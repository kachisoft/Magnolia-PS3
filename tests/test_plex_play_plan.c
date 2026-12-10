#include "plex_play_plan.h"
#include "plex_library.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static PlexVersion movie(void) {
    PlexVersion v={.width=1920,.height=1080,.fps100=2397,.bitrate=12000,.video_bitrate=9600,
        .depth=8,.level=41,.refs=4,.channels=6,.audio_tracks=1,.part_count=1};
    strcpy(v.video,"h264"); strcpy(v.profile,"high"); strcpy(v.audio,"eac3"); strcpy(v.container,"mkv");
    return v;
}

static void hls_video_profile(const PlexPlayPlan *plan,const char *audio) {
    char profile[760],target[160];
    assert(plex_hls_profile(plan,profile,sizeof profile));
    snprintf(target,sizeof target,"add-transcode-target(type=videoProfile&context=streaming&protocol=hls"
        "&container=mpegts&videoCodec=h264&audioCodec=%s&replace=true)",audio);
    assert(!strncmp(profile,target,strlen(target)));
    assert(!strstr(profile,"video.bitrate") && !strstr(profile,"audio.bitrate"));
}

static void test_provenance(void) {
    const char metadata[]="{\"MediaContainer\":{\"Metadata\":[{\"ratingKey\":\"17\",\"type\":\"movie\",\"title\":\"Synthetic\",\"Media\":["
        "{\"id\":18,\"videoCodec\":\"av1\",\"audioCodec\":\"opus\",\"width\":1920,\"height\":1080,\"videoFrameRate\":\"24p\",\"Part\":[{}]},"
        "{\"id\":19,\"videoCodec\":\"h264\",\"audioCodec\":\"eac3\",\"width\":1920,\"height\":1080,"
        "\"videoFrameRate\":\"24p\",\"bitrate\":14000,\"audioChannels\":6,\"container\":\"mkv\",\"Part\":[{\"id\":21,"
        "\"Stream\":[{\"streamType\":1,\"bitrate\":9000},{\"streamType\":2,\"codec\":\"opus\",\"channels\":2},{\"streamType\":2,\"selected\":true,\"codec\":\"eac3\",\"channels\":6}]}]}]}]}}";
    const PlexLibraryRequest request={.kind=PLEX_LIB_DETAIL,.id=17};
    PlexLibraryPage page;
    assert(plex_library_parse(&request,metadata,strlen(metadata),-1,-1,&page));
    assert(!strcmp(page.rows[0].video,"av1") && !strcmp(page.rows[0].audio,"opus"));
    PlexVersion versions[2];
    assert(plex_media_versions(metadata,strlen(metadata),17,versions,2)==2);
    PlexPlayPlan p=plex_choose_plan(versions,1,480);
    assert(p.mode==PLEX_PLAN_VIDEO && p.audio==PLEX_CODEC_AAC);
    assert(!strcmp(p.source_video,"av1") && !strcmp(p.source_audio,"opus"));
    char profile[768],path[768];
    assert(plex_hls_profile(&p,profile,sizeof profile));
    assert(strstr(profile,"video.width") && strstr(profile,"video.height") && strstr(profile,"video.frameRate"));
    p=plex_choose_plan(versions+1,1,1080);
    assert(p.mode==PLEX_PLAN_REMUX && p.audio==PLEX_CODEC_EAC3 && p.channels==6);
    p=plex_choose_plan(versions,2,480);
    assert(p.mode==PLEX_PLAN_REMUX && p.version_count==2 && p.media_index==1 && p.media_id==19 && p.part_id==21);
    assert(!strcmp(p.source_video,"h264") && !strcmp(p.source_audio,"eac3"));
    assert(plex_hls_profile(&p,profile,sizeof profile));
    assert(strstr(profile,"protocol=hls&container=mpegts&videoCodec=h264&audioCodec=eac3"));
    assert(!strstr(profile,"video.width") && !strstr(profile,"video.frameRate"));
    const char session[]="00001111222233334444555566667777";
    assert(plex_plan_request(&p,17,session,PLEX_STAGE_DECISION,path,sizeof path));
    assert(strstr(path,"directPlay=0&directStream=1&directStreamAudio=1"));
    assert(strstr(path,"mediaIndex=1&partIndex=0") && strstr(path,session) && !strstr(path,"maxVideoBitrate"));
    assert(plex_plan_request(&p,17,session,PLEX_STAGE_START,path,sizeof path));
    assert(strstr(path,"start.m3u8") && strstr(path,"mediaIndex=1&partIndex=0") && strstr(path,session));
    assert(strstr(path,"subtitles=none") && !strstr(path,"subtitles=burn") && !strstr(path,"subtitleStreamID"));
    assert(!plex_plan_request(&p,18,session,PLEX_STAGE_START,path,sizeof path));

    char decision[768];
    const char fmt[]="{\"MediaContainer\":{\"generalDecisionCode\":1001,\"Metadata\":[{\"ratingKey\":17,\"Media\":["
        "{\"id\":19,\"mediaIndex\":%d,\"protocol\":\"hls\",\"container\":\"mpegts\",\"Part\":[{\"id\":%d,\"partIndex\":%d,\"decision\":\"transcode\","
        "\"Stream\":[{\"streamType\":1,\"codec\":\"h264\",\"decision\":\"copy\"},{\"streamType\":2,\"codec\":\"%s\",\"decision\":\"%s\"}]}]}]}]}}";
    for(int i=0;i<4;i++) {
        snprintf(decision,sizeof decision,fmt,i==1?0:1,i==2?22:21,i==3?1:0,"eac3","copy");
        PlexPlayDiagnostic d={0};
        if(i==0) assert(plex_decision(decision,strlen(decision),&p,&d) && d.video_action==PLEX_DECISION_COPY);
        else assert(!plex_decision(decision,strlen(decision),&p,&d) && d.reason==PLEX_REASON_STALE_VERSION);
    }
    const char burned[]="{\"MediaContainer\":{\"Metadata\":[{\"Media\":[{\"container\":\"mpegts\",\"protocol\":\"http\",\"Part\":[{\"Stream\":["
        "{\"streamType\":1,\"codec\":\"h264\",\"decision\":\"copy\"},"
        "{\"streamType\":2,\"codec\":\"eac3\",\"channels\":6,\"decision\":\"copy\"},"
        "{\"streamType\":3,\"id\":77,\"decision\":\"burn\"}]}]}]}]}}";
    PlexPlayDiagnostic burn_diag={0};
    assert(!plex_decision(burned,strlen(burned),&p,&burn_diag) && burn_diag.reason==PLEX_REASON_SUBTITLE);
    strcpy(versions[1].audio,"truehd");
    p=plex_choose_plan(versions,2,480);
    assert(p.mode==PLEX_PLAN_REMUX && !strcmp(p.source_audio,"truehd") && p.audio==PLEX_CODEC_TRUEHD);
    assert(plex_hls_profile(&p,profile,sizeof profile) && strstr(profile,"audioCodec=truehd"));
    p.mode=PLEX_PLAN_AUDIO; p.copy_audio=0; p.audio=PLEX_CODEC_AAC; p.channels=2;
    snprintf(decision,sizeof decision,fmt,1,21,0,"aac","transcode");
    PlexPlayDiagnostic d={0};
    assert(plex_decision(decision,strlen(decision),&p,&d) && d.video_action==PLEX_DECISION_COPY &&
        d.audio_action==PLEX_DECISION_CONVERT);
    assert(plex_plan_request(&p,17,session,PLEX_STAGE_DECISION,path,sizeof path));
    assert(strstr(path,"directPlay=0&directStream=1&directStreamAudio=0"));

    const char refusal[]="{\"MediaContainer\":{\"generalDecisionCode\":2000,\"generalDecisionText\":\"No decision\","
        "\"directPlayDecisionCode\":1001,\"directPlayDecisionText\":\"Direct Play disabled\","
        "\"transcodeDecisionCode\":4001,\"transcodeDecisionText\":\"Video transcoding is not allowed. https://private.invalid/?token=secret\","
        "\"Metadata\":[{\"Media\":[{\"Part\":[{\"decisionCode\":4401,\"decision\":\"transcode\"}]}]}]}}";
    d=(PlexPlayDiagnostic){.http=200};
    p=plex_choose_plan(versions,1,480);
    assert(!plex_decision(refusal,strlen(refusal),&p,&d) && d.http==200 && d.general_code==2000);
    assert(d.transcode_code==4001 && d.direct_code==1001 && d.part_code==4401 &&
        d.part_action==PLEX_DECISION_CONVERT && d.reason==PLEX_REASON_PERMISSION);
    assert(!strcmp(d.hint,"Transcoding disabled or not allowed"));
    const char limited[]="{\"MediaContainer\":{\"generalDecisionCode\":2000,\"transcodeDecisionCode\":4002,"
        "\"Metadata\":[{\"Media\":[{\"Part\":[{\"Stream\":[{\"streamType\":1,\"decision\":\"transcode\","
        "\"decisionCode\":4301,\"decisionReason\":\"Source exceeds bandwidth limit\"}]}]}]}]}}";
    d=(PlexPlayDiagnostic){0};
    assert(!plex_decision(limited,strlen(limited),&p,&d) && d.transcode_code==4002 &&
        d.video_code==4301 && d.reason==PLEX_REASON_BANDWIDTH);
}
static void test_versions_and_parts(void) {
    const char metadata[]=
        "{\"MediaContainer\":{\"Metadata\":[{\"ratingKey\":17,\"duration\":60000,\"Media\":["
        "{\"id\":90,\"videoCodec\":\"av1\",\"container\":\"mkv\",\"width\":3840,\"height\":2160,\"Part\":[{}]},"
        "{\"id\":101,\"videoCodec\":\"h264\",\"container\":\"mp4\",\"videoFrameRate\":\"24p\","
        "\"width\":1920,\"height\":1080,\"bitrate\":31000,\"audioCodec\":\"ac3\",\"audioChannels\":6,\"Part\":["
        "{\"id\":20,\"bitrate\":12000,\"duration\":25000,\"key\":\"/library/parts/20/1/file.mp4\",\"Stream\":["
        "{\"streamType\":2,\"id\":200,\"languageCode\":\"eng\",\"codec\":\"ac3\",\"channels\":6,\"selected\":true,\"index\":1},"
        "{\"streamType\":3,\"id\":201,\"languageCode\":\"eng\",\"codec\":\"srt\",\"key\":\"/library/streams/201\",\"selected\":true}]},"
        " {\"id\":21,\"bitrate\":13000,\"duration\":35000,\"container\":\"mkv\",\"key\":\"/library/parts/21/2/file.mkv\",\"Stream\":["
        "{\"streamType\":2,\"id\":210,\"languageCode\":\"fra\",\"codec\":\"aac\",\"channels\":2,\"selected\":true,\"index\":1},"
        "{\"streamType\":2,\"id\":211,\"languageCode\":\"eng\",\"codec\":\"ac3\",\"channels\":6,\"index\":2},"
        "{\"streamType\":3,\"id\":212,\"languageCode\":\"eng\",\"codec\":\"srt\",\"index\":3,\"forced\":true},"
        "{\"streamType\":3,\"id\":213,\"languageCode\":\"eng\",\"codec\":\"srt\",\"index\":4}]} ]},"
        "{\"id\":102,\"videoCodec\":\"h264\",\"container\":\"mp4\",\"videoFrameRate\":\"24p\","
        "\"width\":1280,\"height\":720,\"bitrate\":3800,\"audioCodec\":\"ac3\",\"audioChannels\":6,\"Part\":["
        "{\"id\":22,\"duration\":60000,\"key\":\"/library/parts/22/2/file.mp4\",\"Stream\":["
        "{\"streamType\":2,\"id\":220,\"languageCode\":\"eng\",\"codec\":\"ac3\",\"channels\":6,\"index\":1,\"selected\":true},"
        "{\"streamType\":3,\"id\":221,\"languageCode\":\"eng\",\"codec\":\"srt\",\"index\":2}]}]}]}]}}";
    PlexVersion parts[4];
    assert(plex_media_versions(metadata,strlen(metadata),17,parts,4)==4);
    PlexTrackPreference none={0};
    PlexMediaChoice first=plex_choose_item(parts,4,1080,0,PLEX_MEDIA_HTTP,0,60000,-1,0,none);
    assert(first.entry==1 && first.plan.media_index==1 && first.plan.part_id==20);
    assert(first.plan.kbps==12000 && !first.plan.media_ceiling_kbps);
    assert(first.plan.media_duration_ms==60000 && plex_next_part_offset(&first.plan)==25000);
    const PlexTrackPreference pref={&parts[1].audio_choices[first.audio],&parts[1].subtitles[first.subtitle],0};
    const PlexMediaChoice next=plex_choose_item(parts,4,1080,0,PLEX_MEDIA_HTTP,25000,60000,1,0,pref);
    assert(next.entry==2 && !strcmp(next.plan.source_container,"mkv"));
    assert(next.plan.part_index==1 && next.plan.part_id==21 && next.plan.part_start_ms==25000);
    assert(next.audio==1 && next.subtitle==1 && next.plan.selected_audio_id==211);
    assert(next.plan.audio_index_plus_one==3 && next.plan.audio==PLEX_CODEC_AC3);
    assert(plex_movie_position(&next.plan,0)==25000 && plex_movie_position(&next.plan,50000)==60000);
    assert(plex_next_part_offset(&next.plan)<0);
    PlexMediaChoice seek=plex_choose_item(parts,4,1080,0,PLEX_MEDIA_HTTP,30250,60000,1,0,pref);
    assert(plex_plan_seek(&seek.plan,30250-seek.plan.part_start_ms,seek.plan.part_duration_ms));
    char path[768];
    for(int stage=PLEX_STAGE_DECISION;stage<=PLEX_STAGE_START;++stage) {
        assert(plex_plan_request(&seek.plan,17,"00001111222233334444555566667777",stage,path,sizeof path));
        assert(strstr(path,"mediaIndex=1&partIndex=1") && strstr(path,"offset=5.250") &&
            strstr(path,"subtitles=none"));
    }
    const char decision[]="{\"MediaContainer\":{\"generalDecisionCode\":1001,\"Metadata\":[{\"ratingKey\":17,\"Media\":["
        "{\"id\":90,\"Part\":[]},{\"id\":101,\"mediaIndex\":1,\"protocol\":\"hls\",\"container\":\"mpegts\",\"Part\":["
        "{\"id\":20,\"partIndex\":0},{\"id\":21,\"partIndex\":1,\"Stream\":["
        "{\"streamType\":1,\"codec\":\"h264\",\"decision\":\"copy\"},"
        "{\"streamType\":2,\"codec\":\"ac3\",\"channels\":6,\"id\":211,\"decision\":\"copy\"}]}]}]}]}}";
    PlexPlayDiagnostic diag={0};
    assert(plex_decision(decision,strlen(decision),&seek.plan,&diag));
    seek.plan.selected_audio_id=210;
    assert(!plex_decision(decision,strlen(decision),&seek.plan,&diag) && diag.reason==PLEX_REASON_AUDIO);
    seek.plan.part_id=29;
    assert(!plex_decision(decision,strlen(decision),&seek.plan,&diag) && diag.reason==PLEX_REASON_STALE_VERSION);
    assert(plex_choose_item(parts,4,1080,0,PLEX_MEDIA_HTTP,24999,60000,1,0,pref).entry==1);
    assert(plex_choose_item(parts,4,1080,0,PLEX_MEDIA_HTTP,60000,60000,1,0,pref).entry<0);
    const PlexMediaChoice secure=plex_choose_item(parts,4,1080,0,PLEX_MEDIA_HTTPS,30250,60000,-1,0,pref);
    assert(secure.entry==3 && secure.plan.media_ceiling_kbps==5000 && secure.plan.part_start_ms==0);
    assert(parts[secure.entry].subtitles[secure.subtitle].id==221);
    parts[2].subtitle_count=0;
    assert(plex_choose_item(parts,4,1080,0,PLEX_MEDIA_HTTP,30250,60000,1,0,pref).subtitle<0);
    parts[2].depth=10;
    assert(plex_choose_media_plan(parts,4,1080,0,PLEX_MEDIA_HTTP,0).media_index==2);
    PlexVersion tiny=movie();
    strcpy(tiny.video,"av1"); tiny.width=320; tiny.height=240;
    PlexPlayPlan transcode=plex_choose_plan(&tiny,1,1080);
    assert(transcode.mode==PLEX_PLAN_VIDEO && transcode.width==320 && transcode.height==240);

    assert(plex_media_versions(metadata,strlen(metadata),17,parts,2)==2);
    assert(parts[0].media_index==0 && parts[1].media_index==2); // no truncated multipart version
    char malformed[sizeof metadata];
    memcpy(malformed,metadata,sizeof malformed);
    memcpy(strstr(malformed,"35000"),"    0",5);
    assert(plex_media_versions(malformed,strlen(malformed),17,parts,4)==2 && parts[1].media_index==2);
}

