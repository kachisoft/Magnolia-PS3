#include "plex_playback_worker.h"
#include "plex_range_play.h"
#include "plex_playback.h"
#include "../player/core/plex_playback_diag.h"
#include "plex_https.h"
#include "plex_network.h"
#include "magnolia_log.h"
#include "magnolia_paths.h"
#ifdef __PPU__
#include "plex_art_cache.h"
#endif
#include "monocypher.h"
#include <time.h>
#ifdef __PPU__
#include <lv2/systime.h>
#include "meminfo.h"
#endif
#include <net/net.h>
#include <sysmodule/sysmodule.h>
#include <sys/thread.h>
#include <lv2/system.h>
#include <unistd.h>
#include <string.h>

static PlexStreamRing ring;
static bool format_verified;
static unsigned char hls_tail[PLEX_TS_PACKET];
static size_t hls_tail_size;
static PlexTsAudio delivered_audio;
static int ready, finished, started, codec_error;
static volatile int cancelled;
static unsigned cancelled_at;
static PlexDiscoveryIO result;
static PlexLibraryServer server;
static int rating_key;
static PlexPlayPlan plan;
static PlexPlayPlan https_fallback_plan;
static PlexPlayDiagnostic diagnostic;
static sys_ppu_thread_t thread;
static PlexTransportStats transport_stats;
static unsigned startup_segments, startup_media_ms;
static unsigned blocked_ms, read_bytes, underruns;
static unsigned presenting, session_underruns;
static unsigned consumed_bytes, published_bytes;
static volatile unsigned starved, producer_wait_since_ms;
static unsigned fallback_stage, fallback_result;
static unsigned timeline_duration;
static uint64_t timeline_sample;
static PlexTimelineTermination timeline_termination;
static int timeline_terminated;

static bool stopping() { return __atomic_load_n(&cancelled,__ATOMIC_ACQUIRE)!=0; }
static bool fallback_allowed(PlexDiscoveryIO code) {
    return !stopping() && code!=PLEX_DISC_IO_CANCELLED && code!=PLEX_DISC_IO_AUTH &&
        code!=PLEX_DISC_IO_TLS && code!=PLEX_DISC_IO_IDENTITY && code!=PLEX_DISC_IO_HTTP_MEDIA_AUTH;
}
static bool trial_startup_failed(PlexDiscoveryIO code,int probe_error,bool format_ok,
                                 const PlexPlayDiagnostic &diag) {
    if(!fallback_allowed(code) || diag.reason==PLEX_REASON_HLS_BUDGET ||
       diag.reason==PLEX_REASON_HLS_BUFFER ||
       diag.reason==PLEX_REASON_PERMISSION || diag.reason==PLEX_REASON_SUBTITLE ||
       diag.reason==PLEX_REASON_STALE_VERSION || diag.stage==PLEX_STAGE_IDENTITY)
        return false;
    return probe_error || (code==PLEX_DISC_IO_OK && !format_ok) ||
        code==PLEX_DISC_IO_TIMEOUT || code==PLEX_DISC_IO_HTTP ||
        code==PLEX_DISC_IO_RESPONSE || code==PLEX_DISC_IO_UNSUPPORTED;
}
static void discard_unpublished_input() {
    plex_ring_reset(&ring);
    hls_tail_size=0;
    transport_stats.hls_fill_deadline=0;
    codec_error=0;
    format_verified=false;
    transport_stats.gate_ready=0;
    startup_segments=startup_media_ms=0;
    delivered_audio={};
    __atomic_store_n(&transport_stats.http_input_failed,0,__ATOMIC_RELEASE);
    __atomic_store_n(&transport_stats.input_done,0,__ATOMIC_RELEASE);
    __atomic_store_n(&transport_stats.input_complete,0,__ATOMIC_RELEASE);
}
static void publish_ready(unsigned threshold) {
    transport_stats.gate_ready=1;
    magnolia_event(MAG_PLAY_GATE,1,(int)plex_ring_size(&ring),threshold);
    __atomic_store_n(&ready,1,__ATOMIC_RELEASE);
}
static bool playback_session(char (&session)[33]) {
    unsigned char random[16];
    if(sysGetRandomNumber(random,sizeof random)!=0) return false;
    const char hex[]="0123456789abcdef";
    for(unsigned i=0;i<sizeof random;++i) {
        session[2*i]=hex[random[i]>>4];
        session[2*i+1]=hex[random[i]&15];
    }
    session[32]=0;
    return true;
}

struct TimelineContext {
    const char *ca;
    const char *session;
    int finished;
};

static uint64_t timeline_millis() {
#ifdef __PPU__
    return (uint64_t)sysGetSystemTime()/1000;
#else
    struct timespec t={};
    clock_gettime(CLOCK_MONOTONIC,&t);
    return (uint64_t)t.tv_sec*1000+(uint64_t)t.tv_nsec/1000000;
#endif
}

