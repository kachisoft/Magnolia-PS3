#pragma once
#include <stdint.h>

class PlaybackMemorySamples {
    unsigned latest=UINT32_MAX, minimum=UINT32_MAX;
public:
    // Called before creating any worker for this session.
    void reset() {
        __atomic_store_n(&latest,UINT32_MAX,__ATOMIC_RELAXED);
        __atomic_store_n(&minimum,UINT32_MAX,__ATOMIC_RELAXED);
    }

    void record(bool valid,unsigned kib) {
        if(valid) {
            unsigned previous=__atomic_load_n(&minimum,__ATOMIC_RELAXED);
            while(kib<previous && !__atomic_compare_exchange_n(&minimum,&previous,kib,
                false,__ATOMIC_RELAXED,__ATOMIC_RELAXED)) {}
        }
        __atomic_store_n(&latest,valid?kib:UINT32_MAX,__ATOMIC_RELEASE);
    }

    bool read(unsigned *available,unsigned *low) const {
        *available=__atomic_load_n(&latest,__ATOMIC_ACQUIRE);
        *low=__atomic_load_n(&minimum,__ATOMIC_RELAXED);
        return *available!=UINT32_MAX;
    }
};
