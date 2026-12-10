#pragma once
#include <ppu-types.h>
#ifndef __cplusplus
#include <stdbool.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

// LV2's view of the process's main-memory budget (syscall 352).  This is the
// pool malloc grows into, so it is the number that decides whether a decode
// can get its transient buffer.  PSL1GHT has no wrapper for it.
bool meminfo_get(u32 *total_bytes, u32 *avail_bytes);

// Free main memory in KB, or 0 if the syscall fails.  Cheap enough to call
// from a log line.
u32  meminfo_avail_kb(void);

enum PlaybackMemoryPhase {
    PLAY_MEMORY_PERIODIC, PLAY_MEMORY_BEGIN, PLAY_MEMORY_ADAPTER,
    PLAY_MEMORY_RANGE, PLAY_MEMORY_HLS, PLAY_MEMORY_DECODERS,
    PLAY_MEMORY_REOPEN, PLAY_MEMORY_LIBRARY, PLAY_MEMORY_DECODERS_CLOSED
};
void playback_memory_begin(void);
void playback_memory_sample(enum PlaybackMemoryPhase phase);
bool playback_memory_read(u32 *available_kib,u32 *minimum_kib);
u32 playback_memory_total_kib(void);
#ifdef __cplusplus
}
#endif
