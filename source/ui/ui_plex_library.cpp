#include "ui_plex_library.h"
#include "ui_plex_library_nav.h"
#include "ui_plex_grid.h"
#include "velvet.h"
#include "plex_track_picker.h"
#include "plex_detail_layout.h"
#include "lang_names.h"
#include "velvet_settings_layout.h"
#include "plex_discovery_worker.h"
#include "plex_library_worker.h"
#include "plex_playback_worker.h"
#include "plex_player.h"
#include "plex_settings.h"
#include "statsovl.h"
#include "meminfo.h"
#include "plex_art_cache.h"
#include "ui.h"
#include "ui_visuals.h"
#include "ui_wave.h"
#include "ui_startup.h"
#include "ui_card_gpu.h"
#include "grid_cell.h"
#include "line_break.h"
#include "timing.h"
#include "monocypher.h"
#include "magnolia_log.h"
#include "magnolia_paths.h"
#include <new>
#include <memory>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

void xmb_show_about();
int get_input_system(char *out,int max_len,const char *prompt,bool is_password,bool keep_text);

struct View {
    PlexLibraryRequest request;
    PlexGridWindow window;
    PlexLibraryItem detail;
    PlexPlayPlan plan;
    std::unique_ptr<PlexVersion[]> parts;
    int part_count=0;
    PlexSubtitleTrack subtitles[PLEX_MAX_SUBTITLES];
    int subtitle_count, subtitle_choice;
    PlexAudioTrack audio[PLEX_MAX_AUDIO_TRACKS];
    int audio_count, audio_choice, audio_pending;
    PlexTrackPicker tracks;
    int next_episode_offset, next_episode_pages;
    PlexLibraryItem next_episode;
    bool has_detail, landscape, cached_page, play_again;
    PlexBitrateMode plan_bitrate_mode;
    int focus, top, scroll, synopsis, synopsis_limit, settle;
    PlexDiscoveryIO error;
    char title[192];
};
static View *views[PlexLibraryNavigation::max_depth];
static PlexLibraryNavigation nav;
static PlexLibraryServer server;
static bool play_requested, play_exiting, player_returned;
static PlexDiscoveryIO play_error;
static PlexPlayDiagnostic playback_diag;
static char play_termination[192];
static int play_offset_ms, play_restart_ms=-1;
static uint64_t resumed_hls_budget;
static int play_audio_target, play_media_index, play_part_id;
static int play_locked_media=-1, play_subtitle_media=-1, play_subtitle_part, play_subtitle_track;
static PlexAudioTrack play_audio_preference;
static PlexSubtitleTrack play_subtitle_preference;
static bool play_subtitles_off, play_https_reselect;
static bool play_after_audio;
static bool play_start_paused;
static bool play_https_only;
static bool play_pcm_only, play_skip_core;
static bool play_transition;
static bool playback_stats_session;
static void finish_playback_stats() {
    if(!playback_stats_session) return;
    playback_memory_sample(PLAY_MEMORY_LIBRARY);
    statsovl_session_end();
    playback_stats_session=false;
}
static bool play_http_consent_pending;
static PlexArtKey http_consent_key,bitrate_mode_key;
static PlexBitrateMode bitrate_mode,bitrate_mode_draft;
static PlexPlayerChoices play_choices;
static bool subtitle_pending;
static char *play_subtitle;
static size_t play_subtitle_size;
static bool play_local_sub_declined;
static bool play_fetch_declined;
static int play_subtitle_method, play_subtitle_result=-1;
static bool subtitle_unavailable;
static int play_subtitle_http;
static bool settings_open, settings_saved;
static bool settings_dirty;
static PlexSettings settings_draft;
static int settings_row;
enum SettingsTab { SETTINGS_PLAYBACK, SETTINGS_SUBTITLES, SETTINGS_DISPLAY, SETTINGS_STORAGE, SETTINGS_ACCOUNT };
static const char *const settings_tabs[]={"Playback","Subtitles","Display","Storage","Account"};
static constexpr int settings_first[]={0,7,10,11,12,15};
static bool settings_pending() { return settings_dirty || bitrate_mode_draft!=bitrate_mode; }
static bool settings_row_visible(int row) {
    if(row==4) return settings_draft.bitstream && settings_draft.optical;
    if(row==5) return settings_draft.bitstream && settings_draft.optical && settings_draft.encode;
    return true;
}
static int settings_tab;
static bool settings_signout_confirm;
static PlexLibraryExit library_exit;
static int home_focus;
static bool storage_open, storage_measure, storage_known, storage_failed;
static int storage_row, storage_confirm=-1;
static uint64_t storage_bytes;
static char search_query[96];
static const char *const home_items[]={"Home","Movies","TV Series","Watchlist","Search","Settings"};
static const char *watch_notice;
static PlexWatchMembership watch_membership;
static bool watch_verified;
static u64 watch_retry_at;
static int grid_plan_id;
static const char *grid_plan_subtitles;
static int grid_plan_rate;
static PlexPlayPlan grid_plan;
static bool submit(const PlexLibraryRequest &request);
static constexpr int home_count=sizeof home_items/sizeof home_items[0];
static PlexLibraryPage home_pages[2];
static bool home_loaded[2], home_refresh[2];
static PlexDiscoveryIO home_error[2];
static int home_shelf=-1, home_entry;
enum class SubtitleSearch { Closed, Language, Searching, Results, Acquiring, Refreshing };
static SubtitleSearch subtitle_search=SubtitleSearch::Closed;
static PlexSubtitleMatch subtitle_matches[PLEX_SUBTITLE_MATCHES];
static int subtitle_match_count, subtitle_focus, subtitle_language, subtitle_previous_id;
static u64 subtitle_check_after, subtitle_deadline;
static const char *subtitle_notice;
static bool subtitle_resume_playback;
static bool subtitle_submitted;

static PlexPosterKeys keys;
struct Poster {
    int w,h;
    bool uploaded;
    uint32_t *rgb;
};
static Poster posters[PlexPosterKeys::capacity];
static_assert(PlexPosterKeys::capacity==GPU_TEX_PLEX_COUNT,"Plex texture slot count");
static bool gpu_path() { return ui_card_gpu_ready(); }
static void release_posters() {
    rsxSync();
    keys=PlexPosterKeys{};
    for(int i=0;i<PlexPosterKeys::capacity;i++) {
        posters[i].w=posters[i].h=0;
        free(posters[i].rgb);
        posters[i].rgb=nullptr;
        posters[i].uploaded=false;
        ui_gpu_tex_release(GPU_TEX_PLEX_FIRST+i);
    }
}
static View &view() { return *views[nav.depth-1]; }
static bool detail(const View &v) { return v.request.kind==PLEX_LIB_DETAIL; }
static bool sections(const View &v) { return v.request.kind==PLEX_LIB_SECTIONS; }
static int ox() { return overscan_x(); }
static int oy() { return overscan_y(); }
static int sw() { return uis_safe_w(); }
static int sh() { return uis_safe_h(); }
static PlexGridLayout geometry(const View &v) {
    return plex_grid_layout(ox(),oy(),sw(),sh(),display_par_num,display_par_den,v.landscape || sections(v));
}

static const PlexLibraryItem *focused(const View &v) {
    if(detail(v)) return v.has_detail?&v.detail:nullptr;
    return v.window.item(v.focus);
}
static bool wide_art(const PlexLibraryItem &item) { return item.type==PLEX_MEDIA_EPISODE; }

static void invalidate() {
    nav.invalidate();
    grid_plan_id=0;
    plex_library_cancel();
    plex_artwork_cancel();
}
static void restart(View &v) {
    invalidate();
    for(auto &entry:v.window.entries) entry.tag=0;
    v.window.high=0;
    v.window.end=-1;
    v.window.loaded=false;
    v.has_detail=false;
    v.synopsis_limit=0;
    v.cached_page=false;
    v.plan={};
    v.parts.reset();
    v.part_count=0;
    v.subtitle_count=0;
    v.subtitle_choice=-1;
    v.audio_count=v.audio_pending=0;
    v.audio_choice=-1;
    v.tracks={};
    v.next_episode_offset=-1;
    v.next_episode_pages=0;
    v.next_episode={};
    v.settle=0;
    v.error=PLEX_DISC_IO_OK;
    watch_notice=nullptr;
}
static void push(PlexLibraryKind kind,int id,const char *title,bool wide=false) {
    if(!nav.push()) return;
    views[nav.depth-1]=new(std::nothrow) View{};
    if(!views[nav.depth-1]) { nav.back(); return; }
    View &v=view();
    play_error=PLEX_DISC_IO_OK;
    playback_diag={};
    play_termination[0]=0;
    v.request={};
    v.request.kind=kind;
    v.request.id=id;
    v.landscape=wide;
    v.focus=v.top=v.scroll=v.synopsis=0;
    snprintf(v.title,sizeof v.title,"%s",title);
    restart(v);
}
bool ui_plex_library_open() {
    if(nav.depth || plex_library_active() || !plex_discovery_library_server(&server)) return false;
    unsigned char fingerprint[32];
    crypto_blake2b(fingerprint,sizeof fingerprint,reinterpret_cast<const unsigned char *>(server.token),strlen(server.token));
    PlexLibraryRequest choice={};
    strcpy(choice.query,"http-media-consent-v1");
    plex_cache_scoped_key(&http_consent_key,fingerprint,server.identifier,&choice);
    crypto_wipe(fingerprint,sizeof fingerprint);
    const char saved=plex_http_choice_read(MAGNOLIA_SETTINGS,http_consent_key.bytes);
    server.http_consent=saved=='Y'?PLEX_HTTP_ALLOW:saved=='N'?PLEX_HTTP_DENY:PLEX_HTTP_ASK;
    crypto_blake2b(bitrate_mode_key.bytes,sizeof bitrate_mode_key.bytes,
        reinterpret_cast<const unsigned char *>(server.identifier),strlen(server.identifier));
    bitrate_mode=plex_bitrate_read(MAGNOLIA_SETTINGS,bitrate_mode_key.bytes);
    play_error=PLEX_DISC_IO_OK;
    home_focus=0;
    home_shelf=-1;
    memset(home_loaded,0,sizeof home_loaded);
    memset(home_refresh,0,sizeof home_refresh);
    memset(home_error,0,sizeof home_error);
    memset(home_pages,0,sizeof home_pages);
    search_query[0]=0;
    watch_membership={};
    watch_verified=false;
    watch_retry_at=0;
    grid_plan_id=0;
    push(PLEX_LIB_SECTIONS,0,"Home");
    if(!nav.depth) crypto_wipe(&server,sizeof server);
    return nav.depth!=0;
}
void ui_plex_library_close() {
    if(!nav.depth) return;
    invalidate();
    play_requested=play_exiting=false;
    play_transition=false;
    play_http_consent_pending=false;
    play_after_audio=false;
    play_restart_ms=-1;
    subtitle_pending=false;
    subtitle_unavailable=false;
    free(play_subtitle);
    play_subtitle=nullptr;
    settings_open=false;
    subtitle_search=SubtitleSearch::Closed;
    subtitle_resume_playback=false;
    storage_open=false;
    plex_play_cancel();
    while(nav.depth) delete views[--nav.depth];
    release_posters();
    crypto_wipe(&server,sizeof server);
}
bool ui_plex_library_visible() { return nav.depth!=0; }
bool ui_plex_library_busy() { return plex_library_active() || plex_play_active(); }
bool ui_plex_library_take_player_return() {
    const bool returned=player_returned;
    player_returned=false;
    return returned;
}
PlexLibraryExit ui_plex_library_take_exit() {
    auto action=library_exit;
    library_exit=PlexLibraryExit::None;
    return action;
}

static void open_item(View &v,const PlexLibraryItem &item,bool from_start=false) {
    if(sections(v)) push(PLEX_LIB_ITEMS,item.id,item.title);
    else if(detail(v)) {
        if(item.type==PLEX_MEDIA_SHOW) push(PLEX_LIB_CHILDREN,item.id,item.title);
        else if(v.plan.mode && (item.type==PLEX_MEDIA_MOVIE || item.type==PLEX_MEDIA_EPISODE)) {
            play_offset_ms=plex_playback_start_ms(item.resume,v.plan.media_duration_ms,from_start || v.play_again);
            play_locked_media=-1;
            play_subtitle_media=-1;
            play_https_reselect=false;
            play_audio_preference=v.audio_choice>=0?v.audio[v.audio_choice]:PlexAudioTrack{};
            play_subtitle_preference=v.subtitle_choice>=0?v.subtitles[v.subtitle_choice]:PlexSubtitleTrack{};
            play_subtitles_off=v.subtitle_choice<0;
            play_start_paused=false;
            play_https_only=false;
            play_pcm_only=false;
            play_skip_core=false;
            play_transition=false;
            play_fetch_declined=play_local_sub_declined=false;
            play_subtitle_method=0;
            play_subtitle_result=-1;
            play_subtitle_http=0;
            subtitle_unavailable=false;
            play_requested=true;
            play_error=PLEX_DISC_IO_OK;
            playback_diag={};
            play_termination[0]=0;
            invalidate();
        }
    } else if(item.type==PLEX_MEDIA_SEASON) push(PLEX_LIB_CHILDREN,item.id,item.title,true);
    else push(PLEX_LIB_DETAIL,item.id,item.title,wide_art(item));
}
static void start_subtitle_search(bool resume) {
    invalidate();
    subtitle_search=SubtitleSearch::Language;
    subtitle_language=plex_settings.subtitle_language;
    subtitle_notice=nullptr;
    subtitle_match_count=0;
    subtitle_resume_playback=resume;
    subtitle_submitted=false;
}

static bool on_watchlist(const PlexLibraryItem &item) {
    return watch_membership.complete && plex_watch_membership_find(watch_membership,item.plex_id)>=0;
}

static bool refresh_watch_membership() {
    const u64 now=timing_get_us();
    if(now<watch_retry_at || plex_library_active()) return false;
    PlexLibraryRequest job={};
    job.kind=PLEX_LIB_WATCH_MEMBERSHIP;
    if(!plex_library_start(server,job,nav.generation,plex_settings.library_cache)) return false;
    watch_retry_at=now+5000000;
    return true;
}

static const PlexLibraryResult *poll_library() {
    const auto *result=plex_library_poll();
    if(!result || result->kind!=PLEX_LIB_WATCH_MEMBERSHIP) return result;
    if(nav.accepts(result->generation)) {
        if(result->error==PLEX_DISC_IO_OK) {
            watch_membership=result->membership;
            watch_verified=true;
            watch_retry_at=timing_get_us()+120000000;
        } else {
            watch_verified=false;
            if(result->error==PLEX_DISC_IO_AUTH) watch_membership={};
        }
    }
    return nullptr;
}

