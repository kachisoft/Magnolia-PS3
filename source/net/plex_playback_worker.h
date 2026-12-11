#pragma once
#include "plex_playback_transport.h"
#include "plex_playback.h"
#include <stdint.h>

enum { PLEX_STREAM_HANDLE=0x20000000 };
bool plex_play_start(const PlexLibraryServer &server,int rating_key,const PlexPlayPlan &plan,
                     unsigned duration_ms=0,const PlexPlayPlan *https_fallback=nullptr,
                     uint64_t resumed_hls_budget=0);
uint64_t plex_play_hls_budget_after_reap();
void plex_play_timeline(PlexTimelineState state,unsigned position_ms);
bool plex_play_terminated();
const char *plex_play_termination_text();
void plex_play_cancel();
void plex_play_stats_begin(); // UI thread, before the first transport of a movie
void plex_play_mark_presenting();
unsigned plex_play_session_underruns();
bool plex_play_active();
uint64_t plex_play_range_coverage();
bool plex_play_ready();
int plex_play_startup_stage();
// Call after acquiring readiness. Negotiation may have selected stereo AAC.
PlexPlayPlan plex_play_accepted_plan();
PlexTsAudio plex_play_delivered_audio();
bool plex_play_input_ended();
bool plex_play_input_complete();
bool plex_play_http_failed();
bool plex_play_starved();
unsigned plex_play_buffered();
unsigned plex_play_capacity();
bool plex_play_reap();
PlexDiscoveryIO plex_play_result();
PlexPlayDiagnostic plex_play_diagnostic();
bool plex_play_readable();
int plex_play_read(uint8_t *output,int count);
/* Decoder only. Returns packet count, 0 for temporary underflow, -1 at end. */
int plex_play_read_packets(uint8_t *output,unsigned max_packets);
struct PlexPlaybackStats {
    PlexTransportStats transport;
    unsigned buffered, blocked_ms, read_bytes, underruns;
    unsigned route, fallback_stage, fallback_result;
    bool starved;
    const char *source_audio;
    const char *target_audio;
    int source_channels, target_channels;
    bool copy_audio;
    PlexPlanMode mode;
    bool range;
    PlexMediaScheme media_scheme;
    int media_ceiling_kbps, video_target_kbps;
};
PlexPlaybackStats plex_play_stats();
