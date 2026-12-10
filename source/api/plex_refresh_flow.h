#pragma once
#include "plex_pin_flow.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { PLEX_REFRESH_OK, PLEX_REFRESH_CLOCK_ERROR, PLEX_REFRESH_NETWORK_ERROR,
               PLEX_REFRESH_BAD_RESPONSE, PLEX_REFRESH_CANCELLED } PlexRefreshResult;
/* Performs up to two requests; call on a worker. Returned token is unvalidated. */
PlexRefreshResult plex_refresh_run(const PlexIdentity *identity, uint64_t unix_seconds,
    PlexPinRequest request, void *ctx, char *token, size_t token_cap);

#ifdef __cplusplus
}
#endif
