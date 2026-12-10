#pragma once
#include "native_audio_policy.h"
#include <stdint.h>

// Main thread owns open/close. The decoder owns the packer and the audio
// thread owns DMA writes. Close is called only after both threads join.
bool native_audio_open(NativeAudioPlan plan,bool optical,int source_channels,
                       PlexAudioCodec source=PLEX_CODEC_UNKNOWN);
void native_audio_begin_request(NativeRequest request,NativeAudioPlan plan,PlexAudioCodec codec,int channels,
                                bool retry_pcm=false);
void native_audio_report_pcm_failure(int rc);
const char *native_audio_request_name();
const char *native_audio_fallback_name();
unsigned native_audio_error_code();
bool native_audio_close(void (*pump)()=nullptr);
void native_audio_recover();
bool native_audio_raw();
bool native_audio_encoded();
bool native_audio_core();
bool native_audio_faulted();
void native_audio_report_fault();
bool native_audio_safe();
void native_audio_cleanup_failed();
bool native_audio_write(bool hold);
void native_audio_drain();
void native_audio_poll();
void native_audio_feed(PlexAudioCodec codec,const void *bytes,unsigned size,uint64_t pts,bool valid);
void native_audio_finish();
bool native_audio_pending();
unsigned native_audio_ready_frames();
uint64_t native_audio_clock();
const char *native_audio_route_name();
PlexAudioCodec native_audio_output_codec();
int native_audio_output_channels();
