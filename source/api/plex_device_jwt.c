#include "plex_device_jwt.h"
#include "monocypher-ed25519.h"
#include "monocypher.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* IDs and nonce are serialized into JSON; reject syntax and control bytes. */
static int safe_id(const char *s) {
    size_t n = 0;
    if (!s) return 0;
    for (; *s; ++s, ++n) {
        unsigned char c = (unsigned char)*s;
        if (n >= 96 || !((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                         (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.')) return 0;
    }
    return n != 0;
}

static int b64url(char *out, size_t cap, const uint8_t *in, size_t n) {
    static const char abc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    size_t need = (n / 3) * 4 + (n % 3 ? n % 3 + 1 : 0), w = 0;
    if (!out || cap <= need) return 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16;
        if (i + 1 < n) v |= (uint32_t)in[i + 1] << 8;
        if (i + 2 < n) v |= in[i + 2];
        out[w++] = abc[(v >> 18) & 63]; out[w++] = abc[(v >> 12) & 63];
        if (i + 1 < n) out[w++] = abc[(v >> 6) & 63];
        if (i + 2 < n) out[w++] = abc[v & 63];
    }
    out[w] = 0;
    return 1;
}

void plex_device_keypair(const uint8_t seed[32], uint8_t secret[64], uint8_t public_key[32]) {
    uint8_t copy[32];
    memcpy(copy, seed, sizeof copy);
    crypto_ed25519_key_pair(secret, public_key, copy);
    crypto_wipe(copy, sizeof copy);
}

int plex_device_jwk(char *out, size_t cap, const uint8_t public_key[32], const char *kid) {
    char x[44];
    if (!out || !cap) return 0;
    out[0] = 0;
    if (!public_key || !safe_id(kid) || !b64url(x, sizeof x, public_key, 32)) return 0;
    int n = snprintf(out, cap, "{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"x\":\"%s\",\"kid\":\"%s\",\"use\":\"sig\",\"alg\":\"EdDSA\"}", x, kid);
    if (n < 0 || (size_t)n >= cap) { out[0] = 0; return 0; }
    return 1;
}

int plex_device_jwt(char *out, size_t cap, const uint8_t secret[64],
                    const char *client_id, const char *kid, const char *nonce,
                    uint64_t issued, uint64_t expires) {
    char header[160], payload[400], h64[220], p64[540], signed_data[770], s64[87];
    uint8_t signature[64];
    int hn, pn, sn, ok = 0;
    if (!out || !cap) return 0;
    out[0] = 0;
    if (!secret || !safe_id(client_id) || !safe_id(kid) || (nonce && !safe_id(nonce)) ||
        !issued || expires <= issued || expires - issued > 3600) return 0;
    hn = snprintf(header, sizeof header, "{\"kid\":\"%s\",\"alg\":\"EdDSA\",\"typ\":\"JWT\"}", kid);
    pn = snprintf(payload, sizeof payload,
                  "{\"aud\":\"plex.tv\",\"iss\":\"%s\",\"iat\":%" PRIu64 ",\"exp\":%" PRIu64 "%s%s%s}",
                  client_id, issued, expires, nonce ? ",\"scope\":\"username\",\"nonce\":\"" : "", nonce ? nonce : "", nonce ? "\"" : "");
    if (hn < 0 || (size_t)hn >= sizeof header || pn < 0 || (size_t)pn >= sizeof payload ||
        !b64url(h64, sizeof h64, (const uint8_t *)header, (size_t)hn) ||
        !b64url(p64, sizeof p64, (const uint8_t *)payload, (size_t)pn)) goto done;
    sn = snprintf(signed_data, sizeof signed_data, "%s.%s", h64, p64);
    if (sn < 0 || (size_t)sn >= sizeof signed_data) goto done;
    crypto_ed25519_sign(signature, secret, (const uint8_t *)signed_data, (size_t)sn);
    if (!b64url(s64, sizeof s64, signature, sizeof signature)) goto done;
    sn = snprintf(out, cap, "%s.%s", signed_data, s64);
    if (sn < 0 || (size_t)sn >= cap) { out[0] = 0; goto done; }
    ok = 1;
done:
    crypto_wipe(signature, sizeof signature);
    crypto_wipe(signed_data, sizeof signed_data);
    return ok;
}
