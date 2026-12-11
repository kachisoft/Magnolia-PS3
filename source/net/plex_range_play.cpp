#include "plex_range_play.h"
#include "plex_playback.h"
#include "magnolia_log.h"
#ifdef __PPU__
#include "meminfo.h"
#endif
#include "mkv_ts.h"
#include "mp4_demux.h"
#include "local_subs.h"
#include "subtitles.h"
#include <limits.h>
#include <memory>
#include <new>
#include <string.h>

struct RangeContainer {
    std::unique_ptr<MkvFile> mkv;
    Mp4File *mp4=nullptr;
    Mp4Reader *mp4_reader=nullptr;
    MkvTs *ts=nullptr;
    int video=0;
    bool frame_buffer_used=false;
    ~RangeContainer() {
        if(ts) mkv_ts_close(ts);
        if(mp4_reader) mp4_reader_close(mp4_reader);
        if(mp4) mp4_close(mp4);
        if(mkv) mkv_close(mkv.get());
        if(frame_buffer_used) mkv_ts_release();
    }
};

static int mp4_next(void *ctx,MkvFrame *out) {
    return mp4_reader_next(static_cast<RangeContainer *>(ctx)->mp4_reader,out);
}
static bool mp4_seek(void *ctx,uint64_t target) {
    auto &container=*static_cast<RangeContainer *>(ctx);
    return mp4_reader_seek(container.mp4_reader,container.video,target);
}

static MkvAudioCodec demux_codec(PlexAudioCodec codec) {
    switch(codec) {
    case PLEX_CODEC_AAC: return MKV_AC_AAC;
    case PLEX_CODEC_AC3: return MKV_AC_AC3;
    case PLEX_CODEC_EAC3: return MKV_AC_EAC3;
    case PLEX_CODEC_DTS: return MKV_AC_DTS;
    case PLEX_CODEC_TRUEHD: return MKV_AC_TRUEHD;
    case PLEX_CODEC_MP3: return MKV_AC_MP3;
    case PLEX_CODEC_FLAC: return MKV_AC_FLAC;
    case PLEX_CODEC_PCM: return MKV_AC_PCM;
    default: return MKV_AC_OTHER;
    }
}

static bool choose_tracks(const MkvFile &file,const PlexPlayPlan &plan,int &video,int &audio) {
    const MkvAudioCodec wanted=demux_codec(plan.original_audio);
    if(wanted==MKV_AC_OTHER) return false;
    for(int i=0;i<file.n_tracks;++i) {
        const auto &track=file.tracks[i];
        if(!track.enabled) continue;
        if(track.type==MKV_TRACK_VIDEO) {
            if(video || mkv_video_codec(&track)!=MKV_VC_AVC ||
               track.width!=plan.width || track.height!=plan.height) return false;
            video=track.number;
        } else if(track.type==MKV_TRACK_AUDIO &&
                  (!plan.audio_index_plus_one || plan.audio_index_plus_one==i+1) &&
                  mkv_audio_codec(&track)==wanted &&
                  track.channels==plan.source_channels) {
            // Identical track descriptions cannot establish which PMS stream was selected.
            if(audio || !mkv_ts_audio_track_supported(&track,nullptr,0)) return false;
            audio=track.number;
        }
    }
    return video && audio;
}

static LocalSubKind subtitle_kind(PlexEmbeddedSub kind) {
    switch(kind) {
    case PLEX_EMBEDDED_SRT: return LS_SRT;
    case PLEX_EMBEDDED_ASS: return LS_ASS;
    case PLEX_EMBEDDED_PGS: return LS_PGS;
    default: return LS_OTHER;
    }
}

static PlexDiscoveryIO format_failure(PlexPartReader *reader) {
    auto error=plex_part_error(reader);
    return error==PLEX_DISC_IO_OK?PLEX_DISC_IO_UNSUPPORTED:error;
}

