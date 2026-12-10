#pragma once
#include "plex_auth_model.h"
#include "plex_identity.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { PLEX_PIN_HTTP_OK, PLEX_PIN_HTTP_ERROR, PLEX_PIN_HTTP_CANCELLED } PlexPinHttpResult;
typedef enum { PLEX_PIN_FAILURE_NONE, PLEX_PIN_FAILURE_NETWORK, PLEX_PIN_FAILURE_RESPONSE,
               PLEX_PIN_FAILURE_CANCELLED, PLEX_PIN_FAILURE_EXPIRED } PlexPinFailure;
typedef PlexPinHttpResult (*PlexPinRequest)(void *ctx, const char *url, const char *client_id,
    const char *post_json, char *response, size_t cap, size_t *response_len, long *status);
typedef struct {
    PlexAuthModel model;
    const PlexIdentity *identity;
    char authorization_url[512];
    PlexPinFailure failure;
} PlexPinFlow;
/* These calls perform at most one request and belong on a worker, not the UI thread.
   The caller serializes access, supplies a checked clock, and owns token storage. */
int plex_pin_flow_begin(PlexPinFlow *flow, const PlexIdentity *identity, uint64_t monotonic_ms,
                        PlexPinRequest request, void *ctx, int strong_pin);
int plex_pin_flow_poll(PlexPinFlow *flow, uint64_t monotonic_ms, uint64_t unix_seconds,
                       PlexPinRequest request, void *ctx, char *token, size_t token_cap);
void plex_pin_flow_cancel(PlexPinFlow *flow);

#ifdef __cplusplus
}
#endif
