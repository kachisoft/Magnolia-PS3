#pragma once
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
#define PLEX_RESOURCES_MAX_SERVERS 32
#define PLEX_RESOURCES_MAX_CONNECTIONS 16
#define PLEX_RESOURCES_MAX_BYTES (512U * 1024U)
typedef struct { char uri[512]; char ipv4[16]; int local, relay, https; } PlexResourceConnection;
typedef struct {
    char name[256], identifier[97], access_token[4097];
    int owned, allows_insecure_media;
    size_t connection_count;
    PlexResourceConnection connections[PLEX_RESOURCES_MAX_CONNECTIONS];
} PlexDiscoveredServer;
typedef struct { size_t count; PlexDiscoveredServer servers[PLEX_RESOURCES_MAX_SERVERS]; } PlexResourceList;
typedef enum { PLEX_RESOURCES_OK, PLEX_RESOURCES_INVALID, PLEX_RESOURCES_LIMIT, PLEX_RESOURCES_DUPLICATE } PlexResourcesResult;
/* Caller owns output and must keep it off the PS3 thread stack. Tokens are secrets.
   Output is cleared on failure; clear it when no longer needed. No pointers alias input. */
PlexResourcesResult plex_resources_parse(const char *json, size_t len, PlexResourceList *out);
void plex_resources_clear(PlexResourceList *out);
#ifdef __cplusplus
}
#endif