static void targeted_hls_requests(void) {
    const char session[]="00001111222233334444555566667777";
    PlexVersion v=movie();
    strcpy(v.video,"hevc");
    strcpy(v.audio,"dtshd_ma");
    v.channels=8;
    v.audio_sample_rate=48000;
    v.audio_bitrate=3000;
    v.fps100=2397;
    const PlexMediaScheme schemes[]={PLEX_MEDIA_HTTP,PLEX_MEDIA_HTTP,PLEX_MEDIA_HTTPS};
    for(unsigned i=0;i<sizeof schemes/sizeof *schemes;++i) {
        PlexPlayPlan p=plex_choose_media_plan(&v,1,480,1,schemes[i],i==1);
        const int secure=schemes[i]==PLEX_MEDIA_HTTPS;
        assert(p.mode==PLEX_PLAN_VIDEO && p.media_ceiling_kbps==(secure?5000:0));
        assert(!!plex_hls_lossless_trial(&p)==!secure);
        if(!secure) assert(p.width==1920 && p.height==1080 && p.fps==24);
        plex_hls_prepare_audio(&p);
        assert(p.audio==(secure?PLEX_CODEC_AAC:PLEX_CODEC_DTS) && p.copy_audio==!secure);
        if(secure) assert(p.max_conversion_channels==6);
        const int targets[]={10000,4000,1750};
        assert(p.kbps==targets[i]);
        hls_video_profile(&p,secure?"aac":"dca");
        for(int stage=PLEX_STAGE_DECISION;stage<=PLEX_STAGE_START;++stage) {
            char path[600],expected[600];
            assert(plex_plan_request(&p,13,session,stage,path,sizeof path));
            if(!secure) {
                snprintf(expected,sizeof expected,"/video/:/transcode/universal/%s?path=%%2Flibrary%%2Fmetadata%%2F13"
                    "&protocol=hls&directPlay=0&directStream=0&directStreamAudio=1&subtitles=none"
                    "&mediaIndex=0&partIndex=0&mediaBufferSize=512&location=wan&session=%s&offset=0.000&videoResolution=1920x1080"
                    "&videoBitrate=%d",
                    stage==PLEX_STAGE_DECISION?"decision":"start.m3u8",session,targets[i]);
                assert(!strcmp(path,expected));
            } else {
                assert(strstr(path,"&autoAdjustQuality=0&") &&
                    strstr(path,"&maxVideoBitrate=1750&videoBitrate=1750") &&
                    strstr(path,"directStreamAudio=0"));
            }
        }
    }
    strcpy(v.audio,"truehd");
    PlexPlayPlan truehd=plex_choose_media_plan(&v,1,1080,0,PLEX_MEDIA_HTTP,1);
    // A total above both the video target and the HTTPS budget is valid over HTTP.
    const char with_truehd[]="{\"MediaContainer\":{\"Metadata\":[{\"Media\":[{\"bitrate\":7000,\"Part\":[{\"Stream\":["
        "{\"streamType\":1,\"codec\":\"h264\",\"decision\":\"transcode\",\"bitrate\":4000},"
        "{\"streamType\":2,\"codec\":\"truehd\",\"decision\":\"copy\",\"bitrate\":3000,\"channels\":8}]}]}]}]}}";
    PlexPlayDiagnostic diag={0};
    assert(plex_hls_lossless_trial(&truehd));
    hls_video_profile(&truehd,"truehd");
    assert(plex_decision(with_truehd,strlen(with_truehd),&truehd,&diag));
    const PlexPlayPlan https=plex_choose_media_plan(&v,1,1080,0,PLEX_MEDIA_HTTPS,1);
    assert(!plex_decision(with_truehd,strlen(with_truehd),&https,&diag) &&
        diag.reason==PLEX_REASON_BANDWIDTH);
    const char refused[]="{\"MediaContainer\":{\"generalDecisionCode\":2000,"
        "\"transcodeDecisionCode\":4005,\"directPlayDecisionCode\":3000}}";
    diag=(PlexPlayDiagnostic){0};
    assert(!plex_decision(refused,strlen(refused),&truehd,&diag) &&
        diag.general_code==2000 && diag.transcode_code==4005 && diag.direct_code==3000);
    truehd.audio=PLEX_CODEC_EAC3;
    truehd.copy_audio=0;
    truehd.channels=6;
    hls_video_profile(&truehd,"eac3");
    truehd.audio=PLEX_CODEC_AAC;
    truehd.channels=2;
    hls_video_profile(&truehd,"aac");
    strcpy(v.audio,"dtshd_ma");
    v.audio_sample_rate=96000;
    PlexPlayPlan p=plex_choose_media_plan(&v,1,1080,0,PLEX_MEDIA_HTTP,0);
    assert(!plex_hls_lossless_trial(&p));
    plex_hls_prepare_audio(&p);
    assert(!p.copy_audio && p.max_conversion_channels==6);
    strcpy(v.audio,"ac3");
    v.channels=6;
    v.audio_sample_rate=48000;
    p=plex_choose_media_plan(&v,1,1080,0,PLEX_MEDIA_HTTP,0);
    plex_hls_prepare_audio(&p);
    assert(p.copy_audio && p.audio==PLEX_CODEC_AC3);
}

