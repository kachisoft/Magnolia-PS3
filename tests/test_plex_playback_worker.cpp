#include "plex_playback_worker.h"
#include "plex_playback.h"
#include "plex_https.h"
#include <sys/thread.h>
#include <assert.h>
#include <atomic>
#include <chrono>
#include <stdio.h>
#include <string.h>
#include <thread>

static std::thread thread;
static std::thread reporter;
static thread_local bool timeline_thread;
static std::atomic<unsigned> bytes_written(0);
static std::atomic<unsigned> stopped_position(0);
static std::atomic<char> stopped_session(0), stream_session(0);
static std::atomic<bool> release_cleanup(false);
static int refs, joins;
static bool fail_create, flood, delay_cleanup, terminate;
static unsigned char fixture[PLEX_TS_PREFIX];
static size_t fixture_size;
static unsigned char surround_ts[PLEX_TS_PREFIX];
static size_t surround_size;
static unsigned char truehd_ts[PLEX_TS_PREFIX],dts_core_ts[PLEX_TS_PREFIX];
static size_t truehd_size,dts_core_size;
enum class LosslessCase { None, Valid, Rejected, Timeout, Missing, CoreOnly, CoreEOF, FullMA, BadSurround, Cancelled };
static LosslessCase lossless_case;
static char last_trial_session;
static bool fail_hls_allocation, incomplete_hls;
static std::atomic<bool> pause_fill{false}, fill_paused{false};
extern "C" void *__real_malloc(size_t);
extern "C" void *__wrap_malloc(size_t size) {
    return fail_hls_allocation && size==PLEX_HLS_ALLOC?nullptr:__real_malloc(size);
}
static bool retry_wide;
static char wide_session;
static int original_attempts, server_attempts;
static bool original_subtitle_missing;
static PlexDiscoveryIO original_result=PLEX_DISC_IO_UNSUPPORTED;
static bool reject_plaintext;
static bool reject_delegation;
static char rejected_session;
static PlexDiscoveryIO http_ready=PLEX_DISC_IO_OK;
PlexDiscoveryIO plex_media_prepare_http(PlexLibraryServer *selected,const char *,volatile int *) {
    if(reject_delegation) strcpy(selected->http_delegation,"transient-fixture");
    return http_ready;
}
PlexDiscoveryIO plex_media_http_server_fallback(const PlexLibraryServer *selected) {
    return selected->http_consent==PLEX_HTTP_ALLOW?PLEX_DISC_IO_OK:PLEX_DISC_IO_HTTP_CONSENT;
}
PlexDiscoveryIO plex_range_play(const PlexLibraryServer *,const char *,volatile int *,const char *,
    PlexPlayPlan *plan,PlexMediaWrite sink,void *ctx,bool *started,PlexTransportStats *) {
    assert(plex_play_capacity()==PLEX_STREAM_CAP);
    *started=original_subtitle_missing;
    ++original_attempts;
    if(original_result==PLEX_DISC_IO_OK) {
        plan->range_transport=1;
        plan->mode=PLEX_PLAN_DIRECT;
        assert(sink(ctx,fixture,fixture_size)==fixture_size);
    }
    return original_result;
}

