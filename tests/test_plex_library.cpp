#include "../source/api/plex_library.h"
#include "../source/api/plex_play_plan.h"
#include "../source/ui/ui_plex_library_nav.h"
#include "../source/ui/plex_track_picker.h"
#include "../source/ui/plex_detail_layout.h"
#include "../source/video/mkv_demux.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <string>

static char json[PLEX_LIBRARY_BODY+1];
static PlexLibraryPage page;

static void test_details_synopsis_layout() {
    // Representative 480i/576i CRT and 720p/1080p safe areas.
    for(const int height:{432,518,648,972}) {
        const int origin=27;
        const int line=(23*height+719)/720, planned=(20*height+719)/720;
        const int pitch=height*5/100, gap=4*height/720;
        const int reserved=origin+height*78/100;
        const auto regular=plex_synopsis_layout(origin+height*48/100,reserved,pitch,line,planned,gap);
        const auto wrapped=plex_synopsis_layout(origin+height*56/100,reserved,pitch,line,planned,gap);
        assert(regular.visible_lines>4 && wrapped.visible_lines<regular.visible_lines);
        for(const auto layout:{regular,wrapped}) {
            const int last=layout.first_y+(layout.visible_lines-1)*layout.pitch;
            const int edge=reserved-(planned+1)/2-gap;
            assert(last+(line+1)/2<=edge);
            assert(last+layout.pitch+(line+1)/2>edge);
            assert(layout.scroll_limit(1)==0);
            assert(layout.scroll_limit(layout.visible_lines)==0);
            assert(layout.scroll_limit(layout.visible_lines+3)==3);
        }
    }
    const auto cramped=plex_synopsis_layout(100,109,8,14,12,2);
    assert(cramped.visible_lines==0 && cramped.scroll_limit(20)==0);
    const auto scaled_font=plex_synopsis_layout(100,160,8,14,12,2);
    assert(scaled_font.pitch>14 && scaled_font.visible_lines==4);
}

static void test_preplay_track_picker() {
    PlexTrackPicker picker;
    assert(PlexTrackPicker::columns(720,1152,648,1,1));
    assert(!PlexTrackPicker::columns(480,648,432,8,9));
    assert(!PlexTrackPicker::columns(720,864,648,1,1));
    for(int h : {360,432,648,972}) {
        for(int row=0;row<PlexTrackPicker::page_size;++row) {
            assert(PlexTrackPicker::row_y(h,row+1)-PlexTrackPicker::row_y(h,row)>=h*12/100);
        }
        assert(PlexTrackPicker::row_y(h,PlexTrackPicker::page_size)<h*85/100);
    }
    picker.move(0,7,8);
    assert(picker.focus[0]==7 && picker.top[0]==4);
    picker.column=1;
    picker.move(1,8,9);
    assert(picker.focus[1]==8 && picker.top[1]==5 && picker.focus[0]==7);
    picker.move(1,0,1); // only Off remains after a route or metadata change
    assert(picker.focus[1]==0 && picker.top[1]==0);
    picker.move(0,-5,8);
    assert(picker.focus[0]==2 && picker.top[0]==2);
    picker.move(0,0,0); // server default when metadata has no audio rows
    assert(picker.focus[0]==0 && picker.top[0]==0);
}

