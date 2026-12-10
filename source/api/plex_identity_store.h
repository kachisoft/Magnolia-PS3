#pragma once
#include "plex_identity.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Returns 1 on success, 0 on any storage or RNG error. A corrupt existing
   record is never overwritten. Call only from one worker at a time. */
int plex_identity_load_or_create(const char *path, PlexIdentity *identity,
                                 PlexRandomBytes random_bytes, void *context);
/* The target adapter uses the isolated, persistent application directory. */
int plex_identity_ps3_load_or_create(PlexIdentity *identity);

#ifdef __cplusplus
}
#endif
