#pragma once
#include "plex_discovery_core.h"
#include "plex_identity.h"
#include "plex_auth_json.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Worker-owned context; clear after the worker has finished. */
typedef struct {
    PlexIdentity identity;
    char token[PLEX_TOKEN_CAP];
    const char *ca_file;
    volatile int *cancelled;
    /* Optional, worker-owned, non-sensitive probe progress callback. */
    void (*probe_diagnostic)(void *context, int event, int code);
    void *probe_diagnostic_context;
    int probe_socket_error;
    const char *subtitle_client_id; /* Borrowed for the subtitle-only PMS request. */
    const char *subtitle_session;
} PlexDiscoveryAccount;
int plex_discovery_account_load(PlexDiscoveryAccount *account, const char *ca_file, volatile int *cancelled);
PlexDiscoveryIO plex_discovery_account_fetch(void *ctx, char *buffer, size_t capacity, size_t *length);
void plex_discovery_account_clear(PlexDiscoveryAccount *account);
#ifdef __cplusplus
}
#endif