PlexDiscoveryIO plex_range_play(const PlexLibraryServer *server,const char *ca,
    volatile int *cancelled,const char *session,PlexPlayPlan *plan,
    PlexMediaWrite sink,void *context,bool *subtitle_missing,PlexTransportStats *stats) {
    *subtitle_missing=false;
    uint64_t began=plex_media_micros();
    auto report=[&](PlexRangeStartup stage,PlexDiscoveryIO error=PLEX_DISC_IO_OK) {
        const uint64_t now=plex_media_micros();
        magnolia_event(MAG_RANGE_STARTUP,stage,error,(int)((now-began)/1000));
        began=now;
        return error;
    };
    PlexPartReader *part=nullptr;
    uint64_t length=0;
    const PlexDiscoveryIO opened=plex_part_open(server,ca,cancelled,plan->part,session,plan->media_scheme,stats,&part,&length);
    report(PLEX_RANGE_OPEN,opened);
    if(opened!=PLEX_DISC_IO_OK) return opened;
    std::unique_ptr<PlexPartReader,decltype(&plex_part_close)> reader(part,plex_part_close);
    RangeContainer container;
    const MkvFile *tracks=nullptr;
    if(!strcmp(plan->source_container,"mkv")) {
        container.mkv.reset(new(std::nothrow) MkvFile{});
        if(!container.mkv || mkv_open(container.mkv.get(),plex_part_read,part,length)!=0)
            return report(PLEX_RANGE_CONTAINER,format_failure(part));
        tracks=container.mkv.get();
    } else {
        container.mp4=mp4_open(plex_part_read,part,length,nullptr,0);
        if(!container.mp4) return report(PLEX_RANGE_CONTAINER,format_failure(part));
        tracks=mp4_view(container.mp4);
    }
    report(PLEX_RANGE_CONTAINER);
    int audio=0;
    if(!choose_tracks(*tracks,*plan,container.video,audio)) return report(PLEX_RANGE_TRACKS,format_failure(part));
    int subtitle=0;
    const LocalSubKind sub_kind=subtitle_kind(plan->embedded_subtitle);
    if(sub_kind!=LS_OTHER) {
        const auto wanted=sub_kind==LS_SRT?MKV_SC_SRT:sub_kind==LS_ASS?MKV_SC_ASS:MKV_SC_PGS;
        int eligible=0,matches=0;
        if(container.mkv)
            subtitle=mkv_match_subtitle(tracks,wanted,plan->subtitle_index_plus_one-1,
                plan->subtitle_language_code,&eligible,&matches);
        if(!subtitle) {
            *subtitle_missing=true;
            magnolia_event(MAG_RANGE_SUBTITLE,plan->embedded_subtitle,eligible,matches);
            return report(PLEX_RANGE_TRACKS,PLEX_DISC_IO_UNSUPPORTED);
        }
        subs_local_begin(sub_kind==LS_PGS);
    }
    report(PLEX_RANGE_TRACKS);
    const uint64_t target=(uint64_t)plan->offset_ms*1000000;
    uint64_t actual=0;
    container.frame_buffer_used=true;
    if(container.mkv) {
        container.ts=mkv_ts_open_subs(container.mkv.get(),container.video,audio,subtitle,
            subtitle?local_sub_sink:nullptr,reinterpret_cast<void *>(static_cast<intptr_t>(sub_kind)),
            target,&actual,nullptr,0,5000); // Keep the existing bounded seek pre-roll.
    } else {
        uint32_t capacity=0;
        auto *frame=mkv_ts_frame_buffer(&capacity);
        const int selected[]={container.video,audio};
        if(frame) container.mp4_reader=mp4_reader_open(container.mp4,selected,2,frame,capacity);
        if(container.mp4_reader) {
            const MkvTsSource source={mp4_next,mp4_seek,&container};
            container.ts=mkv_ts_open_source(tracks,source,container.video,audio,target,&actual,nullptr,0);
        }
    }
    if(!container.ts || actual/1000000>INT_MAX) return report(PLEX_RANGE_SEEK,format_failure(part));
    report(PLEX_RANGE_SEEK);
    PlexPlayPlan accepted=*plan;
    accepted.mode=PLEX_PLAN_DIRECT;
    accepted.audio=accepted.original_audio;
    accepted.channels=accepted.source_channels;
    accepted.copy_audio=1;
    accepted.range_transport=1;
    accepted.offset_ms=(int)(actual/1000000);
    // Validate locally before committing to this route. A failed format probe
    // must never leave bytes from two different streams in the worker ring.
    std::unique_ptr<uint8_t[]> bytes(new(std::nothrow) uint8_t[PLEX_TS_PREFIX]);
    if(!bytes) return report(PLEX_RANGE_PREFIX,PLEX_DISC_IO_SETUP);
    constexpr int block=188*32;
    int used=0, checked=0;
    while(!checked && PLEX_TS_PREFIX-used>=block) {
        const int count=mkv_ts_read(container.ts,bytes.get()+used,block);
        if(count<=0 || plex_part_error(part)!=PLEX_DISC_IO_OK) return report(PLEX_RANGE_PREFIX,format_failure(part));
        used+=count;
        checked=plex_ts_compatible(bytes.get(),(size_t)used,&accepted);
    }
    if(checked!=1) return report(PLEX_RANGE_PREFIX,PLEX_DISC_IO_UNSUPPORTED);
    report(PLEX_RANGE_PREFIX);
    const auto next_offset=[&] {
        return container.mkv?mkv_ts_next_offset(container.ts):mp4_reader_next_offset(container.mp4_reader,length);
    };
    if(stats) __atomic_store_n(&stats->startup_stage,PLEX_STAGE_FORMAT,__ATOMIC_RELAXED);
    const auto prefill=plex_part_started(part,next_offset());
    report(PLEX_RANGE_PREFILL,prefill);
    if(stats) {
        const auto coverage=__atomic_load_n(&stats->range_coverage,__ATOMIC_ACQUIRE);
        magnolia_event(MAG_RANGE_CACHE,(int)((uint32_t)coverage/1024),(int)((coverage>>32)/1024),0);
    }
#ifdef __PPU__
    magnolia_event(MAG_RANGE_MEMORY,(int)meminfo_avail_kb(),prefill,0);
#endif
    if(prefill!=PLEX_DISC_IO_OK) return prefill;
    *plan=accepted;
    uint64_t remux_us=0;
    do {
        if(cancelled && __atomic_load_n(cancelled,__ATOMIC_ACQUIRE)) return PLEX_DISC_IO_CANCELLED;
        if(sink(context,bytes.get(),(size_t)used)!=(size_t)used) {
            const auto error=plex_part_error(part);
            return error==PLEX_DISC_IO_OK?PLEX_DISC_IO_FAILED:error;
        }
        const uint64_t began=plex_media_micros();
        const uint64_t wait=plex_part_wait_us(part);
        used=mkv_ts_read(container.ts,bytes.get(),188*128);
        plex_part_position(part,next_offset());
        if(stats) {
            const uint64_t elapsed=plex_media_micros()-began;
            const uint64_t stalled=plex_part_wait_us(part)-wait;
            if(elapsed>stalled) remux_us+=elapsed-stalled;
            __atomic_store_n(&stats->remux_ms,(unsigned)(remux_us/1000),__ATOMIC_RELAXED);
        }
    } while(used>0 && plex_part_error(part)==PLEX_DISC_IO_OK);
    if(plex_part_error(part)!=PLEX_DISC_IO_OK) return plex_part_error(part);
    return used<0?PLEX_DISC_IO_RESPONSE:PLEX_DISC_IO_OK;
}
