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

struct PlexBufferStatus {
    unsigned capacity, available, target;

    static PlexBufferStatus range(unsigned capacity,unsigned target,uint64_t coverage) {
        const unsigned available=(uint32_t)coverage;
        return {capacity,capacity && available<=capacity?available:0,target};
    }
    static PlexBufferStatus hls(unsigned capacity,unsigned usable,unsigned readable) {
        return {capacity,readable<=usable?readable:0,usable};
    }
    unsigned percent() const {
        return !target?0:available>=target?100:(unsigned)((uint64_t)available*100/target);
    }
    double seconds(double mbps) const {
        return mbps>0 ? available*0.000008/mbps : 0;
    }
};

// Estimate transferred container bytes per second of media time, rather
// than callback throughput or TS bytes after remuxing. Average over four
// seconds so read-ahead bursts do not dominate the estimate.
struct PlexRangeRate {
    uint64_t position=0, media_ms=0;
    double mbps=0;
    bool sampling=false;

    void sample(uint64_t cursor,uint64_t time_ms,bool playing) {
        if(!playing) {
            sampling=false;
            return;
        }
        if(sampling && (cursor<position || time_ms<media_ms)) {
            sampling=false;
            mbps=0;
        }
        if(!sampling || time_ms-media_ms>=4000) {
            if(sampling) {
                const double rate=(cursor-position)*0.008/(time_ms-media_ms);
                if(rate>0) mbps=rate;
            }
            position=cursor;
            media_ms=time_ms;
            sampling=true;
        }
    }
};