static void hls_lossless_copy_decision(void) {
    const char *const source[]={"truehd","dtshd_ma"},*const output[]={"truehd","dca"};
    const PlexAudioCodec codec[]={PLEX_CODEC_TRUEHD,PLEX_CODEC_DTS};
    for(unsigned i=0;i<2;++i) {
        PlexPlayPlan plan={.mode=PLEX_PLAN_VIDEO,.audio=codec[i],.copy_audio=1,.channels=6};
        strcpy(plan.source_audio,source[i]);
        const char session[]="00001111222233334444555566667777";
        char path[640],decision[640];
        assert(plex_plan_request(&plan,17,session,PLEX_STAGE_START,path,sizeof path));
        assert(strstr(path,"protocol=hls") && strstr(path,"directStreamAudio=1"));
        snprintf(decision,sizeof decision,
            "{\"MediaContainer\":{\"Metadata\":[{\"Media\":[{\"protocol\":\"hls\",\"container\":\"mpegts\",\"Part\":[{"
            "\"Stream\":[{\"streamType\":1,\"codec\":\"h264\",\"decision\":\"transcode\"},"
            "{\"streamType\":2,\"codec\":\"%s\",\"decision\":\"copy\",\"channels\":6}]}]}]}]}}",output[i]);
        PlexPlayDiagnostic diag={0};
        assert(plex_decision(decision,strlen(decision),&plan,&diag) &&
               diag.video_action==PLEX_DECISION_CONVERT && diag.audio_action==PLEX_DECISION_COPY);
        if(i==1) {
            plan.channels=8;
            plan.source_audio_rate=48000;
            plan.media_scheme=PLEX_MEDIA_HTTP;
            assert(plex_hls_lossless_trial(&plan));
            assert(plex_decision(decision,strlen(decision),&plan,&diag) && diag.accepted_channels==6);
            plan.media_ceiling_kbps=5000;
            assert(!plex_decision(decision,strlen(decision),&plan,&diag) && diag.reason==PLEX_REASON_AUDIO);
        }
    }
}

