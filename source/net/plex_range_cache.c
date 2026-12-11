#include "plex_range_cache.h"
#include <string.h>
#include <unistd.h>
#ifndef __PPU__
#include <time.h>
#endif

#ifdef __PPU__
static void lock(PlexRangeCache *c) { sysMutexLock(c->mutex, 0); }
static void unlock(PlexRangeCache *c) { sysMutexUnlock(c->mutex); }
static void signal_change(PlexRangeCache *c) { sysCondBroadcast(c->cond); }
static void wait_idle(PlexRangeCache *c) { sysCondWait(c->cond, 0); }
static void wait_change(PlexRangeCache *c) { sysCondWait(c->cond, 20000); }
#else
static void lock(PlexRangeCache *c) { pthread_mutex_lock(&c->mutex); }
static void unlock(PlexRangeCache *c) { pthread_mutex_unlock(&c->mutex); }
static void signal_change(PlexRangeCache *c) { pthread_cond_broadcast(&c->cond); }
static void wait_idle(PlexRangeCache *c) { pthread_cond_wait(&c->cond, &c->mutex); }
static void wait_change(PlexRangeCache *c) {
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_nsec += 20000000;
    if(deadline.tv_nsec >= 1000000000) {
        deadline.tv_nsec -= 1000000000;
        ++deadline.tv_sec;
    }
    pthread_cond_timedwait(&c->cond, &c->mutex, &deadline);
}
#endif

static int stopped(const PlexRangeCache *c) {
    return __atomic_load_n(&c->closing, __ATOMIC_ACQUIRE) ||
        (c->cancelled && __atomic_load_n(c->cancelled, __ATOMIC_ACQUIRE));
}

static uint64_t target_end(const PlexRangeCache *c) {
    return c->size - c->cursor <= PART_FORWARD ? c->size : c->cursor + PART_FORWARD;
}

static PartWindow *find(PlexRangeCache *c, uint64_t at, int slots) {
    for(int i = 0; i < slots; ++i) {
        PartWindow *w = &c->windows[i];
        if(at >= w->offset && at - w->offset < w->length) return w;
    }
    return NULL;
}

static uint64_t contiguous_end(PlexRangeCache *c) {
    uint64_t end = c->cursor;
    PartWindow *w;
    while((w = find(c, end, PART_WINDOWS - 1))) end = w->offset + w->length;
    return end;
}

static void publish(PlexRangeCache *c) {
    const uint64_t goal = target_end(c) - c->cursor;
    const uint64_t available = contiguous_end(c) - c->cursor;
    if(available >= goal) __atomic_store_n(&c->prefilled, 1, __ATOMIC_RELEASE);
    if(c->published)
        __atomic_store_n(c->published, (goal << 32) | available, __ATOMIC_RELEASE);
}

// One slot is reserved for 512 KiB sparse reads. Forward slots use a fixed grid
// and protect the windows intersecting the current unread target interval.
static PartWindow *victim(PlexRangeCache *c, const PartWindow *reserved) {
    PartWindow *oldest = NULL, *consumed = NULL;
    const uint64_t end = target_end(c);
    for(int i = 0; i < PART_WINDOWS - 1; ++i) {
        PartWindow *w = &c->windows[i];
        if(w == reserved) continue;
        if(!w->length) return w;
        if(w->offset < end && w->offset + w->length > c->cursor) continue;
        if(w->offset + w->length <= c->cursor && (!consumed || w->used_at < consumed->used_at))
            consumed = w;
        if(!oldest || w->used_at < oldest->used_at) oldest = w;
    }
    return consumed ? consumed : oldest;
}

static void refill(PlexRangeCache *c) {
    size_t span;
    uint64_t offset;
    PartWindow *first, *second;
    lock(c);
    while(!stopped(c)) {
        second = NULL;
        const uint64_t end = target_end(c);
        if(c->sparse_pending) {
            offset = c->demand;
            span = PART_BLOCK;
            first = &c->windows[PART_WINDOWS - 1];
        } else {
            offset = contiguous_end(c);
            if(offset >= end) { wait_idle(c); continue; }
            offset -= offset % PART_WINDOW;
            first = victim(c, NULL);
            if(!first) { c->failed = 1; break; }
            span = PART_WINDOW;
            const uint64_t next = offset + PART_WINDOW;
            if(next < end && !find(c, next, PART_WINDOWS - 1)) {
                second = victim(c, first);
                if(second) span += PART_WINDOW;
            }
        }
        // Destinations are invisible while the callback owns their storage.
        first->length = 0;
        if(second) second->length = 0;
        unlock(c);
        // Only this worker owns the transfer and reserved destinations.
        const int received = c->fill(c->context, first, second, offset, span);
        lock(c);
        if(stopped(c)) break;
        if(!received) { c->failed = 1; break; }
        first->offset = offset;
        first->length = c->size - offset < PART_WINDOW ? c->size - offset : PART_WINDOW;
        if(span == PART_BLOCK && first->length > PART_BLOCK) first->length = PART_BLOCK;
        first->used_at = ++c->touches;
        if(second) {
            second->offset = offset + PART_WINDOW;
            second->length = c->size - second->offset < PART_WINDOW ? c->size - second->offset : PART_WINDOW;
            second->used_at = ++c->touches;
        }
        if(span == PART_BLOCK) c->sparse_pending = 0;
        publish(c);
        signal_change(c);
    }
    if(c->failed && c->published_failure)
        __atomic_store_n(c->published_failure, 1, __ATOMIC_RELEASE);
    signal_change(c);
    unlock(c);
    __atomic_store_n(&c->finished,1,__ATOMIC_RELEASE);
}