// Row zero is always Off. The existing playback compatibility rules supply
// the rest of the list, including any locally extractable subtitles.
static int subtitle_rows(const View &v,int *rows) {
    int count=1;
    rows[0]=-1;
    for(int track=-1;(track=plex_subtitle_next(&v.plan,v.subtitles,v.subtitle_count,track))>=0;)
        rows[count++]=track;
    return count;
}
static void open_track_picker(View &v) {
    v.tracks={};
    v.tracks.open=true;
    v.tracks.column=v.audio_count?0:1;
    v.tracks.move(0,v.audio_choice,v.audio_count);
    int rows[PLEX_MAX_SUBTITLES+1];
    const int count=subtitle_rows(v,rows);
    for(int i=0;i<count;++i)
        if(rows[i]==v.subtitle_choice) v.tracks.move(1,i,count);
}
static void track_picker_controls(View &v) {
    if(BTN_PRESSED(circle)) {
        v.tracks.open=false;
        return;
    }
    if(BTN_PRESSED(l1)) {
        start_subtitle_search(false);
        return;
    }
    if(BTN_PRESSED(left)) v.tracks.column=0;
    if(BTN_PRESSED(right)) v.tracks.column=1;
    int rows[PLEX_MAX_SUBTITLES+1];
    const int counts[]={v.audio_count,subtitle_rows(v,rows)};
    const int column=v.tracks.column;
    v.tracks.move(column,(int)BTN_REPEAT(down)-(int)BTN_REPEAT(up),counts[column]);
    if(!BTN_PRESSED(cross) || !counts[column]) return;
    // Keep both preferences local until the existing playback preparation
    // selects the exact Media and Part and applies any PMS audio change.
    if(column==0) v.audio_choice=v.tracks.focus[0];
    else v.subtitle_choice=rows[v.tracks.focus[1]];
}

static void controls(View &v,const PlexGridLayout &g) {
    const int vertical=(int)BTN_REPEAT(down)-(int)BTN_REPEAT(up);
    const int horizontal=(int)BTN_REPEAT(right)-(int)BTN_REPEAT(left);
    if(subtitle_unavailable) {
        if(BTN_PRESSED(cross)) {
            subtitle_unavailable=false;
            play_local_sub_declined=play_fetch_declined=false;
            play_error=PLEX_DISC_IO_OK;
            play_requested=true;
        } else if(BTN_PRESSED(triangle)) {
            subtitle_unavailable=false;
            v.subtitle_choice=-1;
            play_subtitle_preference={};
            play_subtitles_off=true;
            play_subtitle_method=0;
            play_subtitle_result=-1;
            play_local_sub_declined=play_fetch_declined=false;
            free(play_subtitle);
            play_subtitle=nullptr;
            play_subtitle_size=0;
            play_error=PLEX_DISC_IO_OK;
            play_requested=true;
        } else if(BTN_PRESSED(l1)) {
            start_subtitle_search(true);
        } else if(BTN_PRESSED(circle)) {
            subtitle_unavailable=false;
        }
        return;
    }
    if(BTN_PRESSED(circle)) {
        if(nav.depth==1) ui_plex_library_close();
        else { invalidate(); delete views[nav.depth-1]; nav.back(); view().scroll=0; }
        return;
    }
    if(v.error!=PLEX_DISC_IO_OK && BTN_PRESSED(cross)) {
        restart(v);
        v.request.refresh=1;
        return;
    }
    const bool watchlist=v.request.kind==PLEX_LIB_WATCHLIST;
    const auto *watch_item=focused(v);
    if((detail(v)?BTN_PRESSED(r1):BTN_PRESSED(square)) && watch_item && watch_item->plex_id[0]) {
        PlexLibraryRequest request={};
        if(!watchlist && !watch_verified) {
            refresh_watch_membership();
            watch_notice="Watchlist membership is not available yet";
            return;
        }
        request.kind=watchlist || on_watchlist(*watch_item)?PLEX_LIB_WATCH_REMOVE:PLEX_LIB_WATCH_ADD;
        snprintf(request.query,sizeof request.query,"%s",watch_item->plex_id);
        watch_notice=submit(request)?"Updating Watchlist...":"Wait for the current request";
        return;
    }
    if(watchlist && BTN_PRESSED(triangle)) { restart(v); v.request.refresh=1; return; }
    if(BTN_PRESSED(square)) {
        if(detail(v)) {
            if(watch_item && watch_item->type!=PLEX_MEDIA_SHOW && v.plan.mode) open_track_picker(v);
        }
        else if(const auto *item=focused(v)) {
            int slot=keys.find(item->thumb,wide_art(*item));
            if(slot>=0 && !posters[slot].w) keys.keys[slot].path[0]=0;
        }
        return;
    }
    if(detail(v)) {
        const auto *item=focused(v);
        if(v.next_episode_offset<0 && v.next_episode.id && BTN_PRESSED(select)) {
            v.request.id=v.next_episode.id;
            snprintf(v.title,sizeof v.title,"%s",v.next_episode.title);
            v.synopsis=0;
            v.play_again=false;
            play_error=PLEX_DISC_IO_OK;
            playback_diag={};
            play_termination[0]=0;
            restart(v);
            return;
        }
        if(v.audio_pending) return;
        if(BTN_PRESSED(triangle) && item && item->resume>0 && item->resume<v.plan.media_duration_ms && v.plan.mode) {
            open_item(v,*item,true);
            return;
        }
        if(vertical<0 && v.synopsis>0) --v.synopsis;
        if(vertical>0 && v.synopsis<v.synopsis_limit) ++v.synopsis;
    } else if(v.window.loaded && (vertical || horizontal)) {
        int next=plex_grid_move(v.window,v.focus,g.columns,vertical?0:horizontal,vertical);
        if(next!=v.focus) {
            int top=plex_grid_top(v.top,next,g.columns);
            v.scroll+= (top-v.top)*g.pitch_y;
            if(v.scroll>g.pitch_y) v.scroll=g.pitch_y;
            if(v.scroll < -g.pitch_y) v.scroll=-g.pitch_y;
            v.focus=next;
            v.top=top;
            v.settle=0;
        }
    }
    if(BTN_PRESSED(cross)) if(const auto *item=focused(v)) {
        if(watchlist) {
            PlexLibraryRequest request={};
            request.kind=PLEX_LIB_WATCH_RESOLVE;
            request.id=item->type;
            snprintf(request.query,sizeof request.query,"%s",item->plex_id);
            watch_notice=submit(request)?"Checking selected server...":"Wait for the current request";
        } else open_item(v,*item);
    }
}

static void settings_controls() {
    if(settings_signout_confirm) {
        if(BTN_PRESSED(circle)) settings_signout_confirm=false;
        else if(BTN_PRESSED(cross)) {
            settings_signout_confirm=false;
            library_exit=PlexLibraryExit::SignOut;
            ui_plex_library_close();
        }
        return;
    }
    if(BTN_PRESSED(circle) || BTN_PRESSED(select)) {
        settings_open=false;
        return;
    }
    const int tab_delta=(int)BTN_PRESSED(r1)-(int)BTN_PRESSED(l1);
    if(tab_delta) {
        settings_tab=(settings_tab+tab_delta+5)%5;
        settings_row=settings_first[settings_tab];
    }
    const int first=settings_first[settings_tab], count=settings_first[settings_tab+1]-first;
    const int movement=(int)BTN_REPEAT(down)-(int)BTN_REPEAT(up);
    if(movement) do {
        settings_row=first+(settings_row-first+movement+count)%count;
    } while(!settings_row_visible(settings_row));
    const int change=(int)BTN_PRESSED(right)-(int)BTN_PRESSED(left);
    if(BTN_PRESSED(cross)) {
        if(settings_pending()) {
            settings_saved=!settings_dirty || plex_settings_save(settings_draft);
            if(settings_dirty && settings_saved) {
                settings_dirty=false;
                magnolia_event(MAG_AUDIO_SETTING,plex_settings.bitstream,plex_settings.optical,plex_settings.encode);
                if(settings_draft.safe_area_steps>=0)
                    overscan_set_frac(settings_draft.safe_area_steps*OVERSCAN_STEP_FRAC);
            }
            if(settings_saved && bitrate_mode_draft!=bitrate_mode) {
                settings_saved=plex_bitrate_write(MAGNOLIA_SETTINGS,bitrate_mode_key.bytes,bitrate_mode_draft);
                if(settings_saved) {
                    bitrate_mode=bitrate_mode_draft;
                    grid_plan_id=0;
                }
            }
        } else if(settings_tab==SETTINGS_STORAGE) {
            invalidate();
            storage_open=storage_measure=true;
            storage_known=storage_failed=false;
            storage_row=0;
            storage_confirm=-1;
        } else if(settings_tab==SETTINGS_ACCOUNT) {
            if(settings_row==12) {
                library_exit=PlexLibraryExit::ChangeServer;
                ui_plex_library_close();
            } else if(settings_row==13) settings_signout_confirm=true;
            else xmb_show_about();
        }
        return;
    }
    if(!change) return;
    switch(settings_row) {
    case 0: settings_draft.bitstream=!settings_draft.bitstream; break;
    case 1: settings_draft.auto_24hz=!settings_draft.auto_24hz; break;
    case 2:
        if(settings_draft.bitstream) settings_draft.optical=!settings_draft.optical;
        else settings_draft.stereo=!settings_draft.stereo;
        break;
    case 3: settings_draft.stats=!settings_draft.stats; break;
    case 4: settings_draft.encode=!settings_draft.encode; break;
    case 5: settings_draft.dts_encoder=!settings_draft.dts_encoder; break;
    case 6:
        {
            // The on-screen order differs from the stored Standard=0 default.
            const int index=bitrate_mode_draft==PLEX_BITRATE_LOW?0:
                bitrate_mode_draft==PLEX_BITRATE_STANDARD?1:2;
            const PlexBitrateMode modes[]={PLEX_BITRATE_LOW,PLEX_BITRATE_STANDARD,PLEX_BITRATE_UNLIMITED};
            bitrate_mode_draft=modes[(index+change+3)%3];
        }
        settings_saved=true;
        return;
    case 7: settings_draft.subtitle_size=(settings_draft.subtitle_size+change+3)%3; break;
    case 8:
        if(settings_draft.subtitle_delay+change>=-SUBTITLE_MAX_STEPS &&
           settings_draft.subtitle_delay+change<=SUBTITLE_MAX_STEPS)
            settings_draft.subtitle_delay+=change;
        break;
    case 9:
        settings_draft.subtitle_language=(settings_draft.subtitle_language+change+PLEX_SUBTITLE_LANGUAGES)%PLEX_SUBTITLE_LANGUAGES;
        break;
    case 10: {
        int steps=settings_draft.safe_area_steps;
        if(steps<0) steps=(int)(overscan_frac()/OVERSCAN_STEP_FRAC+.5f);
        steps+=change;
        if(steps<0 || steps>PLEX_SAFE_AREA_STEPS) return;
        settings_draft.safe_area_steps=steps;
        break;
    }
    default: return;
    }
    settings_dirty=true;
    settings_saved=true;
}

static void protect(const PlexLibraryItem *item,bool *visible) {
    if(!item) return;
    int slot=keys.find(item->thumb,wide_art(*item));
    if(slot>=0) visible[slot]=true;
}
static void accept_art(const View &v,const PlexGridLayout &g,const PlexArtworkResult &result) {
    if(result.error==PLEX_DISC_IO_CANCELLED) return;
    bool visible[PlexPosterKeys::capacity]={};
    if(nav.depth==1) {
        for(const auto &page:home_pages)
            for(int i=0;i<page.count && i<3;++i) {
                const int slot=keys.find(page.rows[i].thumb,false);
                if(slot>=0) visible[slot]=true;
            }
    } else if(detail(v)) protect(focused(v),visible);
    else for(int i=v.top*g.columns;i<(v.top+g.rows)*g.columns;i++) protect(v.window.item(i),visible);
    int slot=keys.victim(visible);
    if(slot<0) return;
    snprintf(keys.keys[slot].path,sizeof keys.keys[slot].path,"%s",result.request.thumb);
    keys.keys[slot].wide=result.request.landscape!=0;
    keys.touch(slot);
    auto &poster=posters[slot];
    free(poster.rgb);
    poster.rgb=nullptr;
    const bool ok=result.error==PLEX_DISC_IO_OK;
    poster.w=ok?result.width:0;
    poster.h=ok?result.height:0;
    const bool replacing_texture=poster.uploaded;
    poster.uploaded=false;
    ui_gpu_tex_clear(GPU_TEX_PLEX_FIRST+slot);
    if(!ok) return;
    if(gpu_path()) {
        const u64 started=timing_get_us();
        if(replacing_texture) rsxSync();
        const u64 fenced=timing_get_us();
        const Bitmap image={(u32)poster.w,(u32)poster.h,const_cast<u32 *>(result.pixels),0};
        poster.uploaded=ui_gpu_tex_upload(GPU_TEX_PLEX_FIRST+slot,&image);
        const u64 uploaded=timing_get_us();
        if(uploaded-started>=8000)
            magnolia_event(MAG_UI_ART,(int)((fenced-started)/1000),(int)((uploaded-fenced)/1000),poster.uploaded);
    }
    if(!poster.uploaded) {
        // Bound main-memory poster copies even when the RSX path is unavailable.
        while(poster.w*poster.h>240*360) {
            poster.w/=2;
            poster.h/=2;
            if(!poster.w) poster.w=1;
            if(!poster.h) poster.h=1;
        }
        poster.rgb=static_cast<uint32_t *>(malloc(sizeof(uint32_t)*poster.w*poster.h));
        if(!poster.rgb) {
            poster.w=poster.h=0;
            return;
        }
        for(int y=0;y<poster.h;++y)
            for(int x=0;x<poster.w;++x)
                poster.rgb[y*poster.w+x]=result.pixels[
                    (y*result.height/poster.h)*result.width+x*result.width/poster.w];
    }
    magnolia_event(MAG_ART_DISPLAY,poster.w,poster.h,poster.uploaded);
}
static bool submit(const PlexLibraryRequest &request) {
    return plex_library_start(server,request,nav.generation,nav.depth>1 && plex_settings.library_cache);
}
static bool request_art(const PlexLibraryItem *item,bool upright=false) {
    if(!item || !*item->thumb || keys.find(item->thumb,!upright && wide_art(*item))>=0) return false;
    PlexLibraryRequest request={};
    request.kind=PLEX_LIB_ART;
    request.landscape=!upright && wide_art(*item);
    snprintf(request.thumb,sizeof request.thumb,"%s",item->thumb);
    if(view().request.kind==PLEX_LIB_WATCHLIST) {
        request.id=item->type;
        snprintf(request.query,sizeof request.query,"%s",item->plex_id);
    }
    return plex_artwork_start(server,request,nav.generation);
}

static PlexTrackPreference playback_preference() {
    return {play_audio_preference.id?&play_audio_preference:nullptr,
        play_subtitle_preference.id?&play_subtitle_preference:nullptr,play_subtitles_off};
}

static void display_choice(View &v,const PlexMediaChoice &choice) {
    v.plan=choice.plan;
    v.plan_bitrate_mode=bitrate_mode;
    v.subtitle_count=v.audio_count=0;
    v.subtitle_choice=choice.subtitle;
    v.audio_choice=choice.audio;
    if(choice.entry<0) return;
    const auto &part=v.parts[choice.entry];
    v.subtitle_count=part.subtitle_count;
    memcpy(v.subtitles,part.subtitles,sizeof v.subtitles);
    v.audio_count=part.audio_count;
    memcpy(v.audio,part.audio_choices,sizeof v.audio);
}

static void select_part_audio(View &v,int track) {
    play_after_audio=true;
    v.audio_pending=play_audio_target=track;
    play_media_index=v.plan.media_index;
    play_part_id=v.plan.part_id;
}

