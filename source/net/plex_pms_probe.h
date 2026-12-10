#pragma once
#include "plex_discovery_core.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef enum { PLEX_PROBE_NONE, PLEX_PROBE_ENTERED, PLEX_PROBE_URL_VALID,
 PLEX_PROBE_CURL_INITIALIZED, PLEX_PROBE_OPTIONS_SET, PLEX_PROBE_PERFORM_ENTERED,
 PLEX_PROBE_PERFORM_RETURNED, PLEX_PROBE_HTTP_RECEIVED, PLEX_PROBE_IDENTITY_CHECKED,
 PLEX_PROBE_RESULT, PLEX_PROBE_PROGRESS, PLEX_PROBE_CANCEL_ACK,
 PLEX_PROBE_ROUTE, PLEX_PROBE_SOCKET, PLEX_PROBE_TCP, PLEX_PROBE_TLS,
 PLEX_PROBE_DNS_BLOCKED, PLEX_PROBE_NBIO_SET, PLEX_PROBE_NBIO_FAILED,
 PLEX_PROBE_CLEANUP_START, PLEX_PROBE_CLEANUP_DONE,
 PLEX_PROBE_LIBRARY_IDENTITY, PLEX_PROBE_LIBRARY_REQUEST, PLEX_PROBE_SUBTITLE_SELECT,
 PLEX_PROBE_SUBTITLE_ERROR } PlexProbeEvent;
/* Internal curl resolver callback: ctx is a PlexPmsDnsGuard. */
typedef struct { void *account; int invoked; } PlexPmsDnsGuard;
int plex_pms_dns_guard(void *resolver_state, void *reserved, void *ctx);
/* Performs a token-free TLS-verified identity probe on one discovered origin. */
PlexDiscoveryIO plex_pms_probe(void *ctx,const PlexDiscoveredServer *server,size_t candidate);
#ifdef __cplusplus
}
#endif
