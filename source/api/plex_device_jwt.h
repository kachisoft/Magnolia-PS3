#pragma once
#include <stddef.h>
#include <stdint.h>

/* Pure formatting/signing helpers. Callers must supply an OS-generated seed,
   protect the secret key, validate the clock, and never log a device JWT. */
void plex_device_keypair(const uint8_t seed[32], uint8_t secret[64], uint8_t public_key[32]);
int plex_device_jwk(char *out, size_t cap, const uint8_t public_key[32], const char *kid);
/* nonce may be NULL for PIN polling; refresh JWTs request only username scope. */
int plex_device_jwt(char *out, size_t cap, const uint8_t secret[64],
                    const char *client_id, const char *kid, const char *nonce,
                    uint64_t issued, uint64_t expires);
