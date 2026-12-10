#pragma once
#include "plex_play_plan.h"
#include "plex_library_transport.h"
struct PlexPlayerChoices {
    const PlexAudioTrack *audio;
    const PlexSubtitleTrack *subtitles;
    int audio_count, subtitle_count, selected_audio, selected_subtitle;
    int audio_id=0, subtitle_index=-2;
    int subtitle_method=0, subtitle_result=-1;
    bool start_paused=false, was_paused=false;
    bool find_subtitles=false;
    bool subtitle_unreadable=false;
    bool subtitle_route_notice=false, audio_route_notice=false;
    bool subtitle_use_range=false;
    bool retry_https=false;
    bool pcm_only=false;
    bool skip_core=false;
    bool transition_in=false, transition_out=false;
    const PlexLibraryServer *server=nullptr;
};
// Returns a requested absolute seek in milliseconds, -2 when input drains
// naturally, or -1 on an ordinary stop. The caller checks transfer success.
int show_plex_player(const char *title,int id,int duration_ms,bool episode,const PlexPlayPlan &plan,
                     const char *subtitle,size_t subtitle_size,bool bitmap,PlexPlayerChoices &choices);
