#pragma once
#include "plex_resources.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Caller allocates all buffers off the PS3 thread stack. The fetch callback is
   responsible for the fixed, authenticated account endpoint. The probe callback
   must validate TLS and server identity and never follow redirects with tokens. */
typedef enum { PLEX_DISC_IO_OK, PLEX_DISC_IO_FAILED, PLEX_DISC_IO_CANCELLED,
               PLEX_DISC_IO_AUTH, PLEX_DISC_IO_TOO_LARGE, PLEX_DISC_IO_UNSUPPORTED,
               PLEX_DISC_IO_SETUP, PLEX_DISC_IO_TLS, PLEX_DISC_IO_TIMEOUT,
               PLEX_DISC_IO_HTTP, PLEX_DISC_IO_IDENTITY, PLEX_DISC_IO_RESPONSE,
               PLEX_DISC_IO_HTTP_CONSENT, PLEX_DISC_IO_HTTP_MEDIA_AUTH } PlexDiscoveryIO;
typedef PlexDiscoveryIO (*PlexDiscoveryFetch)(void *ctx, char *buffer, size_t capacity, size_t *length);
typedef PlexDiscoveryIO (*PlexDiscoveryProbe)(void *ctx, const PlexDiscoveredServer *server, size_t candidate);
typedef enum { PLEX_DISC_OK, PLEX_DISC_NETWORK, PLEX_DISC_CANCELLED, PLEX_DISC_AUTH,
               PLEX_DISC_SIZE, PLEX_DISC_RESPONSE } PlexDiscoveryResult;
typedef struct {
    int online;
    int selected_connection;
    /* First failure on the highest-priority attempted route, or AUTH when
       discovery did not supply credentials for this server. */
    PlexDiscoveryIO failure;
    unsigned attempts;
} PlexDiscoveryStatus;
typedef enum { PLEX_DISC_EVENT_FETCH_START, PLEX_DISC_EVENT_FETCH_DONE,
    PLEX_DISC_EVENT_PARSED, PLEX_DISC_EVENT_PROBE_START, PLEX_DISC_EVENT_PROBE_DONE } PlexDiscoveryEvent;
typedef void (*PlexDiscoveryObserver)(void *ctx, PlexDiscoveryEvent event, unsigned current, unsigned total);
PlexDiscoveryResult plex_discovery_list(PlexResourceList *resources,PlexDiscoveryStatus *statuses,
    size_t status_count,char *buffer,size_t capacity,volatile int *cancelled,
    PlexDiscoveryFetch fetch,void *ctx,PlexDiscoveryObserver observer);
PlexDiscoveryIO plex_discovery_connect(const PlexDiscoveredServer *server,PlexDiscoveryStatus *status,
    volatile int *cancelled,PlexDiscoveryProbe probe,void *ctx,PlexDiscoveryObserver observer);
/* Synchronous core: execute on a worker and serialize access. Caller wipes both
   buffers and parsed data after use. No token is logged or sent by this module. */
PlexDiscoveryResult plex_discovery_run(PlexResourceList *resources, PlexDiscoveryStatus *statuses,
    size_t status_count, char *buffer, size_t capacity, volatile int *cancelled,
    PlexDiscoveryFetch fetch, PlexDiscoveryProbe probe, void *ctx);
PlexDiscoveryResult plex_discovery_run_observed(PlexResourceList *resources, PlexDiscoveryStatus *statuses,
    size_t status_count, char *buffer, size_t capacity, volatile int *cancelled,
    PlexDiscoveryFetch fetch, PlexDiscoveryProbe probe, void *ctx, PlexDiscoveryObserver observer);
#ifdef __cplusplus
}
#endif
