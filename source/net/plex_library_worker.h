#pragma once
#include "plex_library_transport.h"
#include "plex_play_plan.h"
#include <stdint.h>

struct PlexWatchMembership {
    static constexpr unsigned capacity=1024;
    unsigned count;
    uint8_t complete;
    char ids[capacity][25];
};
bool plex_watch_membership_update(PlexWatchMembership &membership,const char *id,bool add);
int plex_watch_membership_find(const PlexWatchMembership &membership,const char *id);
struct PlexLibraryResult {
    unsigned generation;
    PlexLibraryKind kind;
    PlexDiscoveryIO error;
    char watch_id[25];
    PlexWatchMembership membership;
    PlexLibraryPage page;
    int part_count;
    bool cached_detail;
    PlexVersion parts[PLEX_MAX_MEDIA_PARTS];
    uint64_t cache_bytes;
    int match_count;
    size_t subtitle_size;
    int subtitle_http;
    PlexSubtitleMatch matches[PLEX_SUBTITLE_MATCHES];
    const char *subtitle;
};

struct PlexArtworkResult {
    unsigned generation;
    PlexDiscoveryIO error;
    PlexLibraryRequest request;
    int width, height;
    const uint32_t *pixels;
};
bool plex_artwork_start(const PlexLibraryServer &server,const PlexLibraryRequest &request,unsigned generation);
void plex_artwork_cancel();
bool plex_artwork_active();
// Pixels remain valid until the next artwork submission or explicit release.
const PlexArtworkResult *plex_artwork_poll();
void plex_artwork_release();
const PlexWatchMembership *plex_library_watch_preview(unsigned generation);

/* UI thread owns submission and reaping. Result stays valid until next start. */
bool plex_library_start(const PlexLibraryServer &server,const PlexLibraryRequest &request,unsigned generation,
                        bool use_metadata_cache = false);
void plex_library_cancel();
bool plex_library_active();
const PlexLibraryResult *plex_library_poll();
// Transfers a reaped bitmap result to the UI. The caller owns it with free().
char *plex_library_take_bitmap(const PlexLibraryResult *ready);
// Valid until the next start. Publication is independent of network completion.
const PlexLibraryPage *plex_library_take_cached(unsigned generation,PlexLibraryKind *kind=nullptr);
