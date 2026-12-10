#include "plex_play_plan.h"
#include <stdio.h>
#include <string.h>
#include <limits.h>

int plex_dts_hd(const char *codec) {
    return !strcmp(codec,"dts-hd") || !strcmp(codec,"dtshd_ma") || !strcmp(codec,"dtshd_hra");
}
static PlexAudioCodec audio_codec(const char *codec) {
    if(!strcmp(codec,"aac")) return PLEX_CODEC_AAC;
    if(!strcmp(codec,"ac3")) return PLEX_CODEC_AC3;
    if(!strcmp(codec,"eac3")) return PLEX_CODEC_EAC3;
    if(!strcmp(codec,"dca") || !strcmp(codec,"dts") || plex_dts_hd(codec)) return PLEX_CODEC_DTS;
    if(!strcmp(codec,"truehd")) return PLEX_CODEC_TRUEHD;
    return PLEX_CODEC_UNKNOWN;
}
const char *plex_audio_name(PlexAudioCodec codec) {
    switch(codec) {
    case PLEX_CODEC_AAC: return "aac";
    case PLEX_CODEC_AC3: return "ac3";
    case PLEX_CODEC_EAC3: return "eac3";
    case PLEX_CODEC_DTS: return "dca";
    case PLEX_CODEC_FLAC: return "flac";
    case PLEX_CODEC_PCM: return "pcm";
    case PLEX_CODEC_TRUEHD: return "truehd";
    case PLEX_CODEC_MP3: return "mp3";
    default: return "unknown";
    }
}
const char *plex_plan_label(PlexPlanMode mode) {
    switch(mode) {
    case PLEX_PLAN_DIRECT: return "Direct Play";
    case PLEX_PLAN_REMUX: return "Direct Stream";
    case PLEX_PLAN_AUDIO: return "Audio transcode";
    case PLEX_PLAN_VIDEO: return "Video transcode";
    default: return "Playback unavailable";
    }
}
const char *plex_codec_label(const char *codec) {
    static const struct { const char *id,*label; } known[]={
        {"h264","H.264"},{"hevc","HEVC"},{"av1","AV1"},{"vp9","VP9"},
        {"mpeg2video","MPEG-2"},{"mpeg4","MPEG-4"},{"vc1","VC-1"},
        {"aac","AAC"},{"ac3","AC-3"},{"eac3","E-AC-3"},{"dca","DTS"},
        {"dts","DTS"},{"dts-hd","DTS-HD"},{"dtshd_ma","DTS-HD MA"},{"dtshd_hra","DTS-HD HRA"},
        {"truehd","TrueHD"},{"opus","Opus"},
        {"pcm","PCM"},{"flac","FLAC"},{"mp3","MP3"}
    };
    for(size_t i=0;i<sizeof known/sizeof known[0];i++)
        if(!strcmp(codec,known[i].id)) return known[i].label;
    return *codec?"Other":"Unknown";
}
const char *plex_action_label(int action) {
    switch(action) {
    case PLEX_DECISION_COPY: return "copy";
    case PLEX_DECISION_CONVERT: return "convert";
    case PLEX_DECISION_DIRECT: return "direct";
    case PLEX_DECISION_SKIP: return "skip";
    default: return "-";
    }
}
int plex_part_path(const char *s) {
    if(!s || strncmp(s,"/library/parts/",15)) return 0;
    s+=15;
    if(!*s || *s=='/' || strchr(s,'?') || strstr(s,"..") || strstr(s,"//")) return 0;
    return strspn(s,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-/")==strlen(s);
}
int plex_h264_limits(int w,int h,int fps100,int level,int refs) {
    if(w<=0 || h<=0 || w>1920 || h>1080 || level>42 || fps100<=0 ||
       fps100>((w<=1280 && h<=720)?6000:3000)) return 0;
    const int blocks=((w+15)/16)*((h+15)/16);
    const int fs=level==31?3600:level==32?5120:level>0 && level<31?1620:level==42?8704:8192;
    const int mbps=level==31?108000:level==32?216000:level>0 && level<31?40500:level==42 || level<=0?522240:245760;
    const int dpb=level==31?18000:level==32?20480:level>0 && level<31?8100:32768;
    return blocks<=fs && (long long)blocks*fps100<=(long long)mbps*100 &&
        (refs<=0 || (long long)blocks*refs<=dpb);
}
static int native_video(const PlexVersion *v) {
    if(strcmp(v->video,"h264") || v->hdr || (v->depth>0 && v->depth!=8) ||
       (*v->chroma && strcmp(v->chroma,"4:2:0") && strcmp(v->chroma,"420")) ||
       (*v->profile && strcmp(v->profile,"baseline") && strcmp(v->profile,"constrained baseline") &&
        strcmp(v->profile,"main") && strcmp(v->profile,"high"))) return 0;
    return plex_h264_limits(v->width,v->height,v->fps100,v->level,v->refs);
}
static PlexAudioCodec range_audio(const PlexVersion *v) {
    if(!plex_part_path(v->part) || v->channels<1 || v->channels>8 ||
       (strcmp(v->container,"mkv") && strcmp(v->container,"mp4") &&
        strcmp(v->container,"m4v") && strcmp(v->container,"mov"))) return PLEX_CODEC_UNKNOWN;
    if(!strcmp(v->audio,"flac")) return PLEX_CODEC_FLAC;
    if(!strncmp(v->audio,"pcm",3)) return PLEX_CODEC_PCM;
    if(!strcmp(v->audio,"mp3") && v->channels<=2) return PLEX_CODEC_MP3;
    return audio_codec(v->audio);
}
static PlexPlayPlan choose(const PlexVersion *v,int display,int aspect_4_3,PlexMediaScheme scheme,int bitrate_mode) {
    PlexPlayPlan p; memset(&p,0,sizeof p);
    p.media_scheme=scheme;
    p.media_ceiling_kbps=scheme==PLEX_MEDIA_HTTPS?5000:0;
    const int unlimited=scheme==PLEX_MEDIA_HTTP && bitrate_mode==PLEX_BITRATE_UNLIMITED;
    const int low=bitrate_mode==PLEX_BITRATE_LOW;
    p.http_video_target_kbps=scheme==PLEX_MEDIA_HTTP && !unlimited?
        (low?PLEX_HTTP_LOW_VIDEO_KBPS:PLEX_HTTP_HLS_VIDEO_KBPS):0;
    const int media_ceiling=p.media_ceiling_kbps;
    if(v->media_index<0 || v->part_index<0 || !*v->video) return p;
    p.media_index=v->media_index; p.part_index=v->part_index; p.media_id=v->media_id; p.source_height=v->height;
    p.rating_key=v->rating_key; p.part_id=v->part_id; p.version_count=v->version_count;
    p.part_start_ms=v->part_start_ms;
    p.part_duration_ms=v->part_duration_ms;
    p.media_duration_ms=v->media_duration_ms;
    p.part_count=v->part_count;
    snprintf(p.source_video,sizeof p.source_video,"%s",v->video);
    snprintf(p.source_audio,sizeof p.source_audio,"%s",v->audio);
    snprintf(p.source_container,sizeof p.source_container,"%s",v->container);
    p.audio=audio_codec(v->audio);
    if(v->channels<=0 || v->channels>((p.audio==PLEX_CODEC_DTS || p.audio==PLEX_CODEC_TRUEHD ||
       p.audio==PLEX_CODEC_EAC3)?8:6))
        p.audio=PLEX_CODEC_UNKNOWN;
    p.copy_audio=p.audio!=PLEX_CODEC_UNKNOWN;
    p.source_channels=v->channels;
    p.source_audio_rate=v->audio_sample_rate;
    p.audio_index_plus_one=v->audio_index_plus_one;
    if(v->audio_tracks>1)
        for(int i=0;i<v->audio_count && i<PLEX_MAX_AUDIO_TRACKS;++i)
            if(v->audio_choices[i].selected) p.selected_audio_id=v->audio_choices[i].id;
    p.channels=v->channels;
    const int source_kbps=v->video_bitrate>0?v->video_bitrate:v->bitrate;
    p.source_kbps=source_kbps;
    p.source_video_kbps=v->video_bitrate;
    const int total_kbps=v->rate_is_media_average || v->bitrate<=0?0:v->bitrate;
    p.source_container_kbps=total_kbps;
    const int http_video_fits=v->video_bitrate>0 && v->video_bitrate<=p.http_video_target_kbps;
    const int range_ceiling=media_ceiling?media_ceiling:PLEX_HTTP_RANGE_KBPS;
    const int original_fits=unlimited ||
        (total_kbps>0 && total_kbps<=range_ceiling && (media_ceiling || !low || http_video_fits));
    const int mux_budget=media_ceiling/20;
    const int audio_conversion_budget=v->channels>=6?1024:512;
    const int source_audio_budget=v->audio_bitrate>0?v->audio_bitrate:
        (v->video_bitrate>0 && total_kbps>v->video_bitrate?total_kbps-v->video_bitrate:0);
    const int selected_fits=v->video_bitrate>0 &&
        (long long)v->video_bitrate+mux_budget+source_audio_budget<=media_ceiling && source_audio_budget>0;
    const int video_copy_fits=source_kbps>0 &&
        (long long)source_kbps+mux_budget+audio_conversion_budget<=media_ceiling;
    const PlexAudioCodec original_audio=original_fits?range_audio(v):PLEX_CODEC_UNKNOWN;
    const int fits=media_ceiling?(original_fits || selected_fits || video_copy_fits):
        (unlimited || original_audio || http_video_fits);
    if(native_video(v) && fits) {
        p.width=v->width; p.height=v->height; p.fps=(v->fps100+99)/100;
        p.kbps=v->video_bitrate>0?v->video_bitrate:v->bitrate;
        p.original_audio=original_audio;
        if(original_audio) snprintf(p.part,sizeof p.part,"%s",v->part);
        if(media_ceiling && !original_fits && !selected_fits) {
            p.audio=PLEX_CODEC_UNKNOWN;
            p.copy_audio=0;
        }
        if(p.audio==PLEX_CODEC_UNKNOWN) {
            p.mode=PLEX_PLAN_AUDIO; p.audio=PLEX_CODEC_AAC; p.channels=2;
        } else p.mode=PLEX_PLAN_REMUX;
    } else {
        p.mode=PLEX_PLAN_VIDEO;
        int hd=display>=1000 && v->fps100<=3000;
        int wide=display>=700;
        int w=hd?1920:wide?1280:aspect_4_3?640:854, h=hd?1080:wide?720:480;
        p.kbps=media_ceiling?(hd?8000:wide?4000:2000):p.http_video_target_kbps;
        if(!media_ceiling) { w=1920; h=1080; }
        if(media_ceiling) {
            // Budget the mux and audio separately from the video encoder target.
            if(!p.copy_audio || !source_audio_budget ||
               source_audio_budget>media_ceiling-mux_budget-512) {
                p.copy_audio=0;
                p.audio=PLEX_CODEC_AAC;
                p.channels=2;
            }
            // The copy proposal can still negotiate a stereo fallback.
            const int audio_budget=p.copy_audio && source_audio_budget>audio_conversion_budget?
                source_audio_budget:audio_conversion_budget;
            const int video_budget=media_ceiling-mux_budget-audio_budget;
            if(p.kbps>video_budget) p.kbps=video_budget;
            if(p.kbps<=0) p.mode=PLEX_PLAN_NONE;
        }
        if(v->width>0 && v->height>0 && v->width<=32768 && v->height<=32768) {
            if((long long)w*v->height>(long long)h*v->width) w=h*v->width/v->height;
            else h=w*v->height/v->width;
            if(w>v->width) w=v->width;
            if(h>v->height) h=v->height;
        }
        p.width=w>1?w&~1:2; p.height=h>1?h&~1:2;
        int fps=(v->fps100>0 && v->fps100<=100000)?(v->fps100+99)/100:30;
        const int cap=media_ceiling?(wide && !hd?60:30):
            (p.width<=1280 && p.height<=720?60:30);
        p.fps=fps<cap?fps:cap;
        if(p.audio==PLEX_CODEC_UNKNOWN) { p.audio=PLEX_CODEC_AAC; p.channels=2; }
    }
    return p;
}

int plex_hls_profile(const PlexPlayPlan *plan,char *out,size_t cap) {
    if(!plan || plan->mode<PLEX_PLAN_REMUX || plan->mode>PLEX_PLAN_VIDEO ||
       plan->audio<=PLEX_CODEC_UNKNOWN || plan->audio>PLEX_CODEC_TRUEHD) return 0;
    int n=snprintf(out,cap,"add-transcode-target(type=videoProfile&context=streaming&protocol=hls"
        "&container=mpegts&videoCodec=h264&audioCodec=%s&replace=true)",
        plex_audio_name(plan->audio));
    if(n<0 || (size_t)n>=cap) return 0;
    // A sourced copy is adjudicated by PMS and independently checked before
    // playback. Apply encoder limits only when asking PMS to convert video.
    if(plan->mode==PLEX_PLAN_VIDEO) {
        int m=snprintf(out+n,cap-n,
            "+add-limitation(scope=videoCodec&scopeName=h264&type=upperBound&name=video.width&value=%d)"
            "+add-limitation(scope=videoCodec&scopeName=h264&type=upperBound&name=video.height&value=%d)"
            "+add-limitation(scope=videoCodec&scopeName=h264&type=upperBound&name=video.frameRate&value=%d)",
            plan->width,plan->height,plan->fps);
        if(m<0 || (size_t)m>=cap-(size_t)n) return 0;
    }
    return 1;
}
static int audio_choice(const PlexVersion *part,const PlexAudioTrack *preferred) {
    int best=-1,score=0;
    for(int i=0;i<part->audio_count;++i) {
        const PlexAudioTrack *track=&part->audio_choices[i];
        if(preferred && track->id==preferred->id) return i;
        if(preferred && (preferred->language_code[0]?
            strcmp(preferred->language_code,track->language_code):
            strcmp(preferred->label,track->label))) continue;
        int rank=1+track->selected;
        if(preferred) {
            if(!strcmp(preferred->codec,track->codec)) rank+=2;
            if(preferred->label[0] && !strcmp(preferred->label,track->label)) rank+=4;
        } else if(track->index_plus_one && track->index_plus_one==part->audio_index_plus_one) rank+=2;
        if(rank>score) { best=i; score=rank; }
    }
    return best;
}

static int pgs_track(const PlexSubtitleTrack *track) {
    return track->mode==PLEX_SUB_PGS || track->embedded==PLEX_EMBEDDED_PGS;
}

static int subtitle_choice(const PlexVersion *part,const PlexPlayPlan *plan,PlexTrackPreference pref) {
    if(pref.subtitles_off) return -1;
    int best=-1,score=0;
    for(int i=0;i<part->subtitle_count;++i) {
        const PlexSubtitleTrack *track=&part->subtitles[i],*wanted=pref.subtitle;
        const int available=plex_subtitle_source(plan,track,0,0)!=PLEX_SUB_SOURCE_UNAVAILABLE;
        if(wanted && wanted->id==track->id) return available?i:-1;
        if(!available) continue;
        if(!wanted) {
            if(track->selected) return i;
            continue;
        }
        if(wanted->forced!=track->forced || wanted->hearing_impaired!=track->hearing_impaired ||
           (wanted->language_code[0]?strcmp(wanted->language_code,track->language_code):
            strcmp(wanted->label,track->label))) continue;
        int rank=1+track->selected+(wanted->mode==track->mode?2:0);
        if(rank>score) { best=i; score=rank; }
    }
    return best;
}

int plex_playback_start_ms(int saved_ms,int duration_ms,int from_start) {
    return !from_start && saved_ms>0 && saved_ms<duration_ms?saved_ms:0;
}
int plex_clamp_seek_ms(int64_t target_ms,int duration_ms) {
    if(duration_ms<=0 || target_ms<=0) return 0;
    return target_ms>=duration_ms?duration_ms-1:(int)target_ms;
}

int plex_movie_position(const PlexPlayPlan *plan,int64_t part_ms) {
    const int base=plan->part_start_ms>0?plan->part_start_ms:0;
    if(part_ms<0) part_ms=0;
    if(plan->part_duration_ms>0 && part_ms>plan->part_duration_ms) part_ms=plan->part_duration_ms;
    if(part_ms>INT_MAX-base) return INT_MAX;
    return base+(int)part_ms;
}
int plex_next_part_offset(const PlexPlayPlan *plan) {
    const int end=plex_movie_position(plan,plan->part_duration_ms);
    return plan->part_index+1<plan->part_count && plan->part_duration_ms>0 &&
        end<plan->media_duration_ms?end:-1;
}

PlexMediaChoice plex_choose_item(const PlexVersion *parts,int count,int display,int crt,
    PlexMediaScheme scheme,int movie_ms,int movie_duration_ms,int media_index,int bitrate_mode,PlexTrackPreference preference) {
    PlexMediaChoice best;
    memset(&best,0,sizeof best);
    best.entry=best.audio=best.subtitle=-1;
    long long best_scores[7]={0};
    for(int start=0;start<count;) {
        const PlexVersion *first=&parts[start];
        const int n=first->part_count;
        if(n<1 || n>count-start || first->part_index!=0) { ++start; continue; }
        if(media_index>=0 && first->media_index!=media_index) { start+=n; continue; }
        const int duration=n>1?first->media_duration_ms:
            (movie_duration_ms>0?movie_duration_ms:first->media_duration_ms);
        PlexMediaChoice candidate;
        candidate.entry=-1;
        int missing=0,transcodes=0,valid=movie_ms>=0 && (movie_ms==0 || movie_ms<duration);
        for(int j=0;valid && j<n;++j) {
            PlexVersion part=parts[start+j];
            if(part.media_index!=first->media_index || part.part_count!=n || part.part_index!=j ||
               (n>1 && (part.part_id<=0 || part.part_duration_ms<=0))) { valid=0; break; }
            const int a=audio_choice(&part,preference.audio);
            if(preference.audio && a<0) missing+=2;
            if(a>=0 && preference.audio && !part.audio_choices[a].selected) {
                const PlexAudioTrack *track=&part.audio_choices[a];
                if(track->codec[0]) memcpy(part.audio,track->codec,sizeof part.audio);
                if(track->channels>0) part.channels=track->channels;
                part.audio_bitrate=track->bitrate;
                part.audio_sample_rate=track->sample_rate;
                part.audio_index_plus_one=track->index_plus_one;
                for(int k=0;k<part.audio_count;++k) part.audio_choices[k].selected=(k==a);
            }
            PlexPlayPlan plan=choose(&part,display,crt,scheme,bitrate_mode);
            if(!plan.mode) { valid=0; break; }
            const int s=subtitle_choice(&part,&plan,preference);
            // Embedded tracks and PGS must not force a different video encode.
            if(preference.subtitle && !preference.subtitles_off && s<0 &&
               !plex_subtitle_excluded_on_hls(preference.subtitle)) ++missing;
            if(plan.mode==PLEX_PLAN_VIDEO) ++transcodes;
            if(movie_ms>=part.part_start_ms && (n==1 || movie_ms-part.part_start_ms<part.part_duration_ms)) {
                plan.media_duration_ms=duration;
                if(n==1) plan.part_duration_ms=duration;
                if(a>=0 && preference.audio && part.audio_tracks>1)
                    plan.selected_audio_id=part.audio_choices[a].id;
                candidate=(PlexMediaChoice){plan,start+j,a,s};
            }
        }
        start+=n;
        if(!valid || candidate.entry<0) continue;
        const PlexVersion *part=&parts[candidate.entry];
        const PlexPlayPlan *p=&candidate.plan;
        const long long pixels=(long long)p->width*p->height;
        const long long source=(long long)part->width*part->height;
        const int route=p->original_audio?0:p->mode==PLEX_PLAN_REMUX?1:2;
        const int rate=transcodes?p->source_kbps:p->kbps;
        const long long scores[]={missing,transcodes!=0,-pixels,transcodes?-source:0,-(long long)rate,
            -p->fps,route};
        int better=best.entry<0;
        for(unsigned k=0;!better && k<sizeof scores/sizeof *scores;++k) {
            if(scores[k]==best_scores[k]) continue;
            better=scores[k]<best_scores[k];
            break;
        }
        if(better) {
            best=candidate;
            memcpy(best_scores,scores,sizeof scores);
        }
    }
    return best;
}

PlexPlayPlan plex_choose_media_plan(const PlexVersion *versions,int count,int display,int aspect_4_3,
                                  PlexMediaScheme scheme,int bitrate_mode) {
    const PlexTrackPreference preference={NULL,NULL,0};
    return plex_choose_item(versions,count,display,aspect_4_3,scheme,0,0,-1,bitrate_mode,preference).plan;
}
PlexPlayPlan plex_choose_plan_for_output(const PlexVersion *v,int n,int display,int aspect_4_3) {
    return plex_choose_media_plan(v,n,display,aspect_4_3,PLEX_MEDIA_HTTP,0);
}
PlexPlayPlan plex_choose_plan(const PlexVersion *v,int n,int display) {
    return plex_choose_plan_for_output(v,n,display,0);
}

void plex_hls_prepare_video(PlexPlayPlan *plan) {
    // A Ranges candidate can exceed the HTTP HLS target. Reuse its validated
    // dimensions and frame rate when converting video after the route fails.
    if(plan->http_video_target_kbps && plan->mode!=PLEX_PLAN_VIDEO &&
       (plan->source_video_kbps<=0 || plan->source_video_kbps>plan->http_video_target_kbps)) {
        plan->mode=PLEX_PLAN_VIDEO;
        plan->kbps=plan->http_video_target_kbps;
    }
}

int plex_plan_media_ceiling(const PlexPlayPlan *plan) {
    if(plan->media_ceiling_kbps || plan->media_scheme!=PLEX_MEDIA_HTTP) return plan->media_ceiling_kbps;
    return plan->range_transport && plan->http_video_target_kbps ? PLEX_HTTP_RANGE_KBPS : 0;
}
void plex_plan_policy_label(PlexMediaScheme scheme,int total,int video,int range,char *out,size_t cap) {
    const char *wire=scheme==PLEX_MEDIA_HTTP?"HTTP":"HTTPS";
    if(total && video && scheme==PLEX_MEDIA_HTTPS)
        snprintf(out,cap,"%s / %g Mb/s total max, %g Mb/s video target",wire,total/1000.0,video/1000.0);
    else if(total && video)
        snprintf(out,cap,"%s / %g Mb/s video, %g Mb/s total max",wire,video/1000.0,total/1000.0);
    else if(total) snprintf(out,cap,"%s / %g Mb/s total max",wire,total/1000.0);
    else if(video) snprintf(out,cap,"%s / %g Mb/s video %s",wire,video/1000.0,range?"limit":"target");
    else snprintf(out,cap,"%s / No bitrate cap",wire);
}

int plex_plan_video_target(const PlexPlayPlan *plan) {
    if(plan->media_scheme==PLEX_MEDIA_HTTPS && plan->media_ceiling_kbps &&
       !plan->range_transport && plan->mode==PLEX_PLAN_VIDEO) return plan->kbps;
    if(plan->range_transport && plan->http_video_target_kbps==PLEX_HTTP_HLS_VIDEO_KBPS) return 0;
    return plan->http_video_target_kbps;
}

int plex_hls_lossless_trial(const PlexPlayPlan *plan) {
    return plan->mode==PLEX_PLAN_VIDEO && plan->media_scheme==PLEX_MEDIA_HTTP &&
        !plan->media_ceiling_kbps && plan->copy_audio && plan->channels>=1 && plan->channels<=8 &&
        ((plan->audio==PLEX_CODEC_TRUEHD && plan->source_audio_rate<=0) ||
         (plan->source_audio_rate==48000 && (plan->audio==PLEX_CODEC_TRUEHD ||
          (plan->audio==PLEX_CODEC_DTS && !strcmp(plan->source_audio,"dtshd_ma")))));
}

void plex_hls_prepare_audio(PlexPlayPlan *plan) {
    if(plan->mode!=PLEX_PLAN_VIDEO || plex_hls_lossless_trial(plan) ||
       (plan->audio!=PLEX_CODEC_TRUEHD && strcmp(plan->source_audio,"truehd") &&
        !plex_dts_hd(plan->source_audio))) return;
    // Keep the existing 5.1-first conversion policy for capped plans and
    // lossless sources that cannot use the experimental copy path.
    plan->copy_audio=0;
    plan->audio=PLEX_CODEC_AAC;
    plan->channels=2;
    plan->max_conversion_channels=6;
}

int plex_hls_audio_retryable(const PlexPlayPlan *plan) {
    return !plan->range_transport &&
        (plan->mode==PLEX_PLAN_VIDEO || plan->mode==PLEX_PLAN_REMUX || plan->mode==PLEX_PLAN_AUDIO) &&
        (plan->copy_audio?(plan->audio==PLEX_CODEC_TRUEHD ||
          (plan->audio==PLEX_CODEC_DTS && plex_dts_hd(plan->source_audio))):plan->channels>6);
}

int plex_plan_uses_hls(const PlexPlayPlan *plan) {
    return plan->mode!=PLEX_PLAN_NONE && plan->mode!=PLEX_PLAN_DIRECT &&
        !plan->range_transport;
}

int plex_subtitle_excluded_on_hls(const PlexSubtitleTrack *track) {
    return track->embedded || track->index_plus_one || track->mode==PLEX_SUB_EXTRACT ||
        pgs_track(track);
}

PlexSubtitleSource plex_subtitle_source(const PlexPlayPlan *plan,const PlexSubtitleTrack *track,
    int local_failed,int fetch_failed) {
    if(!plan || !track) return PLEX_SUB_SOURCE_UNAVAILABLE;
    const int range=plan->range_transport || (plan->original_audio && !plan->range_failed);
    if(!range && plex_plan_uses_hls(plan) && plex_subtitle_excluded_on_hls(track))
        return PLEX_SUB_SOURCE_UNAVAILABLE;
    const int local_available=range && track->embedded && plan->original_audio &&
        plex_part_path(plan->part) && !strcmp(plan->source_container,"mkv");
    if(pgs_track(track)) {
        const int sup=track->id>0 && track->mode==PLEX_SUB_PGS && !fetch_failed;
        const int mkv=local_available && track->embedded==PLEX_EMBEDDED_PGS &&
            (track->index_plus_one>0 || track->language_code[0]) &&
            !local_failed && !plan->range_failed;
        // Prefer a native file for PMS playback. Reopen using the original MKV
        // only if its Range path is compatible and has not already failed.
        if(sup && (!mkv || !plan->range_transport)) return PLEX_SUB_SOURCE_PMS;
        if(mkv) return PLEX_SUB_SOURCE_LOCAL;
        return PLEX_SUB_SOURCE_UNAVAILABLE;
    }
    if(local_available && !local_failed) return PLEX_SUB_SOURCE_LOCAL;
    if(!fetch_failed && (track->mode==PLEX_SUB_TEXT || track->mode==PLEX_SUB_EXTRACT))
        return PLEX_SUB_SOURCE_PMS;
    return PLEX_SUB_SOURCE_UNAVAILABLE;
}

int plex_subtitle_next(const PlexPlayPlan *plan,const PlexSubtitleTrack *tracks,int count,int current) {
    for(int i=current+1;i<count && i<PLEX_MAX_SUBTITLES;++i)
        if(plex_subtitle_source(plan,&tracks[i],0,0)!=PLEX_SUB_SOURCE_UNAVAILABLE) return i;
    return -1;
}

int plex_plan_seek(PlexPlayPlan *plan,int target_ms,int duration_ms) {
    if(!plan || plan->mode==PLEX_PLAN_NONE || target_ms<0 ||
       (target_ms>0 && (duration_ms<=0 || target_ms>=duration_ms))) return 0;
    plan->offset_ms=target_ms;
    plan->hls_start_ms_plus_one=0;
    return 1;
}

int plex_plan_request(const PlexPlayPlan *plan,int id,const char *session,int stage,char *out,size_t cap) {
    if(!plan || !session || strlen(session)!=32 || strspn(session,"0123456789abcdef")!=32 ||
       id<=0 || !plan->mode || (plan->rating_key>0 && plan->rating_key!=id) ||
       plan->media_index<0 || plan->part_index<0 || plan->offset_ms<0) return 0;
    if(stage!=PLEX_STAGE_DECISION && stage!=PLEX_STAGE_START) return 0;
    const char *endpoint=stage==PLEX_STAGE_DECISION?"decision":"start.m3u8";
    const int remux=plan->mode==PLEX_PLAN_REMUX || plan->mode==PLEX_PLAN_AUDIO;
    int n=snprintf(out,cap,"/video/:/transcode/universal/%s?path=%%2Flibrary%%2Fmetadata%%2F%d"
        "&protocol=hls&directPlay=0&directStream=%d&directStreamAudio=%d&subtitles=none"
        "&mediaIndex=%d&partIndex=%d&mediaBufferSize=512&location=wan%s&session=%s",
        endpoint,id,remux,
        plan->copy_audio || plan->mode==PLEX_PLAN_REMUX,
        plan->media_index,plan->part_index,
        plan->media_scheme==PLEX_MEDIA_HTTPS?"&autoAdjustQuality=0":"",session);
    if(n<0 || (size_t)n>=cap) return 0;
    {
        const int extra=snprintf(out+n,cap-n,"&offset=%d.%03d",plan->offset_ms/1000,plan->offset_ms%1000);
        if(extra<0 || (size_t)extra>=cap-(size_t)n) return 0;
        n+=extra;
    }
    if(plan->mode==PLEX_PLAN_VIDEO) {
        int extra=snprintf(out+n,cap-n,"&videoResolution=%dx%d",plan->width,plan->height);
        if(extra<0 || (size_t)extra>=cap-(size_t)n) return 0;
        n+=extra;
        if(plan->media_ceiling_kbps) {
            extra=snprintf(out+n,cap-n,"&maxVideoBitrate=%d&videoBitrate=%d",plan->kbps,plan->kbps);
            if(extra<0 || (size_t)extra>=cap-(size_t)n) return 0;
            n+=extra;
        }
    }
    if(plan->media_scheme==PLEX_MEDIA_HTTP && plan->http_video_target_kbps) {
        const int extra=snprintf(out+n,cap-n,"&videoBitrate=%d",plan->http_video_target_kbps);
        if(extra<0 || (size_t)extra>=cap-(size_t)n) return 0;
        n+=extra;
    }
    if(!plan->copy_audio &&
       (plan->mode==PLEX_PLAN_AUDIO || plan->mode==PLEX_PLAN_VIDEO)) {
        int extra=snprintf(out+n,cap-n,"&audioChannelCount=%d",plan->channels);
        if(extra<0 || (size_t)extra>=cap-(size_t)n) return 0;
    }
    return 1;
}

int plex_hls_path(const char *base,const char *ref,size_t len,char *out,size_t cap) {
    const char root[]="/video/:/transcode/universal/";
    if(!len || len>=cap || len>=512 || memchr(ref,0,len)) return 0;
    char local[512];
    memcpy(local,ref,len);
    local[len]=0;
    if(strspn(local,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-.~/:?=&")!=len ||
       strstr(local,"..") || strstr(local,"//") || strchr(local,'#') ||
       (local[0]!='/' && strchr(local,':'))) return 0;
    size_t prefix=0;
    if(local[0]!='/') {
        const char *query=strchr(base,'?');
        if(!query) query=base+strlen(base);
        while(query>base && query[-1]!='/') --query;
        prefix=(size_t)(query-base);
    }
    if(prefix+len>=cap) return 0;
    memmove(out,base,prefix);
    memcpy(out+prefix,local,len+1);
    return !strncmp(out,root,sizeof root-1);
}
static int contains(const char *p,size_t n,const char *word) {
    size_t len=strlen(word);
    for(size_t i=0;i+len<=n;i++) if(!memcmp(p+i,word,len)) return 1;
    return 0;
}
static int starts(const char *p,size_t n,const char *prefix) {
    size_t len=strlen(prefix);
    return n>=len && !memcmp(p,prefix,len);
}
static unsigned hls_duration_ms(const char *p,size_t n) {
    unsigned seconds=0,fraction=0,scale=100;
    size_t i=0;
    while(i<n && p[i]>='0' && p[i]<='9') {
        seconds=10*seconds+(unsigned)(p[i++]-'0');
        if(seconds>86400) return 0;
    }
    if(!i) return 0;
    if(i<n && p[i]=='.') {
        ++i;
        while(i<n && p[i]>='0' && p[i]<='9') {
            fraction+=(unsigned)(p[i++]-'0')*scale;
            scale/=10;
        }
    }
    return i==n || p[i]==','?1000*seconds+fraction:0;
}
int plex_hls_parse(const char *p,size_t len,const char *base,int wanted,int resume_ms,int part_ms,PlexHlsEntry *out) {
    memset(out,0,sizeof *out);
    if(!starts(p,len,"#EXTM3U") || len<8 || (p[7]!='\r' && p[7]!='\n')) return 0;
    out->resume_sequence=out->resume_start_ms=-1;
    long long elapsed_ms=0;
    int timed=1;
    int start=0, segments=0, variant=0, extinf=0;
    unsigned media_ms=0;
    const char *end=p+len;
    while(p<end) {
        const char *next=(const char *)memchr(p,'\n',end-p);
        if(!next) next=end;
        size_t n=(size_t)(next-p);
        if(n && p[n-1]=='\r') n--;
        if(n && *p!='#') {
            if(variant) {
                if(!out->path[0] && !plex_hls_path(base,p,n,out->path,sizeof out->path)) return 0;
                out->master=1;
                variant=0;
            } else {
                if(!extinf || out->master || start>INT_MAX-segments-1) return 0;
                if(!out->path[0] && (wanted<0 || start+segments==wanted)) {
                    if(!plex_hls_path(base,p,n,out->path,sizeof out->path)) return 0;
                    out->sequence=start+segments;
                    out->media_ms=media_ms;
                }
                if(elapsed_ms<=resume_ms && resume_ms<elapsed_ms+media_ms) {
                    out->resume_sequence=start+segments;
                    out->resume_start_ms=(int)elapsed_ms;
                }
                if(!media_ms) timed=0;
                elapsed_ms+=media_ms;
                segments++;
                extinf=0;
            }
        } else if(starts(p,n,"#EXT-X-MEDIA-SEQUENCE:")) {
            if(segments || n<=22) return 0;
            start=0;
            for(size_t i=22;i<n;i++) {
                int d=p[i]-'0';
                if(d<0 || d>9 || start>(INT_MAX-d)/10) return 0;
                start=start*10+d;
            }
        } else if(starts(p,n,"#EXT-X-STREAM-INF:")) {
            if(segments || contains(p,n,"AUDIO=")) return 0;
            variant=1;
        } else if(starts(p,n,"#EXTINF:")) {
            extinf=1;
            media_ms=hls_duration_ms(p+8,n-8);
        }
        else if(starts(p,n,"#EXT-X-ENDLIST")) out->end=1;
        else if(starts(p,n,"#EXT-X-KEY:") || starts(p,n,"#EXT-X-MAP:") ||
            starts(p,n,"#EXT-X-BYTERANGE:") || starts(p,n,"#EXT-X-DISCONTINUITY") ||
            starts(p,n,"#EXT-X-GAP")) return 0;
        p=next<end?next+1:end;
    }
    if(variant || extinf) return 0;
    // A rebased or sliding playlist must start at its advertised first entry.
    if(!timed || start || !out->end || part_ms<=0 ||
       elapsed_ms<part_ms-1000LL || elapsed_ms>part_ms+1000LL)
        out->resume_sequence=out->resume_start_ms=-1;
    out->count=segments;
    if(!out->path[0]) out->sequence=start;
    return out->master || (!segments || wanted<0 || wanted>=start);
}