static void test_hubs_and_subtitle_tracks() {
    PlexLibraryRequest request={};
    request.kind=PLEX_LIB_SEARCH;
    strcpy(request.query,"Č & ?");
    char path[256];
    assert(plex_library_path(&request,path,sizeof path));
    assert(!strcmp(path,"/hubs/search?limit=20&query=%C4%8C%20%26%20%3F"));
    const char hubs[]=R"({"MediaContainer":{"Hub":[
        {"type":"show","Directory":[{"ratingKey":"56","type":"show","title":"Series"}]},
        {"type":"movie","Metadata":[{"ratingKey":"61","type":"movie","title":"Movie"}]},
        {"type":"person","Metadata":[{"ratingKey":"62","type":"person","title":"Person"}]}]}})";
    assert(plex_library_parse(&request,hubs,strlen(hubs),-1,-1,&page));
    assert(page.count==2 && page.rows[0].id==56 && page.rows[1].id==61);
    request.kind=PLEX_LIB_CONTINUE;
    const char recent[]=R"({"MediaContainer":{"size":1,"Directory":[{"type":"episode","ratingKey":"23","title":"Episode","grandparentTitle":"Series","grandparentRatingKey":"21","parentIndex":1,"index":2,"grandparentThumb":"/library/metadata/21/thumb/123","viewOffset":6000,"duration":22000}]}})";
    assert(plex_library_parse(&request,recent,strlen(recent),-1,-1,&page));
    assert(page.count==1 && !strcmp(page.rows[0].title,"Series — S01E02 — Episode"));
    assert(!strcmp(page.rows[0].thumb,"/library/metadata/21/thumb/123") && page.rows[0].resume==6000);
    const char detail[]=R"({"MediaContainer":{"Metadata":[{"ratingKey":"61","Media":[{
        "id":7,"videoCodec":"h264","Part":[{"id":8,"Stream":[
        {"id":21,"streamType":2,"codec":"ac3","languageCode":"hrv","language":"Croatian","title":"Komentar žirija","channels":6},
        {"id":12,"streamType":3,"codec":"srt","key":"/library/streams/12","selected":true,"language":"Croatian","title":"Prijevod"},
        {"id":13,"streamType":3,"codec":"srt","key":"https://untrusted.test/13"},
        {"id":14,"streamType":3,"codec":"pgs","index":0},
        {"id":15,"streamType":3,"codec":"pgs","index":3,"key":"/library/streams/15.sup"},
        {"id":16,"streamType":3,"codec":"pgssub","index":4,"key":"/library/streams/16.srt"},
        {"id":17,"streamType":3,"codec":"srt","format":"HDMV_PGS_SUBTITLE","index":5},
        {"id":18,"streamType":3,"codec":"srt","key":"/library/streams/18.sup"},
        {"id":19,"streamType":3,"key":"/library/streams/19.sup"}]}]}]}]}})";
    PlexVersion version={};
    assert(plex_media_versions(detail,strlen(detail),61,&version,1)==1);
    assert(version.subtitle_count==7 && version.subtitles[0].selected && version.subtitles[0].id==12);
    assert(version.subtitles[0].mode==PLEX_SUB_TEXT);
    assert(!version.subtitles[0].metadata_embedded && !strcmp(version.subtitles[0].format,"srt") &&
           !strcmp(version.subtitles[0].language,"Croatian") && !strcmp(version.subtitles[0].title,"Prijevod"));
    assert(version.subtitles[1].metadata_embedded && !strcmp(version.subtitles[1].format,"PGS"));
    assert(version.audio_count==1 && version.audio_choices[0].channels==6 &&
           !strcmp(version.audio_choices[0].title,"Komentar žirija") &&
           !strcmp(version.audio_choices[0].language,"Croatian"));
    assert(version.subtitles[1].mode==PLEX_SUB_UNSUPPORTED && version.subtitles[1].embedded==PLEX_EMBEDDED_PGS);
    assert(version.subtitles[2].mode==PLEX_SUB_PGS && version.subtitles[2].embedded==PLEX_EMBEDDED_PGS &&
           version.subtitles[2].index_plus_one==4);
    assert(version.subtitles[3].mode==PLEX_SUB_UNSUPPORTED && version.subtitles[3].embedded==PLEX_EMBEDDED_PGS);
    assert(version.subtitles[4].mode==PLEX_SUB_UNSUPPORTED && version.subtitles[4].embedded==PLEX_EMBEDDED_PGS);
    assert(version.subtitles[5].mode==PLEX_SUB_PGS && strstr(version.subtitles[5].label,"PGS"));
    assert(version.subtitles[6].id==19 && version.subtitles[6].mode==PLEX_SUB_PGS &&
           version.subtitles[6].embedded==PLEX_EMBEDDED_NONE);
    PlexPlayPlan plan={};
    plan.part_id=8;
    auto mislabeled=version.subtitles[4];
    mislabeled.mode=PLEX_SUB_EXTRACT;
    assert(!plex_library_subtitle_request(&mislabeled,&plan,61,&request));
    assert(plex_library_subtitle_request(&version.subtitles[5],&plan,61,&request));
    assert(plex_library_path(&request,path,sizeof path) && !strcmp(path,"/library/streams/18.sup"));
    request={};
    request.kind=PLEX_LIB_SUBTITLE;
    request.id=version.subtitles[0].id;
    assert(plex_library_path(&request,path,sizeof path) && !strcmp(path,"/library/streams/12.srt"));
    request={};
    request.kind=PLEX_LIB_EXTRACT_SUBTITLE;
    request.id=61;
    request.offset=12;
    request.media_index=2;
    request.part_index=0;
    assert(plex_library_path(&request,path,sizeof path));
    assert(strstr(path,"mediaIndex=2&partIndex=0&subtitles=sidecar&advancedSubtitles=text"));
    assert(!strstr(path,"subtitleStreamID"));
    assert(!strstr(path,"subtitles=burn"));
}

