#include "meminfo.h"
#include <ppu-lv2.h>
#include <stdint.h>
#include "magnolia_log.h"
#include "playback_memory_samples.h"

// sys_memory_get_user_memory_size(sys_memory_info_t *)
//   struct { u32 total_user_memory; u32 available_user_memory; }
// Not exposed by PSL1GHT's sys/memory.h, so the syscall is issued directly.
struct lv2_mem_info { u32 total; u32 avail; };

LV2_SYSCALL sys_memory_get_user_memory_size(struct lv2_mem_info *info)
{
    lv2syscall1(352, (u64)(uintptr_t)info);
    return_to_user_prog(s32);
}

bool meminfo_get(u32 *total_bytes, u32 *avail_bytes)
{
    struct lv2_mem_info info = { 0, 0 };
    if (sys_memory_get_user_memory_size(&info) != 0) return false;
    if (total_bytes) *total_bytes = info.total;
    if (avail_bytes) *avail_bytes = info.avail;
    return true;
}

u32 meminfo_avail_kb(void)
{
    u32 avail = 0;
    if (!meminfo_get(NULL, &avail)) return 0;
    return avail / 1024;
}

static PlaybackMemorySamples samples;
static unsigned playback_total;

void playback_memory_begin() {
    samples.reset();
    __atomic_store_n(&playback_total,0,__ATOMIC_RELAXED);
    playback_memory_sample(PLAY_MEMORY_BEGIN);
}

void playback_memory_sample(PlaybackMemoryPhase phase) {
    u32 total=0,available=0;
    const bool valid=meminfo_get(&total,&available);
    if(valid) __atomic_store_n(&playback_total,total/1024,__ATOMIC_RELAXED);
    samples.record(valid,available/1024);
    if(phase!=PLAY_MEMORY_PERIODIC) {
        unsigned latest,minimum;
        const bool current=samples.read(&latest,&minimum);
        magnolia_event(MAG_PLAY_MEMORY,phase,current?(int)latest:-1,minimum==UINT32_MAX?-1:(int)minimum);
    }
}

bool playback_memory_read(u32 *available,u32 *minimum) {
    return samples.read(available,minimum);
}

u32 playback_memory_total_kib() { return __atomic_load_n(&playback_total,__ATOMIC_RELAXED); }