static void low_bitrate_policy(void) {
    PlexVersion v=movie();
    strcpy(v.part,"/library/parts/1/file.mkv");
    strcpy(v.audio,"ac3");
    v.channels=6;
    v.bitrate=16000;
    v.audio_bitrate=9000; // Audio counts toward the Part total, separate from the video limit.
    const int video_rates[]={3999,4000,4001,0};
    for(unsigned i=0;i<sizeof video_rates/sizeof *video_rates;++i) {
        v.video_bitrate=video_rates[i];
        const PlexPlayPlan p=plex_choose_media_plan(&v,1,1080,0,PLEX_MEDIA_HTTP,1);
        assert(p.media_scheme==PLEX_MEDIA_HTTP && !p.media_ceiling_kbps &&
            p.http_video_target_kbps==4000);
        if(i<2) assert(p.original_audio==PLEX_CODEC_AC3 && p.channels==6 && p.width==1920);
        else assert(p.mode==PLEX_PLAN_VIDEO && !p.original_audio && p.copy_audio &&
                    p.kbps==4000 && p.channels==6);
    }
    v.bitrate=3800; // Even a small estimate for the whole Part is not a video bitrate.
    assert(plex_choose_media_plan(&v,1,1080,0,PLEX_MEDIA_HTTP,1).mode==PLEX_PLAN_VIDEO);
    v.bitrate=16000;
    v.video_bitrate=15000;
    PlexPlayPlan normal=plex_choose_media_plan(&v,1,1080,0,PLEX_MEDIA_HTTP,0);
    assert(normal.original_audio==PLEX_CODEC_AC3 && normal.kbps==15000);
    normal.range_transport=1;
    assert(plex_plan_video_target(&normal)==0);
    normal.range_transport=0;
    plex_hls_prepare_video(&normal);
    assert(normal.mode==PLEX_PLAN_VIDEO && normal.kbps==10000 && normal.copy_audio);
    assert(plex_plan_video_target(&normal)==10000);
    v.video_bitrate=4000;
    PlexPlayPlan low=plex_choose_media_plan(&v,1,1080,0,PLEX_MEDIA_HTTP,1);
    low.range_transport=1;
    assert(plex_plan_video_target(&low)==4000);
    low.range_transport=0;
    plex_hls_prepare_video(&low);
    assert(low.mode==PLEX_PLAN_REMUX && low.copy_audio);
    const char session[]="00001111222233334444555566667777";
    char path[600];
    assert(plex_plan_request(&low,13,session,PLEX_STAGE_START,path,sizeof path));
    assert(strstr(path,"&videoBitrate=4000") && !strstr(path,"maxVideoBitrate") && !strstr(path,"autoAdjustQuality"));
    hls_video_profile(&low,"ac3");
    v.bitrate=4500;
    v.audio_bitrate=640;
    v.video_bitrate=2800;
    const PlexPlayPlan secure=plex_choose_media_plan(&v,1,1080,0,PLEX_MEDIA_HTTPS,1);
    assert(secure.original_audio==PLEX_CODEC_AC3 && secure.media_ceiling_kbps==5000 &&
        !secure.http_video_target_kbps);
    strcpy(v.video,"hevc");
    const PlexPlayPlan incompatible=plex_choose_media_plan(&v,1,1080,0,PLEX_MEDIA_HTTPS,1);
    assert(incompatible.mode==PLEX_PLAN_VIDEO && !incompatible.original_audio &&
           incompatible.media_ceiling_kbps==5000 && incompatible.copy_audio);
}

static void http_range_ceiling(void) {
    const char metadata[]=
        "{\"MediaContainer\":{\"Metadata\":[{\"ratingKey\":1,\"Media\":[{\"videoCodec\":\"h264\","
        "\"audioCodec\":\"truehd\",\"audioChannels\":8,\"width\":1920,\"height\":1080,"
        "\"container\":\"mkv\",\"videoFrameRate\":\"24p\",\"bitrate\":15000,\"Part\":["
        "{\"id\":1,\"duration\":1000,\"size\":2000000,\"key\":\"/library/parts/1/file.mkv\"},"
        "{\"id\":2,\"duration\":1000,\"size\":2000001,\"key\":\"/library/parts/2/file.mkv\"},"
        "{\"id\":3,\"duration\":1000,\"key\":\"/library/parts/3/file.mkv\"}]}]}]}}";
    PlexVersion parts[3];
    assert(plex_media_versions(metadata,strlen(metadata),1,parts,3)==3);
    const int totals[]={16000,16001,0};
    for(int i=0;i<3;++i) parts[i].video_bitrate=4000;
    for(int i=0;i<3;++i) {
        for(int low=0;low<2;++low) {
            const PlexMediaChoice c=plex_choose_item(parts,3,1080,0,PLEX_MEDIA_HTTP,
                i*1000,3000,-1,low,(PlexTrackPreference){0});
            assert(c.entry==i && c.plan.source_container_kbps==totals[i]);
            assert(c.plan.original_audio==(i==0?PLEX_CODEC_TRUEHD:PLEX_CODEC_UNKNOWN));
            assert(c.plan.copy_audio && c.plan.audio==PLEX_CODEC_TRUEHD && !c.plan.media_ceiling_kbps);
            if(i) {
                char path[600];
                assert(c.plan.mode==PLEX_PLAN_REMUX && plex_plan_uses_hls(&c.plan));
                assert(plex_plan_request(&c.plan,1,"00001111222233334444555566667777",
                    PLEX_STAGE_DECISION,path,sizeof path));
                assert(strstr(path,low?"&videoBitrate=4000":"&videoBitrate=10000"));
            }
        }
    }
}

