#pragma once
#include <stdint.h>
#include "plex_library_transport.h"
#include "plex_play_plan.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef size_t (*PlexMediaWrite)(void *context,const void *bytes,size_t length);
typedef enum { PLEX_HLS_AUDIO_INITIAL, PLEX_HLS_AUDIO_SURROUND, PLEX_HLS_AUDIO_AAC } PlexHlsAudioAttempt;
typedef struct {
    unsigned active_segment, segment, bytes, duration_ms, wait_ms, failures, input_done;
    unsigned segment_sink_ms;
    unsigned media_ms, first_body_ms, request_gap_ms, new_connections;
    unsigned recv_requested_kib, recv_before_kib, recv_after_kib, recv_option_error;
    unsigned range_requests, range_last_ms, range_last_bytes, payload_kbps;
    unsigned read_wait_ms, remux_ms, dispatch_us;
    unsigned callback_count, callback_bytes, callback_max_bytes;
    uint64_t payload_bytes_total;
    unsigned body_entry_ms, body_gap_ms, body_processing_ms;
    unsigned body_active_since_ms, body_callback_seen, body_callback_active;
    unsigned http_input_failed, input_complete, startup_stage;
    /* Owned by the playback worker and its synchronous transport callbacks. */
    unsigned gate_required, gate_ready;
    int (*startup_segment)(int sequence,unsigned media_ms,unsigned body_bytes);
    uint64_t hls_began_ms;
    PlexHlsAudioAttempt hls_audio_attempt;
    uint64_t range_coverage; /* target bytes in high word, validated unread bytes in low word */
    unsigned range_failed;
    uint64_t hls_fill_deadline; /* Owned by the synchronous HLS transfer and its sink. */
    unsigned range_capacity, range_target, range_sparse_requests, range_busy_since_ms;
    uint64_t range_position;
} PlexTransportStats; /* Published by the transfer thread using atomic stores. */
uint64_t plex_media_micros(void);
int plex_media_http_available(const PlexLibraryServer *server);
PlexDiscoveryIO plex_media_prepare_http(PlexLibraryServer *server,const char *ca,volatile int *cancelled);
PlexDiscoveryIO plex_media_http_server_fallback(const PlexLibraryServer *server);
typedef enum {
    PLEX_RANGE_IDENTITY=1, PLEX_RANGE_OPEN, PLEX_RANGE_CONTAINER,
    PLEX_RANGE_TRACKS, PLEX_RANGE_SEEK, PLEX_RANGE_PREFIX, PLEX_RANGE_PREFILL
} PlexRangeStartup;
static inline int plex_media_can_retry_https(PlexDiscoveryIO error) {
    return error!=PLEX_DISC_IO_OK && error!=PLEX_DISC_IO_CANCELLED &&
        error!=PLEX_DISC_IO_TLS && error!=PLEX_DISC_IO_IDENTITY && error!=PLEX_DISC_IO_HTTP_CONSENT;
}
PlexDiscoveryIO plex_media_fetch(const PlexLibraryServer *server,const char *ca,
    volatile int *cancelled,int id,const char *session,PlexPlayPlan *plan,PlexMediaWrite sink,void *context,
    PlexPlayDiagnostic *diag,PlexTransportStats *stats);
typedef struct PlexPartReader PlexPartReader;
uint64_t plex_part_wait_us(const PlexPartReader *reader);
/* The worker owns the reader and keeps server, CA, and cancellation state alive. */
PlexDiscoveryIO plex_part_open(const PlexLibraryServer *server,const char *ca,
    volatile int *cancelled,const char *path,const char *session,PlexMediaScheme scheme,PlexTransportStats *stats,
    PlexPartReader **out,uint64_t *size);
int plex_part_read(void *reader,uint64_t position,uint8_t *out,int size);
PlexDiscoveryIO plex_part_started(PlexPartReader *reader,uint64_t cursor);
void plex_part_position(PlexPartReader *reader,uint64_t cursor);
PlexDiscoveryIO plex_part_error(PlexPartReader *reader);
void plex_part_close(PlexPartReader *reader);
typedef enum { PLEX_TIMELINE_NONE, PLEX_TIMELINE_PLAYING, PLEX_TIMELINE_PAUSED,
               PLEX_TIMELINE_BUFFERING, PLEX_TIMELINE_STOPPED } PlexTimelineState;
PlexDiscoveryIO plex_media_timeline(const PlexLibraryServer *server,const char *ca,int id,
    const char *session,PlexTimelineState state,unsigned position_ms,unsigned duration_ms,
    PlexTimelineTermination *termination);
#ifdef __cplusplus
}
#endif