static bool playback_tick(bool input,const PlexLibraryResult *result) {
    if(!play_requested && !plex_play_active()) {
        if(!play_after_audio) finish_playback_stats();
        resumed_hls_budget=0;
        return false;
    }
    plex_artwork_cancel();
    if(play_http_consent_pending) {
        if(!input) {
            play_http_consent_pending=play_requested=false;
        } else if(BTN_PRESSED(cross) || BTN_PRESSED(circle)) {
            const bool allow=BTN_PRESSED(cross) && !BTN_PRESSED(circle);
            server.http_consent=allow?PLEX_HTTP_ALLOW:PLEX_HTTP_DENY;
            if(!plex_http_choice_write(MAGNOLIA_SETTINGS,http_consent_key.bytes,allow?'Y':'N'))
                magnolia_event(MAG_STORAGE,0,3);
            play_https_only=!allow;
            if(!allow) play_locked_media=-1;
            play_http_consent_pending=false;
        }
        return true;
    }
    if(!input || BTN_PRESSED(circle)) {
        resumed_hls_budget=0;
        play_requested=false;
        play_restart_ms=-1;
        if(subtitle_pending) plex_library_cancel();
        plex_play_cancel();
    }
    if(subtitle_pending && result &&
       (result->kind==PLEX_LIB_SUBTITLE || result->kind==PLEX_LIB_EXTRACT_SUBTITLE)) {
        subtitle_pending=false;
        if(play_requested && result->generation==nav.generation) {
            play_subtitle_method=result->kind==PLEX_LIB_EXTRACT_SUBTITLE?2:1;
            play_subtitle_result=result->error;
            play_subtitle_http=result->subtitle_http;
            if(result->error==PLEX_DISC_IO_OK) {
                play_subtitle=plex_library_take_bitmap(result);
                if(!play_subtitle && result->subtitle) {
                    const size_t size=result->subtitle_size+1;
                    play_subtitle=(char *)malloc(size);
                    if(play_subtitle) memcpy(play_subtitle,result->subtitle,size);
                }
                play_subtitle_size=result->subtitle_size;
            }
            if(!play_subtitle && result->error!=PLEX_DISC_IO_CANCELLED) {
                play_fetch_declined=true;
            }
        }
        free(plex_library_take_bitmap(result));
    }
    if(play_requested && !plex_play_active() && !plex_library_active()) {
        auto &v=view();
        const auto *item=focused(v);
        const bool crt=display_par_num && display_par_den &&
            (uint64_t)display_width*display_par_num*2<(uint64_t)display_height*display_par_den*3;
        const bool use_http=!play_https_only && plex_media_http_available(&server);
        const int duration=item?item->duration:0;
        auto preference=playback_preference();
        auto choice=plex_choose_item(v.parts.get(),v.part_count,display_height,crt,
            use_http?PLEX_MEDIA_HTTP:PLEX_MEDIA_HTTPS,play_offset_ms,duration,play_locked_media,bitrate_mode,preference);
        if(choice.entry<0) {
            play_requested=false;
            play_error=PLEX_DISC_IO_UNSUPPORTED;
            return true;
        }
        display_choice(v,choice);
        auto plan=choice.plan;
        const int subtitle_id=choice.subtitle>=0?v.subtitles[choice.subtitle].id:0;
        if(play_subtitle_media!=plan.media_index || play_subtitle_part!=plan.part_id ||
           play_subtitle_track!=subtitle_id) {
            if(play_subtitle_media>=0) {
                free(play_subtitle);
                play_subtitle=nullptr;
                play_subtitle_size=0;
                play_fetch_declined=play_local_sub_declined=false;
                play_subtitle_method=0;
                play_subtitle_result=-1;
                play_subtitle_http=0;
            }
            play_subtitle_media=plan.media_index;
            play_subtitle_part=plan.part_id;
            play_subtitle_track=subtitle_id;
        }
        // A route that cannot render the selected embedded subtitle can
        // still play. Keep the requested track for a later compatible Part.
        if(preference.subtitle && choice.subtitle<0 &&
           !(plex_plan_uses_hls(&plan) && plex_subtitle_excluded_on_hls(preference.subtitle))) {
            subtitle_unavailable=true;
            play_requested=false;
            return true;
        }
        if(preference.audio && choice.audio>=0 && plan.selected_audio_id &&
           !v.audio[choice.audio].selected) {
            select_part_audio(v,plan.selected_audio_id);
            play_requested=false;
            return true;
        }
        const auto *sub=v.subtitle_choice>=0?&v.subtitles[v.subtitle_choice]:nullptr;
        PlexPlayPlan https={};
        play_https_reselect=false;
        if(use_http) {
            const auto fallback=plex_choose_item(v.parts.get(),v.part_count,display_height,crt,
                PLEX_MEDIA_HTTPS,play_offset_ms,duration,-1,bitrate_mode,preference);
            if(fallback.entry==choice.entry && fallback.audio==choice.audio && fallback.subtitle==choice.subtitle)
                https=fallback.plan;
            else play_https_reselect=fallback.entry>=0;
        }
        const bool needs_sub=sub && !play_subtitle;
        const auto sub_source=needs_sub?plex_subtitle_source(&plan,sub,play_local_sub_declined,play_fetch_declined):
            PLEX_SUB_SOURCE_PMS;
        if(needs_sub)
            magnolia_event(MAG_SUB_DELIVERY,0,sub->embedded*16+sub->mode,sub_source);
        if(needs_sub && sub_source==PLEX_SUB_SOURCE_LOCAL) {
            play_subtitle_method=3;
            play_subtitle_result=-1;
            plan.embedded_subtitle=sub->embedded;
            plan.subtitle_index_plus_one=sub->index_plus_one;
            memcpy(plan.subtitle_language_code,sub->language_code,sizeof plan.subtitle_language_code);
        }
        if(item && needs_sub && sub_source==PLEX_SUB_SOURCE_PMS) {
            PlexLibraryRequest track={};
            const bool request_ok=plex_library_subtitle_request(sub,&plan,item->id,&track);
            play_subtitle_method=track.kind==PLEX_LIB_EXTRACT_SUBTITLE?2:1;
            play_subtitle_result=-1;
            if(request_ok && plex_library_start(server,track,nav.generation)) {
                subtitle_pending=true;
                return true;
            }
            play_fetch_declined=true;
            if(plex_subtitle_source(&plan,sub,play_local_sub_declined,play_fetch_declined)==
               PLEX_SUB_SOURCE_LOCAL) {
                play_subtitle_method=3;
                play_subtitle_result=-1;
                plan.embedded_subtitle=sub->embedded;
                plan.subtitle_index_plus_one=sub->index_plus_one;
                memcpy(plan.subtitle_language_code,sub->language_code,sizeof plan.subtitle_language_code);
            } else {
                subtitle_unavailable=true;
                play_requested=false;
                play_error=PLEX_DISC_IO_OK;
                return true;
            }
        }
        if(needs_sub && sub_source==PLEX_SUB_SOURCE_UNAVAILABLE) {
            subtitle_unavailable=true;
            play_requested=false;
            play_error=PLEX_DISC_IO_OK;
            return true;
        }
        if(item && use_http) {
            if(plan.embedded_subtitle!=PLEX_EMBEDDED_NONE) {
                if(plex_subtitle_source(&https,sub,0,1)==PLEX_SUB_SOURCE_LOCAL) {
                    https.embedded_subtitle=plan.embedded_subtitle;
                    https.subtitle_index_plus_one=plan.subtitle_index_plus_one;
                    memcpy(https.subtitle_language_code,plan.subtitle_language_code,sizeof https.subtitle_language_code);
                } else {
                    if(https.mode) play_https_reselect=true;
                    https={}; // Reevaluate subtitle delivery on the new transport.
                }
            }
            if(!plex_plan_seek(&https,play_offset_ms-https.part_start_ms,https.part_duration_ms)) https={};
        }
        if(!playback_stats_session) {
            playback_memory_begin();
            plex_play_stats_begin();
            statsovl_session_begin(plex_settings.stats);
            playback_stats_session=true;
        }
        const uint64_t carried_budget=resumed_hls_budget;
        resumed_hls_budget=0;
        if(!item || !plex_plan_seek(&plan,play_offset_ms-plan.part_start_ms,plan.part_duration_ms) ||
           !plex_play_start(server,item->id,plan,(unsigned)plan.media_duration_ms,use_http?&https:nullptr,
                            carried_budget)) {
            play_requested=false;
            play_error=PLEX_DISC_IO_SETUP;
        }
    }
    if(input && play_requested && plex_play_ready() && !plex_play_terminated()) {
        const auto *item=focused(view());
        play_requested=false;
        if(item) {
            magnolia_event(MAG_PLAY_READY,plex_play_accepted_plan().mode,
                plex_play_accepted_plan().range_transport);
            magnolia_log_flush(true);
            release_posters();
            auto &v=view();
            play_choices={v.audio,v.subtitles,v.audio_count,v.subtitle_count,
                v.audio_choice,v.subtitle_choice};
            const bool local_subtitle=plex_play_accepted_plan().embedded_subtitle!=PLEX_EMBEDDED_NONE;
            play_https_only=plex_play_accepted_plan().media_scheme==PLEX_MEDIA_HTTPS;
            play_choices.subtitle_method=local_subtitle?3:play_subtitle?play_subtitle_method:0;
            play_choices.subtitle_result=local_subtitle?PLEX_DISC_IO_OK:play_subtitle_result;
            play_choices.audio_route_notice=play_audio_preference.id && v.audio_choice<0;
            play_choices.subtitle_route_notice=play_subtitle_preference.id && v.subtitle_choice<0;
            play_choices.start_paused=play_start_paused;
            play_choices.transition_in=play_transition;
            play_choices.server=&server;
            play_choices.pcm_only=play_pcm_only;
            play_choices.skip_core=play_skip_core;
            play_transition=false;
            const auto accepted=plex_play_accepted_plan();
            if(v.subtitle_choice>=0 && plex_plan_uses_hls(&accepted) &&
               plex_subtitle_excluded_on_hls(&v.subtitles[v.subtitle_choice])) {
                free(play_subtitle);
                play_subtitle=nullptr;
                play_subtitle_size=0;
                play_choices.selected_subtitle=-1;
                play_choices.subtitle_method=0;
                play_choices.subtitle_route_notice=true;
            }
            const int offered_subtitle=play_choices.selected_subtitle;
            play_locked_media=accepted.media_index;
            play_restart_ms=show_plex_player(item->title,item->id,accepted.media_duration_ms,
                item->type==PLEX_MEDIA_EPISODE,accepted,play_subtitle,
                play_subtitle_size,v.subtitle_choice>=0 && v.subtitles[v.subtitle_choice].mode==PLEX_SUB_PGS,
                play_choices);
            v.play_again=play_restart_ms==-2;
            if(!v.play_again) {
                v.next_episode={};
                v.next_episode_offset=-1;
            }
            if(play_choices.subtitle_unreadable && v.subtitle_choice>=0) {
                free(play_subtitle);
                play_subtitle=nullptr;
                play_subtitle_size=0;
                play_fetch_declined=true;
                const auto &track=v.subtitles[v.subtitle_choice];
                if(plex_subtitle_source(&accepted,&track,play_local_sub_declined,true)==PLEX_SUB_SOURCE_LOCAL)
                    play_restart_ms=play_offset_ms;
                else subtitle_unavailable=true;
            }
            play_pcm_only=play_choices.pcm_only;
            play_skip_core=play_choices.skip_core;
            if(play_choices.selected_subtitle!=offered_subtitle) {
                view().subtitle_choice=play_choices.selected_subtitle;
                play_subtitle_preference=play_choices.selected_subtitle>=0?
                    v.subtitles[play_choices.selected_subtitle]:PlexSubtitleTrack{};
                play_subtitles_off=play_choices.selected_subtitle<0;
                free(play_subtitle);
                play_subtitle=nullptr;
                play_subtitle_size=0;
                play_fetch_declined=play_local_sub_declined=false;
            }
            play_transition=play_restart_ms>=0 && play_choices.transition_out && !play_choices.find_subtitles;
            if(play_choices.retry_https) {
                play_https_only=true;
                play_locked_media=-1;
                if(accepted.media_duration_ms>0 && play_restart_ms>=accepted.media_duration_ms) play_restart_ms=-1;
            }
            player_returned=true;
            if(play_restart_ms<0 && !subtitle_unavailable) {
                view().request.refresh=1;
                view().has_detail=false;
            }
        }
        play_exiting=true;
        plex_play_cancel();
    }
    if(plex_play_reap()) {
        playback_memory_sample(PLAY_MEMORY_REOPEN);
        home_loaded[0]=false;
        home_refresh[0]=true;
        playback_diag=plex_play_diagnostic();
        const PlexDiscoveryIO error=plex_play_result();
        if(input && play_requested && error==PLEX_DISC_IO_HTTP_CONSENT) {
            play_http_consent_pending=true;
            return true;
        }
        if(input && play_requested && play_https_reselect && plex_play_http_failed()) {
            resumed_hls_budget=plex_play_hls_budget_after_reap();
            play_https_only=true;
            play_locked_media=-1;
            play_https_reselect=false;
            return true;
        }
        if(play_requested && playback_diag.reason==PLEX_REASON_LOCAL_SUBTITLE &&
           error!=PLEX_DISC_IO_CANCELLED) {
            play_local_sub_declined=true;
            magnolia_event(MAG_SUBTITLE,4,error,play_subtitle_method);
            return true;
        }
        if(plex_play_terminated()) {
            snprintf(play_termination,sizeof play_termination,"%s",plex_play_termination_text());
            if(!play_termination[0])
                snprintf(play_termination,sizeof play_termination,"The Plex server ended this session.");
            play_restart_ms=-1;
        }
        if((play_exiting || play_requested) && error!=PLEX_DISC_IO_CANCELLED) play_error=error;
        if(play_requested) {
            play_requested=false;
        }
        play_exiting=false;
        if(play_restart_ms==-2 && input && error==PLEX_DISC_IO_OK) {
            auto &v=view();
            if(v.detail.type==PLEX_MEDIA_EPISODE && v.detail.show_id>0 &&
               v.detail.parent_index>=0 && v.detail.index>=0) {
                v.next_episode={};
                v.next_episode_offset=0;
                v.next_episode_pages=0;
            }
        }
        if(input && play_restart_ms>=0) {
            play_offset_ms=play_restart_ms;
            play_start_paused=play_choices.was_paused;
            if(play_choices.find_subtitles) {
                play_restart_ms=-1;
                start_subtitle_search(true);
                return true;
            }
            auto &v=view();
            if(play_choices.subtitle_index>=-1) {
                v.subtitle_choice=play_choices.subtitle_index;
                play_subtitle_preference=v.subtitle_choice>=0?
                    v.subtitles[v.subtitle_choice]:PlexSubtitleTrack{};
                play_subtitles_off=v.subtitle_choice<0;
                play_subtitle_track=play_subtitle_preference.id;
                play_fetch_declined=play_choices.subtitle_use_range;
                play_local_sub_declined=false;
                free(play_subtitle);
                play_subtitle=nullptr;
            }
            if(play_choices.audio_id && v.plan.part_id>0) {
                play_pcm_only=play_skip_core=false;
                for(int i=0;i<v.audio_count;++i)
                    if(v.audio[i].id==play_choices.audio_id) play_audio_preference=v.audio[i];
                select_part_audio(v,play_choices.audio_id);
            } else play_requested=true;
            play_error=PLEX_DISC_IO_OK;
            playback_diag={};
        } else {
            finish_playback_stats();
            free(play_subtitle);
            play_subtitle=nullptr;
        }
        play_restart_ms=-1;
    }
    return true;
}