static void timeline_worker(void *arg) {
    auto &context=*static_cast<TimelineContext *>(arg);
    PlexTimelineState previous=PLEX_TIMELINE_NONE;
    uint64_t last=0;
    while(!stopping()) {
        const auto sample=__atomic_load_n(&timeline_sample,__ATOMIC_ACQUIRE);
        const auto state=static_cast<PlexTimelineState>(sample>>32);
        const auto now=timeline_millis();
        const bool changed=state!=previous && (!last || now-last>=1000);
        if(state!=PLEX_TIMELINE_NONE && state!=PLEX_TIMELINE_STOPPED &&
           (changed || now-last>=10000)) {
            PlexTimelineTermination termination={};
            const char *session=__atomic_load_n(&context.session,__ATOMIC_ACQUIRE);
            const auto result=plex_media_timeline(&server,context.ca,rating_key,session,
                state,(unsigned)sample,timeline_duration,&termination);
            if(termination.code) {
                timeline_termination=termination;
                __atomic_store_n(&timeline_terminated,1,__ATOMIC_RELEASE);
                plex_https_cancel(&cancelled);
                break;
            }
            if(result==PLEX_DISC_IO_AUTH) {
                __atomic_store_n(&context.finished,1,__ATOMIC_RELEASE);
                sysThreadExit(0);
                return;
            }
            previous=state;
            last=timeline_millis();
        }
        usleep(100000);
    }
    const auto sample=__atomic_load_n(&timeline_sample,__ATOMIC_ACQUIRE);
    if(sample) {
        const auto status=plex_media_timeline(&server,context.ca,rating_key,
            __atomic_load_n(&context.session,__ATOMIC_ACQUIRE),
            PLEX_TIMELINE_STOPPED,(unsigned)sample,timeline_duration,nullptr);
#ifdef __PPU__
        if(status==PLEX_DISC_IO_OK) {
            // Continue Watching may change membership even with the same title metadata.
            PlexLibraryRequest request={};
            PlexArtKey key;
            request.kind=PLEX_LIB_DETAIL;
            request.id=rating_key;
            plex_cache_scoped_key(&key,server.cache_scope,server.identifier,&request);
            plex_cache_progress_invalidate(MAGNOLIA_LIBRARY,&key);
            request.kind=PLEX_LIB_CONTINUE;
            request.id=0;
            plex_cache_scoped_key(&key,server.cache_scope,server.identifier,&request);
            plex_cache_progress_invalidate(MAGNOLIA_LIBRARY,&key);
        }
#else
        (void)status;
#endif
    }
    __atomic_store_n(&context.finished,1,__ATOMIC_RELEASE);
    sysThreadExit(0);
}

void plex_play_timeline(PlexTimelineState state,unsigned position) {
    if(!timeline_duration || state<PLEX_TIMELINE_PLAYING || state>PLEX_TIMELINE_STOPPED) return;
    if(position>timeline_duration) position=timeline_duration;
    __atomic_store_n(&timeline_sample,((uint64_t)state<<32)|position,__ATOMIC_RELEASE);
}
bool plex_play_terminated() {
    return __atomic_load_n(&timeline_terminated,__ATOMIC_ACQUIRE)!=0;
}
const char *plex_play_termination_text() {
    return plex_play_terminated()?timeline_termination.text:"";
}
static unsigned startup_target() {
    return plan.range_transport?PLEX_STREAM_CAP/2:PLEX_HLS_TARGET;
}

static void publish_if_full() {
    const unsigned target=startup_target();
    if(format_verified && !plex_play_ready() && plex_ring_size(&ring)>=target)
        publish_ready(target);
}

static bool range_failed() {
    return plan.range_transport && __atomic_load_n(&transport_stats.range_failed,__ATOMIC_ACQUIRE);
}
static bool enqueue(const void *bytes,size_t size) {
    const auto *p=(const unsigned char *)bytes;
    unsigned waited=0;
    unsigned blocked_since=0;
    while(size && !stopping() && !range_failed()) {
        size_t n=plex_ring_put(&ring,p,size);
        size-=n;
        p+=n;
        publish_if_full();
        if(!n) {
            if(!blocked_since) {
                blocked_since=(unsigned)timeline_millis();
                if(!blocked_since) blocked_since=1;
                __atomic_store_n(&producer_wait_since_ms,blocked_since,__ATOMIC_RELEASE);
            }
            usleep(plan.range_transport?1000:5000);
        } else if(blocked_since) {
            waited+=(unsigned)timeline_millis()-blocked_since;
            blocked_since=0;
            __atomic_store_n(&producer_wait_since_ms,0,__ATOMIC_RELEASE);
        }
    }
    if(blocked_since) {
        waited+=(unsigned)timeline_millis()-blocked_since;
        __atomic_store_n(&producer_wait_since_ms,0,__ATOMIC_RELEASE);
    }
    if(waited) __atomic_add_fetch(&blocked_ms,waited,__ATOMIC_RELAXED);
    return !stopping() && !range_failed();
}
static void accept_format() {
    __atomic_store_n(&transport_stats.startup_stage,PLEX_STAGE_FORMAT,__ATOMIC_RELAXED);
    magnolia_event(MAG_AUDIO_STARTUP,plan.audio,delivered_audio.codec,delivered_audio.channels);
    if(plex_plan_uses_hls(&plan)) {
        transport_stats.hls_fill_deadline=timeline_millis()+PLEX_HLS_REFILL_MS;
        magnolia_event(MAG_HLS_PAYLOAD,plan.audio,delivered_audio.codec,delivered_audio.probe_flags);
    }
    format_verified=true;
}
static bool accept_dts_core() {
    if(stopping() || codec_error || format_verified ||
       !(delivered_audio.probe_flags&PLEX_TS_DTS_CORE_READY)) return false;
    plan.dts_core_delivery=1;
    plan.channels=delivered_audio.channels;
    diagnostic.accepted_channels=plan.channels;
    accept_format();
    return true;
}