static void test_next_episode() {
    PlexLibraryRequest request={};
    request.kind=PLEX_LIB_EPISODES;
    request.id=21;
    char path[128];
    assert(plex_library_path(&request,path,sizeof path));
    assert(!strcmp(path,"/library/metadata/21/allLeaves"));
    const char first[]=R"({"MediaContainer":{"offset":0,"totalSize":4,"Metadata":[
        {"ratingKey":"31","type":"episode","title":"Current","grandparentRatingKey":"21","parentIndex":1,"index":8},
        {"ratingKey":"37","type":"episode","title":"Later","grandparentRatingKey":"21","parentIndex":3,"index":1}]}})";
    assert(plex_library_parse(&request,first,strlen(first),0,4,&page) && page.next==2);
    const PlexLibraryItem current=page.rows[0];
    PlexLibraryItem next={};
    plex_library_next_episode(&current,&page,&next);
    assert(next.id==37);
    request.offset=page.next;
    const char second[]=R"({"MediaContainer":{"offset":2,"totalSize":4,"Metadata":[
        {"ratingKey":"38","type":"episode","title":"Different show","grandparentRatingKey":"22","parentIndex":1,"index":9},
        {"ratingKey":"36","type":"episode","title":"Next season","grandparentRatingKey":"21","parentIndex":2,"index":1}]}})";
    assert(plex_library_parse(&request,second,strlen(second),2,4,&page) && !page.next);
    plex_library_next_episode(&current,&page,&next);
    assert(next.id==36);
}