static void open_settings() {
    invalidate();
    settings_open=true;
    settings_row=0;
    settings_tab=0;
    settings_signout_confirm=false;
    settings_saved=true;
    settings_dirty=false;
    settings_draft=plex_settings;
    bitrate_mode_draft=bitrate_mode;
}

static void open_search(bool fallback) {
    invalidate();
    auto keyboard=fallback?get_input:get_input_system;
    if(keyboard(search_query,sizeof search_query,"Search this Plex server",false,true)!=1 || !search_query[0])
        return;
    const int depth=nav.depth;
    push(PLEX_LIB_SEARCH,0,"Search results");
    if(nav.depth!=depth) snprintf(view().request.query,sizeof view().request.query,"%s",search_query);
}

static void home_controls() {
    const int direction=(int)BTN_REPEAT(down)-(int)BTN_REPEAT(up);
    if(home_shelf>=0) {
        if(BTN_PRESSED(circle) || (BTN_PRESSED(left) && !home_entry)) { home_shelf=-1; return; }
        if(BTN_PRESSED(square) ||
           (BTN_PRESSED(cross) && home_error[home_shelf]!=PLEX_DISC_IO_OK)) {
            home_loaded[home_shelf]=false;
            home_refresh[home_shelf]=true;
            home_error[home_shelf]=PLEX_DISC_IO_OK;
            return;
        }
        int entries=home_pages[home_shelf].count;
        if(entries>3) entries=3;
        const int next=home_entry+(int)BTN_REPEAT(right)-(int)BTN_REPEAT(left);
        if(direction) { home_shelf^=1; home_entry=0; }
        else if(next>=0 && next<entries) home_entry=next;
        if(BTN_PRESSED(cross) && home_entry<home_pages[home_shelf].count) {
            const auto &item=home_pages[home_shelf].rows[home_entry];
            push(PLEX_LIB_DETAIL,item.id,item.title,wide_art(item));
        }
        return;
    }
    home_focus=(home_focus+direction+home_count)%home_count;
    if(BTN_PRESSED(right)) { home_shelf=0; home_entry=0; return; }
    if(BTN_PRESSED(circle)) { ui_plex_library_close(); return; }
    if(BTN_PRESSED(square) && home_focus==4) { open_search(true); return; }
    if(!BTN_PRESSED(cross)) return;
    switch(home_focus) {
    case 0: home_shelf=0; home_entry=0; break;
    case 1: push(PLEX_LIB_SECTIONS,PLEX_MEDIA_MOVIE,home_items[1]); break;
    case 2: push(PLEX_LIB_SECTIONS,PLEX_MEDIA_SHOW,home_items[2]); break;
    case 3: push(PLEX_LIB_WATCHLIST,0,home_items[3]); break;
    case 4: open_search(false); break;
    case 5: open_settings(); break;
    }
}

static void home_tick(bool input) {
    PlexLibraryKind cached_kind=PLEX_LIB_SECTIONS;
    if(const auto *cached=plex_library_take_cached(nav.generation,&cached_kind)) {
        if(cached_kind==PLEX_LIB_CONTINUE || cached_kind==PLEX_LIB_RECENT)
            home_pages[cached_kind==PLEX_LIB_RECENT]=*cached;
    }
    if(const auto *result=poll_library()) {
        if(nav.accepts(result->generation) &&
           (result->kind==PLEX_LIB_CONTINUE || result->kind==PLEX_LIB_RECENT)) {
            const int shelf=result->kind==PLEX_LIB_RECENT;
            if(result->error!=PLEX_DISC_IO_CANCELLED) {
                home_error[shelf]=result->error;
                home_loaded[shelf]=true;
                home_refresh[shelf]=false;
                if(result->error==PLEX_DISC_IO_OK) home_pages[shelf]=result->page;
                else if(result->error==PLEX_DISC_IO_AUTH || result->error==PLEX_DISC_IO_IDENTITY)
                    home_pages[shelf]={};
                if(home_shelf==shelf && home_entry>=home_pages[shelf].count) home_entry=0;
            }
        }
    }
    if(!input) return;
    home_controls();
    if(nav.depth!=1 || settings_open || storage_open || plex_library_active()) return;
    for(int i=0;i<2;++i) {
        if(home_loaded[i]) continue;
        PlexLibraryRequest request={};
        request.kind=i?PLEX_LIB_RECENT:PLEX_LIB_CONTINUE;
        request.refresh=home_refresh[i];
        if(!plex_library_start(server,request,nav.generation,plex_settings.library_cache)) {
            home_loaded[i]=true;
            home_error[i]=PLEX_DISC_IO_SETUP;
        }
        return;
    }
    if(refresh_watch_membership()) return;
    for(const auto &page:home_pages)
        for(int i=0;i<page.count && i<3;++i)
            if(request_art(&page.rows[i],true)) return;
}

static void storage_tick(bool input) {
    if(const auto *result=poll_library()) {
        if(nav.accepts(result->generation) && result->kind>=PLEX_LIB_CACHE_USAGE) {
            storage_failed=result->error!=PLEX_DISC_IO_OK;
            if(result->kind==PLEX_LIB_CACHE_USAGE) {
                storage_known=!storage_failed;
                storage_bytes=result->cache_bytes;
            } else if(!storage_failed) {
                if(result->kind==PLEX_LIB_CLEAR_POSTERS) release_posters();
                storage_measure=true;
            }
        }
    }
    if(!input) return;
    if(BTN_PRESSED(circle)) {
        if(storage_confirm>=0) storage_confirm=-1;
        else {
            invalidate();
            storage_open=false;
        }
        return;
    }
    if(plex_library_active()) return;
    PlexLibraryRequest command={};
    if(storage_measure) {
        command.kind=PLEX_LIB_CACHE_USAGE;
        storage_measure=false;
        if(!plex_library_start(server,command,nav.generation)) storage_failed=true;
        return;
    }
    if(storage_confirm<0) {
        const int delta=(int)BTN_REPEAT(down)-(int)BTN_REPEAT(up);
        storage_row=(storage_row+delta+4)%4;
    }
    if(!BTN_PRESSED(cross)) return;
    if(storage_row==0) {
        auto settings=plex_settings;
        settings.library_cache=!settings.library_cache;
        storage_failed=!plex_settings_save(settings);
        if(!storage_failed) settings_draft.library_cache=settings.library_cache;
    } else if(storage_row==1) {
        home_loaded[0]=home_loaded[1]=false;
        home_refresh[0]=home_refresh[1]=true;
        home_error[0]=home_error[1]=PLEX_DISC_IO_OK;
        storage_open=settings_open=false;
        restart(view());
        view().request.refresh=1;
    } else if(storage_confirm<0) storage_confirm=storage_row;
    else {
        command.kind=storage_confirm==2?PLEX_LIB_CLEAR_METADATA:PLEX_LIB_CLEAR_POSTERS;
        storage_confirm=-1;
        storage_known=false;
        if(!plex_library_start(server,command,nav.generation)) storage_failed=true;
    }
}

static void subtitle_search_tick(bool input) {
    View &v=view();
    const auto *result=poll_library();
    if(!input || BTN_PRESSED(circle)) {
        invalidate();
        subtitle_search=SubtitleSearch::Closed;
        play_requested=input && subtitle_resume_playback && !subtitle_unavailable;
        subtitle_resume_playback=false;
        return;
    }
    if(result && nav.accepts(result->generation)) {
        subtitle_submitted=false;
        if(result->error!=PLEX_DISC_IO_OK) {
            subtitle_notice=result->error==PLEX_DISC_IO_AUTH?
                "Plex denied subtitle access.":"Subtitle service unavailable on this server.";
            subtitle_search=SubtitleSearch::Language;
        } else if(result->kind==PLEX_LIB_FIND_SUBTITLES) {
            subtitle_match_count=result->match_count;
            memcpy(subtitle_matches,result->matches,sizeof subtitle_matches);
            subtitle_focus=0;
            subtitle_notice=subtitle_match_count?nullptr:"No matching subtitles.";
            subtitle_search=SubtitleSearch::Results;
        } else if(result->kind==PLEX_LIB_GET_SUBTITLE) {
            const u64 now=timing_get_us();
            subtitle_check_after=now+500000;
            subtitle_deadline=now+30000000;
            subtitle_search=SubtitleSearch::Refreshing;
        } else if(result->kind==PLEX_LIB_DETAIL && subtitle_search==SubtitleSearch::Refreshing) {
            const auto &wanted=subtitle_matches[subtitle_focus];
            for(int i=0;i<result->part_count;++i) {
                const auto &version=result->parts[i];
                if(version.media_index!=v.plan.media_index || version.part_id!=v.plan.part_id) continue;
                const int track=plex_library_subtitle_activation(&version,&wanted,v.subtitles,
                    v.subtitle_count,subtitle_previous_id);
                if(track<0 || plex_subtitle_source(&v.plan,&version.subtitles[track],0,0)==
                    PLEX_SUB_SOURCE_UNAVAILABLE) continue;
                for(int j=0;j<v.part_count;++j)
                    if(v.parts[j].media_index==version.media_index && v.parts[j].part_id==version.part_id)
                        v.parts[j]=version;
                memcpy(v.subtitles,version.subtitles,sizeof v.subtitles);
                v.subtitle_count=version.subtitle_count;
                v.subtitle_choice=track;
                if(v.tracks.open) {
                    open_track_picker(v);
                    v.tracks.column=1;
                }
                subtitle_search=SubtitleSearch::Closed;
                subtitle_unavailable=false;
                if(subtitle_resume_playback) {
                    play_subtitle_preference=v.subtitles[track];
                    play_subtitles_off=false;
                    free(play_subtitle);
                    play_subtitle=nullptr;
                    play_fetch_declined=play_local_sub_declined=false;
                    play_requested=true;
                    subtitle_resume_playback=false;
                }
                return;
            }
            subtitle_check_after=timing_get_us()+800000;
        }
    }
    if(subtitle_search==SubtitleSearch::Language || subtitle_search==SubtitleSearch::Results) {
        const int direction=(int)BTN_REPEAT(down)-(int)BTN_REPEAT(up);
        if(subtitle_search==SubtitleSearch::Language)
            subtitle_language=(subtitle_language+direction+PLEX_SUBTITLE_LANGUAGES)%PLEX_SUBTITLE_LANGUAGES;
        else if(subtitle_match_count)
            subtitle_focus=(subtitle_focus+direction+subtitle_match_count)%subtitle_match_count;
        if(!BTN_PRESSED(cross)) return;
        subtitle_notice=nullptr;
        subtitle_search=subtitle_search==SubtitleSearch::Results && subtitle_match_count?
            SubtitleSearch::Acquiring:SubtitleSearch::Searching;
    }
    // An obsolete artwork/metadata job may still own the worker. Keep input
    // responsive and submit the requested action after its cancellation.
    if(plex_library_active() || subtitle_submitted) return;
    PlexLibraryRequest request={};
    request.id=v.detail.id;
    if(subtitle_search==SubtitleSearch::Refreshing) {
        if(timing_get_us()<subtitle_check_after) return;
        if(timing_get_us()>=subtitle_deadline) {
            subtitle_search=SubtitleSearch::Language;
            subtitle_notice="Plex accepted the download. The track has not appeared yet.";
            return;
        }
        request.kind=PLEX_LIB_DETAIL;
        request.refresh=1;
    } else if(subtitle_search==SubtitleSearch::Searching) {
            if(plex_settings.subtitle_language!=subtitle_language) {
                auto settings=plex_settings;
                settings.subtitle_language=subtitle_language;
                if(!plex_settings_save(settings)) subtitle_notice="Language preference couldn't be saved.";
            }
            request.kind=PLEX_LIB_FIND_SUBTITLES;
            snprintf(request.query,sizeof request.query,"%s",plex_subtitle_codes[subtitle_language]);
    } else if(subtitle_search==SubtitleSearch::Acquiring) {
            request.kind=PLEX_LIB_GET_SUBTITLE;
            request.media_index=v.detail.id;
            request.offset=subtitle_matches[subtitle_focus].id;
            subtitle_previous_id=0;
            for(int i=0;i<v.subtitle_count;++i) if(v.subtitles[i].selected) subtitle_previous_id=v.subtitles[i].id;
    } else return;
    if(!plex_library_start(server,request,nav.generation)) {
        subtitle_search=SubtitleSearch::Language;
        subtitle_notice="Could not start subtitle request.";
    } else subtitle_submitted=true;
}

void ui_plex_library_present_artwork(bool frame_ready) {
    const bool visible=nav.depth && !settings_open && !storage_open &&
        subtitle_search==SubtitleSearch::Closed && !play_requested && !plex_play_active();
    if(visible && !frame_ready) return;
    if(const auto *poster=plex_artwork_poll()) {
        if(visible && nav.accepts(poster->generation))
            accept_art(view(),geometry(view()),*poster);
        plex_artwork_release();
    }
}