static bool receive_packets(const unsigned char *bytes,size_t size) {
    if(stopping()) return false;
    size_t consumed=0;
    if(!format_verified) {
        // Bound codec inspection independently of the transport ring size.
        constexpr size_t probe_limit=PLEX_TS_PREFIX/PLEX_TS_PACKET*PLEX_TS_PACKET;
        const size_t remaining=probe_limit-plex_ring_size(&ring);
        consumed=plex_ring_put(&ring,bytes,size<remaining?size:remaining);
        const size_t prefix=plex_ring_size(&ring);
        const int match=plex_ts_inspect(ring.bytes,prefix,&plan,&delivered_audio);
        if(match<0 || (!match && prefix>=probe_limit && !accept_dts_core())) {
            magnolia_event(MAG_AUDIO_STARTUP,plan.audio,delivered_audio.codec,match<0?-1:0);
            magnolia_event(MAG_PLAY_GATE,-1,(int)prefix,PLEX_TS_PREFIX);
            codec_error=1;
            return false;
        }
        if(match>0) accept_format();
        if(!format_verified) return true;
        publish_if_full();
    }
    return enqueue(bytes+consumed,size-consumed);
}

static size_t receive(void *,const void *data,size_t size) {
    const auto *bytes=static_cast<const unsigned char *>(data);
    if(plan.range_transport) return receive_packets(bytes,size)?size:0;

    // Curl callbacks can split a TS packet. Keep its tail outside the ring
    // until the transport's sync checks and the remaining packet bytes arrive.
    size_t used=0;
    if(hls_tail_size) {
        const size_t need=PLEX_TS_PACKET-hls_tail_size;
        used=size<need?size:need;
        memcpy(hls_tail+hls_tail_size,bytes,used);
        hls_tail_size+=used;
        if(hls_tail_size<PLEX_TS_PACKET) return stopping()?0:size;
        if(!receive_packets(hls_tail,PLEX_TS_PACKET)) return 0;
        hls_tail_size=0;
    }
    const size_t whole=(size-used)/PLEX_TS_PACKET*PLEX_TS_PACKET;
    if(whole && !receive_packets(bytes+used,whole)) return 0;
    hls_tail_size=size-used-whole;
    if(hls_tail_size) memcpy(hls_tail,bytes+used+whole,hls_tail_size);
    return stopping()?0:size;
}

static int startup_segment(int sequence,unsigned media_ms,unsigned body_bytes) {
    if(plex_play_ready()) return 1;
    ++startup_segments;
    // A one-packet resume segment cannot contain a complete A/V program.
    if(body_bytes>PLEX_TS_PACKET) startup_media_ms+=media_ms;
    if(startup_segments<=3)
        magnolia_event(MAG_HLS_PROBE,sequence,body_bytes,delivered_audio.probe_flags);
    if(!format_verified && startup_segments>=3 && startup_media_ms>=6000) accept_dts_core();
    if(!format_verified && startup_segments>=3 && startup_media_ms>=6000) {
        magnolia_event(MAG_HLS_PROBE,sequence,body_bytes,delivered_audio.probe_flags);
        magnolia_event(MAG_PLAY_GATE,-1,(int)plex_ring_size(&ring),PLEX_TS_PREFIX);
        codec_error=1;
        return 0;
    }
    return 1;
}

static bool prepare_ring(bool hls) {
    const unsigned allocation=hls?PLEX_HLS_ALLOC:PLEX_STREAM_CAP;
    if(plex_play_capacity()==(hls?PLEX_HLS_TARGET:PLEX_STREAM_CAP)) return true;
    if(plex_ring_allocate(&ring,allocation,hls?PLEX_HLS_TARGET:PLEX_STREAM_CAP)) {
#ifdef __PPU__
        playback_memory_sample(hls?PLAY_MEMORY_HLS:PLAY_MEMORY_ADAPTER);
        u32 memory,low;
        const bool valid=playback_memory_read(&memory,&low);
        magnolia_event(MAG_PLAY_BUFFER,(int)(allocation/1024),valid?(int)memory:-1,hls);
#endif
        return true;
    }
    magnolia_event(MAG_PLAY_BUFFER,-1,(int)(allocation/1024),hls);
    return false;
}

static PlexDiscoveryIO fetch_hls(const char *ca,const char *session) {
    __atomic_store_n(&transport_stats.range_coverage,0,__ATOMIC_RELEASE);
    if(!prepare_ring(true)) {
        diagnostic.stage=PLEX_STAGE_FORMAT;
        diagnostic.reason=PLEX_REASON_BUFFER_MEMORY;
        return PLEX_DISC_IO_SETUP;
    }
    return plex_media_fetch(&server,ca,&cancelled,rating_key,session,&plan,
        receive,nullptr,&diagnostic,&transport_stats);
}

