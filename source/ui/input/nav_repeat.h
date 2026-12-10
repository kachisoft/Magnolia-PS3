#pragma once
#include <stdint.h>

struct NavRepeat {
    uint64_t next=0;
    bool active=false;

    // Return 1 for a fresh press and 2 for a later repeat.
    int tick(bool held,uint64_t now,uint64_t delay,uint64_t interval) {
        if(!held) { active=false; return 0; }
        if(!active) {
            active=true;
            next=now+delay;
            return 1;
        }
        if(now<next) return 0;
        next=now+interval;
        return 2;
    }
};