static void subtitle_activation() {
    PlexVersion version={};
    PlexSubtitleMatch wanted={};
    wanted.id=88;
    strcpy(wanted.title,"Provider title");
    PlexSubtitleTrack previous[1]={};
    previous[0].id=10;
    previous[0].selected=1;
    version.subtitle_count=2;
    version.subtitles[0]=previous[0];
    version.subtitles[1].id=11;
    version.subtitles[1].mode=PLEX_SUB_TEXT;
    version.subtitles[1].selected=1;
    assert(plex_library_subtitle_activation(&version,&wanted,previous,1,10)==1);
    version.subtitles[0].id=88;
    assert(plex_library_subtitle_activation(&version,&wanted,previous,1,10)==0);
    version.subtitles[0]=previous[0];
    version.subtitles[1].selected=0;
    assert(plex_library_subtitle_activation(&version,&wanted,previous,1,10)==-1);
    strcpy(version.subtitles[1].title,"Provider title");
    assert(plex_library_subtitle_activation(&version,&wanted,previous,1,10)==1);
    version.subtitles[2]=version.subtitles[1];
    version.subtitles[2].id=12;
    version.subtitle_count=3;
    assert(plex_library_subtitle_activation(&version,&wanted,previous,1,10)==-1);
}
static void test_mkv_subtitles_match_stream_identity() {
    static MkvFile mkv;
    mkv.n_tracks=2;
    for(int i=0;i<mkv.n_tracks;++i) {
        auto &track=mkv.tracks[i];
        track.type=MKV_TRACK_SUBTITLE;
        track.enabled=true;
        track.number=i+10;
        strcpy(track.codec_id,"S_HDMV/PGS");
    }
    strcpy(mkv.tracks[0].language,"fr");
    strcpy(mkv.tracks[1].language,"EN-US");
    int eligible=0,matches=0;
    assert(mkv_match_subtitle(&mkv,MKV_SC_PGS,0,"eng",&eligible,&matches)==11);
    assert(eligible==2 && matches==1);
    strcpy(mkv.tracks[0].language,"eng");
    assert(mkv_match_subtitle(&mkv,MKV_SC_PGS,-1,"en",&eligible,&matches)==0 && matches==2);
    assert(mkv_match_subtitle(&mkv,MKV_SC_PGS,0,"en",&eligible,&matches)==10);
    strcpy(mkv.tracks[0].codec_id,"S_TEXT/UTF8");
    assert(mkv_match_subtitle(&mkv,MKV_SC_SRT,1,"en",&eligible,&matches)==10);
    mkv.tracks[0].unsupported_encoding=true;
    assert(mkv_match_subtitle(&mkv,MKV_SC_SRT,0,"en",&eligible,&matches)==0 && eligible==0);
}

static void test_part_total_bitrate() {
    const char detail[]=R"({"MediaContainer":{"Metadata":[{"ratingKey":17,"duration":6000000,"Media":[
        {"videoCodec":"h264","bitrate":4400,"Part":[{"id":2,"size":"3750000001","duration":6000000}]},
        {"videoCodec":"h264","bitrate":4700,"Part":[{"id":3,"duration":6000000}]},
        {"videoCodec":"h264","bitrate":3200,"Part":[{"id":4,"duration":3000000},{"id":5,"duration":3000000}]}
    ]}]}})";
    PlexVersion parts[4]={};
    assert(plex_media_versions(detail,strlen(detail),17,parts,4)==4);
    assert(parts[0].bitrate==5001 && parts[1].bitrate==4700);
    assert(parts[2].bitrate==3200 && parts[2].rate_is_media_average && parts[3].rate_is_media_average);
}