static void work(void *) {
    static const char ca[]=MAGNOLIA_CA_FILE;
    result=PLEX_DISC_IO_SETUP;
    char session[33],audio_sessions[6][33],https_session[33],credential_session[33];
    unsigned audio_sessions_used=0;
    if(!stopping() && playback_session(session)) {
#ifdef __PPU__
        if(plex_network_ready()) {
#else
        if(sysModuleLoad(SYSMODULE_NET)<0) goto done;
        const bool network=netInitialize()>=0;
        if(network && plex_https_init()) {
#endif
            TimelineContext timeline={ca,session,0};
            sys_ppu_thread_t reporter=0;
            char name[]="magnolia_timeline";
            const bool reporting=timeline_duration &&
                sysThreadCreate(&reporter,timeline_worker,&timeline,1800,96*1024,THREAD_JOINABLE,name)==0;
            int fallback_stage=0,fallback_result=0;
            const char *route_session=session;
            bool authorized=true,subtitle_missing=false;
            if(plan.media_scheme==PLEX_MEDIA_HTTP) {
                result=plex_media_prepare_http(&server,ca,&cancelled);
                authorized=result==PLEX_DISC_IO_OK;
                if(authorized) result=PLEX_DISC_IO_SETUP;
            }
            for(;;) {
                const PlexPlayPlan requested=plan;
                transport_stats.hls_audio_attempt=PLEX_HLS_AUDIO_INITIAL;
                if(authorized) {
                    const bool tried_range=plan.original_audio!=0;
                    if(tried_range) {
                        __atomic_store_n(&transport_stats.startup_stage,PLEX_STAGE_ORIGINAL,__ATOMIC_RELAXED);
                        diagnostic.stage=PLEX_STAGE_ORIGINAL;
                        if(!prepare_ring(false)) {
                            diagnostic.reason=PLEX_REASON_BUFFER_MEMORY;
                            result=PLEX_DISC_IO_SETUP;
                            break;
                        }
                        result=plex_range_play(&server,ca,&cancelled,route_session,&plan,receive,nullptr,&subtitle_missing,&transport_stats);
                        if(!plex_play_ready() && !stopping() && result!=PLEX_DISC_IO_OK)
                            magnolia_event(MAG_PLAY_FALLBACK,PLEX_STAGE_ORIGINAL,result,requested.media_scheme);
                        if(!plex_play_ready() && result!=PLEX_DISC_IO_OK && plan.embedded_subtitle)
                            diagnostic.reason=PLEX_REASON_LOCAL_SUBTITLE;
                    }
                    if(subtitle_missing) {
                        fallback_stage=PLEX_STAGE_ORIGINAL;
                        fallback_result=result;
                        break;
                    }
                    if((!tried_range || (!plex_play_ready() && (result!=PLEX_DISC_IO_OK || !format_verified))) &&
                       fallback_allowed(result)) {
                        if(tried_range) {
                            fallback_stage=PLEX_STAGE_ORIGINAL;
                            fallback_result=codec_error || result==PLEX_DISC_IO_OK?PLEX_DISC_IO_UNSUPPORTED:result;
                            discard_unpublished_input();
                            plan=requested;
                            plan.range_failed=1;
                        }
                        if(plan.embedded_subtitle!=PLEX_EMBEDDED_NONE) {
                            diagnostic.reason=PLEX_REASON_LOCAL_SUBTITLE;
                            if(result==PLEX_DISC_IO_OK) result=PLEX_DISC_IO_UNSUPPORTED;
                        } else {
                            result=fetch_hls(ca,route_session);
                        }
                    }
                }
                // A clean end can't supply any more extensions. Keep the
                // buffered core if the full program already passed validation.
                if(result==PLEX_DISC_IO_OK && accept_dts_core()) publish_ready(0);
                // Retire each rejected startup before publishing the next
                // session or exposing any of its buffered data to playback.
                const bool trial=plex_hls_lossless_trial(&plan);
                const bool legacy_retry=!trial && plex_hls_audio_retryable(&plan) &&
                    (codec_error || diagnostic.reason==PLEX_REASON_HLS_INIT ||
                     (result==PLEX_DISC_IO_OK && !format_verified)) && fallback_allowed(result);
                if(authorized && !plex_play_ready() &&
                   (legacy_retry || (trial && trial_startup_failed(result,codec_error,format_verified,diagnostic)))) {
                    for(int attempt=0;attempt<(trial?2:1);++attempt) {
                        if(stopping() || audio_sessions_used>=sizeof audio_sessions/sizeof *audio_sessions) break;
                        auto &audio_session=audio_sessions[audio_sessions_used++];
                        if(!playback_session(audio_session)) break;
                        fallback_stage=trial && diagnostic.stage && !codec_error?
                            diagnostic.stage:PLEX_STAGE_FORMAT;
                        fallback_result=codec_error || result==PLEX_DISC_IO_OK?PLEX_DISC_IO_UNSUPPORTED:result;
                        if(trial) {
                            magnolia_event(MAG_HLS_PAYLOAD,plan.audio,delivered_audio.codec,delivered_audio.probe_flags);
                            magnolia_event(MAG_HLS_AUDIO_RETRY,fallback_stage,fallback_result,diagnostic.reason);
                        }
                        discard_unpublished_input();
                        transport_stats.hls_audio_attempt=trial?
                            (attempt==0?PLEX_HLS_AUDIO_SURROUND:PLEX_HLS_AUDIO_AAC):PLEX_HLS_AUDIO_INITIAL;
                        if(plan.mode==PLEX_PLAN_REMUX) plan.mode=PLEX_PLAN_AUDIO;
                        plan.copy_audio=0;
                        plan.max_conversion_channels=6;
                        plan.audio=PLEX_CODEC_AAC;
                        plan.channels=2;
                        __atomic_store_n(&timeline.session,(const char *)audio_session,__ATOMIC_RELEASE);
                        diagnostic={};
                        result=fetch_hls(ca,audio_session);
                        if(plex_play_ready() || plan.audio!=PLEX_CODEC_EAC3 ||
                           !trial_startup_failed(result,codec_error,format_verified,diagnostic)) break;
                    }
                }
                if(requested.media_scheme==PLEX_MEDIA_HTTP && result==PLEX_DISC_IO_HTTP_MEDIA_AUTH &&
                   server.http_delegation[0] && !plex_play_ready() && !stopping()) {
                    crypto_wipe(server.http_delegation,sizeof server.http_delegation);
                    result=plex_media_http_server_fallback(&server);
                    if(result==PLEX_DISC_IO_OK) {
                        if(!playback_session(credential_session)) { result=PLEX_DISC_IO_SETUP; break; }
                        discard_unpublished_input();
                        route_session=credential_session;
                        __atomic_store_n(&timeline.session,route_session,__ATOMIC_RELEASE);
                        plan=requested;
                        diagnostic={};
                        result=PLEX_DISC_IO_SETUP;
                        continue;
                    }
                }
                if(requested.media_scheme!=PLEX_MEDIA_HTTP || plex_play_ready() || stopping() ||
                   diagnostic.reason==PLEX_REASON_HLS_BUDGET ||
                   diagnostic.reason==PLEX_REASON_HLS_BUFFER || diagnostic.reason==PLEX_REASON_BUFFER_MEMORY ||
                   (!plex_media_can_retry_https(result) &&
                    !(result==PLEX_DISC_IO_OK && !format_verified))) break;
                if(!https_fallback_plan.mode) {
                    if(requested.embedded_subtitle) diagnostic.reason=PLEX_REASON_LOCAL_SUBTITLE;
                    break;
                }
                if(!playback_session(https_session)) { result=PLEX_DISC_IO_SETUP; break; }
                fallback_stage=diagnostic.stage;
                fallback_result=codec_error?PLEX_DISC_IO_UNSUPPORTED:result;
                discard_unpublished_input();
                route_session=https_session;
                __atomic_store_n(&timeline.session,route_session,__ATOMIC_RELEASE);
                plan=https_fallback_plan;
                diagnostic={};
                result=PLEX_DISC_IO_SETUP;
                authorized=true;
            }
            diagnostic.fallback_stage=fallback_stage;
            diagnostic.fallback_result=fallback_result;
            if(fallback_stage) {
                __atomic_store_n(&::fallback_stage,(unsigned)fallback_stage,__ATOMIC_RELEASE);
                __atomic_store_n(&::fallback_result,(unsigned)fallback_result,__ATOMIC_RELEASE);
                magnolia_event(MAG_PLAY_FALLBACK,fallback_stage,fallback_result);
            }
            if(result==PLEX_DISC_IO_OK && format_verified && !stopping() && !plex_play_ready())
                publish_ready(0); // Clean EOF is the only short-fill exception.
            if(codec_error || (result==PLEX_DISC_IO_OK && !format_verified)) {
                diagnostic.stage=PLEX_STAGE_FORMAT;
                if(plex_plan_uses_hls(&plan))
                    diagnostic.reason=PLEX_REASON_HLS_INIT;
                result=PLEX_DISC_IO_UNSUPPORTED;
            }
            if(plex_play_ready() && plan.mode==PLEX_PLAN_DIRECT) diagnostic.confirmed=1;
            if(!subtitle_missing && plan.media_scheme==PLEX_MEDIA_HTTP && plex_media_can_retry_https(result) &&
               diagnostic.reason!=PLEX_REASON_HLS_BUDGET && diagnostic.reason!=PLEX_REASON_HLS_BUFFER &&
               diagnostic.reason!=PLEX_REASON_BUFFER_MEMORY)
                __atomic_store_n(&transport_stats.http_input_failed,1,__ATOMIC_RELEASE);
            __atomic_store_n(&transport_stats.input_complete,result==PLEX_DISC_IO_OK && format_verified && !stopping(),
                __ATOMIC_RELEASE);
            if(reporting) {
                __atomic_store_n(&transport_stats.input_done,1,__ATOMIC_RELEASE);
                if(!plex_play_ready()) plex_https_cancel(&cancelled);
                // Keep the lease until playback drains and the UI requests
                // shutdown. The reporter owns its own curl handle.
                u64 status;
                while(!__atomic_load_n(&timeline.finished,__ATOMIC_ACQUIRE)) usleep(10000);
                sysThreadJoin(reporter,&status);
            }
#ifndef __PPU__
            plex_https_cleanup();
#endif
        }
#ifndef __PPU__
        if(network) netDeinitialize();
        sysModuleUnload(SYSMODULE_NET);
#endif
    }
#ifndef __PPU__
done:
#endif
    if(stopping() && result==PLEX_DISC_IO_SETUP) result=PLEX_DISC_IO_CANCELLED;
    magnolia_event(MAG_PLAY_DONE,diagnostic.stage,result,diagnostic.http);
    crypto_wipe(&server,sizeof server);
    __atomic_store_n(&finished,1,__ATOMIC_RELEASE);
    sysThreadExit(0);
}

bool plex_play_start(const PlexLibraryServer &selected,int id,const PlexPlayPlan &chosen,
                     unsigned duration_ms,const PlexPlayPlan *https_fallback,uint64_t resumed_hls_budget) {
    if(started || id<=0 || !chosen.mode || chosen.mode==PLEX_PLAN_DIRECT ||
       (https_fallback && https_fallback->mode==PLEX_PLAN_DIRECT)) return false;
    plex_ring_reset(&ring);
    hls_tail_size=0;
    transport_stats.hls_fill_deadline=0;
    format_verified=false;
    delivered_audio={};
    codec_error=0;
    ready=finished=0;
    result=PLEX_DISC_IO_SETUP;
    __atomic_store_n(&cancelled,0,__ATOMIC_RELAXED);
    cancelled_at=0;
    rating_key=id;
    plan=chosen;
    https_fallback_plan=https_fallback?*https_fallback:PlexPlayPlan{};
    diagnostic={};
    transport_stats={};
    startup_segments=startup_media_ms=0;
    transport_stats.gate_required=1;
    transport_stats.startup_segment=startup_segment;
    transport_stats.hls_began_ms=resumed_hls_budget;
    blocked_ms=read_bytes=underruns=consumed_bytes=published_bytes=0;
    __atomic_store_n(&presenting,0,__ATOMIC_RELAXED);
    __atomic_store_n(&starved,0,__ATOMIC_RELAXED);
    __atomic_store_n(&producer_wait_since_ms,0,__ATOMIC_RELAXED);
    __atomic_store_n(&fallback_stage,0,__ATOMIC_RELAXED);
    __atomic_store_n(&fallback_result,0,__ATOMIC_RELAXED);
    timeline_duration=duration_ms;
    __atomic_store_n(&timeline_terminated,0,__ATOMIC_RELAXED);
    timeline_termination={};
    __atomic_store_n(&timeline_sample,0,__ATOMIC_RELAXED);
    server=selected;
    magnolia_event(MAG_PLAY_START,chosen.mode,chosen.original_audio,chosen.kbps);
    char name[]="plex_stream";
    if(sysThreadCreate(&thread,work,nullptr,1500,128*1024,THREAD_JOINABLE,name)!=0) {
        crypto_wipe(&server,sizeof server);
        return false;
    }
    started=1;
    return true;
}
bool plex_play_active() { return started!=0; }
uint64_t plex_play_hls_budget_after_reap() { return started?0:transport_stats.hls_began_ms; }
uint64_t plex_play_range_coverage() {
    return __atomic_load_n(&transport_stats.range_coverage,__ATOMIC_ACQUIRE);
}
bool plex_play_ready() { return __atomic_load_n(&ready,__ATOMIC_ACQUIRE)!=0; }
int plex_play_startup_stage() { return __atomic_load_n(&transport_stats.startup_stage,__ATOMIC_RELAXED); }
PlexPlayPlan plex_play_accepted_plan() { return plan; }
PlexTsAudio plex_play_delivered_audio() { return plex_play_ready()?delivered_audio:PlexTsAudio{}; }
bool plex_play_input_ended() {
    return __atomic_load_n(&transport_stats.input_done,__ATOMIC_ACQUIRE) ||
           __atomic_load_n(&finished,__ATOMIC_ACQUIRE);
}
bool plex_play_input_complete() {
    return (plex_play_ready() || __atomic_load_n(&finished,__ATOMIC_ACQUIRE)) &&
        __atomic_load_n(&transport_stats.input_complete,__ATOMIC_ACQUIRE)!=0;
}
bool plex_play_http_failed() {
    return __atomic_load_n(&transport_stats.http_input_failed,__ATOMIC_ACQUIRE)!=0;
}
bool plex_play_starved() { return __atomic_load_n(&starved,__ATOMIC_ACQUIRE)!=0; }
unsigned plex_play_capacity() { return (unsigned)plex_ring_capacity(&ring); }
unsigned plex_play_buffered() {
    const size_t bytes=plex_ring_size(&ring);
    // An observer can straddle a consumer advance and a producer refill.
    return (unsigned)bytes;
}
void plex_play_cancel() {
    if(started && !stopping()) {
        cancelled_at=(unsigned)timeline_millis();
        plex_https_cancel(&cancelled);
    }
}
bool plex_play_reap() {
    if(!started || !__atomic_load_n(&finished,__ATOMIC_ACQUIRE)) return false;
    u64 status;
    if(sysThreadJoin(thread,&status)!=0) return false;
    __atomic_store_n(&ready,0,__ATOMIC_RELEASE);
    started=0;
    if(cancelled_at)
        magnolia_event(MAG_PLAY_CANCEL,(int)((unsigned)timeline_millis()-cancelled_at),result,plan.range_transport);
    plex_ring_release(&ring);
    return true;
}
PlexDiscoveryIO plex_play_result() {
    return __atomic_load_n(&finished,__ATOMIC_ACQUIRE)?result:PLEX_DISC_IO_OK;
}
PlexPlayDiagnostic plex_play_diagnostic() {
    return __atomic_load_n(&finished,__ATOMIC_ACQUIRE)?diagnostic:PlexPlayDiagnostic{};
}
static void publish_consumed() {
    if(consumed_bytes==published_bytes) return;
    published_bytes=consumed_bytes;
    __atomic_store_n(&read_bytes,published_bytes,__ATOMIC_RELAXED);
}
void plex_play_stats_begin() { __atomic_store_n(&session_underruns,0,__ATOMIC_RELAXED); }
void plex_play_mark_presenting() { __atomic_store_n(&presenting,1,__ATOMIC_RELEASE); }
unsigned plex_play_session_underruns() { return __atomic_load_n(&session_underruns,__ATOMIC_RELAXED); }

static void note_starved() {
    publish_consumed();
    if(!__atomic_load_n(&starved,__ATOMIC_RELAXED)) {
        __atomic_add_fetch(&underruns,1,__ATOMIC_RELAXED);
        if(__atomic_load_n(&presenting,__ATOMIC_ACQUIRE))
            __atomic_add_fetch(&session_underruns,1,__ATOMIC_RELAXED);
        __atomic_store_n(&starved,1,__ATOMIC_RELEASE);
    }
}
bool plex_play_readable() {
    if(plex_ring_size(&ring)>=PLEX_TS_PACKET || stopping() || __atomic_load_n(&finished,__ATOMIC_ACQUIRE)
       || __atomic_load_n(&transport_stats.input_done,__ATOMIC_ACQUIRE)) {
        __atomic_store_n(&starved,0,__ATOMIC_RELEASE);
        return true;
    }
    note_starved();
    return false;
}
int plex_play_read(uint8_t *out,int count) {
    if(count<=0 || stopping()) return -1;
    if(!plex_ring_get(&ring,out,(size_t)count)) {
        publish_consumed();
        if(!plex_play_input_ended()) return 0;
        // A producer can publish its final packet between the first check and EOF.
        if(!plex_ring_get(&ring,out,(size_t)count)) return -1;
    }
    // The prefill and decode threads consume in sequence. Publish the
    // telemetry in batches so it doesn't need a PPU atomic RMW per packet.
    consumed_bytes+=(unsigned)count;
    if(consumed_bytes-published_bytes>=32*PLEX_TS_PACKET) publish_consumed();
    return 1;
}
int plex_play_read_packets(uint8_t *out,unsigned max_packets) {
    if(!max_packets || stopping()) return -1;
    size_t packets=plex_ring_get_packets(&ring,out,max_packets);
    if(!packets) {
        if(!plex_play_input_ended()) { note_starved(); return 0; }
        // EOF is published after the final write. Recheck the cursor after
        // acquiring EOF so that a final batch cannot be lost.
        packets=plex_ring_get_packets(&ring,out,max_packets);
        if(!packets) {
            publish_consumed();
            __atomic_store_n(&starved,0,__ATOMIC_RELEASE);
            return -1;
        }
    }
    if(__atomic_load_n(&starved,__ATOMIC_RELAXED))
        __atomic_store_n(&starved,0,__ATOMIC_RELEASE);
    consumed_bytes+=(unsigned)packets*PLEX_TS_PACKET;
    if(consumed_bytes-published_bytes>=32*PLEX_TS_PACKET) publish_consumed();
    return (int)packets;
}
PlexPlaybackStats plex_play_stats() {
    const unsigned range_requests=__atomic_load_n(&transport_stats.range_requests,__ATOMIC_ACQUIRE);
    const unsigned body_callback_seen=__atomic_load_n(&transport_stats.body_callback_seen,__ATOMIC_ACQUIRE);
    const unsigned body_entry_ms=__atomic_load_n(&transport_stats.body_entry_ms,__ATOMIC_RELAXED);
    const unsigned body_callback_active=__atomic_load_n(&transport_stats.body_callback_active,__ATOMIC_ACQUIRE);
    const unsigned body_active_since_ms=__atomic_load_n(&transport_stats.body_active_since_ms,__ATOMIC_RELAXED);
    const unsigned body_processing_ms=__atomic_load_n(&transport_stats.body_processing_ms,__ATOMIC_RELAXED);
    unsigned total_blocked=__atomic_load_n(&blocked_ms,__ATOMIC_RELAXED);
    const unsigned wait_since=__atomic_load_n(&producer_wait_since_ms,__ATOMIC_ACQUIRE);
    if(wait_since) total_blocked+=(unsigned)timeline_millis()-wait_since;
    return {{__atomic_load_n(&transport_stats.active_segment,__ATOMIC_RELAXED),
             __atomic_load_n(&transport_stats.segment,__ATOMIC_RELAXED),
             __atomic_load_n(&transport_stats.bytes,__ATOMIC_RELAXED),
             __atomic_load_n(&transport_stats.duration_ms,__ATOMIC_RELAXED),
             __atomic_load_n(&transport_stats.wait_ms,__ATOMIC_RELAXED),
             __atomic_load_n(&transport_stats.failures,__ATOMIC_RELAXED),0,
             __atomic_load_n(&transport_stats.segment_sink_ms,__ATOMIC_RELAXED),
             __atomic_load_n(&transport_stats.media_ms,__ATOMIC_RELAXED),
             __atomic_load_n(&transport_stats.first_body_ms,__ATOMIC_RELAXED),
             __atomic_load_n(&transport_stats.request_gap_ms,__ATOMIC_RELAXED),
             __atomic_load_n(&transport_stats.new_connections,__ATOMIC_RELAXED),
             __atomic_load_n(&transport_stats.recv_requested_kib,__ATOMIC_RELAXED),
             __atomic_load_n(&transport_stats.recv_before_kib,__ATOMIC_RELAXED),
             __atomic_load_n(&transport_stats.recv_after_kib,__ATOMIC_RELAXED),
             __atomic_load_n(&transport_stats.recv_option_error,__ATOMIC_RELAXED),range_requests,
             __atomic_load_n(&transport_stats.range_last_ms,__ATOMIC_RELAXED),
             __atomic_load_n(&transport_stats.range_last_bytes,__ATOMIC_RELAXED),
             __atomic_load_n(&transport_stats.payload_kbps,__ATOMIC_RELAXED),
             __atomic_load_n(&transport_stats.read_wait_ms,__ATOMIC_RELAXED),
             __atomic_load_n(&transport_stats.remux_ms,__ATOMIC_RELAXED),
             __atomic_load_n(&transport_stats.dispatch_us,__ATOMIC_RELAXED),
             __atomic_load_n(&transport_stats.callback_count,__ATOMIC_RELAXED),
             __atomic_load_n(&transport_stats.callback_bytes,__ATOMIC_RELAXED),
             __atomic_load_n(&transport_stats.callback_max_bytes,__ATOMIC_RELAXED),
             __atomic_load_n(&transport_stats.payload_bytes_total,__ATOMIC_RELAXED),
             body_entry_ms,
             __atomic_load_n(&transport_stats.body_gap_ms,__ATOMIC_RELAXED),
             body_processing_ms,
             body_active_since_ms,
             body_callback_seen,
             body_callback_active,
             __atomic_load_n(&transport_stats.http_input_failed,__ATOMIC_ACQUIRE),
             __atomic_load_n(&transport_stats.input_complete,__ATOMIC_ACQUIRE),
             (unsigned)plex_play_startup_stage(),0,0,nullptr,0,PLEX_HLS_AUDIO_INITIAL,
             __atomic_load_n(&transport_stats.range_coverage,__ATOMIC_ACQUIRE),
             __atomic_load_n(&transport_stats.range_failed,__ATOMIC_ACQUIRE),0,
             __atomic_load_n(&transport_stats.range_capacity,__ATOMIC_ACQUIRE),
             __atomic_load_n(&transport_stats.range_target,__ATOMIC_RELAXED),
             __atomic_load_n(&transport_stats.range_sparse_requests,__ATOMIC_RELAXED),
             __atomic_load_n(&transport_stats.range_busy_since_ms,__ATOMIC_ACQUIRE),
             __atomic_load_n(&transport_stats.range_position,__ATOMIC_RELAXED)},
            plex_play_buffered(),total_blocked,
            __atomic_load_n(&read_bytes,__ATOMIC_RELAXED),__atomic_load_n(&underruns,__ATOMIC_RELAXED),
            plan.range_transport?PLEX_ROUTE_RANGE:PLEX_ROUTE_HLS,
            __atomic_load_n(&fallback_stage,__ATOMIC_ACQUIRE),
            __atomic_load_n(&fallback_result,__ATOMIC_ACQUIRE),
            __atomic_load_n(&starved,__ATOMIC_ACQUIRE)!=0,
            plex_codec_label(plan.source_audio),plex_codec_label(plan.audio==PLEX_CODEC_DTS && plan.copy_audio && !plan.dts_core_delivery &&
                plex_dts_hd(plan.source_audio)?plan.source_audio:plex_audio_name(plan.audio)),
            plan.source_channels,plan.channels,plan.copy_audio!=0,plan.mode,
            plan.range_transport!=0,
            plan.media_scheme,
            plex_plan_media_ceiling(&plan),
            plex_plan_video_target(&plan)};
}
