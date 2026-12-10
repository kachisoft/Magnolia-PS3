#pragma once
#include <stdint.h>

struct PlexRebuffer {
    uint64_t dry_since=0, holding_since=0, retry_at=0;

    bool holding() const { return holding_since!=0; }
    // The full adapter can be moving data into an empty decode ring.
    // Relax the reserve only when backpressure prevents any further fill.
    static unsigned recovery_reserve(unsigned target,unsigned buffered,
                                     bool adapter_full,bool downstream_full) {
        return adapter_full && downstream_full && buffered<target?buffered:target;
    }
    // Returns true for the duration of an automatic pause. A full TS queue
    // with few pictures points downstream, so it never triggers this pause.
    bool update(uint64_t now,bool playing,bool ended,unsigned buffered,unsigned reserve,int pictures,
                bool pcm_ready=true,bool producer_ready=true) {
        if(holding()) {
            // Time alone cannot replenish the input. Once compressed data is ready,
            // allow the downstream queues to make progress even on sparse audio.
            if(!ended && (buffered<reserve || !producer_ready ||
                (now-holding_since<3000000 && (pictures<2 || !pcm_ready)))) return true;
            holding_since=0;
            retry_at=now+1000000;
        }
        if(!playing || ended || now<retry_at || buffered>=64*1024 || pictures>1) {
            dry_since=0;
            return false;
        }
        if(!dry_since) dry_since=now;
        if(now-dry_since<200000) return false;
        holding_since=now;
        dry_since=0;
        return true;
    }
    void manual_pause(uint64_t now) {
        holding_since=dry_since=0;
        retry_at=now+5000000;
    }
};