#ifdef __PPU__
static void worker(void *context) { refill(context); sysThreadExit(0); }
#else
static void *worker(void *context) { refill(context); return NULL; }
#endif

int plex_range_cache_start(PlexRangeCache *c, uint64_t cursor, uint64_t size,
    const volatile int *cancelled, uint64_t *published, unsigned *published_failure, PlexRangeFill fill, void *context) {
    if(!size || cursor > size) return 0;
    c->cursor = cursor;
    c->size = size;
    c->cancelled = cancelled;
    c->published = published;
    c->published_failure = published_failure;
    c->fill = fill;
    c->context = context;
    // Opening probes use half windows at arbitrary offsets. A fresh grid keeps
    // them from fragmenting the useful streaming reserve.
    for(int i = 0; i < PART_WINDOWS; ++i) c->windows[i].length = 0;
#ifdef __PPU__
    sys_mutex_attr_t mutex_attr = {0};
    sys_cond_attr_t cond_attr = {0};
    sysMutexAttrInitialize(mutex_attr);
    sysCondAttrInitialize(cond_attr);
    if(sysMutexCreate(&c->mutex, &mutex_attr)) return 0;
    if(sysCondCreate(&c->cond, c->mutex, &cond_attr)) {
        sysMutexDestroy(c->mutex);
        return 0;
    }
    publish(c);
    char name[] = "magnolia_range";
    const int rc = sysThreadCreate(&c->worker, worker, c, 1500, 96 * 1024, THREAD_JOINABLE, name);
#else
    if(pthread_mutex_init(&c->mutex, NULL)) return 0;
    if(pthread_cond_init(&c->cond, NULL)) {
        pthread_mutex_destroy(&c->mutex);
        return 0;
    }
    publish(c);
    const int rc = pthread_create(&c->worker, NULL, worker, c);
#endif
    c->started = 1;
    if(rc) {
        // No worker handle was created.
#ifdef __PPU__
        sysCondDestroy(c->cond);
        sysMutexDestroy(c->mutex);
#else
        pthread_cond_destroy(&c->cond);
        pthread_mutex_destroy(&c->mutex);
#endif
        c->started = 0;
        return 0;
    }
    return 1;
}

void plex_range_cache_position(PlexRangeCache *c, uint64_t cursor) {
    lock(c);
    if(cursor > c->size) cursor = c->size;
    if(c->cursor != cursor) {
        c->cursor = cursor;
        publish(c);
        signal_change(c);
    }
    unlock(c);
}

int plex_range_cache_read(PlexRangeCache *c, uint64_t position, uint8_t *out, int count,
    uint64_t *wait_us, uint64_t (*clock_us)(void)) {
    int copied = 0;
    lock(c);
    while(copied < count && position < c->size && !c->failed && !stopped(c)) {
        PartWindow *w = find(c, position, PART_WINDOWS);
        if(!w) {
            // Outside the forward band (e.g. MP4 sample tables), demand gets
            // priority after the current GET and cannot occupy a forward slot.
            if(!c->sparse_pending && (position < c->cursor || position >= target_end(c))) {
                c->sparse_pending = 1;
                c->demand = position - position % PART_BLOCK;
                signal_change(c);
            }
            const uint64_t began=clock_us();
            wait_change(c);
            *wait_us+=clock_us()-began;
            continue;
        }
        const size_t offset = position - w->offset;
        size_t bytes = w->length - offset;
        if(bytes > (size_t)(count - copied)) bytes = count - copied;
        memcpy(out + copied, w->data + offset, bytes);
        w->used_at = ++c->touches;
        copied += (int)bytes;
        position += bytes;
    }
    const int error = c->failed || stopped(c);
    unlock(c);
    return error ? -1 : copied;
}

int plex_range_cache_wait(PlexRangeCache *c) {
    lock(c);
    while(!c->failed && !stopped(c) && contiguous_end(c)<target_end(c)) wait_change(c);
    const int ready=!c->failed && !stopped(c);
    unlock(c);
    return ready;
}

int plex_range_cache_failed(PlexRangeCache *c) {
    lock(c);
    const int failed = c->failed;
    unlock(c);
    return failed;
}

void plex_range_cache_close(PlexRangeCache *c) {
    if(!c->started) return;
    lock(c);
    __atomic_store_n(&c->closing, 1, __ATOMIC_RELEASE);
    signal_change(c);
    unlock(c);
#ifdef __PPU__
    uint64_t status;
    // A failed join cannot grant ownership of the worker's memory.
    if(sysThreadJoin(c->worker, &status)) {
        while(!__atomic_load_n(&c->finished,__ATOMIC_ACQUIRE)) usleep(1000);
    }
    sysCondDestroy(c->cond);
    sysMutexDestroy(c->mutex);
#else
    pthread_join(c->worker, NULL);
    pthread_cond_destroy(&c->cond);
    pthread_mutex_destroy(&c->mutex);
#endif
    c->started = 0;
}