int main() {
    test_details_synopsis_layout();
    subtitle_activation();
    {
        std::string json=R"({"MediaContainer":{"Metadata":[{"ratingKey":11,"Media":[{"videoCodec":"h264","Part":[{"id":21,"Stream":[)";
        for(int i=0;i<PLEX_MAX_SUBTITLES;++i) {
            if(i) json+=',';
            json+="{\"streamType\":3,\"codec\":\"srt\",\"id\":"+std::to_string(100+i)+"}";
        }
        json+=R"(,{"streamType":3,"format":"srt","id":234,"key":"/library/streams/234.srt","selected":true,"languageCode":"eng"}]}]}]}]}})";
        PlexVersion version={};
        assert(plex_media_versions(json.data(),json.size(),11,&version,1)==1);
        const auto &added=version.subtitles[PLEX_MAX_SUBTITLES-1];
        assert(version.subtitle_count==PLEX_MAX_SUBTITLES && added.id==234 &&
               added.mode==PLEX_SUB_TEXT && added.selected && !strcmp(added.language_code,"eng"));
    }
    PlexSubtitleMatch matches[3]={};
    const char provider[]=R"({"Stream":[{"key":"/library/streams/50","format":"subrip","displayTitle":"Želim čitati","languageCode":"hr"},{"key":"/library/streams/50","codec":"srt"},{"id":"51","key":"/library/streams/52","codec":"srt"},{"key":"https://example.invalid/library/streams/53","codec":"srt"}]})";
    assert(plex_subtitle_search_parse(provider,strlen(provider),matches,3)==1);
    assert(matches[0].id==50 && !strcmp(matches[0].title,"Želim čitati") && !strcmp(matches[0].language,"hr"));
    assert(plex_subtitle_search_parse(provider,strlen(provider)-1,matches,3)==-1);
    test_preplay_track_picker();
    test_part_total_bitrate();
    test_mkv_subtitles_match_stream_identity();
    test_hubs_and_subtitle_tracks();
    test_next_episode();
    PlexTimelineTermination termination={};
    const char ordinary[]=R"({"MediaContainer":{"viewOffset":60000}})";
    assert(!plex_timeline_termination(ordinary,strlen(ordinary),&termination) && !termination.code);
    const char stopped[]=R"({"MediaContainer":{"terminationCode":2005,"terminationText":"Čekaj\nmolim."}})";
    assert(plex_timeline_termination(stopped,strlen(stopped),&termination));
    assert(termination.code==2005 && !strcmp(termination.text,"Čekaj molim."));
    assert(!plex_timeline_termination(stopped,strlen(stopped)-1,&termination) && !termination.code);
    auto pos=(size_t)snprintf(json,sizeof json,"{\"MediaContainer\":{\"Metadata\":[");
    for(int i=0;i<10000;i++) {
        int n=snprintf(json+pos,sizeof json-pos,
            "%s{\"type\":\"movie\",\"ratingKey\":%d,\"title\":\"X\"}",i?",":"",i+1);
        assert(n>0 && (size_t)n<sizeof json-pos);
        pos+=(size_t)n;
    }
    strcpy(json+pos,"]}}");
    PlexLibraryRequest request={};
    request.kind=PLEX_LIB_ITEMS;
    request.id=1;
    request.offset=9960;
    assert(plex_library_parse(&request,json,strlen(json),-1,-1,&page));
    assert(page.count==20 && page.rows[0].id==9961 && page.next==9980);
    request.offset=page.next;
    assert(plex_library_parse(&request,json,strlen(json),-1,-1,&page));
    assert(page.count==20 && !page.next);
    assert(!plex_library_parse(&request,json,strlen(json)-1,-1,-1,&page));
    assert(!plex_library_parse(&request,json,sizeof json,-1,-1,&page));
    constexpr char malformed[]="{\"MediaContainer\":{\"Metadata\":[{\"ratingKey\":\"../3\",\"type\":\"movie\",\"title\":\"X\"}]}}";
    request.offset=0;
    assert(!plex_library_parse(&request,malformed,strlen(malformed),0,-1,&page));
    constexpr char empty[]="{\"MediaContainer\":{\"size\":0}}";
    assert(plex_library_parse(&request,empty,strlen(empty),0,0,&page) && !page.count);
    constexpr char short_page[]="{\"MediaContainer\":{\"Metadata\":[{\"ratingKey\":\"5\",\"type\":\"movie\",\"title\":\"Five\"}]}}";
    request.offset=40;
    assert(plex_library_parse(&request,short_page,strlen(short_page),40,-1,&page));
    assert(page.span==1 && page.next==41 && page.rows[0].source_index==0);

    PlexLibraryNavigation nav;
    assert(nav.push());
    nav.invalidate();
    auto sections=nav.generation;
    assert(nav.push());
    nav.invalidate();
    auto movies=nav.generation;
    assert(!nav.accepts(sections) && nav.accepts(movies));
    nav.back();
    nav.invalidate();
    assert(nav.depth==1 && !nav.accepts(movies));
    auto back=nav.generation;
    nav.back();
    nav.invalidate();
    assert(!nav.accepts(back));
    assert(nav.push());
    nav.invalidate();
    assert(!nav.accepts(back));
    puts("Plex library: bounded large pages, malformed metadata and stale navigation results passed");
}
