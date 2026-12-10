#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char client_id[37];
    uint8_t public_key[32];
    uint8_t secret_key[64];
} PlexIdentity;

/* The RNG callback must return 0 only when every byte was securely filled. */
typedef int (*PlexRandomBytes)(void *context, uint8_t *out, size_t size);
int plex_identity_generate(PlexIdentity *identity, PlexRandomBytes random_bytes, void *context);
void plex_identity_clear(PlexIdentity *identity);

#ifdef __cplusplus
}
#endif
