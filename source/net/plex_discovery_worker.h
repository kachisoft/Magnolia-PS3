#pragma once
#include <stddef.h>
#include "plex_library_transport.h"
#ifdef __cplusplus
extern "C" {
#endif
#define PLEX_DISCOVERY_MAX_SERVERS 32
typedef enum { PLEX_DISCOVERY_IDLE, PLEX_DISCOVERY_RUNNING, PLEX_DISCOVERY_READY,
 PLEX_DISCOVERY_CANCELLED, PLEX_DISCOVERY_ERROR, PLEX_DISCOVERY_CANCELLING } PlexDiscoveryState;
typedef enum { PLEX_DISC_STAGE_IDLE, PLEX_DISC_STAGE_CREATE, PLEX_DISC_STAGE_CREATED,
 PLEX_DISC_STAGE_ENTERED, PLEX_DISC_STAGE_STORAGE, PLEX_DISC_STAGE_STORAGE_DONE,
 PLEX_DISC_STAGE_NETWORK, PLEX_DISC_STAGE_TLS, PLEX_DISC_STAGE_FETCH,
 PLEX_DISC_STAGE_FETCH_DONE, PLEX_DISC_STAGE_PARSED, PLEX_DISC_STAGE_PROBE,
 PLEX_DISC_STAGE_PROBE_DONE, PLEX_DISC_STAGE_CLEANUP, PLEX_DISC_STAGE_EXITED,
 PLEX_DISC_STAGE_CREATE_FAILED } PlexDiscoveryStage;
typedef struct {
 char name[256], identifier[97];
 int owned, online, failure;
 unsigned attempts;
} PlexDiscoveryItem;
typedef struct { int state, error, stage, probe_event, probe_code, resolver_async, cancel_ack, probe_route;
 unsigned current, total, servers_found, probe_ticks; size_t count; PlexDiscoveryItem items[PLEX_DISCOVERY_MAX_SERVERS]; } PlexDiscoverySnapshot;
int plex_discovery_start(void);
int plex_discovery_refresh(void);
void plex_discovery_cancel(void);
void plex_discovery_snapshot(PlexDiscoverySnapshot *out);
int plex_discovery_select(size_t index);
int plex_discovery_connect_selected(size_t index);
/* Call on the UI thread only after READY; output contains a secret token. */
int plex_discovery_selected(char *uri, size_t uri_cap, char *token, size_t token_cap);
int plex_discovery_library_server(PlexLibraryServer *out);
const char *plex_discovery_preferred(void);
const char *plex_discovery_current_name(void);
/* UI thread only. Returns zero while active or if reaping failed. */
int plex_discovery_stop(void);
#ifdef __cplusplus
}
#endif