void ui_plex_library_tick(bool input) {
    const bool playback=play_requested || plex_play_active();
    if(input && !watch_verified)
        if(const auto *membership=plex_library_watch_preview(nav.generation))
            watch_membership=*membership;
    if(playback || !input || !nav.depth) plex_artwork_cancel();
    if(nav.depth && !input) view().tracks.open=false;
    if(subtitle_search!=SubtitleSearch::Closed) { subtitle_search_tick(input); return; }
    if(storage_open) { storage_tick(input); return; }
    if(nav.depth && input && !playback && !settings_open && !view().tracks.open &&
       !(view().next_episode_offset<0 && view().next_episode.id) && BTN_PRESSED(select)) {
        open_settings();
        return;
    }
    if(settings_open) {
        poll_library();
        if(input) settings_controls();
        return;
    }
    if(nav.depth==1 && !playback) {
        home_tick(input);
        return;
    }
    if(nav.depth && input && !playback) {
        if(view().tracks.open) track_picker_controls(view());
        else controls(view(),geometry(view()));
    }
    if(nav.depth && !playback)
        if(const auto *cached=plex_library_take_cached(nav.generation)) {
            view().window.accept(*cached);
            view().cached_page=true;
        }
    const auto *result=poll_library();
    if(playback_tick(input,result) || !nav.depth) return;
    View &v=view();
    const auto g=geometry(v);
    if(v.scroll) {
        int step=(v.scroll>0?v.scroll:-v.scroll)/3+1;
        v.scroll+=v.scroll>0?-step:step;
    }
    v.top=plex_grid_top(v.top,v.focus,g.columns);
    if(v.settle<60) ++v.settle;
    if(result && nav.accepts(result->generation)) {
        if(result->kind==PLEX_LIB_GRID_PLAN) {
            grid_plan={};
            grid_plan_subtitles="none";
            grid_plan_rate=0;
            if(result->error==PLEX_DISC_IO_OK) {
                const bool crt=display_par_num && display_par_den &&
                    (uint64_t)display_width*display_par_num*2<(uint64_t)display_height*display_par_den*3;
                grid_plan=plex_choose_media_plan(result->parts,result->part_count,display_height,
                    crt,plex_media_http_available(&server)?PLEX_MEDIA_HTTP:PLEX_MEDIA_HTTPS,bitrate_mode);
                for(int i=0;i<result->part_count;++i)
                    if(result->parts[i].part_id==grid_plan.part_id) {
                        const auto &version=result->parts[i];
                        grid_plan_rate=version.bitrate;
                        grid_plan_subtitles=version.subtitle_count?"optional":"none";
                        for(int j=0;j<version.subtitle_count;++j) {
                            const auto &track=version.subtitles[j];
                            if(!track.selected) continue;
                            grid_plan_subtitles=track.mode==PLEX_SUB_UNSUPPORTED?"Unavailable":
                                track.mode==PLEX_SUB_EXTRACT?"local if extractable":"local";
                            break;
                        }
                        break;
                    }
            }
            return;
        }
        if(result->kind==PLEX_LIB_WATCH_ADD || result->kind==PLEX_LIB_WATCH_REMOVE) {
            if(result->error==PLEX_DISC_IO_OK) {
                const bool added=result->kind==PLEX_LIB_WATCH_ADD;
                if(watch_membership.complete && !plex_watch_membership_update(watch_membership,result->watch_id,added))
                    watch_membership.complete=false;
                watch_retry_at=timing_get_us()+5000000;
                if(v.request.kind==PLEX_LIB_WATCHLIST) { restart(v); v.request.refresh=1; }
                watch_notice=added?"Added to Watchlist":"Removed from Watchlist";
            } else watch_notice="Plex could not update the Watchlist";
            return;
        } else if(result->kind==PLEX_LIB_WATCH_RESOLVE) {
            if(result->error!=PLEX_DISC_IO_OK) watch_notice="Could not check the selected server";
            else if(!result->page.count) watch_notice="Unavailable on this server";
            else {
                const auto &item=result->page.rows[0];
                push(PLEX_LIB_DETAIL,item.id,item.title,false);
            }
            return;
        } else if(result->kind==PLEX_LIB_EPISODES) {
            if(result->error==PLEX_DISC_IO_OK) {
                plex_library_next_episode(&v.detail,&result->page,&v.next_episode);
                const bool consecutive=v.next_episode.id &&
                    v.next_episode.parent_index==v.detail.parent_index &&
                    v.next_episode.index-1==v.detail.index;
                if(result->page.next>v.next_episode_offset && !consecutive &&
                   ++v.next_episode_pages<32) v.next_episode_offset=result->page.next;
                else {
                    if(result->page.next && !consecutive) v.next_episode={};
                    v.next_episode_offset=-1;
                }
            } else {
                v.next_episode={};
                v.next_episode_offset=-1;
            }
        }
        else if(result->kind==PLEX_LIB_SELECT_AUDIO) {
            restart(v);
            v.request.refresh=1;
            v.error=result->error;
            if(v.error!=PLEX_DISC_IO_OK) play_after_audio=false;
            return;
        }
        else if(result->error!=PLEX_DISC_IO_OK) {
            if(result->kind==PLEX_LIB_DETAIL) play_after_audio=false;
            if(v.request.kind!=PLEX_LIB_WATCHLIST &&
               (result->error==PLEX_DISC_IO_AUTH || result->error==PLEX_DISC_IO_IDENTITY)) {
                ui_plex_library_close();
                library_exit=PlexLibraryExit::ChangeServer;
                return;
            }
            v.error=result->error;
        }
        else if(detail(v)) {
            v.request.refresh=0;
            v.detail=result->page.rows[0];
            auto update_progress=[&](PlexLibraryItem &item) {
                if(item.id!=v.detail.id) return;
                if(result->cached_detail) {
                    if(item.views!=-2) v.detail.views=item.views;
                    if(item.resume>=0) v.detail.resume=item.resume;
                    if(item.viewed_leaves>=0) v.detail.viewed_leaves=item.viewed_leaves;
                } else {
                    item.views=v.detail.views;
                    item.resume=v.detail.resume;
                    item.viewed_leaves=v.detail.viewed_leaves;
                }
            };
            for(auto &page:home_pages)
                for(int i=0;i<page.count;++i) update_progress(page.rows[i]);
            if(nav.depth>2)
                for(auto &entry:views[nav.depth-2]->window.entries)
                    if(entry.tag && entry.item.type!=PLEX_MEDIA_UNKNOWN) update_progress(entry.item);
            bool crt=display_par_num && display_par_den &&
                (uint64_t)display_width*display_par_num*2 < (uint64_t)display_height*display_par_den*3;
            v.parts.reset();
            v.part_count=result->part_count;
            if(v.part_count) {
                v.parts.reset(new(std::nothrow) PlexVersion[v.part_count]);
                if(!v.parts) { v.part_count=0; v.error=PLEX_DISC_IO_SETUP; return; }
                memcpy(v.parts.get(),result->parts,v.part_count*sizeof *result->parts);
            }
            if(play_after_audio) {
                bool selected=false;
                for(int i=0;i<result->part_count;++i) {
                    const auto &version=result->parts[i];
                    if(version.media_index!=play_media_index || version.part_id!=play_part_id) continue;
                    for(int j=0;j<version.audio_count;++j)
                        if(version.audio_choices[j].id==play_audio_target && version.audio_choices[j].selected) {
                            selected=true;
                            break;
                        }
                    break;
                }
                if(!selected) {
                    play_after_audio=false;
                    v.error=PLEX_DISC_IO_RESPONSE;
                    return;
                }
            }
            const auto scheme=(!play_after_audio || !play_https_only) && plex_media_http_available(&server)?
                PLEX_MEDIA_HTTP:PLEX_MEDIA_HTTPS;
            if(v.play_again) v.detail.resume=0;
            const int resume=play_after_audio?play_offset_ms:
                plex_playback_start_ms(v.detail.resume,v.detail.duration,v.play_again);
            auto choice=plex_choose_item(v.parts.get(),v.part_count,display_height,crt,scheme,
                resume,v.detail.duration,play_after_audio?play_media_index:-1,bitrate_mode,
                play_after_audio?playback_preference():PlexTrackPreference{});
            if(choice.entry<0 && resume>0 && !play_after_audio)
                choice=plex_choose_item(v.parts.get(),v.part_count,display_height,crt,scheme,
                    0,v.detail.duration,-1,bitrate_mode,PlexTrackPreference{});
            display_choice(v,choice);
            v.has_detail=true;
            if(play_after_audio) {
                play_after_audio=false;
                play_requested=v.plan.mode!=PLEX_PLAN_NONE;
            }
        } else {
            const int focused_id=focused(v)?focused(v)->id:0;
            if(v.cached_page) {
                v.window.end=-1;
                v.cached_page=false;
            }
            v.window.accept(result->page);
            v.request.refresh=0;
            if(focused_id) for(int i=0;i<result->page.count;++i)
                if(result->page.rows[i].id==focused_id) {
                    v.focus=result->page.offset+result->page.rows[i].source_index;
                    break;
                }
            if(v.window.end>=0 && v.focus>=v.window.end)
                v.focus=v.window.end?v.window.end-1:0;
            if(v.window.at(v.focus) && !v.window.item(v.focus)) {
                int next=plex_grid_move(v.window,v.focus,g.columns,1,0);
                v.focus=next!=v.focus?next:plex_grid_move(v.window,v.focus,g.columns,-1,0);
            }
            v.top=plex_grid_top(v.top,v.focus,g.columns);
        }
    }
    if(!input || v.error!=PLEX_DISC_IO_OK) return;
    if(plex_library_active()) return;
    const auto *selected=focused(v);
    if(detail(v)) {
        if(v.audio_pending) {
            PlexLibraryRequest selection={};
            selection.kind=PLEX_LIB_SELECT_AUDIO;
            selection.id=v.plan.part_id;
            selection.offset=v.audio_pending;
            selection.media_index=v.request.id;
            if(!submit(selection)) {
                v.audio_pending=0;
                play_after_audio=false;
                v.error=PLEX_DISC_IO_SETUP;
            }
        } else if(!v.has_detail) { if(!submit(v.request)) v.error=PLEX_DISC_IO_SETUP; }
        else if(v.next_episode_offset>=0) {
            PlexLibraryRequest request={};
            request.kind=PLEX_LIB_EPISODES;
            request.id=v.detail.show_id;
            request.offset=v.next_episode_offset;
            if(!submit(request)) {
                v.next_episode_offset=-1;
                v.next_episode={};
            }
        } else if(!refresh_watch_membership()) request_art(selected);
        return;
    }

    const int first=v.top*g.columns, stop=first+g.columns*g.rows;
    const int missing=v.request.refresh && !v.window.loaded?first:
        plex_grid_fetch_offset(v.window,first,v.focus,g.columns,false);
    if(missing>=0) {
        auto request=v.request;
        request.offset=missing;
        if(!submit(request)) v.error=PLEX_DISC_IO_SETUP;
        return;
    }
    if(sections(v)) return;
    if(v.scroll || v.settle<6) return;
    if(v.settle>=24 && selected && v.request.kind!=PLEX_LIB_WATCHLIST &&
       (selected->type==PLEX_MEDIA_MOVIE || selected->type==PLEX_MEDIA_EPISODE) && grid_plan_id!=selected->id) {
        PlexLibraryRequest preview={};
        preview.kind=PLEX_LIB_GRID_PLAN;
        preview.id=selected->id;
        if(submit(preview)) {
            grid_plan_id=selected->id;
            grid_plan={};
            return;
        }
    }
    if(refresh_watch_membership()) return;
    if(request_art(selected)) return;
    for(int i=first;i<stop;i++)
        if(request_art(v.window.item(i))) return;
    const int nearby=plex_grid_fetch_offset(v.window,first,v.focus,g.columns,true);
    if(nearby>=0) {
        auto request=v.request;
        request.offset=nearby;
        if(!submit(request)) v.error=PLEX_DISC_IO_SETUP;
        return;
    }
}

struct Box { int x,y,w,h; };
static Box fit(Box box,int w,int h) {
    const int pn=display_par_num?display_par_num:1, pd=display_par_den?display_par_den:1;
    int dw=box.w,dh=box.h;
    if((long long)dw*pn*h>(long long)dh*pd*w) dw=(int)((long long)dh*pd*w/(pn*h));
    else dh=(int)((long long)dw*pn*h/(pd*w));
    return {box.x+(box.w-dw)/2,box.y+(box.h-dh)/2,dw,dh};
}
static int text_y(int percent) { return oy()+sh()*percent/100; }
static int text_x(int percent) { return ox()+sw()*percent/100; }
struct LabelFont { float px; bool bold; };
static int label_width(const char *value,void *context) {
    const auto &font=*static_cast<const LabelFont *>(context);
    return ttf_text_width(value,font.px,font.bold);
}
static void text(int x,int y,int width,const char *value,int size,u32 color=Velvet::text,bool bold=false,bool right=false,bool center_y=false) {
    if(width<=0) return;
    char label[256]={};
    const size_t count=strnlen(value,sizeof label-1);
    size_t end=count;
    while(end && ((unsigned char)value[end]&0xc0)==0x80) --end;
    memcpy(label,value,end);
    LabelFont font={UIS_TF(size),bold};
    lb_ellipsize(label,sizeof label,width,label_width,&font);
    const int left=right?x+width-ttf_text_width(label,font.px,bold):x;
    if(center_y) drawTTF_vcentered(left,y,label,font.px,color,bold);
    else drawTTF(left,y,label,font.px,color,bold);
}
static const char *title_line(const char *value,char *out,int capacity,int width,int size,bool bold=false) {
    LabelFont font={UIS_TF(size),bold};
    const int n=lb_fit(value,width,capacity-1,label_width,&font);
    memcpy(out,value,n);
    out[n]=0;
    value+=n;
    while(*value==' ') ++value;
    return value;
}
struct Wrapped {
    char original[sizeof(PlexLibraryItem::summary)];
    struct Line { uint16_t offset,length; } lines[sizeof original];
    char preview[sizeof original+3];
    int count,width,preview_index;
    float font;
};
static Wrapped wrapped;
static Wrapped &wrap(const char *body,int width,int size) {
    const float font=UIS_TF(size);
    if(wrapped.width==width && wrapped.font==font && !strcmp(wrapped.original,body)) return wrapped;
    snprintf(wrapped.original,sizeof wrapped.original,"%s",body);
    wrapped.width=width;
    wrapped.font=font;
    wrapped.preview_index=-1;
    wrapped.count=0;
    LabelFont metrics={font,false};
    char line[sizeof wrapped.original];
    for(body=lb_skip_space(wrapped.original);*body;) {
        const char *next=lb_wrap_line(body,line,sizeof line,width,false,label_width,&metrics);
        wrapped.lines[wrapped.count++]={(uint16_t)(body-wrapped.original),(uint16_t)strlen(line)};
        body=next;
    }
    return wrapped;
}
static void numbers(char *buf,size_t cap,const PlexLibraryItem &item) {
    if(item.type==PLEX_MEDIA_EPISODE && item.parent_index>=0 && item.index>=0)
        snprintf(buf,cap,"S%d E%d",item.parent_index,item.index);
    else if(item.type==PLEX_MEDIA_SEASON && item.index>=0)
        snprintf(buf,cap,"Season %d",item.index);
    else if(item.year>0) snprintf(buf,cap,"%d",item.year);
    if(item.duration>0)
        snprintf(buf+strlen(buf),cap-strlen(buf),"%s%d min",*buf?"  /  ":"",item.duration/60000);
    if(item.views!=-2 && (item.views>0 || item.resume>0 || item.type==PLEX_MEDIA_MOVIE || item.type==PLEX_MEDIA_EPISODE)) {
        snprintf(buf+strlen(buf),cap-strlen(buf),"%s%s",*buf?"  /  ":"",
            item.views>0?"Watched":item.resume>0?"In progress":"Unwatched");
    }
    if(item.resume>0)
        snprintf(buf+strlen(buf),cap-strlen(buf),"  /  Resume %d:%02d",item.resume/60000,item.resume/1000%60);
    if(item.type==PLEX_MEDIA_SHOW && item.leaf_count>0 && item.viewed_leaves>=0)
        snprintf(buf+strlen(buf),cap-strlen(buf),"%s%d of %d watched",*buf?"  /  ":"",item.viewed_leaves,item.leaf_count);
}
static void codecs(char *buf,size_t cap,const PlexLibraryItem &item) {
    const char *values[]={item.resolution,item.video,item.audio,item.container};
    for(const char *value:values) if(*value)
        snprintf(buf+strlen(buf),cap-strlen(buf),"%s%s",*buf?"  /  ":"",value);
    if(item.channels>0) snprintf(buf+strlen(buf),cap-strlen(buf),"%s%d ch",*buf?"  /  ":"",item.channels);
}
static void progress_strip(Box box,const PlexLibraryItem &item) {
    if(item.duration<=0 || item.resume<=0) return;
    int h=UIS_H(6);
    if(h<2) h=2;
    int w=item.resume>=item.duration?box.w:(int)((long long)box.w*item.resume/item.duration);
    drawRect(box.x,box.y+box.h-h,box.w,h,Velvet::selected);
    if(w) drawRect(box.x,box.y+box.h-h,w,h,Velvet::focus);
}
static bool art_gpu(Box box,const PlexLibraryItem *item,bool upright=false) {
    if(!item) return false;
    const int slot=keys.find(item->thumb,!upright && wide_art(*item));
    if(slot<0 || !posters[slot].w) return false;
    const Poster &poster=posters[slot];
    if(!poster.uploaded) return false;
    const Box image=fit(box,poster.w,poster.h);
    ui_rect_gpu_draw(box.x,box.y,box.w,box.h,Velvet::background,255);
    return ui_gpu_tex_draw(GPU_TEX_PLEX_FIRST+slot,image.x,image.y,image.w,image.h);
}
static void art_cpu(Box box,const PlexLibraryItem *item,bool section,bool loading,bool upright=false) {
    const int slot=item?keys.find(item->thumb,!upright && wide_art(*item)):-1;
    if(slot>=0) keys.touch(slot);
    const Poster *poster=slot>=0?&posters[slot]:nullptr;
    if(gpu_path() && poster && poster->uploaded) return;
    drawRect(box.x,box.y,box.w,box.h,Velvet::panel);
    if(poster && poster->w && !poster->uploaded) {
        Box image=fit(box,poster->w,poster->h);
        drawScaledArtwork(poster->rgb,poster->w,poster->h,image.x,image.y,image.w,image.h);
    } else {
        const char *label=section && item?(item->type==PLEX_MEDIA_SHOW?"TV LIBRARY":"MOVIE LIBRARY"):
            loading?"Loading":item && item->type==PLEX_MEDIA_EPISODE?"Episode":"Magnolia";
        const float font=UIS_TF(18);
        int w=ttf_text_width(label,font);
        int x=box.x+(box.w-w)/2;
        if(x<box.x+3) x=box.x+3;
        text(x,box.y+box.h/2,box.x+box.w-x-3,label,18,Velvet::secondary);
    }
}
static void border(Box b,bool selected) {
    const int t=selected?(UIS_H(5)>1?UIS_H(5):2):1;
    u32 color=selected?Velvet::focus:Velvet::border;
    drawRect(b.x-t,b.y-t,b.w+2*t,t,color);
    drawRect(b.x-t,b.y+b.h,b.w+2*t,t,color);
    drawRect(b.x-t,b.y,t,b.h,color);
    drawRect(b.x+b.w,b.y,t,b.h,color);
}

