#pragma once
#include "plex_pin_flow.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Caller owns the context for the entire worker lifetime. */
typedef struct { const char *ca_file; volatile int *cancelled; } PlexPinTransport;
PlexPinHttpResult plex_pin_https_request(void *ctx, const char *url, const char *client_id,
    const char *post_json, char *response, size_t cap, size_t *response_len, long *status);
#ifdef __cplusplus
}
#endif
