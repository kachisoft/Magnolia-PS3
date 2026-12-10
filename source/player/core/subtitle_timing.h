#pragma once

#include <stdint.h>
#include "../../util/plex_settings.h"

constexpr int64_t SUBTITLE_PTS_PERIOD_US=(int64_t(1)<<33)*100/9;

struct SubtitleTiming {
    uint64_t origin_us,seek_us,last_video_us;
    int64_t part_us;
    bool origin_valid,display_valid;

    int64_t part_position_us(uint64_t pts) const {
        int64_t delta=int64_t(pts)-int64_t(origin_us);
        if(delta>SUBTITLE_PTS_PERIOD_US/2) delta-=SUBTITLE_PTS_PERIOD_US;
        else if(delta<-SUBTITLE_PTS_PERIOD_US/2) delta+=SUBTITLE_PTS_PERIOD_US;
        return int64_t(seek_us)+delta;
    }

    // Missing VDEC timestamps are represented as zero. Keep the last known
    // picture time unless zero belongs to a zero-based or wrapping stream.
    bool observe(uint64_t pts) {
        if(!pts && !(origin_valid && !origin_us && !last_video_us) &&
           !(display_valid && last_video_us>=SUBTITLE_PTS_PERIOD_US-1000000)) return display_valid;
        if(!origin_valid) {
            origin_us=pts;
            origin_valid=true;
        }
        part_us=part_position_us(pts);
        display_valid=true;
        last_video_us=pts;
        return true;
    }

    int64_t lookup_ms(int steps) const {
        const auto us=part_us-int64_t(steps)*SUBTITLE_STEP_MS*1000;
        return us<0?-1:us/1000;
    }
};

// Both HLS audio backends expose stream PTS. Map that clock to media time
// without changing the raw timestamps used by the decoder or A/V sync.
inline uint64_t plex_hls_position_us(const SubtitleTiming &timing,uint64_t pts,bool valid) {
    if(!valid || !timing.origin_valid)
        return timing.display_valid && timing.part_us>=0?(uint64_t)timing.part_us:timing.seek_us;
    const int64_t part=timing.part_position_us(pts);
    return part>0?(uint64_t)part:0;
}

inline int subtitle_adjust_steps(int steps,int delta,bool reset) {
    if(reset) return 0;
    steps+=delta;
    return steps<-SUBTITLE_MAX_STEPS?-SUBTITLE_MAX_STEPS:
        steps>SUBTITLE_MAX_STEPS?SUBTITLE_MAX_STEPS:steps;
}

enum class PlexCircleAction { Ignore, Arm, Stop };
inline PlexCircleAction plex_circle_exit(uint64_t &deadline,uint64_t now,bool pressed,
                                         bool controls_visible,bool consumed) {
    if(consumed || (controls_visible && !pressed) || now>=deadline) deadline=0;
    if(!pressed || consumed) return PlexCircleAction::Ignore;
    if(deadline && !controls_visible) {
        deadline=0;
        return PlexCircleAction::Stop;
    }
    deadline=now+3500000;
    return PlexCircleAction::Arm;
}
