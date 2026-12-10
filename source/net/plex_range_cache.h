#pragma once

#include <stddef.h>
#include <stdint.h>
#ifdef __PPU__
#include <lv2/system.h>
#include <sys/mutex.h>
#include <sys/cond.h>
#include <sys/thread.h>
#else
#include <pthread.h>
#endif

#ifndef PLEX_RANGE_WINDOWS
#define PLEX_RANGE_WINDOWS 6
#endif
#if PLEX_RANGE_WINDOWS != 6 && PLEX_RANGE_WINDOWS != 12
#error "Use 6 or 12 Ranges cache windows"
#endif

enum {
    PART_BLOCK = 512 * 1024,
    PART_WINDOW = 2 * PART_BLOCK,
    PART_WINDOWS = PLEX_RANGE_WINDOWS,
    PART_FORWARD = (PART_WINDOWS - 2) * PART_WINDOW
};

typedef struct {
    uint64_t offset, used_at;
    size_t length;
    char data[PART_WINDOW + 1];
} PartWindow;

// The caller supplies both destinations directly to the validated Range download.
typedef int (*PlexRangeFill)(void *, PartWindow *, PartWindow *, uint64_t, size_t);

typedef struct {
    PartWindow windows[PART_WINDOWS];
    uint64_t cursor, size, demand, touches;
    uint64_t *published;
    unsigned *published_failure;
    const volatile int *cancelled;
    volatile int closing;
    int failed, started, sparse_pending, finished, prefilled;
    PlexRangeFill fill;
    void *context;
#ifdef __PPU__
    sys_mutex_t mutex;
    sys_cond_t cond;
    sys_ppu_thread_t worker;
#else
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    pthread_t worker;
#endif
} PlexRangeCache;

#ifdef __cplusplus
extern "C" {
#endif
int plex_range_cache_start(PlexRangeCache *, uint64_t cursor, uint64_t size,
    const volatile int *cancelled, uint64_t *published, unsigned *published_failure, PlexRangeFill, void *);
void plex_range_cache_position(PlexRangeCache *, uint64_t cursor);
int plex_range_cache_read(PlexRangeCache *, uint64_t position, uint8_t *, int, uint64_t *wait_us, uint64_t (*clock_us)(void));
int plex_range_cache_wait(PlexRangeCache *);
int plex_range_cache_failed(PlexRangeCache *);
void plex_range_cache_close(PlexRangeCache *);
#ifdef __cplusplus
}
#endif