int sysThreadCreate(sys_ppu_thread_t *id,void (*fn)(void *),void *arg,int,int,int flags,char *name) {
    const bool timeline=!strcmp(name,"magnolia_timeline");
    std::thread &target=timeline?reporter:thread;
    assert(!target.joinable() && flags==THREAD_JOINABLE);
    if(fail_create) return -1;
    *id=timeline?2:1;
    target=std::thread([=](){ timeline_thread=timeline; fn(arg); });
    return 0;
}
int sysThreadJoin(sys_ppu_thread_t id,u64 *) {
    if(id==2) reporter.join();
    else { assert(id==1); thread.join(); joins++; }
    return 0;
}
void sysThreadExit(u64) { if(!timeline_thread) assert(!refs); }
uint32_t sysGetRandomNumber(void *out,u64 n) {
    static unsigned next=0;
    memset(out,(++next & 15)*17,n);
    return 0;
}
int sysModuleLoad(int) { assert(refs==0); ++refs; return 0; }
int netInitialize() { assert(refs==1); ++refs; return 0; }
int netDeinitialize() { assert(refs==2); --refs; return 0; }
int sysModuleUnload(int) { assert(refs==1); --refs; return 0; }
extern "C" int plex_https_init() { assert(refs==2); ++refs; return 1; }
extern "C" void plex_https_cleanup() { assert(refs==3); --refs; }
extern "C" void plex_https_cancel(volatile int *flag) { __atomic_store_n(flag,1,__ATOMIC_RELEASE); }
extern "C" void crypto_wipe(void *ptr,size_t size) { memset(ptr,0,size); }
extern "C" PlexDiscoveryIO plex_media_timeline(const PlexLibraryServer *,const char *,int,
    const char *session,PlexTimelineState state,unsigned position,unsigned duration,PlexTimelineTermination *message) {
    assert(duration==60000 && position<=duration);
    if(state==PLEX_TIMELINE_STOPPED) {
        stopped_session.store(session[0]);
        stopped_position.store(position);
    }
    else if(terminate && message) {
        message->code=2005;
        strcpy(message->text,"Stopped by server administrator.");
    }
    return PLEX_DISC_IO_OK;
}
extern "C" PlexDiscoveryIO plex_media_fetch(const PlexLibraryServer *server,const char *,
    volatile int *cancelled,int id,const char *session,PlexPlayPlan *plan,PlexMediaWrite sink,void *ctx,
    PlexPlayDiagnostic *diag,PlexTransportStats *stats) {
    assert(refs==3 && id==9 && strlen(session)==32 && !strcmp(server->token,"mock"));
    assert(plex_plan_uses_hls(plan) && plex_play_capacity()==PLEX_HLS_TARGET);
    ++server_attempts;
    if(lossless_case!=LosslessCase::None) {
        assert(plan->media_scheme==PLEX_MEDIA_HTTP && !plan->media_ceiling_kbps);
        if(stats->hls_audio_attempt==PLEX_HLS_AUDIO_INITIAL) {
            assert(plex_hls_lossless_trial(plan));
            last_trial_session=session[0];
            if(lossless_case==LosslessCase::Cancelled) return PLEX_DISC_IO_CANCELLED;
            if(lossless_case==LosslessCase::Rejected) {
                diag->stage=PLEX_STAGE_DECISION;
                diag->reason=PLEX_REASON_AUDIO;
                return PLEX_DISC_IO_HTTP;
            }
            if(lossless_case==LosslessCase::Timeout) {
                diag->stage=PLEX_STAGE_SEGMENT;
                return PLEX_DISC_IO_TIMEOUT;
            }
            if(lossless_case==LosslessCase::CoreOnly || lossless_case==LosslessCase::CoreEOF ||
               lossless_case==LosslessCase::FullMA) {
                unsigned char null_ts[2*188]={0x47,0x1f,0xff,0x10};
                null_ts[188]=0x47;
                null_ts[189]=0x1f;
                null_ts[190]=0xff;
                null_ts[191]=0x11;
                assert(sink(ctx,dts_core_ts,dts_core_size)==dts_core_size);
                assert(stats->startup_segment(0,2000,dts_core_size) && !plex_play_ready());
                if(lossless_case==LosslessCase::CoreEOF) return PLEX_DISC_IO_OK;
                if(lossless_case==LosslessCase::FullMA) {
                    // Synthetic startup signatures on the fixture's audio PID.
                    // Tests late XLL recognition, not software decoding of XLL.
                    unsigned char xll[188]={0x47,0x01,0x01,0x10,0x64,0x58,0x20,0x25,0x41,0xa2,0x95,0x47};
                    assert(sink(ctx,xll,sizeof xll)==sizeof xll);
                    assert(stats->startup_segment(1,2000,sizeof xll) && !plex_play_ready());
                } else {
                    for(int i=1;i<3;++i) {
                        assert(sink(ctx,null_ts,sizeof null_ts)==sizeof null_ts);
                        assert(stats->startup_segment(i,2000,sizeof null_ts));
                        assert(!plex_play_ready());
                    }
                }
                return PLEX_DISC_IO_OK;
            }
            if(lossless_case==LosslessCase::Missing || lossless_case==LosslessCase::BadSurround) {
                assert(sink(ctx,fixture,fixture_size)==0);
                return PLEX_DISC_IO_UNSUPPORTED;
            }
            assert(sink(ctx,truehd_ts,truehd_size)==truehd_size);
            assert(stats->startup_segment(0,2000,truehd_size) && !plex_play_ready());
            return PLEX_DISC_IO_OK;
        }
        assert(!plan->copy_audio && plan->max_conversion_channels==6 && session[0]!=last_trial_session);
        last_trial_session=session[0];
        if(stats->hls_audio_attempt==PLEX_HLS_AUDIO_SURROUND) {
            plan->audio=PLEX_CODEC_EAC3;
            plan->channels=6;
            if(lossless_case==LosslessCase::BadSurround) {
                assert(sink(ctx,fixture,fixture_size)==0);
                return PLEX_DISC_IO_UNSUPPORTED;
            }
            assert(sink(ctx,surround_ts,surround_size)==surround_size);
            assert(stats->startup_segment(0,2000,surround_size) && !plex_play_ready());
            return PLEX_DISC_IO_OK;
        }
        assert(stats->hls_audio_attempt==PLEX_HLS_AUDIO_AAC && lossless_case==LosslessCase::BadSurround);
        assert(plan->audio==PLEX_CODEC_AAC && plan->channels==2);
        assert(sink(ctx,fixture,fixture_size)==fixture_size);
        assert(stats->startup_segment(0,2000,fixture_size) && !plex_play_ready());
        return PLEX_DISC_IO_OK;
    }
    if(retry_wide) {
        if(plan->channels==8) {
            wide_session=session[0];
            unsigned char no_tables[188*2]={0x47,0x1f,0xff,0x10};
            no_tables[188]=0x47;
            for(int sequence=0;sequence<14;++sequence) {
                assert(sink(ctx,no_tables,188)==188);
                assert(stats->startup_segment(sequence,2000,188) && !plex_play_ready());
            }
            for(int sequence=0;sequence<3;++sequence) {
                assert(sink(ctx,no_tables,sizeof no_tables)==sizeof no_tables);
                assert(stats->startup_segment(sequence,2000,sizeof no_tables)==(sequence<2));
            }
            return PLEX_DISC_IO_UNSUPPORTED;
        }
        assert(plan->max_conversion_channels==6 && !plan->copy_audio &&
               session[0]!=wide_session && plan->offset_ms==10875);
        plan->audio=PLEX_CODEC_EAC3;
        plan->channels=6;
        assert(surround_size<PLEX_STREAM_CAP/2 && sink(ctx,surround_ts,surround_size)==surround_size);
        assert(!plex_play_ready() && stats->startup_segment(0,2000,surround_size));
        assert(!plex_play_ready());
        return PLEX_DISC_IO_OK;
    }
    if(reject_delegation && plan->media_scheme==PLEX_MEDIA_HTTP) {
        if(server->http_delegation[0]) {
            rejected_session=session[0];
            return PLEX_DISC_IO_HTTP_MEDIA_AUTH;
        }
        assert(server->http_consent==PLEX_HTTP_ALLOW && session[0]!=rejected_session);
    }
    if(reject_plaintext && plan->media_scheme==PLEX_MEDIA_HTTP) {
        assert(plan->media_ceiling_kbps==0);
        rejected_session=session[0];
        return PLEX_DISC_IO_AUTH;
    }
    if(reject_plaintext) {
        assert(plan->media_scheme==PLEX_MEDIA_HTTPS && plan->media_ceiling_kbps==5000);
        assert(plan->mode==PLEX_PLAN_VIDEO && plan->kbps==4200 && session[0]!=rejected_session);
    }
    stream_session.store(session[0]);
    do {
        for(size_t cursor=0;cursor<fixture_size;) {
            size_t n=fixture_size-cursor;
            if(n>137) n=137;
            if(sink(ctx,fixture+cursor,n)!=n) {
                return __atomic_load_n(cancelled,__ATOMIC_ACQUIRE)?PLEX_DISC_IO_CANCELLED:PLEX_DISC_IO_FAILED;
            }
            bytes_written.fetch_add((unsigned)n);
            if(pause_fill && bytes_written.load()>=PLEX_HLS_TARGET/2) {
                fill_paused=true;
                while(pause_fill && !__atomic_load_n(cancelled,__ATOMIC_ACQUIRE))
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            cursor+=n;
        }
    } while(flood || (delay_cleanup && bytes_written.load()<PLEX_HLS_TARGET));
    if(incomplete_hls) {
        assert(sink(ctx,fixture,PLEX_TS_PACKET-1)==PLEX_TS_PACKET-1);
        return PLEX_DISC_IO_RESPONSE;
    }
    if(delay_cleanup) {
        __atomic_store_n(&stats->input_complete,1,__ATOMIC_RELEASE);
        __atomic_store_n(&stats->input_done,1,__ATOMIC_RELEASE);
        while(!release_cleanup.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return PLEX_DISC_IO_OK;
}

template<class Test> static void wait(Test test) {
    for(int i=0;i<5000;i++) {
        if(test()) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    assert(false);
}
int main(int argc,char **argv) {
    assert(argc==5);
    FILE *f=fopen(argv[1],"rb");
    assert(f);
    fixture_size=fread(fixture,1,sizeof fixture,f);
    fclose(f);
    fixture_size-=fixture_size%188;
    f=fopen(argv[2],"rb");
    assert(f);
    surround_size=fread(surround_ts,1,sizeof surround_ts,f);
    fclose(f);
    surround_size-=surround_size%188;
    f=fopen(argv[3],"rb");
    assert(f);
    truehd_size=fread(truehd_ts,1,sizeof truehd_ts,f);
    fclose(f);
    truehd_size-=truehd_size%188;
    f=fopen(argv[4],"rb");
    assert(f);
    dts_core_size=fread(dts_core_ts,1,sizeof dts_core_ts,f);
    fclose(f);
    dts_core_size-=dts_core_size%188;
    PlexLibraryServer server={};
    strcpy(server.token,"mock");

    PlexPlayPlan plan={};
    plan.mode=PLEX_PLAN_VIDEO; plan.audio=PLEX_CODEC_AAC;
    plan.width=864; plan.height=480; plan.fps=30; plan.channels=2;
    fail_create=true;
    assert(!plex_play_start(server,9,plan) && !plex_play_active());
    fail_create=false;
    assert(plex_play_start(server,9,plan) && !plex_play_start(server,9,plan));
    wait(plex_play_ready);
    unsigned char batch[32*PLEX_TS_PACKET];
    for(size_t cursor=0;cursor<fixture_size;) {
        wait(plex_play_readable);
        const int count=plex_play_read_packets(batch,32);
        assert(count>0 && (unsigned)count<=32);
        const size_t length=count*PLEX_TS_PACKET;
        assert(cursor+length<=fixture_size && !memcmp(batch,fixture+cursor,length));
        cursor+=length;
    }
    wait(plex_play_readable);
    assert(plex_play_read_packets(batch,32)<0);
    assert(plex_play_stats().read_bytes==fixture_size);
    wait(plex_play_reap);
    assert(plex_play_result()==PLEX_DISC_IO_OK && joins==1 && plex_play_input_complete());
    // A library request can defer the next start after the old worker was joined.
    assert(!plex_play_active() && !plex_play_ready() && !plex_play_capacity());

    flood=true;
    bytes_written.store(0);
    pause_fill=true;
    assert(plex_play_start(server,9,plan));
    wait([](){return fill_paused.load();});
    assert(!plex_play_ready() && plex_play_buffered()<PLEX_HLS_TARGET);
    pause_fill=false;
    wait(plex_play_ready);
    assert(plex_play_buffered()==PLEX_HLS_TARGET && plex_play_capacity()==PLEX_HLS_TARGET);
    assert(!plex_play_reap());
    assert(bytes_written.load()<PLEX_HLS_TARGET+PLEX_TS_PACKET);
    const auto full_bytes=bytes_written.load();
    assert(plex_play_read_packets(batch,32)==32);
    wait([&](){return bytes_written.load()>full_bytes;});
    plex_play_cancel();
    wait(plex_play_reap);
    assert(!plex_play_active() && plex_play_result()==PLEX_DISC_IO_CANCELLED && joins==2 &&
        !plex_play_input_complete());
    assert(!plex_play_ready());

    flood=false;
    delay_cleanup=true;
    bytes_written.store(0);
    assert(plex_play_start(server,9,plan));
    wait(plex_play_ready);
    int rd=0;
    unsigned drained=0;
    wait([&](){
        while((rd=plex_play_read_packets(batch,32))>0) drained+=rd*PLEX_TS_PACKET;
        return rd<0;
    });
    assert(drained==bytes_written.load() && drained>=PLEX_HLS_TARGET &&
        plex_play_input_complete() && !plex_play_reap());
    release_cleanup.store(true);
    wait(plex_play_reap);
    assert(plex_play_result()==PLEX_DISC_IO_OK && joins==3);
    delay_cleanup=false;
    assert(plex_play_start(server,9,plan,60000));
    wait(plex_play_ready);
    plex_play_timeline(PLEX_TIMELINE_PLAYING,12000);
    plex_play_timeline(PLEX_TIMELINE_STOPPED,12700);
    plex_play_cancel();
    wait(plex_play_reap);
    assert(stopped_position.load()==12700 && joins==4);
    terminate=true;
    flood=true;
    assert(plex_play_start(server,9,plan,60000) && !plex_play_terminated());
    wait(plex_play_ready);
    plex_play_timeline(PLEX_TIMELINE_PLAYING,23000);
    wait(plex_play_reap);
    assert(plex_play_terminated() && !strcmp(plex_play_termination_text(),"Stopped by server administrator."));
    assert(stopped_position.load()==23000 && plex_play_result()==PLEX_DISC_IO_CANCELLED && joins==5);
    flood=terminate=false;
    int prior=server_attempts;
    plan.original_audio=PLEX_CODEC_AAC;
    assert(plex_play_start(server,9,plan));
    wait(plex_play_reap);
    assert(original_attempts==1 && server_attempts==prior+1 && plex_play_result()==PLEX_DISC_IO_OK);
    ++prior;
    original_result=PLEX_DISC_IO_TLS;
    assert(plex_play_start(server,9,plan));
    wait(plex_play_reap);
    assert(original_attempts==2 && server_attempts==prior && plex_play_result()==PLEX_DISC_IO_TLS);
    original_result=PLEX_DISC_IO_UNSUPPORTED;
    plan.embedded_subtitle=PLEX_EMBEDDED_PGS;
    assert(plex_play_start(server,9,plan));
    wait(plex_play_reap);
    assert(original_attempts==3 && server_attempts==prior &&
           plex_play_diagnostic().reason==PLEX_REASON_LOCAL_SUBTITLE);
    original_subtitle_missing=true;
    plan.media_scheme=PLEX_MEDIA_HTTP;
    PlexPlayPlan secure_for_subtitle=plan;
    secure_for_subtitle.media_scheme=PLEX_MEDIA_HTTPS;
    secure_for_subtitle.embedded_subtitle=PLEX_EMBEDDED_NONE;
    assert(plex_play_start(server,9,plan,0,&secure_for_subtitle));
    wait(plex_play_reap);
    assert(original_attempts==4 && server_attempts==prior && !plex_play_http_failed() &&
           plex_play_diagnostic().reason==PLEX_REASON_LOCAL_SUBTITLE);
    original_subtitle_missing=false;
    plan.media_scheme=PLEX_MEDIA_HTTPS;
    plan.embedded_subtitle=PLEX_EMBEDDED_NONE;
    // A copy-compatible MKV uses Ranges before any PMS conversion proposal.
    plan.mode=PLEX_PLAN_REMUX;
    plan.copy_audio=1;
    strcpy(plan.source_container,"mkv");
    original_result=PLEX_DISC_IO_TLS;
    assert(plex_play_start(server,9,plan));
    wait(plex_play_reap);
    assert(original_attempts==5 && server_attempts==prior && plex_play_result()==PLEX_DISC_IO_TLS);
    original_result=PLEX_DISC_IO_OK;
    assert(plex_play_start(server,9,plan));
    wait(plex_play_reap);
    assert(original_attempts==6 && server_attempts==prior && plex_play_result()==PLEX_DISC_IO_OK);
    assert(plex_play_accepted_plan().range_transport &&
           !plex_play_accepted_plan().range_failed);
    original_result=PLEX_DISC_IO_TIMEOUT;
    plan.media_scheme=PLEX_MEDIA_HTTP;
    plan.selected_audio_id=65;
    assert(plex_play_start(server,9,plan));
    wait(plex_play_reap);
    const PlexPlayPlan hls_after_range=plex_play_accepted_plan();
    ++prior;
    assert(original_attempts==7 && server_attempts==prior && plex_play_result()==PLEX_DISC_IO_OK);
    assert(plex_plan_uses_hls(&hls_after_range) && hls_after_range.range_failed &&
           hls_after_range.media_scheme==PLEX_MEDIA_HTTP && hls_after_range.selected_audio_id==65);
    assert(plex_play_diagnostic().fallback_stage==PLEX_STAGE_ORIGINAL &&
           plex_play_diagnostic().fallback_result==PLEX_DISC_IO_TIMEOUT);
    PlexSubtitleTrack embedded_pgs={};
    embedded_pgs.id=42;
    embedded_pgs.mode=PLEX_SUB_UNSUPPORTED;
    embedded_pgs.embedded=PLEX_EMBEDDED_PGS;
    embedded_pgs.index_plus_one=3;
    assert(plex_subtitle_source(&hls_after_range,&embedded_pgs,0,0)==PLEX_SUB_SOURCE_UNAVAILABLE);
    embedded_pgs.mode=PLEX_SUB_PGS;
    assert(plex_subtitle_source(&hls_after_range,&embedded_pgs,0,0)==PLEX_SUB_SOURCE_UNAVAILABLE);
    assert(plex_subtitle_source(&hls_after_range,&embedded_pgs,0,1)==PLEX_SUB_SOURCE_UNAVAILABLE);
    // Sources without local Range support start directly in HLS.
    plan.original_audio=PLEX_CODEC_UNKNOWN;
    plan.media_scheme=PLEX_MEDIA_HTTPS;
    assert(plex_play_start(server,9,plan,60000));
    wait(plex_play_ready);
    plex_play_timeline(PLEX_TIMELINE_STOPPED,25000);
    plex_play_cancel();
    wait(plex_play_reap);
    ++prior;
    const auto hls_without_range=plex_play_accepted_plan();
    assert(original_attempts==7 && server_attempts==prior && plex_play_result()==PLEX_DISC_IO_OK &&
           plex_plan_uses_hls(&hls_without_range));
    assert(stopped_position.load()==25000 && stopped_session.load()==stream_session.load());
    reject_plaintext=true;
    plan.mode=PLEX_PLAN_REMUX;
    plan.media_scheme=PLEX_MEDIA_HTTP;
    plan.media_ceiling_kbps=0;
    PlexPlayPlan secure=plan;
    secure.mode=PLEX_PLAN_VIDEO;
    secure.media_scheme=PLEX_MEDIA_HTTPS;
    secure.media_ceiling_kbps=5000;
    secure.kbps=4200;
    assert(plex_play_start(server,9,plan,0,&secure));
    wait(plex_play_ready);
    assert(plex_play_stats().media_scheme==PLEX_MEDIA_HTTPS &&
           plex_play_stats().media_ceiling_kbps==5000);
    wait(plex_play_reap);
    http_ready=PLEX_DISC_IO_HTTP_CONSENT;
    prior=server_attempts;
    assert(plex_play_start(server,9,plan,0,&secure));
    wait(plex_play_reap);
    assert(server_attempts==prior && plex_play_result()==PLEX_DISC_IO_HTTP_CONSENT);
    reject_plaintext=false;
    reject_delegation=true;
    http_ready=PLEX_DISC_IO_OK;
    assert(plex_play_start(server,9,plan,0,&secure));
    wait(plex_play_reap);
    assert(server_attempts==prior+1 && plex_play_result()==PLEX_DISC_IO_HTTP_CONSENT);
    server.http_consent=PLEX_HTTP_ALLOW;
    assert(plex_play_start(server,9,plan,0,&secure));
    wait(plex_play_ready);
    assert(plex_play_stats().media_scheme==PLEX_MEDIA_HTTP &&
           plex_play_stats().media_ceiling_kbps==0);
    wait(plex_play_reap);
    assert(server_attempts==prior+3 && plex_play_result()==PLEX_DISC_IO_OK);
    reject_delegation=false;
    plan.mode=PLEX_PLAN_VIDEO;
    plan.audio=PLEX_CODEC_TRUEHD;
    plan.copy_audio=1;
    strcpy(plan.source_audio,"truehd");
    const int before_lossless=server_attempts;
    assert(plex_play_start(server,9,plan));
    wait(plex_play_ready);
    assert(plex_play_delivered_audio().codec==PLEX_CODEC_AAC);
    wait(plex_play_reap);
    assert(server_attempts==before_lossless+2 && plex_play_diagnostic().fallback_stage==PLEX_STAGE_FORMAT);
    assert(plex_play_accepted_plan().mode==PLEX_PLAN_VIDEO && !plex_play_accepted_plan().copy_audio);
    retry_wide=true;
    plan.audio=PLEX_CODEC_EAC3;
    plan.copy_audio=0;
    plan.channels=plan.source_channels=8;
    plan.offset_ms=10875;
    const int before_wide=server_attempts;
    assert(plex_play_start(server,9,plan));
    wait(plex_play_ready);
    assert(plex_play_accepted_plan().channels==6 && plex_play_delivered_audio().channels==6);
    wait(plex_play_reap);
    assert(server_attempts==before_wide+2 && plex_play_result()==PLEX_DISC_IO_OK);
    retry_wide=false;
    plan.offset_ms=0;
    plan.channels=2;
    plan.audio=PLEX_CODEC_AAC;
    plan.media_scheme=PLEX_MEDIA_HTTPS;
    plan.media_ceiling_kbps=5000;
    plan.media_duration_ms=60000;
    plan.part_count=2;
    plan.part_duration_ms=25000;
    for(int part=0;part<2;++part) {
        plan.part_index=part;
        plan.part_start_ms=part==0?0:25000;
        plan.part_duration_ms=part==0?25000:35000;
        plan.part_id=40+part;
        stopped_position.store(0);
        assert(plex_play_start(server,9,plan,plan.media_duration_ms));
        wait(plex_play_ready);
        wait(plex_play_input_complete);
        const auto accepted=plex_play_accepted_plan();
        assert(accepted.part_id==40+part && accepted.part_index==part);
        plex_play_timeline(PLEX_TIMELINE_STOPPED,accepted.part_start_ms+accepted.part_duration_ms);
        plex_play_cancel();
        wait(plex_play_reap);
        assert(stopped_position.load()==(part==0?25000:60000));
    }
    plan.media_scheme=PLEX_MEDIA_HTTP;
    plan.media_ceiling_kbps=0;
    plan.source_audio_rate=48000;
    plan.source_channels=6;
    plan.channels=6;
    plan.copy_audio=1;
    const LosslessCase cases[]={LosslessCase::Valid,LosslessCase::Rejected,LosslessCase::Timeout,
        LosslessCase::Missing,LosslessCase::CoreOnly,LosslessCase::CoreEOF,LosslessCase::FullMA,
        LosslessCase::BadSurround,LosslessCase::Cancelled};
    for(auto scenario:cases) {
        lossless_case=scenario;
        const bool core_only=scenario==LosslessCase::CoreOnly || scenario==LosslessCase::CoreEOF;
        const bool dts=core_only || scenario==LosslessCase::FullMA;
        plan.audio=dts?PLEX_CODEC_DTS:PLEX_CODEC_TRUEHD;
        strcpy(plan.source_audio,dts?"dtshd_ma":"truehd");
        const int before=server_attempts;
        assert(plex_play_start(server,9,plan));
        if(scenario==LosslessCase::Cancelled) {
            wait(plex_play_reap);
            assert(server_attempts==before+1 && plex_play_result()==PLEX_DISC_IO_CANCELLED &&
                   !plex_play_ready());
            continue;
        }
        wait(plex_play_ready);
        const auto delivered=plex_play_delivered_audio();
        const auto accepted=plex_play_accepted_plan();
        const auto metrics=plex_play_stats();

        wait(plex_play_reap);
        assert(plex_play_result()==PLEX_DISC_IO_OK);
        if(scenario==LosslessCase::Valid)
            assert(server_attempts==before+1 && delivered.codec==PLEX_CODEC_TRUEHD && delivered.lossless);
        else if(core_only) {
            assert(server_attempts==before+1 && accepted.copy_audio && accepted.dts_core_delivery &&
                   accepted.channels==2 && delivered.codec==PLEX_CODEC_DTS && !delivered.lossless &&
                   !strcmp(metrics.target_audio,"DTS") && !strcmp(metrics.source_audio,"DTS-HD MA"));
        } else if(scenario==LosslessCase::FullMA) {
            assert(server_attempts==before+1 && !accepted.dts_core_delivery &&
                   accepted.channels==6 && delivered.lossless && !strcmp(metrics.target_audio,"DTS-HD MA"));
        } else if(scenario==LosslessCase::BadSurround)
            assert(server_attempts==before+3 && delivered.codec==PLEX_CODEC_AAC);
        else
            assert(server_attempts==before+2 && delivered.codec==PLEX_CODEC_EAC3 && delivered.channels==6);
    }
    lossless_case=LosslessCase::None;
    plan={};
    plan.mode=PLEX_PLAN_VIDEO; plan.audio=PLEX_CODEC_AAC;
    plan.width=864; plan.height=480; plan.fps=30; plan.channels=2;
    fail_hls_allocation=true;
    assert(plex_play_start(server,9,plan));
    wait(plex_play_reap);
    assert(plex_play_diagnostic().reason==PLEX_REASON_BUFFER_MEMORY && !plex_play_capacity());
    fail_hls_allocation=false;
    incomplete_hls=true;
    assert(plex_play_start(server,9,plan));
    wait(plex_play_reap);
    assert(plex_play_result()==PLEX_DISC_IO_RESPONSE && !plex_play_input_complete() && !plex_play_capacity());
    incomplete_hls=false;
    puts("Plex playback worker: format gate, backpressure, cancellation, EOF and timeline termination passed");
}