template <typename Visitor>
static void visit_grid(const View &v,const PlexGridLayout &g,Visitor visit) {
    if(!v.window.loaded) return;
    const int limit=v.window.limit(g.columns);
    const int first=v.top*g.columns;
    const int start=v.scroll>0?-g.columns:0;
    const int stop=g.columns*(g.rows+(v.scroll<0));
    for(int rel=start;rel<stop;rel++) {
        const int index=first+rel;
        if(index<0 || index>=limit) continue;
        const auto *item=v.window.item(index);
        if(!item && v.window.at(index)) continue;
        Box box={0,0,g.width,g.height};
        grid_cell_at(rel,g.columns,g.x,g.y+v.scroll,g.pitch_x,g.pitch_y,box.x,box.y);
        visit(box,item,index==v.focus);
    }
}
static Box detail_art(const View &v) {
    Box bounds={text_x(5),text_y(17),sw()*32/100,sh()*65/100};
    return fit(bounds,v.landscape?16:2,v.landscape?9:3);
}
static Box home_art(int shelf,int index) {
    const int column=sw()*54/300;
    return fit({text_x(40)+index*column,text_y(29+shelf*34),column-UIS_W(10),sh()*20/100},2,3);
}
static VelvetSettingsLayout settings_layout() {
    const bool compact=settings_tab==SETTINGS_PLAYBACK && settings_row_visible(5);
    return {ox(),oy(),sw(),sh(),compact};
}

static void settings_surfaces() {
    const auto layout=settings_layout();
    const int left=layout.x(7), width=layout.x(93)-left;
    int row=0;
    for(int i=settings_first[settings_tab];i<settings_first[settings_tab+1];++i) {
        if(!settings_row_visible(i)) continue;
        velvet_panel_gpu(left,layout.row_top(row++),width,layout.row_height(),UIS_H(7),
                         i==settings_row);
    }
}

static bool track_picker_columns() {
    return PlexTrackPicker::columns(display_height,sw(),sh(),display_par_num,display_par_den);
}
static Box track_picker_panel(int column) {
    const bool wide=track_picker_columns();
    const int left=wide?(column==0?5:51):5;
    const int right=wide?(column==0?49:95):95;
    return {text_x(left),text_y(17),text_x(right)-text_x(left),text_y(85)-text_y(17)};
}

bool ui_plex_library_video_loading() {
    return nav.depth && !play_http_consent_pending && !subtitle_unavailable &&
        (play_transition ? (play_requested || plex_play_active() || play_after_audio) : play_requested);
}

void ui_plex_library_gpu() {
    if(!nav.depth || ui_plex_library_video_loading()) return;
    if(play_http_consent_pending || storage_open || subtitle_search!=SubtitleSearch::Closed) {
        const int top=text_y(play_http_consent_pending?15:5);
        velvet_panel_gpu(text_x(5),top,sw()*90/100,text_y(91)-top,UIS_H(10));
        return;
    }
    if(settings_open) {
        settings_surfaces();
        return;
    }
    if(view().tracks.open) {
        const auto &picker=view().tracks;
        for(int column=0;column<2;++column) {
            if(!track_picker_columns() && column!=picker.column) continue;
            const auto box=track_picker_panel(column);
            velvet_panel_gpu(box.x,box.y,box.w,box.h,UIS_H(9));
        }
        return;
    }
    if(!gpu_path()) return;
    const View &v=view();
    if(nav.depth==1) {
        for(int shelf=0;shelf<2;++shelf)
            for(int j=0;j<home_pages[shelf].count && j<3;++j)
                art_gpu(home_art(shelf,j),&home_pages[shelf].rows[j],true);
    } else if(detail(v)) art_gpu(detail_art(v),focused(v));
    else if(!sections(v)) {
        const auto g=geometry(v);
        ui_card_gpu_clip(g.y-4,g.y+g.pitch_y*g.rows);
        visit_grid(v,g,[](Box b,const PlexLibraryItem *item,bool){ art_gpu(b,item); });
        ui_card_gpu_clip(0,0);
    }
    ui_card_gpu_end();
}

static const char *failure(PlexDiscoveryIO error) {
    switch(error) {
    case PLEX_DISC_IO_AUTH: return "Plex denied library access";
    case PLEX_DISC_IO_TLS: return "Could not verify the secure connection";
    case PLEX_DISC_IO_TIMEOUT: return "The server timed out";
    case PLEX_DISC_IO_TOO_LARGE: return "The response is too large";
    case PLEX_DISC_IO_RESPONSE: return "Plex sent an unreadable response";
    case PLEX_DISC_IO_IDENTITY: return "Server identity verification failed";
    default: return "Could not load the library";
    }
}
static void footer(const char *hint,bool settings=false) {
    float size=UIS_TF(18);
    const int width=ttf_rich_width(hint,size,false), available=sw()*(settings?71:90)/100;
    if(width>available && available>0) size*=available/(float)width;
    drawTTF_rich((u32)text_x(settings?7:5),(u32)text_y(settings?95:96),hint,size,Velvet::secondary,false);
}
static void track_name(char *out,size_t size,const char *language,const char *code,const char *title) {
    char name[24];
    lang_name(code,name,sizeof name);
    const char *spoken=language[0]?language:name;
    const size_t length=strlen(spoken);
    const bool title_has_language=!strncasecmp(title,spoken,length) &&
        (!title[length] || strchr(" ([/-",title[length]));
    if(title_has_language) snprintf(out,size,"%s",title);
    else if(title[0] && (language[0] || code[0])) snprintf(out,size,"%s  ·  %s",spoken,title);
    else snprintf(out,size,"%s",title[0]?title:spoken);
}
static const char *subtitle_format(const PlexSubtitleTrack &track) {
    if(!strcmp(track.format,"subrip") || !strcmp(track.format,"srt")) return "SRT";
    if(!strcmp(track.format,"ass")) return "ASS";
    if(!strcmp(track.format,"ssa")) return "SSA";
    if(!strcmp(track.format,"webvtt") || !strcmp(track.format,"vtt")) return "WebVTT";
    if(!strcmp(track.format,"mov_text") || !strcmp(track.format,"tx3g")) return "Timed Text";
    return track.format[0]?track.format:"Text";
}
static void draw_track_picker(const View &v) {
    const auto &picker=v.tracks;
    const bool wide=track_picker_columns();
    const char *headings[]={"Audio","Subtitles"};
    int rows[PLEX_MAX_SUBTITLES+1];
    const int counts[]={v.audio_count,subtitle_rows(v,rows)};
    text(text_x(5),text_y(10),sw()*90/100,"Audio & Subtitles",30,Velvet::text,true);
    for(int col=0;col<2;++col) {
        const bool active=col==picker.column;
        if(!wide && !active) continue;
        const auto box=track_picker_panel(col);
        const int pad=UIS_W(12),left=box.x+pad, width=box.w-2*pad;
        const int focus=picker.focus[col], count=counts[col];
        if(wide) {
            text(left,text_y(23),width,headings[col],23,active?Velvet::focus:Velvet::secondary,true);
        } else {
            for(int tab=0;tab<2;++tab) {
                const int tx=left+tab*width/2;
                text(tx,text_y(23),width/2,headings[tab],21,
                    picker.column==tab?Velvet::focus:Velvet::secondary,true);
                if(picker.column==tab)
                    drawRect(tx,text_y(24),UIS_W(49),UIS_H(2),Velvet::focus);
            }
        }
        if(!count) text(left,text_y(36),width,"Server default audio",19,Velvet::secondary);
        const int first=picker.top[col];
        for(int i=first;i<count && i<first+PlexTrackPicker::page_size;++i) {
            const int track=col==0?i:rows[i];
            const bool checked=track==(col==0?v.audio_choice:v.subtitle_choice);
            const bool focused=active && focus==i;
            const int y=oy()+PlexTrackPicker::row_y(sh(),i-first);
            const int bottom=oy()+PlexTrackPicker::row_y(sh(),i-first+1);
            const int height=bottom-y;
            if(focused) {
                drawRect(left,y+1,width,height-2,Velvet::selected);
                drawRect(left,y+1,UIS_W(3),height-2,Velvet::focus);
            }
            char name[192]="Off", format[80]={};
            if(col==0) {
                const auto &track_info=v.audio[track];
                track_name(name,sizeof name,track_info.language,track_info.language_code,
                    track_info.title[0]?track_info.title:
                    (!track_info.language[0] && !track_info.language_code[0]?track_info.label:""));
                const char *codec=plex_codec_label(track_info.codec);
                if(track_info.channels>0)
                    snprintf(format,sizeof format,"%s  ·  %d ch",codec,track_info.channels);
                else snprintf(format,sizeof format,"%s",codec);
            } else if(track>=0) {
                const auto &track_info=v.subtitles[track];
                track_name(name,sizeof name,track_info.language,track_info.language_code,track_info.title);
                snprintf(format,sizeof format,"%s  ·  %s%s%s",subtitle_format(track_info),
                    track_info.metadata_embedded?"Embedded":"External",
                    track_info.forced?"  ·  Forced":"",track_info.hearing_impaired?"  ·  SDH":"");
            }
            const int inset=UIS_W(9);
            const int badge=checked?ttf_text_width("Selected",UIS_TF(14),true)+inset:0;
            const int name_width=width-2*inset-badge;
            const u32 ink=focused?Velvet::focus:Velvet::text;
            const int old_top=g_cpu_clip_top,old_bottom=g_cpu_clip_bot;
            g_cpu_clip_top=y+1;
            g_cpu_clip_bot=bottom-1;
            char first_line[sizeof name];
            const bool wrap_name=ttf_text_width(name,UIS_TF(18),focused)>name_width;
            const char *remainder=name;
            if(wrap_name) {
                LabelFont glyphs={UIS_TF(18),focused};
                const int n=lb_fit(name,name_width,sizeof first_line-1,label_width,&glyphs);
                memcpy(first_line,name,n);
                first_line[n]=0;
                remainder=name+n;
                while(*remainder==' ') ++remainder;
            }
            const int name_y=y+height/(wrap_name?6:3);
            text(left+inset,name_y,name_width,wrap_name?first_line:name,18,ink,focused,false,true);
            if(wrap_name && *remainder)
                text(left+inset,y+height/2,width-2*inset,remainder,18,ink,focused,false,true);
            if(checked)
                text(left+width-inset-badge,name_y,badge,"Selected",14,Velvet::lavender,true,true,true);
            if(format[0])
                text(left+inset,y+height*5/6,width-2*inset,format,14,Velvet::secondary,false,false,true);
            g_cpu_clip_top=old_top;
            g_cpu_clip_bot=old_bottom;
        }
        if(count>PlexTrackPicker::page_size) {
            char range[32];
            const int end=first+PlexTrackPicker::page_size;
            snprintf(range,sizeof range,"%d–%d of %d",first+1,end<count?end:count,count);
            text(left,text_y(81),width,range,15,Velvet::secondary,false,true);
        }
    }
    if(v.plan_bitrate_mode!=bitrate_mode)
        text(text_x(5),text_y(90),sw()*90/100,"Track availability is checked when playback starts.",17,Velvet::secondary);
    else if(counts[1]<=v.subtitle_count)
        text(text_x(5),text_y(90),sw()*90/100,
            plex_plan_uses_hls(&v.plan)?"HLS supports external text subtitles only.":
            "Some subtitles are unavailable on the planned route.",17,Velvet::secondary);
    footer("{DPAD_LR} Audio / Subtitles   {X} Select   {L1} Find New Subtitles   {O} Back");
}

static const char *playback_preparing_label() {
    if(subtitle_pending) return "Loading selected subtitles";
    if(!plex_play_active()) return "Preparing playback";
    const auto stage=plex_play_startup_stage();
    switch(stage) {
    case PLEX_STAGE_DECISION: return "Checking playback with Plex";
    case PLEX_STAGE_START: return "Waiting for Plex playlist";
    case PLEX_STAGE_PLAYLIST: return "Waiting for available Plex segments";
    case PLEX_STAGE_SEGMENT: return "Reading and checking Plex segments";
    case PLEX_STAGE_ORIGINAL:
    case PLEX_STAGE_FORMAT: {
        static char status[48];
        const uint64_t range=plex_play_range_coverage();
        if(!range && stage==PLEX_STAGE_ORIGINAL) return "Opening original media";
        const unsigned target=range?(unsigned)(range>>32):plex_play_capacity();
        const unsigned buffered=range?(uint32_t)range:plex_play_buffered();
        if(!target) return "Buffering video";
        const unsigned percent=buffered>=target?100:buffered*100/target;
        snprintf(status,sizeof status,"Buffering video (%u%%)",percent);
        return status;
    }
    default: return "Preparing playback";
    }
}

