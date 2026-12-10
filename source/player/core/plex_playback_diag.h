#pragma once
#include <stdint.h>

// Pure scheduling helper for one-second playback snapshots. Starvation and
// automatic rebuffer transitions bypass the periodic interval immediately.
struct PlexPlaybackDiagSchedule {
    uint32_t last_ms=0;
    bool initialized=false, was_starved=false, was_buffering=false;

    bool due(uint32_t now_ms,bool starved,bool buffering,bool force=false) {
        const bool transition=initialized &&
            (starved!=was_starved || buffering!=was_buffering);
        const bool emit=force || !initialized || transition ||
            (uint32_t)(now_ms-last_ms)>=1000u;
        if(emit) {
            initialized=true;
            last_ms=now_ms;
            was_starved=starved;
            was_buffering=buffering;
        }
        return emit;
    }
};

enum PlexPlaybackRouteCode {
    PLEX_ROUTE_UNKNOWN=0,
    PLEX_ROUTE_RANGE=2, PLEX_ROUTE_HLS=3
};
