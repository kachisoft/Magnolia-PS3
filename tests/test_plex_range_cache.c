#include "plex_range_cache.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    PlexRangeCache *cache;
    volatile int cancel;
    uint64_t coverage, size;
    unsigned requests, pairs, sparse, entered, failed;
    int hold, fail;
} Fixture;

static uint64_t now_us(void) {
    struct timespec t;
    assert(clock_gettime(CLOCK_MONOTONIC, &t) == 0);
    return (uint64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static int fill(void *ctx, PartWindow *first, PartWindow *second, uint64_t offset, size_t span) {
    Fixture *f = ctx;
    assert(span == PART_BLOCK || span == PART_WINDOW || span == 2 * PART_WINDOW);
    assert(offset < f->size && (!second || (second != first && span == 2 * PART_WINDOW)));
    ++f->requests;
    if(second) ++f->pairs;
    if(span == PART_BLOCK) ++f->sparse;
    // Simulate bytes arriving before the HTTP response is validated.
    memset(first->data, (int)(offset / PART_BLOCK), PART_WINDOW);
    if(second) memset(second->data, (int)((offset + PART_WINDOW) / PART_BLOCK), PART_WINDOW);
    __atomic_store_n(&f->entered, 1, __ATOMIC_RELEASE);
    while(__atomic_load_n(&f->hold, __ATOMIC_ACQUIRE)) {
        if(__atomic_load_n(&f->cancel, __ATOMIC_ACQUIRE) ||
           __atomic_load_n(&f->cache->closing, __ATOMIC_ACQUIRE)) return 0;
        usleep(1000);
    }
    return !f->fail;
}

static void start(Fixture *f, uint64_t cursor, uint64_t size) {
    f->cache = calloc(1, sizeof *f->cache);
    assert(f->cache);
    f->size = size;
    assert(plex_range_cache_start(f->cache, cursor, size, &f->cancel, &f->coverage, &f->failed, fill, f));
}

static uint64_t snapshot(const Fixture *f) { return __atomic_load_n(&f->coverage, __ATOMIC_ACQUIRE); }

static void close_cache(Fixture *f) {
    plex_range_cache_close(f->cache);
    free(f->cache);
}

static void read_byte(Fixture *f, uint64_t position, unsigned expected) {
    uint8_t byte = 0xff;
    uint64_t waited = 0;
    assert(plex_range_cache_read(f->cache, position, &byte, 1, &waited, now_us) == 1);
    assert(byte == expected);
}

static void forward_and_sparse(void) {
    Fixture f = {.hold=1};
    const uint64_t start_at = PART_WINDOW/4;
    start(&f, start_at, 32 * PART_WINDOW);
    while(!__atomic_load_n(&f.entered, __ATOMIC_ACQUIRE)) usleep(1000);
    assert((uint32_t)snapshot(&f) == 0);
    assert(snapshot(&f) >> 32 == PART_FORWARD);
    __atomic_store_n(&f.hold, 0, __ATOMIC_RELEASE);
    // No consumer calls are needed to chain enough GETs to fill the target.
    assert(plex_range_cache_wait(f.cache));
    const uint64_t before = snapshot(&f);
    assert((uint32_t)before == PART_FORWARD + PART_WINDOW - start_at);

    // Non-media table reads don't move the cursor or evict the reserve.
    read_byte(&f, 20 * PART_WINDOW, 40);
    read_byte(&f, 21 * PART_WINDOW + PART_BLOCK, 43);
    assert(snapshot(&f) == before);
    read_byte(&f, PART_FORWARD + 12, 2 * (PART_WINDOWS - 2));

    // Move the cursor while idle, then simulate downstream backpressure by
    // issuing no subsequent reads. Refill must replace the consumed slots.
    plex_range_cache_position(f.cache, 2 * PART_WINDOW + start_at);
    assert(plex_range_cache_wait(f.cache));
    assert(snapshot(&f) == before);
    read_byte(&f, PART_FORWARD + 2 * PART_WINDOW + 12, 2 * PART_WINDOWS);
    close_cache(&f);
    assert(f.pairs >= 2 && f.sparse == 2);
}

static void reanchor_during_fill(void) {
    Fixture f = {.hold=1};
    const uint64_t cursor=20 * PART_WINDOW + 17;
    start(&f, 0, 40 * PART_WINDOW);
    while(!__atomic_load_n(&f.entered, __ATOMIC_ACQUIRE)) usleep(1000);
    plex_range_cache_position(f.cache, cursor);
    assert((uint32_t)snapshot(&f) == 0);
    __atomic_store_n(&f.hold, 0, __ATOMIC_RELEASE);
    assert(plex_range_cache_wait(f.cache));
    read_byte(&f, cursor, 40);
    read_byte(&f, cursor + PART_FORWARD - 1, 40 + 2 * (PART_WINDOWS - 2));
    close_cache(&f);
}

static void eof_failure_and_cancel(void) {
    Fixture f = {0};
    start(&f, PART_WINDOW, PART_WINDOW + 123);
    assert(plex_range_cache_wait(f.cache));
    assert(snapshot(&f) == ((uint64_t)123 << 32 | 123));
    uint8_t buf[8];
    uint64_t waited=0;
    assert(plex_range_cache_read(f.cache, f.size-3, buf, sizeof buf, &waited, now_us)==3);
    plex_range_cache_position(f.cache, f.size);
    assert(plex_range_cache_wait(f.cache) && !snapshot(&f));
    close_cache(&f);

    f=(Fixture){.fail=1};
    start(&f, 0, 20 * PART_WINDOW);
    assert(!plex_range_cache_wait(f.cache));
    assert(plex_range_cache_failed(f.cache) && !(uint32_t)snapshot(&f));
    assert(__atomic_load_n(&f.failed, __ATOMIC_ACQUIRE));
    close_cache(&f);

    f=(Fixture){.hold=1};
    start(&f, 0, 20 * PART_WINDOW);
    while(!__atomic_load_n(&f.entered, __ATOMIC_ACQUIRE)) usleep(1000);
    __atomic_store_n(&f.cancel, 1, __ATOMIC_RELEASE);
    assert(!plex_range_cache_wait(f.cache));
    assert(plex_range_cache_read(f.cache, 0, buf, sizeof buf, &waited, now_us)<0);
    close_cache(&f);
}

int main(void) {
    alarm(10);
    forward_and_sparse();
    reanchor_during_fill();
    eof_failure_and_cancel();
    printf("Ranges cache (%d windows): forward refill, sparse isolation, EOF, validation and cancellation passed\n",
           PART_WINDOWS);
    return 0;
}