static void draw_detail(View &v) {
    const auto *item=focused(v);
    if(!item) {
        text(text_x(6),text_y(28),sw()*88/100,
            v.error==PLEX_DISC_IO_OK?"Loading details":failure(v.error),25);
        footer(v.error==PLEX_DISC_IO_OK?"{O}  Back":"{X} Retry   {O} Back");
        return;
    }
    const int x=text_x(40),w=sw()*55/100;
    drawRect(x-8,text_y(16),w+8,text_y(93)-text_y(16),Velvet::panel);
    auto detail_text=[&](int row,const char *label,int size,u32 color=Velvet::text,bool bold=false) {
        text(x,text_y(row),w-6,label,size,color,bold,false,true);
    };
    const bool playing_status=subtitle_unavailable || play_requested || plex_play_active() ||
        play_termination[0] || play_error!=PLEX_DISC_IO_OK;
    const bool show_plan=item->type!=PLEX_MEDIA_SHOW;
    const bool show_tracks=show_plan && !playing_status && v.plan.mode;
    const int plan_row=playing_status?70:show_tracks?78:90;
    if(show_tracks) {
        char choice[96];
        const auto *audio=v.audio_choice>=0?&v.audio[v.audio_choice]:nullptr;
        snprintf(choice,sizeof choice,"Audio: %s",audio?(audio->title[0]?audio->title:audio->label):"Server default");
        detail_text(84,choice,17,Velvet::text);
        snprintf(choice,sizeof choice,"Subtitles: %s",
            v.subtitle_choice<0?"Off":v.subtitles[v.subtitle_choice].label);
        detail_text(90,choice,17,Velvet::text);
    }
    Box art=detail_art(v);
    art_cpu(art,item,false,false);
    border(art,false);
    progress_strip(art,*item);
    char meta[192]={},formats[192]={};
    numbers(meta,sizeof meta,*item);
    if(v.plan.mode)
        snprintf(formats,sizeof formats,"%s / %s",
            plex_codec_label(v.plan.source_video),plex_codec_label(v.plan.source_audio));
    else codecs(formats,sizeof formats,*item);
    char heading[192];
    LabelFont title_font={UIS_TF(32),true};
    const char *rest=lb_wrap_line(item->title,heading,sizeof heading,w-6,false,label_width,&title_font);
    detail_text(21,heading,32,Velvet::focus,true);
    if(*rest) detail_text(27,rest,30,Velvet::focus,true);
    int last_header=*rest?27:21;
    const int meta_row=*rest?33:30;
    if(*meta) {
        char first[sizeof meta];
        LabelFont meta_font={UIS_TF(22),false};
        const char *remaining=lb_wrap_line(meta,first,sizeof first,w-6,false,label_width,&meta_font);
        detail_text(meta_row,first,22);
        last_header=meta_row;
        if(*remaining) {
            last_header+=5;
            detail_text(last_header,remaining,22);
        }
    }
    if(on_watchlist(*item)) text(text_x(5),text_y(86),sw()*32/100,
        watch_verified?"Watchlisted":"Cached Watchlist",18,Velvet::focus);
    if(*formats) {
        last_header+=6;
        detail_text(last_header,formats,20,Velvet::secondary);
    }
    if(v.plan.mode && v.plan_bitrate_mode==bitrate_mode) {
        char target[144];
        const auto &p=v.plan;
        const bool range_first=p.original_audio!=0;
        const auto audio=range_first?p.original_audio:p.audio;
        const bool audio_copy=range_first || p.copy_audio;
        snprintf(target,sizeof target,"%s %dp / %s %s",
            p.mode==PLEX_PLAN_VIDEO && !range_first?"Encode H.264":"Copy H.264",p.height,
            audio_copy?"copy":"convert",plex_codec_label(audio_copy && plex_dts_hd(p.source_audio)?
                p.source_audio:plex_audio_name(audio)));
        last_header+=5;
        detail_text(last_header,target,20,Velvet::secondary);
    }
    const char *summary=lb_skip_space(item->summary);
    auto &body=wrap(*summary?summary:"No synopsis available.",w-6,23);
    const bool reserved_row=show_plan || playing_status;
    const auto synopsis=plex_synopsis_layout(text_y(last_header+7),
        text_y(reserved_row?plan_row:93),text_y(5)-text_y(0),int(body.font+0.999f),
        reserved_row?int(UIS_TF(20)+0.999f):0,UIS_H(4));
    v.synopsis_limit=synopsis.scroll_limit(body.count);
    if(v.synopsis>v.synopsis_limit) v.synopsis=v.synopsis_limit;
    for(int i=0;i<synopsis.visible_lines && i+v.synopsis<body.count;++i) {
        const int index=i+v.synopsis;
        const auto &span=body.lines[index];
        const char *start=body.original+span.offset;
        char line[sizeof body.original];
        if(i==synopsis.visible_lines-1 && index+1<body.count) {
            if(body.preview_index!=index) {
                LabelFont metrics={body.font,false};
                lb_wrap_line(start,body.preview,sizeof body.preview,body.width,true,label_width,&metrics);
                body.preview_index=index;
            }
            drawTTF_vcentered(x,synopsis.first_y+i*synopsis.pitch,body.preview,body.font,Velvet::text);
        } else {
            memcpy(line,start,span.length);
            line[span.length]=0;
            drawTTF_vcentered(x,synopsis.first_y+i*synopsis.pitch,line,body.font,Velvet::text);
        }
    }
    if(show_plan) {
        const PlexPlayPlan &plan=v.plan;
        char line[192];
        if(!plan.mode) snprintf(line,sizeof line,"Playback unavailable: no usable version");
        else if(v.plan_bitrate_mode!=bitrate_mode)
            snprintf(line,sizeof line,"Playback will be replanned at start");
        else snprintf(line,sizeof line,"%s",
            plan.original_audio?"Planned: Direct Play":plan.mode==PLEX_PLAN_REMUX?"Planned: Direct Stream":
            plan.mode==PLEX_PLAN_AUDIO?"Planned: Convert audio":"Planned: Convert video");
        detail_text(plan_row,line,20,Velvet::focus);
    }
    if(subtitle_unavailable) {
        char reason[80]="This subtitle could not be loaded.";
        const auto *selected=v.subtitle_choice>=0?&v.subtitles[v.subtitle_choice]:nullptr;
        if(play_subtitle_http==501 && (play_subtitle_preference.embedded==PLEX_EMBEDDED_PGS ||
                (selected && selected->mode==PLEX_SUB_PGS)))
            snprintf(reason,sizeof reason,"Plex has no separate PGS file for this track.");
        else if(play_subtitle_preference.embedded==PLEX_EMBEDDED_PGS ||
                (selected && selected->embedded==PLEX_EMBEDDED_PGS && selected->mode==PLEX_SUB_UNSUPPORTED))
            snprintf(reason,sizeof reason,"Embedded PGS needs a compatible MKV route.");
        else if(play_subtitle_http>=400 && play_subtitle_http<=599)
            snprintf(reason,sizeof reason,"Plex refused the subtitle request (HTTP %d).",play_subtitle_http);
        detail_text(77,reason,20,Velvet::focus);
        footer("{X} Retry   {L1} Find New Subtitles   {TRIANGLE} Play without subtitles   {O} Back");
    } else if(play_requested || plex_play_active()) {
        detail_text(88,play_exiting?"Closing Plex stream...":playback_preparing_label(),19,Velvet::focus);
        footer("{O}  Cancel");
    } else {
        if(play_termination[0]) {
            detail_text(75,"Playback ended by Plex",19,Velvet::focus);
            char line[192];
            const char *remaining=title_line(play_termination,line,sizeof line,w-6,19);
            detail_text(80,line,19,Velvet::text);
            detail_text(85,remaining,19,Velvet::text);
        } else if(play_error!=PLEX_DISC_IO_OK) {
            const char *reason="Playback failed";
            switch(playback_diag.reason) {
            case PLEX_REASON_POLICY: reason="PMS refused this playback plan"; break;
            case PLEX_REASON_PERMISSION: reason="PMS denied playback permission"; break;
            case PLEX_REASON_BUSY: reason="PMS reports insufficient transcode resources"; break;
            case PLEX_REASON_PROFILE: reason="PMS refused the requested profile"; break;
            case PLEX_REASON_NO_MEDIA: reason="PMS could not find the selected media"; break;
            case PLEX_REASON_NO_COPY: reason="PMS would not preserve original video"; break;
            case PLEX_REASON_PLAYLIST: reason="Unsupported HLS playlist"; break;
            case PLEX_REASON_AUDIO: reason="PMS could not deliver the planned audio"; break;
            case PLEX_REASON_BANDWIDTH: reason="PMS reports a bandwidth limit"; break;
            case PLEX_REASON_STALE_VERSION: reason="PMS returned different media or part"; break;
            case PLEX_REASON_SUBTITLE: reason="PMS attempted prohibited subtitle burn-in"; break;
            case PLEX_REASON_HLS_BUDGET: reason="Plex did not deliver enough playable video in time"; break;
            case PLEX_REASON_HLS_SEGMENT: reason="Plex returned an empty or invalid TS segment"; break;
            case PLEX_REASON_HLS_BUFFER: reason="Plex could not fill the video buffer in time"; break;
            case PLEX_REASON_BUFFER_MEMORY: reason="PS3 memory is insufficient for the playback buffer"; break;
            case PLEX_REASON_HLS_INIT: reason="Plex stream is missing compatible video or audio initialization"; break;
            default:
                if(play_error==PLEX_DISC_IO_TLS) reason="TLS verification failed";
                else if(play_error==PLEX_DISC_IO_TIMEOUT) reason="Plex playback timed out";
                else if(play_error==PLEX_DISC_IO_UNSUPPORTED) reason="Unsupported MPEG-TS output";
                else if(play_error==PLEX_DISC_IO_RESPONSE) reason="PMS decision incomplete";
                else if(playback_diag.stage==PLEX_STAGE_SEGMENT && playback_diag.http==404)
                    reason="Plex could not provide this segment";
                break;
            }
            const char *message=playback_diag.hint[0]?playback_diag.hint:reason;
            char line[180];
            const char *remaining=title_line(message,line,sizeof line,w-6,19);
            detail_text(77,line,19,Velvet::focus);
            if(*remaining) detail_text(82,remaining,19,Velvet::focus);
            if(playback_diag.http>=400 && playback_diag.http<=599) {
                snprintf(line,sizeof line,"Server response: HTTP %d",playback_diag.http);
                detail_text(88,line,17,Velvet::secondary);
            }
        }
        if(watch_notice && !playing_status)
            text(text_x(5),text_y(91),sw()*32/100,watch_notice,17,Velvet::focus);
        footer(v.next_episode_offset<0 && v.next_episode.id?
            "{SELECT} Next episode   {X} Play again   {SQUARE} Audio & Subtitles   {O} Back":
            v.play_again && v.plan.mode?"{X} Play again   {SQUARE} Audio & Subtitles   {O} Back":
            item->type==PLEX_MEDIA_SHOW?
            (item->plex_id[0]?"{X} Seasons   {R1} Watchlist   {O} Back":"{X} Seasons   {O} Back   {DPAD_UD} Synopsis"):
            v.plan.mode && item->resume>0 && item->resume<v.plan.media_duration_ms?
            (item->plex_id[0]?"{X} Resume   {TRIANGLE} Restart   {SQUARE} Audio & Subtitles   {R1} Watchlist   {O} Back":
                              "{X} Resume   {TRIANGLE} Restart   {SQUARE} Audio & Subtitles   {O} Back"):
            v.plan.mode?(item->plex_id[0]?"{X} Play   {SQUARE} Audio & Subtitles   {R1} Watchlist   {O} Back":
                "{X} Play   {SQUARE} Audio & Subtitles   {O} Back"):
                        "{O} Back   {DPAD_UD} Synopsis");
    }
}
static void draw_grid(View &v) {
    const auto g=geometry(v);
    const int clip_top=g.y-5,clip_bottom=g.y+g.pitch_y*g.rows;
    const int old_top=g_cpu_clip_top,old_bottom=g_cpu_clip_bot;
    g_cpu_clip_top=clip_top;
    g_cpu_clip_bot=clip_bottom;
    visit_grid(v,g,[&](Box box,const PlexLibraryItem *item,bool selected){
        art_cpu(box,item,sections(v),!item);
        border(box,selected);
        if(item) {
            progress_strip(box,*item);
            if(v.landscape || sections(v))
                text(box.x,box.y+box.h+UIS_H(17),box.w,item->title,19,selected?Velvet::focus:Velvet::text,true);
        }
    });
    g_cpu_clip_top=old_top;
    g_cpu_clip_bot=old_bottom;

    const int x=text_x(5),w=sw()*90/100;
    if(const auto *item=focused(v)) {
        char info[256], format[192];
        if(item->year>0 && item->duration>0)
            snprintf(info,sizeof info,"%s  ·  %d  ·  %d min  %s%s",item->title,item->year,item->duration/60000,item->content_rating,
                on_watchlist(*item)?(watch_verified?"  · Watchlisted":"  · Cached Watchlist"):"");
        else snprintf(info,sizeof info,"%s%s",item->title,
            on_watchlist(*item)?(watch_verified?"  · Watchlisted":"  · Cached Watchlist"):"");
        text(x,text_y(78),w,info,22,Velvet::focus,true);
        const bool planned=grid_plan_id==item->id && grid_plan.mode && v.request.kind!=PLEX_LIB_WATCHLIST;
        if(item->video[0] || planned || item->resume>0 || item->views>0) {
            char resolution[24]={},channels[18]={},rate[26]={};
            const int channel_count=planned?grid_plan.source_channels:item->channels;
            const int bitrate=planned?grid_plan_rate:item->bitrate;
            if(planned && grid_plan.source_height>0) snprintf(resolution,sizeof resolution,"%dp",grid_plan.source_height);
            if(channel_count>0) snprintf(channels,sizeof channels,"%d ch",channel_count);
            if(bitrate>0) snprintf(rate,sizeof rate,"· %.1f Mb/s",bitrate/1000.0);
            snprintf(format,sizeof format,"%s  %s  %s  %s  %s  %s%s",planned?resolution:item->resolution,
                planned?grid_plan.source_container:item->container,planned?grid_plan.source_video:item->video,
                planned?grid_plan.source_audio:item->audio,channels,rate,
                item->resume>0?"  · Resume":item->views>0?"  · Watched":"");
            text(x,text_y(82),w,format,15,Velvet::secondary);
        }
        if(planned) {
            char plan[192];
            snprintf(plan,sizeof plan,"Estimate: %s / %s audio / %s / subtitles %s",
                grid_plan.mode==PLEX_PLAN_VIDEO?"H.264 conversion":"original video",
                grid_plan.original_audio || grid_plan.copy_audio?"original":"converted",
                grid_plan.original_audio?"Ranges":"HLS",
                grid_plan_subtitles);
            text(x,text_y(86),w,plan,15,Velvet::focus);
        }
        if(watch_notice) text(x,text_y(93),w,watch_notice,14,Velvet::focus);
        else if(item->summary[0]) {
            char line[sizeof item->summary+3];
            LabelFont font={UIS_TF(14),false};
            const auto *rest=lb_wrap_line(item->summary,line,sizeof line,w,false,label_width,&font);
            drawTTF(x,text_y(90),line,font.px,Velvet::text);
            if(*rest) {
                lb_wrap_line(rest,line,sizeof line,w,true,label_width,&font);
                drawTTF(x,text_y(93),line,font.px,Velvet::text);
            }
        }
    } else text(x,text_y(79),w,v.error!=PLEX_DISC_IO_OK?failure(v.error):
        v.window.end==0?"This library is empty":
        v.window.at(v.focus) && v.window.end>=0?"No supported items":"Loading library",24);
    if(v.error!=PLEX_DISC_IO_OK)
        footer("{X} Retry   {O} Back");
    else if(v.request.kind==PLEX_LIB_WATCHLIST)
        footer("{X} Open   {SQUARE} Remove   {TRIANGLE} Refresh   {O} Back");
    else if(focused(v) && focused(v)->plex_id[0])
        footer("{X} Open   {SQUARE} Watchlist   {O} Back   {SELECT} Settings");
    else footer("{X} Open   {O} Back   {SELECT} Settings");
}

