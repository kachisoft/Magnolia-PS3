#pragma once
#include "plex_pin_transport.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { PLEX_TOKEN_VALID, PLEX_TOKEN_INVALID, PLEX_TOKEN_RETRY, PLEX_TOKEN_CANCELLED } PlexTokenStatus;
/* One bounded HTTPS request; call on a worker. Does not log tokens or user data. */
PlexTokenStatus plex_token_validate(PlexPinTransport *transport, const char *client_id, const char *token);

#ifdef __cplusplus
}
#endif
