#pragma once
#include "plex_play_plan.h"
#include "plex_settings.h"
#include <stdint.h>

enum class NativeRoute { Pcm, Original, Core, Encode };
struct NativeAudioPlan {
    NativeRoute route;
    PlexAudioCodec codec;
};
enum class NativeRequest { Pcm, Hdmi, Optical };
inline NativeRequest native_audio_request(const PlexSettings &settings) {
    return !settings.bitstream?NativeRequest::Pcm:
        settings.optical?NativeRequest::Optical:NativeRequest::Hdmi;
}

inline bool native_audio_capable(NativeAudioPlan plan,int channels,int availability) {
    const int needed=plan.route==NativeRoute::Encode || (plan.route==NativeRoute::Core && channels>6)?
        6:channels;
    return needed>0 && availability>=needed;
}

enum class NativeCycle { Duplicate, Advance, Invalid };
inline uint64_t native_audio_consumed_stamp(const uint64_t *stamps,unsigned previous) {
    return previous<32?stamps[previous]:0;
}
inline NativeCycle native_audio_cycle(unsigned index,uint64_t cursor,unsigned stride,uint64_t elapsed_us) {
    if(cursor>=32 || (stride!=1 && stride!=4) || cursor%stride || elapsed_us>30000)
        return NativeCycle::Invalid;
    if(cursor==index) return NativeCycle::Duplicate;
    return cursor==((index+stride)&31)?NativeCycle::Advance:NativeCycle::Invalid;
}

inline bool native_audio_submit(bool hold,bool pending,bool burst_in_progress,unsigned silence_offset) {
    return !silence_offset && pending && (!hold || burst_in_progress);
}

struct NativeDrainCycles { unsigned silence, zero; };
inline NativeDrainCycles native_audio_drain_cycles(unsigned blocks,unsigned stride,unsigned burst) {
    if(blocks!=32 || (stride!=1 && stride!=4) || !burst || burst>8) return {};
    const unsigned ring=blocks/stride;
    // Replace every block with complete encoded bursts, then replace those
    // with zeroes and observe the cursor leave the last encoded block.
    return {(ring+burst-1)/burst*burst,ring+1};
}

inline NativeAudioPlan native_audio_policy(bool enabled,bool optical,bool encode,bool dts,
                                           PlexAudioCodec source,bool hd,int channels) {
    if(!enabled) return {NativeRoute::Pcm,PLEX_CODEC_UNKNOWN};
    if(source==PLEX_CODEC_AC3 || (source==PLEX_CODEC_DTS && !hd) ||
       (!optical && source==PLEX_CODEC_EAC3)) return {NativeRoute::Original,source};
    if(optical && source==PLEX_CODEC_DTS && hd) return {NativeRoute::Core,PLEX_CODEC_DTS};
    if(optical && (source==PLEX_CODEC_TRUEHD || source==PLEX_CODEC_EAC3))
        return {NativeRoute::Core,PLEX_CODEC_AC3};
    if(optical && encode && channels>=6)
        return {NativeRoute::Encode,dts?PLEX_CODEC_DTS:PLEX_CODEC_AC3};
    return {NativeRoute::Pcm,PLEX_CODEC_UNKNOWN};
}