static void unlimited_bitrate(void) {
    const char session[]="00001111222233334444555566667777";
    PlexVersion v={.width=1920,.height=1080,.fps100=2400,.channels=8,.bitrate=25000,.part_count=1,
        .video="h264",.audio="truehd",.container="mkv",.part="/library/parts/1/file.mkv"};
    PlexPlayPlan p=plex_choose_media_plan(&v,1,1080,0,PLEX_MEDIA_HTTP,PLEX_BITRATE_UNLIMITED);
    assert(p.original_audio==PLEX_CODEC_TRUEHD && !p.http_video_target_kbps);
    assert(plex_choose_media_plan(&v,1,1080,0,PLEX_MEDIA_HTTP,PLEX_BITRATE_STANDARD).original_audio==0);
    v.bitrate=0;
    assert(plex_choose_media_plan(&v,1,1080,0,PLEX_MEDIA_HTTP,PLEX_BITRATE_UNLIMITED).original_audio==PLEX_CODEC_TRUEHD);
    assert(plex_choose_media_plan(&v,1,1080,0,PLEX_MEDIA_HTTPS,PLEX_BITRATE_UNLIMITED).original_audio==0);
    strcpy(v.video,"hevc");
    p=plex_choose_media_plan(&v,1,1080,0,PLEX_MEDIA_HTTP,PLEX_BITRATE_UNLIMITED);
    assert(p.mode==PLEX_PLAN_VIDEO && p.copy_audio && !p.original_audio);
    for(int stage=PLEX_STAGE_DECISION;stage<=PLEX_STAGE_START;stage++) {
        char path[600];
        assert(plex_plan_request(&p,1,session,stage,path,sizeof path));
        assert(!strstr(path,"Bitrate=") && !strstr(path,"videoQuality=") && strstr(path,"videoResolution="));
    }
    const PlexPlayPlan secure=plex_choose_media_plan(&v,1,1080,0,PLEX_MEDIA_HTTPS,PLEX_BITRATE_UNLIMITED);
    const PlexPlayPlan standard=plex_choose_media_plan(&v,1,1080,0,PLEX_MEDIA_HTTPS,PLEX_BITRATE_STANDARD);
    assert(secure.media_ceiling_kbps==5000 && secure.kbps==standard.kbps && !secure.http_video_target_kbps);
    assert(plex_choose_media_plan(&v,1,1080,0,PLEX_MEDIA_HTTP,99).http_video_target_kbps==10000);
}

static void policy_labels(void) {
    const char *const range[]={"HTTP / 16 Mb/s total max",
        "HTTP / 4 Mb/s video, 16 Mb/s total max","HTTP / No bitrate cap"};
    const char *const hls[]={"HTTP / 10 Mb/s video target","HTTP / 4 Mb/s video target","HTTP / No bitrate cap"};
    PlexVersion version={.width=1280,.height=720,.fps100=2400,.channels=2,.bitrate=3500,
        .video_bitrate=3000,.part_count=1,.video="h264",.audio="aac",.container="mkv",
        .part="/library/parts/1/file.mkv"};
    for(int mode=PLEX_BITRATE_STANDARD;mode<=PLEX_BITRATE_UNLIMITED;++mode) {
        char label[80];
        PlexPlayPlan plan=plex_choose_media_plan(&version,1,1080,0,PLEX_MEDIA_HTTP,mode);
        assert(plan.original_audio);
        plan.range_transport=1;
        plex_plan_policy_label(plan.media_scheme,plex_plan_media_ceiling(&plan),
            plex_plan_video_target(&plan),plan.range_transport,label,sizeof label);
        assert(!strcmp(label,range[mode]));
        plan.range_transport=0;
        plex_plan_policy_label(plan.media_scheme,plex_plan_media_ceiling(&plan),
            plex_plan_video_target(&plan),plan.range_transport,label,sizeof label);
        assert(!strcmp(label,hls[mode]));
        plan=plex_choose_media_plan(&version,1,1080,0,PLEX_MEDIA_HTTPS,mode);
        plex_plan_policy_label(plan.media_scheme,plex_plan_media_ceiling(&plan),
            plex_plan_video_target(&plan),0,label,sizeof label);
        assert(!strcmp(label,"HTTPS / 5 Mb/s total max"));
    }
    strcpy(version.video,"hevc");
    const PlexPlayPlan plan=plex_choose_media_plan(&version,1,1080,0,PLEX_MEDIA_HTTPS,PLEX_BITRATE_UNLIMITED);
    assert(plan.mode==PLEX_PLAN_VIDEO && plan.kbps>0);
    char label[80], expected[80], path[600], param[48];
    plex_plan_policy_label(plan.media_scheme,plex_plan_media_ceiling(&plan),
        plex_plan_video_target(&plan),0,label,sizeof label);
    snprintf(expected,sizeof expected,"HTTPS / 5 Mb/s total max, %g Mb/s video target",plan.kbps/1000.0);
    assert(!strcmp(label,expected));
    assert(plex_plan_request(&plan,1,"00001111222233334444555566667777",PLEX_STAGE_START,path,sizeof path));
    snprintf(param,sizeof param,"&videoBitrate=%d",plex_plan_video_target(&plan));
    assert(strstr(path,param));
}

static void resume_and_play_again(void) {
    const int duration=2626000, saved=2400000;
    assert(plex_playback_start_ms(saved,duration,0)==saved);
    assert(plex_playback_start_ms(saved,duration,1)==0);
    assert(plex_playback_start_ms(duration,duration,0)==0);
    assert(plex_playback_start_ms(-1,duration,0)==0);
    assert(plex_clamp_seek_ms(-1,duration)==0 && plex_clamp_seek_ms(duration,duration)==duration-1);
    PlexPlayPlan plan=plex_choose_plan_for_output(&(PlexVersion){.part_count=1,.video="hevc"},1,1080,0);
    char path[600];
    for(int replay=0;replay<2;++replay) {
        const int offset=plex_playback_start_ms(saved,duration,replay);
        plan.hls_start_ms_plus_one=2450001;
        assert(plex_plan_seek(&plan,offset,duration) && !plan.hls_start_ms_plus_one);
        for(int stage=PLEX_STAGE_DECISION;stage<=PLEX_STAGE_START;++stage) {
            assert(plex_plan_request(&plan,7,"00001111222233334444555566667777",stage,path,sizeof path));
            assert(strstr(path,replay?"&offset=0.000":"&offset=2400.000"));
        }
    }
}

