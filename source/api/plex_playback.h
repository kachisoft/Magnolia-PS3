#pragma once
#include <stddef.h>
#include <stdint.h>
#include "plex_play_plan.h"
#ifdef __cplusplus
extern "C" {
#endif
#define PLEX_TS_PACKET 188
#define PLEX_STREAM_CAP (1024u*1024u)
#define PLEX_HLS_ALLOC (12u*1024u*1024u)
#define PLEX_HLS_TARGET (PLEX_HLS_ALLOC/PLEX_TS_PACKET*PLEX_TS_PACKET)
#define PLEX_HLS_REFILL_MS 120000u
#define PLEX_TS_PREFIX (512u*1024u)
typedef struct {
    unsigned read_pos, write_pos;
    unsigned char *bytes;
    size_t capacity;
} PlexStreamRing;
/* Configure and release only while there is no consumer or producer. */
int plex_ring_allocate(PlexStreamRing *ring,size_t allocation,size_t capacity);
void plex_ring_reset(PlexStreamRing *ring);
void plex_ring_release(PlexStreamRing *ring);
size_t plex_ring_capacity(const PlexStreamRing *ring);
size_t plex_ring_size(const PlexStreamRing *ring);
size_t plex_ring_put(PlexStreamRing *ring,const void *data,size_t size);
int plex_ring_get(PlexStreamRing *ring,void *out,size_t size);
/* Copy up to max_packets complete TS packets, leaving partial input queued. */
size_t plex_ring_get_packets(PlexStreamRing *ring,void *out,size_t max_packets);
/* Keep the baseline allocation on low or unknown memory. */
enum { PLEX_DECODE_RESERVE = 4*1024*1024 };
int plex_ts_compatible(const unsigned char *body,size_t size,const PlexPlayPlan *plan);
enum { PLEX_TS_TABLES=1, PLEX_TS_SPS=2, PLEX_TS_PPS=4, PLEX_TS_PICTURE=8, PLEX_TS_AUDIO=16,
       PLEX_TS_DTS_CORE=32, PLEX_TS_DTS_EXT=64, PLEX_TS_DTS_XLL=128, PLEX_TS_LOSSLESS=256,
       PLEX_TS_DTS_CORE_READY=512 };
typedef struct {
    PlexAudioCodec codec;
    int channels, lossless;
    uint64_t video_pts_us;
    int has_video_pts;
    unsigned probe_flags;
} PlexTsAudio;
int plex_ts_inspect(const unsigned char *body,size_t size,const PlexPlayPlan *plan,PlexTsAudio *audio);
#ifdef __cplusplus
}
#endif