void ui_plex_library_draw() {
    if(!nav.depth) return;
    if(play_http_consent_pending) {
        const int x=text_x(8),w=sw()*84/100;
        text(x,text_y(20),w,"Allow HTTP media on this server?",27,Velvet::focus,true);
        text(x,text_y(35),w,"A temporary Plex token was unavailable.",20,Velvet::text);
        text(x,text_y(45),w,"HTTP exposes video and the server token.",20,Velvet::text);
        text(x,text_y(60),w,"Someone on the network could reuse the token.",20,Velvet::text);
        text(x,text_y(75),w,"Your choice is saved for this server credential.",19,Velvet::secondary);
        footer("{X} Allow HTTP   {O} Use HTTPS");
        return;
    }
    if(ui_plex_library_video_loading()) {
        if(play_transition)
            text(text_x(8),text_y(78),sw()*84/100,playback_preparing_label(),22,Velvet::text);
        else
            text(text_x(40),text_y(88),sw()*55/100-6,playback_preparing_label(),19,Velvet::focus);
        if(!play_after_audio) footer("{O} Cancel");
        return;
    }
    if(subtitle_search!=SubtitleSearch::Closed) {
        text(text_x(8),text_y(8),sw()*84/100,"Find New Subtitles",30,Velvet::focus,true);
        if(subtitle_search==SubtitleSearch::Language) {
            const int first=(subtitle_language/6)*6;
            for(int i=first;i<PLEX_SUBTITLE_LANGUAGES && i<first+6;++i)
                text(text_x(8),text_y(22+9*(i-first)),sw()*84/100,
                    plex_subtitle_languages[i],22,i==subtitle_language?Velvet::focus:Velvet::text);
        } else {
            text(text_x(8),text_y(20),sw()*84/100,plex_subtitle_languages[subtitle_language],23,Velvet::text);
        }
        if(subtitle_search==SubtitleSearch::Results) {
            const int first=(subtitle_focus/5)*5;
            for(int i=first;i<subtitle_match_count && i<first+5;++i) {
                const auto &match=subtitle_matches[i];
                const int y=29+10*(i-first);
                text(text_x(8),text_y(y),sw()*84/100,match.title,21,i==subtitle_focus?Velvet::focus:Velvet::text);
                text(text_x(8),text_y(y+4),sw()*84/100,match.provider,15,Velvet::secondary);
            }
        }
        const char *status=subtitle_notice;
        if(!status && subtitle_search==SubtitleSearch::Searching) status="Searching Plex…";
        if(!status && subtitle_search==SubtitleSearch::Acquiring) status="Requesting subtitle…";
        if(!status && subtitle_search==SubtitleSearch::Refreshing) status="Waiting for Plex to add the track…";
        if(status) text(text_x(8),text_y(82),sw()*84/100,status,20,Velvet::secondary);
        footer(subtitle_search==SubtitleSearch::Language?
            "{DPAD_UD} Language   {X} Search   {O} Back":
            subtitle_search==SubtitleSearch::Results?"{X} Download   {O} Back":"{O} Cancel");
        return;
    }
    if(view().tracks.open) {
        draw_track_picker(view());
        return;
    }
    if(storage_open) {
        text(text_x(8),text_y(9),sw()*84/100,"Storage",32,Velvet::focus,true);
        char usage[96];
        if(storage_known)
            snprintf(usage,sizeof usage,"%.2f GB used / %.0f GB maximum",
                (double)storage_bytes/1000000000, (double)MAGNOLIA_CACHE_LIMIT_BYTES/1000000000);
        else snprintf(usage,sizeof usage,"%s",plex_library_active()?"Working…":"Cache usage unavailable");
        text(text_x(8),text_y(21),sw()*84/100,usage,20,Velvet::secondary);
        const char *rows[]={plex_settings.library_cache?"Library Cache  On":"Library Cache  Off",
                            "Refresh Library","Clear Library Cache","Clear Poster Cache"};
        for(int i=0;i<4;++i)
            text(text_x(8),text_y(32+10*i),sw()*84/100,rows[i],23,i==storage_row?Velvet::focus:Velvet::text,i==storage_row);
        if(storage_confirm>=0) {
            text(text_x(8),text_y(77),sw()*84/100,"Clear the selected cache?",22,Velvet::focus,true);
            footer("{X} Confirm   {O} Cancel");
        } else {
            if(storage_failed) text(text_x(8),text_y(77),sw()*84/100,"Storage operation failed",20,Velvet::focus);
            footer("{X} Select   {O} Back");
        }
        return;
    }
    if(settings_open) {
        const auto layout=settings_layout();
        const int left=layout.x(7), right=layout.x(93);
        text(left,layout.y(6),sw()*53/100,"Magnolia",32,Velvet::text,true);
        text(layout.x(68),layout.y(8),right-layout.x(68),"Settings",20,Velvet::secondary,false,true);
        for(int i=0;i<5;++i) {
            const bool active=i==settings_tab;
            const int x=layout.tab_left(i);
            text(x,layout.y(18),layout.tab_width(),settings_tabs[i],19,
                 active?Velvet::focus:Velvet::secondary,active);
            if(active) {
                const int width=ttf_text_width(settings_tabs[i],UIS_TF(19),true);
                drawRect(x,layout.y(24),width<layout.tab_width()?width:layout.tab_width(),
                         UIS_H(3)>1?UIS_H(3):2,Velvet::focus);
            }
        }
        drawRect(left,layout.y(27),right-left,1,Velvet::border);
        const char *names[]={"Audio Bitstream","Auto Frame Rate Switching",
            settings_draft.bitstream?"Audio Output":"PCM Channels","Player Stats",
            "Encode unsupported formats","Encoder Format","Bitrate Mode","Subtitle Size","Subtitle Delay","Subtitle Search Language",
            "Screen Safe Area","Cache and library controls","Change Server","Sign Out","About Magnolia"};
        const char *sizes[]={"Small","Medium","Large"};
        char delay[24], safe_area[24];
        snprintf(delay,sizeof delay,"%+.2f s",settings_draft.subtitle_delay*.25);
        const double inset=settings_draft.safe_area_steps<0?overscan_frac():
            settings_draft.safe_area_steps*OVERSCAN_STEP_FRAC;
        snprintf(safe_area,sizeof safe_area,"%.1f%%",inset*100);
        const char *values[]={settings_draft.bitstream?"On":"Off",settings_draft.auto_24hz?"On":"Off",
            settings_draft.bitstream?(settings_draft.optical?"Optical":"HDMI"):(settings_draft.stereo?"Stereo":"Auto"),
            settings_draft.stats?"On":"Off",
            settings_draft.encode?"On":"Off",settings_draft.dts_encoder?"DTS":"Dolby Digital",bitrate_mode_draft==PLEX_BITRATE_LOW?"Low":
                bitrate_mode_draft==PLEX_BITRATE_UNLIMITED?"Unlimited":"Standard",
            sizes[settings_draft.subtitle_size],delay,plex_subtitle_languages[settings_draft.subtitle_language],
            safe_area,"","","",""};
        const int first=settings_first[settings_tab];
        if(settings_tab==SETTINGS_ACCOUNT) {
            text(left,layout.y(28),right-left,plex_discovery_current_name(),18,Velvet::secondary);
        } else if(settings_tab==SETTINGS_DISPLAY) {
            const bool crt=display_par_num && display_par_den &&
                (uint64_t)display_width*display_par_num*2<(uint64_t)display_height*display_par_den*3;
            text(left,layout.y(28),right-left,crt?"Aspect Ratio  Auto (4:3)":"Aspect Ratio  Auto (16:9)",
                 18,Velvet::secondary);
        }
        int row=0;
        for(int i=first;i<settings_first[settings_tab+1];++i) {
            if(!settings_row_visible(i)) continue;
            const bool active=i==settings_row;
            const int top=layout.row_top(row++), height=layout.row_height();
            const int y=top+(height-(int)UIS_TF(22))/2;
            if(active)
                drawRect(left+UIS_W(4),top+height/5,UIS_W(5)>1?UIS_W(5):2,height*3/5,Velvet::focus);
            text(layout.x(10),y,layout.x(63)-layout.x(10),names[i],22,Velvet::text,active);
            text(layout.x(65),y,layout.x(90)-layout.x(65),values[i],22,
                 active?Velvet::focus:Velvet::secondary,active,true);
        }
        const char *const descriptions[]={
            "Send compatible compressed audio to your receiver.",
            "Match the display refresh rate to the video when supported.",
            "Choose HDMI or Optical for bitstream, or how PCM channels are output.",
            "Show Player Stats at playback start. SELECT toggles them during playback.",
            "Encode eligible multichannel audio for an optical receiver.",
            "Choose the compressed format used for optical encoding.",
            bitrate_mode_draft==PLEX_BITRATE_LOW?"Optimized for slower connections.":
                bitrate_mode_draft==PLEX_BITRATE_UNLIMITED?
                "Removes HTTP bitrate limits. High bitrate media may cause buffering or playback instability.":
                "Recommended balance of quality and playback stability.",
            "Set how large subtitles appear during playback.",
            "Advance or delay subtitles during playback.",
            "Choose the default language for finding new subtitles.",
            "Fit the interface inside your TV’s visible area.",
            "Manage cached library information and artwork.",
            "Return to the list of available Plex servers.",
            "Remove the saved Plex session from this console.",
            "View the application version, credits and licences.",
        };
        static_assert(sizeof descriptions/sizeof *descriptions==sizeof names/sizeof *names,
                      "Settings descriptions must match the existing rows");
        if(!settings_pending() && !settings_signout_confirm) {
            const char *description=descriptions[settings_row];
            if(settings_row==6 && bitrate_mode_draft==PLEX_BITRATE_UNLIMITED) {
                text(left,layout.y(80),right-left,"Removes HTTP bitrate limits.",18,Velvet::secondary);
                text(left,layout.y(86),right-left,"High bitrate media may cause buffering or playback instability.",
                     18,Velvet::secondary);
            } else text(left,layout.y(82),right-left,description,18,Velvet::secondary);
        }
        drawRect(left,layout.y(92),right-left,1,Velvet::border);
        text(layout.x(80),layout.y(95),right-layout.x(80),MAGNOLIA_VERSION,16,
             Velvet::secondary,false,true);
        if(settings_pending()) {
            text(text_x(8),text_y(81),sw()*84/100,
                settings_saved?"Changes pending":"Save failed. Previous settings still active.",20,Velvet::focus);
            if(!settings_saved) {
                const auto error=plex_settings_error();
                char status[70];
                snprintf(status,sizeof status,"Settings %s  E%08X",error.stage?error.stage:"save",error.code);
                text(text_x(8),text_y(86),sw()*84/100,status,20,Velvet::focus);
            }
        }
        if(settings_signout_confirm) {
            text(text_x(8),text_y(82),sw()*84/100,"Sign out of Plex on this console?",22,Velvet::focus,true);
            footer("{X} Sign Out   {O} Cancel",true);
        } else if(settings_tab>=SETTINGS_STORAGE && !settings_dirty)
            footer("{L1} {R1} Tabs   {X} Select   {O} Back",true);
        else footer(settings_pending()?"{L1} {R1} Tabs   {DPAD_LR} Change   {X} Apply   {O} Discard":
            "{L1} {R1} Tabs   {DPAD_LR} Change   {X} Apply   {O} Back",true);
        return;
    }
    if(nav.depth==1) {
        text(text_x(8),text_y(8),sw()*84/100,"Magnolia for PS3",32,Velvet::focus,true);
        for(int i=0;i<home_count;++i) {
            const bool focused=i==home_focus && home_shelf<0;
            const int y=text_y(23+9*i);
            if(focused) {
                drawRect(text_x(7),y-UIS_H(4),sw()*29/100,UIS_H(36),Velvet::selected);
                drawRect(text_x(7),y,UIS_W(4)>1?UIS_W(4):2,UIS_H(28),Velvet::focus);
            }
            text(text_x(9),y,sw()*27/100,home_items[i],21,focused?Velvet::focus:Velvet::text,focused);
        }
        for(int shelf=0;shelf<2;++shelf) {
            const int top=22+shelf*34;
            const int x=text_x(40),w=sw()*54/100;
            text(x,text_y(top),w,shelf?"Recently Added":"Continue Watching",23,Velvet::focus,true);
            const auto &page=home_pages[shelf];
            if(home_error[shelf]!=PLEX_DISC_IO_OK && page.count)
                text(x+w*55/100,text_y(top),w*45/100,"Cached · Retry",15,Velvet::secondary);
            if(!page.count)
                text(x,text_y(top+7),w,!home_loaded[shelf]?"Loading…":
                    home_error[shelf]!=PLEX_DISC_IO_OK?"Unavailable. Select shelf and retry.":
                    shelf?"No recently added items.":"No items in progress.",16,Velvet::secondary);
            for(int j=0;j<page.count && j<3;++j) {
                const auto &item=page.rows[j];
                const bool focused=home_shelf==shelf && home_entry==j;
                const Box box=home_art(shelf,j);
                art_cpu(box,&item,false,false,true);
                border(box,focused);
                if(!shelf) progress_strip(box,item);
                char title[192];
                const int width=sw()*16/100;
                const auto *rest=title_line(item.title,title,sizeof title,width,15);
                text(box.x,box.y+box.h+UIS_H(4),width,title,15,focused?Velvet::focus:Velvet::text);
                if(*rest) text(box.x,box.y+box.h+UIS_H(19),width,rest,15,focused?Velvet::focus:Velvet::text);
            }
        }
        if(home_shelf>=0 && home_entry<home_pages[home_shelf].count) {
            char title[192];
            const int x=text_x(5),width=sw()*90/100;
            const auto *rest=title_line(home_pages[home_shelf].rows[home_entry].title,title,sizeof title,width,19);
            text(x,text_y(89),width,title,19,Velvet::focus,true);
            if(*rest) text(x,text_y(93),width,rest,19,Velvet::focus,true);
        }
        footer(home_shelf>=0?(home_error[home_shelf]!=PLEX_DISC_IO_OK?
                "{X} Retry   {O} Navigation":"{DPAD} Move   {X} Open   {SQUARE} Refresh   {O} Navigation"):
               home_focus==4?"{X} Search   {SQUARE} Alternate keyboard   {O} Servers":
                             "{X} Open   {O} Servers");
        return;
    }
    View &v=view();
    const char *parent=nav.depth>1?views[nav.depth-2]->title:"MAGNOLIA";
    text(text_x(5),text_y(2),sw()*90/100,parent,19,Velvet::secondary);
    if(!detail(v))
        text(text_x(5),text_y(6),sw()*90/100,v.title,32,Velvet::text,true);
    else draw_detail(v);
    if(!detail(v)) draw_grid(v);
}
