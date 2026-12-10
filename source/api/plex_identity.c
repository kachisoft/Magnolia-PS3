#include "plex_identity.h"
#include "plex_device_jwt.h"
#include "monocypher.h"
#include <string.h>

void plex_identity_clear(PlexIdentity *identity) {
    if (identity) crypto_wipe(identity, sizeof *identity);
}

int plex_identity_generate(PlexIdentity *identity, PlexRandomBytes random_bytes, void *context) {
    static const char hex[] = "0123456789abcdef";
    uint8_t bytes[48];
    size_t out = 0;
    if (!identity) return 0;
    plex_identity_clear(identity);
    memset(bytes, 0, sizeof bytes);
    if (!random_bytes || random_bytes(context, bytes, sizeof bytes) != 0) {
        crypto_wipe(bytes, sizeof bytes);
        return 0;
    }
    /* UUIDv4 uses only randomness and is independent of the console ID. */
    bytes[6] = (uint8_t)((bytes[6] & 0x0f) | 0x40);
    bytes[8] = (uint8_t)((bytes[8] & 0x3f) | 0x80);
    for (size_t i = 0; i < 16; ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) identity->client_id[out++] = '-';
        identity->client_id[out++] = hex[bytes[i] >> 4];
        identity->client_id[out++] = hex[bytes[i] & 15];
    }
    identity->client_id[out] = 0;
    plex_device_keypair(bytes + 16, identity->secret_key, identity->public_key);
    crypto_wipe(bytes, sizeof bytes);
    return 1;
}