int main(void) {
    resume_and_play_again();
    http_range_ceiling();
    unlimited_bitrate();
    policy_labels();
    hls_lossless_copy_decision();
    targeted_hls_requests();
    low_bitrate_policy();
    test_versions_and_parts();
    test_provenance();
    char *subtitle=(char *)malloc(PLEX_SUBTITLE_BODY+2);
    assert(subtitle);
    memset(subtitle,'x',PLEX_SUBTITLE_BODY+1);
    memcpy(subtitle+10,"-->",3);
    subtitle[PLEX_SUBTITLE_BODY+1]=0;
    assert(plex_subtitle_response_valid(subtitle,PLEX_SUBTITLE_BODY,0));
    assert(!plex_subtitle_response_valid(subtitle,PLEX_SUBTITLE_BODY+1,0));
    subtitle[10]=0;
    assert(!plex_subtitle_response_valid(subtitle,PLEX_SUBTITLE_BODY,0));
    unsigned char pgs[37]={'P','G',[10]=0x16,[12]=11,[24]='P',[25]='G',[34]=0x80};
    assert(plex_subtitle_response_valid(pgs,sizeof pgs,1));
    assert(!plex_subtitle_response_valid(pgs,sizeof pgs-1,1));
    pgs[12]=64;
    assert(!plex_subtitle_response_valid(pgs,sizeof pgs,1));
    free(subtitle);
    PlexPlayPlan copy={.mode=PLEX_PLAN_REMUX,.audio=PLEX_CODEC_AC3,.original_audio=PLEX_CODEC_AC3,.copy_audio=1};
    strcpy(copy.source_container,"mkv");
    strcpy(copy.part,"/library/parts/1/file.mkv");
    PlexSubtitleTrack sub={.id=64,.mode=PLEX_SUB_EXTRACT,.embedded=PLEX_EMBEDDED_SRT,.index_plus_one=3};
    assert(plex_subtitle_source(&copy,&sub,0,0)==PLEX_SUB_SOURCE_LOCAL);
    assert(plex_subtitle_source(&copy,&sub,1,0)==PLEX_SUB_SOURCE_PMS);
    assert(plex_subtitle_source(&copy,&sub,0,1)==PLEX_SUB_SOURCE_LOCAL);
    PlexPlayPlan hls_only=copy;
    hls_only.original_audio=PLEX_CODEC_UNKNOWN;
    hls_only.mode=PLEX_PLAN_VIDEO;
    assert(plex_subtitle_source(&hls_only,&sub,0,0)==PLEX_SUB_SOURCE_UNAVAILABLE);
    assert(plex_subtitle_source(&hls_only,&sub,0,1)==PLEX_SUB_SOURCE_UNAVAILABLE);
    sub.embedded=PLEX_EMBEDDED_ASS;
    assert(plex_subtitle_source(&hls_only,&sub,0,0)==PLEX_SUB_SOURCE_UNAVAILABLE);
    sub.embedded=PLEX_EMBEDDED_NONE;
    assert(plex_subtitle_source(&hls_only,&sub,0,0)==PLEX_SUB_SOURCE_UNAVAILABLE);
    sub.mode=PLEX_SUB_TEXT;
    assert(plex_subtitle_source(&hls_only,&sub,0,0)==PLEX_SUB_SOURCE_UNAVAILABLE);
    sub.index_plus_one=0;
    assert(plex_subtitle_source(&hls_only,&sub,0,0)==PLEX_SUB_SOURCE_PMS);
    sub.index_plus_one=3;
    sub.mode=PLEX_SUB_EXTRACT;
    sub.embedded=PLEX_EMBEDDED_SRT;
    assert(plex_subtitle_source(&copy,&sub,1,1)==PLEX_SUB_SOURCE_UNAVAILABLE);
    assert(plex_subtitle_source(NULL,&sub,0,0)==PLEX_SUB_SOURCE_UNAVAILABLE);
    sub.mode=PLEX_SUB_PGS;
    sub.embedded=PLEX_EMBEDDED_PGS;
    assert(plex_subtitle_source(&copy,&sub,0,0)==PLEX_SUB_SOURCE_PMS);
    assert(plex_subtitle_source(&copy,&sub,0,1)==PLEX_SUB_SOURCE_LOCAL);
    sub.mode=PLEX_SUB_EXTRACT;
    sub.embedded=PLEX_EMBEDDED_SRT;
    assert(plex_subtitle_source(&copy,&sub,0,0)==PLEX_SUB_SOURCE_LOCAL);
    assert(plex_subtitle_source(&copy,&sub,1,0)==PLEX_SUB_SOURCE_PMS);
    sub.mode=PLEX_SUB_UNSUPPORTED;
    sub.embedded=PLEX_EMBEDDED_PGS;
    assert(plex_subtitle_source(&copy,&sub,0,0)==PLEX_SUB_SOURCE_LOCAL);
    sub.embedded=PLEX_EMBEDDED_NONE;
    assert(plex_subtitle_source(&copy,&sub,0,0)==PLEX_SUB_SOURCE_UNAVAILABLE);
    PlexVersion v=movie();
    PlexPlayPlan p=plex_choose_plan(&v,1,1080);
    assert(p.mode==PLEX_PLAN_REMUX && p.height==1080 && p.fps==24 && p.audio==PLEX_CODEC_EAC3);
    assert(p.source_kbps==9600 && p.kbps==9600);
    PlexVersion original=v;
    strcpy(original.part,"/library/parts/1/2/file.mkv");
    strcpy(original.audio,"dts-hd");
    original.channels=8;
    original.audio_index_plus_one=3;
    PlexPlayPlan native=plex_choose_plan(&original,1,1080);
    assert(native.original_audio==PLEX_CODEC_DTS && native.audio_index_plus_one==3 &&
           native.mode==PLEX_PLAN_REMUX && native.channels==8 && native.copy_audio);
    assert(plex_plan_seek(&native,1001,7200000) && native.original_audio==PLEX_CODEC_DTS);
    original.audio_bitrate=2800;
    PlexPlayPlan video_only=plex_choose_media_plan(&original,1,1080,0,PLEX_MEDIA_HTTPS,0);
    assert(video_only.mode==PLEX_PLAN_VIDEO && video_only.audio==PLEX_CODEC_DTS &&
           video_only.copy_audio && video_only.channels==8 && video_only.kbps==1950);
    char copy_path[600];
    assert(plex_plan_request(&video_only,1,"00001111222233334444555566667777",PLEX_STAGE_START,
        copy_path,sizeof copy_path) && strstr(copy_path,"directStream=0&directStreamAudio=1&subtitles=none"));
    strcpy(v.part,"/library/parts/1/file.mkv");
    v.fps100=3000; v.video_bitrate=20000;
    assert(plex_choose_plan(&v,1,1080).mode==PLEX_PLAN_REMUX);
    v.refs=5;
    assert(plex_choose_plan(&v,1,1080).mode==PLEX_PLAN_VIDEO);
    v.refs=4;
    v.fps100=6000;
    p=plex_choose_plan(&v,1,1080);
    assert(p.mode==PLEX_PLAN_VIDEO && p.height==1080 && p.fps==30 && p.kbps==10000);
    v.width=1280; v.height=720; v.level=42;
    assert(plex_choose_plan(&v,1,720).mode==PLEX_PLAN_REMUX);
    v.bitrate=26000;
    v.video_bitrate=25001;
    p=plex_choose_media_plan(&v,1,720,0,PLEX_MEDIA_HTTP,0);
    assert(p.mode==PLEX_PLAN_VIDEO && p.source_kbps==25001 && p.kbps==10000 && !p.media_ceiling_kbps);
    v.bitrate=16000;
    v.video_bitrate=15000; v.depth=10;
    assert(plex_choose_plan(&v,1,720).mode==PLEX_PLAN_VIDEO);
    v.depth=8; strcpy(v.chroma,"4:2:2");
    assert(plex_choose_plan(&v,1,720).mode==PLEX_PLAN_VIDEO);
    strcpy(v.chroma,"4:2:0");
    strcpy(v.audio,"truehd");
    assert(plex_choose_plan(&v,1,720).mode==PLEX_PLAN_REMUX);
    v=movie(); strcpy(v.container,"mpegts"); strcpy(v.part,"/library/parts/1/2/file.ts");
    p=plex_choose_plan(&v,1,1080);
    assert(p.mode==PLEX_PLAN_REMUX && !p.original_audio && plex_plan_uses_hls(&p));
    assert(plex_plan_seek(&p,62317,7200000) && p.mode==PLEX_PLAN_REMUX);
    char seek[640];
    for(int stage=PLEX_STAGE_DECISION; stage<=PLEX_STAGE_START; ++stage) {
        assert(plex_plan_request(&p,13,"00001111222233334444555566667777",stage,seek,sizeof seek));
        assert(strstr(seek,"&offset=62.317") && strstr(seek,"&directStream=1"));
    }
    assert(!plex_plan_seek(&p,7200000,7200000));
    v.audio_tracks=2;
    assert(plex_choose_plan(&v,1,1080).mode==PLEX_PLAN_REMUX);
    strcpy(v.video,"hevc");
    p=plex_choose_plan(&v,1,480);
    assert(p.mode==PLEX_PLAN_VIDEO && p.height==1080 && p.kbps==10000);
    assert(plex_choose_plan_for_output(&v,1,480,1).width==1920);
    v.width=3840; v.height=2160; v.hdr=1;
    p=plex_choose_plan(&v,1,1080);
    assert(p.mode==PLEX_PLAN_VIDEO && p.height==1080 && p.kbps==10000);
    strcpy(v.video,"av1");
    assert(plex_choose_plan(&v,1,1080).mode==PLEX_PLAN_VIDEO);
    strcpy(v.video,"vp9");
    assert(plex_choose_plan(&v,1,1080).mode==PLEX_PLAN_VIDEO);
    PlexVersion models[]={v,movie()};
    models[1].media_index=1;
    assert(plex_choose_plan(models,2,1080).media_index==1);
    v.part_count=2;
    assert(plex_choose_plan(&v,1,1080).mode==PLEX_PLAN_NONE);

    const char details[]="{\"MediaContainer\":{\"Metadata\":[{\"ratingKey\":\"17\",\"Media\":["
        "{\"videoCodec\":\"hevc\",\"audioCodec\":\"truehd\",\"width\":3840,\"height\":2160,\"videoFrameRate\":\"24p\",\"Part\":[{\"key\":\"/library/parts/2/3/file.mkv\"}]},"
        "{\"id\":19,\"videoCodec\":\"h264\",\"audioCodec\":\"ac3\",\"audioChannels\":6,\"width\":1920,\"height\":1080,\"container\":\"mp4\","
        "\"bitrate\":12000,\"Part\":[{\"key\":\"/library/parts/5/6/file.mp4\",\"Stream\":[{\"streamType\":1,\"frameRate\":23.976,\"bitDepth\":8,\"level\":41}]}]}]}]}}";
    PlexVersion parsed[4];
    assert(plex_media_versions(details,strlen(details),17,parsed,4)==2);
    p=plex_choose_plan(parsed,2,1080);
    assert(p.mode==PLEX_PLAN_REMUX && p.media_index==1 && p.media_id==19 && p.audio==PLEX_CODEC_AC3);
    assert(!plex_media_versions(details,strlen(details),18,parsed,4));

    PlexPlayDiagnostic diag={0};
    const char refused[]="{\"MediaContainer\":{\"generalDecisionCode\":4001,\"generalDecisionText\":\"Not enough resources\"}}";
    assert(!plex_decision(refused,strlen(refused),&p,&diag) && diag.code==4001 && diag.reason==PLEX_REASON_BUSY);
    const char converted[]="{\"MediaContainer\":{\"generalDecisionCode\":1001,\"Metadata\":[{\"Media\":[{\"Part\":[{\"Stream\":["
        "{\"streamType\":1,\"codec\":\"h264\",\"decision\":\"transcode\"},"
        "{\"streamType\":2,\"codec\":\"ac3\",\"channels\":6,\"decision\":\"copy\"}]}]}]}]}}";
    p.mode=PLEX_PLAN_VIDEO;
    diag=(PlexPlayDiagnostic){0};
    assert(plex_decision(converted,strlen(converted),&p,&diag) && diag.confirmed);
    p.mode=PLEX_PLAN_REMUX;
    diag=(PlexPlayDiagnostic){0};
    assert(!plex_decision(converted,strlen(converted),&p,&diag) && diag.reason==PLEX_REASON_NO_COPY);
    const char *base="/video/:/transcode/universal/session/xyz/index.m3u8";
    const char playlist[]="#EXTM3U\n#EXT-X-MEDIA-SEQUENCE:12\n#EXTINF:3,\n12.ts\n#EXTINF:12.6259,long segment\n13.ts\n#EXT-X-ENDLIST\n";
    PlexHlsEntry entry;
    assert(plex_hls_parse(playlist,strlen(playlist),base,13,0,0,&entry) && entry.sequence==13 && entry.end && entry.media_ms==12625);
    assert(strstr(entry.path,"xyz/13.ts"));
    const char vod[]="#EXTM3U\n#EXTINF:3,\n0.ts\n#EXTINF:2,\n1.ts\n#EXT-X-ENDLIST\n";
    assert(plex_hls_parse(vod,strlen(vod),base,0,3000,5000,&entry) && entry.resume_sequence==1 && entry.resume_start_ms==3000);
    assert(plex_hls_parse(vod,strlen(vod),base,0,3000,9000,&entry) && entry.resume_sequence==-1 && entry.resume_start_ms==-1);
    assert(plex_hls_parse(playlist,strlen(playlist),base,12,0,0,&entry) && entry.media_ms==3000);
    assert(!plex_hls_parse(playlist,strlen(playlist),base,11,0,0,&entry));
    assert(!plex_hls_path(base,"../../outside",strlen("../../outside"),entry.path,sizeof entry.path));
    assert(!plex_hls_path(base,"//other.invalid/a",strlen("//other.invalid/a"),entry.path,sizeof entry.path));
    assert(!plex_hls_path(base,"https://other.invalid/a",strlen("https://other.invalid/a"),entry.path,sizeof entry.path));
    const char encrypted[]="#EXTM3U\n#EXT-X-KEY:METHOD=AES-128,URI=\"key\"\n#EXTINF:1,\n1.ts\n";
    assert(!plex_hls_parse(encrypted,strlen(encrypted),base,0,0,0,&entry));
    const char discontinuous[]="#EXTM3U\n#EXT-X-DISCONTINUITY\n#EXTINF:1,\n0.ts\n";
    assert(!plex_hls_parse(discontinuous,strlen(discontinuous),base,0,0,0,&entry));
    PlexVersion transport={0};
    strcpy(transport.video,"h264"); strcpy(transport.audio,"dts");
    strcpy(transport.container,"mkv"); strcpy(transport.part,"/library/parts/5/file.mkv");
    transport.width=1920; transport.height=1080; transport.fps100=2400;
    transport.part_count=1; transport.channels=6; transport.audio_tracks=1;
    transport.bitrate=9000; transport.video_bitrate=7500; transport.audio_bitrate=1500;
    PlexPlayPlan http=plex_choose_media_plan(&transport,1,1080,0,PLEX_MEDIA_HTTP,0);
    assert(http.media_ceiling_kbps==0 && http.media_scheme==PLEX_MEDIA_HTTP &&
        http.mode==PLEX_PLAN_REMUX && http.original_audio==PLEX_CODEC_DTS);
    PlexPlayPlan tls=plex_choose_media_plan(&transport,1,1080,0,PLEX_MEDIA_HTTPS,0);
    assert(tls.media_ceiling_kbps==5000 && tls.mode==PLEX_PLAN_VIDEO && tls.copy_audio && tls.kbps==3250);
    transport.video_bitrate=3000;
    tls=plex_choose_media_plan(&transport,1,1080,0,PLEX_MEDIA_HTTPS,0);
    assert(tls.mode==PLEX_PLAN_REMUX && tls.copy_audio && !tls.original_audio); // Only selected streams fit.
    transport.audio_bitrate=2500;
    tls=plex_choose_media_plan(&transport,1,1080,0,PLEX_MEDIA_HTTPS,0);
    assert(tls.mode==PLEX_PLAN_AUDIO && !tls.copy_audio && !tls.original_audio); // Original video still fits.
    const char over[]="{\"MediaContainer\":{\"Metadata\":[{\"Media\":[{\"bitrate\":5001,\"Part\":[{\"Stream\":["
        "{\"streamType\":1,\"codec\":\"h264\",\"decision\":\"copy\"},"
        "{\"streamType\":2,\"codec\":\"aac\",\"channels\":2,\"decision\":\"transcode\"}]}]}]}]}}";
    assert(!plex_decision(over,strlen(over),&tls,&diag) && diag.reason==PLEX_REASON_BANDWIDTH);
    char token[47]={0};
    const char reecho[]="{\"MediaContainer\":{\"token\":\"this.is.not-a-delegation\"}}";
    const char malformed[]="{\"MediaContainer\":{\"token\":\"transient-90904684-f91a-4391-8bf7-e0dfa724028Z\"}}";
    assert(!plex_library_delegation_token(reecho,strlen(reecho),token,sizeof token) && !token[0]);
    assert(!plex_library_delegation_token(malformed,strlen(malformed),token,sizeof token) && !token[0]);
    strcpy(transport.video,"hevc");
    transport.rating_key=17;
    transport.subtitle_count=1;
    transport.subtitles[0]=(PlexSubtitleTrack){.id=65,.selected=1,
        .mode=PLEX_SUB_UNSUPPORTED,.embedded=PLEX_EMBEDDED_PGS};
    PlexTrackPreference bitmap={.subtitle=&transport.subtitles[0]};
    PlexMediaChoice without_pgs=plex_choose_item(&transport,1,1080,0,PLEX_MEDIA_HTTP,0,60000,-1,0,bitmap);
    assert(without_pgs.entry==0 && without_pgs.subtitle<0 &&
           without_pgs.plan.mode==PLEX_PLAN_VIDEO && !without_pgs.plan.original_audio);
    bitmap.subtitle=NULL;
    bitmap.subtitles_off=1;
    without_pgs=plex_choose_item(&transport,1,1080,0,PLEX_MEDIA_HTTP,0,60000,-1,0,bitmap);
    assert(without_pgs.entry==0 && without_pgs.subtitle<0 && without_pgs.plan.mode==PLEX_PLAN_VIDEO);
    char start[600];
    assert(plex_plan_request(&without_pgs.plan,17,"00001111222233334444555566667777",
                             PLEX_STAGE_START,start,sizeof start));
    assert(strstr(start,"start.m3u8") && strstr(start,"subtitles=none"));

    // Hide an embedded-only PGS on HLS, keeping the raw index of the next
    // selected text track and returning Off after the last visible row.
    transport.subtitles[0].index_plus_one=3;
    transport.subtitle_count=3;
    transport.subtitles[1]=(PlexSubtitleTrack){.id=66,.selected=1,.mode=PLEX_SUB_TEXT};
    transport.subtitles[2]=(PlexSubtitleTrack){.id=67,.mode=PLEX_SUB_PGS};
    PlexTrackPreference automatic={0};
    PlexVersion embedded_text=transport;
    embedded_text.subtitles[0].mode=PLEX_SUB_EXTRACT;
    embedded_text.subtitles[0].embedded=PLEX_EMBEDDED_SRT;
    PlexTrackPreference remembered_text={.subtitle=&embedded_text.subtitles[0]};
    assert(plex_choose_item(&embedded_text,1,1080,0,PLEX_MEDIA_HTTP,0,60000,-1,0,automatic).subtitle==1);
    assert(plex_choose_item(&embedded_text,1,1080,0,PLEX_MEDIA_HTTP,0,60000,-1,0,remembered_text).subtitle==-1);
    PlexMediaChoice hls=plex_choose_item(&transport,1,1080,0,PLEX_MEDIA_HTTP,0,60000,-1,0,automatic);
    assert(hls.subtitle==1 && hls.plan.mode==PLEX_PLAN_VIDEO);
    assert(plex_subtitle_next(&hls.plan,transport.subtitles,3,-1)==1);
    assert(plex_subtitle_next(&hls.plan,transport.subtitles,3,1)==-1);
    assert(plex_subtitle_next(&hls.plan,transport.subtitles,3,2)==-1);
    assert(plex_subtitle_next(&hls.plan,transport.subtitles,1,-1)==-1);
    assert(plex_subtitle_source(&hls.plan,&transport.subtitles[0],0,0)==PLEX_SUB_SOURCE_UNAVAILABLE);
    PlexTrackPreference remembered_sup={.subtitle=&transport.subtitles[2]};
    assert(plex_choose_item(&transport,1,1080,0,PLEX_MEDIA_HTTP,0,60000,-1,0,remembered_sup).subtitle==-1);
    PlexPlayPlan original_ts=hls.plan;
    original_ts.mode=PLEX_PLAN_DIRECT;
    assert(plex_subtitle_source(&original_ts,remembered_sup.subtitle,0,0)==PLEX_SUB_SOURCE_PMS);

    strcpy(transport.video,"h264");
    PlexMediaChoice range=plex_choose_item(&transport,1,1080,0,PLEX_MEDIA_HTTP,0,60000,-1,0,automatic);
    assert(range.subtitle==0 && range.plan.original_audio==PLEX_CODEC_DTS);
    bitmap=(PlexTrackPreference){.subtitle=&transport.subtitles[0]};
    assert(plex_choose_item(&transport,1,1080,0,PLEX_MEDIA_HTTP,0,60000,-1,0,bitmap).subtitle==0);
    assert(plex_choose_item(&transport,1,1080,0,PLEX_MEDIA_HTTPS,0,60000,-1,0,bitmap).subtitle==-1);
    assert(plex_choose_item(&transport,1,1080,0,PLEX_MEDIA_HTTPS,0,60000,-1,0,automatic).subtitle==1);
    assert(plex_subtitle_next(&range.plan,transport.subtitles,3,-1)==0);
    assert(plex_subtitle_source(&range.plan,&transport.subtitles[0],0,0)==PLEX_SUB_SOURCE_LOCAL);
    assert(plex_subtitle_source(&range.plan,&transport.subtitles[2],0,0)==PLEX_SUB_SOURCE_PMS);
    transport.subtitles[2].embedded=PLEX_EMBEDDED_PGS;
    transport.subtitles[2].index_plus_one=5;
    assert(plex_subtitle_source(&range.plan,&transport.subtitles[2],0,1)==PLEX_SUB_SOURCE_LOCAL);
    range.plan.range_failed=1;
    assert(plex_subtitle_next(&range.plan,transport.subtitles,3,-1)==1);
    assert(plex_subtitle_source(&range.plan,&transport.subtitles[2],0,0)==PLEX_SUB_SOURCE_UNAVAILABLE);
    assert(plex_subtitle_source(&range.plan,&transport.subtitles[2],0,1)==PLEX_SUB_SOURCE_UNAVAILABLE);
    range.plan.range_failed=0;
    range.plan.range_transport=1;
    assert(plex_subtitle_source(&range.plan,&transport.subtitles[2],0,0)==PLEX_SUB_SOURCE_LOCAL);
    assert(plex_subtitle_source(&range.plan,&transport.subtitles[2],1,0)==PLEX_SUB_SOURCE_PMS);
    transport.subtitles[0].index_plus_one=0;
    assert(plex_subtitle_source(&range.plan,&transport.subtitles[0],0,0)==PLEX_SUB_SOURCE_UNAVAILABLE);
    puts("Plex planner: version ordering, transport ceilings, decode limits, audio, PMS refusal and HLS boundaries passed");
}
