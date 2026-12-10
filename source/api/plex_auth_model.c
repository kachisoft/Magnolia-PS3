#include "plex_auth_model.h"
#include <limits.h>
#include <stddef.h>
#include <string.h>

void plex_auth_begin(PlexAuthModel *m) {
    memset(m, 0, sizeof(*m));
    m->state = PLEX_AUTH_REQUESTING;
}

void plex_auth_pin(PlexAuthModel *m, uint64_t id, const char *code,
                   unsigned expires_seconds, uint64_t now_ms) {
    if (m->state != PLEX_AUTH_REQUESTING) return;
    size_t n = 0;
    if (code) {
        for (; n < sizeof(m->code) && code[n]; ++n) {
            const char c = code[n];
            if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
                  (c >= 'a' && c <= 'z'))) break;
        }
    }
    if (!id || n < 4 || n >= sizeof(m->code) || code[n] ||
        !expires_seconds || expires_seconds > 86400 ||
        now_ms > UINT64_MAX - (uint64_t)expires_seconds * 1000) {
        m->state = PLEX_AUTH_ERROR;
        return;
    }
    memcpy(m->code, code, n + 1);
    m->pin_id = id;
    m->deadline_ms = now_ms + (uint64_t)expires_seconds * 1000;
    m->state = PLEX_AUTH_WAITING;
}

void plex_auth_tick(PlexAuthModel *m, uint64_t now_ms) {
    if (m->state == PLEX_AUTH_WAITING && now_ms >= m->deadline_ms)
        m->state = PLEX_AUTH_EXPIRED;
}

void plex_auth_poll(PlexAuthModel *m, int transport_ok, int response_valid,
                    int has_token, uint64_t now_ms) {
    plex_auth_tick(m, now_ms);
    if (m->state != PLEX_AUTH_WAITING) return;
    if (!transport_ok) {
        if (++m->consecutive_errors >= 3) m->state = PLEX_AUTH_ERROR;
    } else if (!response_valid) {
        m->state = PLEX_AUTH_ERROR;
    } else {
        m->consecutive_errors = 0;
        if (has_token) m->state = PLEX_AUTH_VERIFYING;
    }
}

void plex_auth_validation_result(PlexAuthModel *m, int status) {
    if (m->state != PLEX_AUTH_VERIFYING) return;
    if (status == 200) m->state = PLEX_AUTH_AUTHORIZED;
    else if (status == 401) m->state = PLEX_AUTH_ERROR;
}

void plex_auth_cancel(PlexAuthModel *m) {
    if (m->state == PLEX_AUTH_REQUESTING || m->state == PLEX_AUTH_WAITING || m->state == PLEX_AUTH_VERIFYING)
        m->state = PLEX_AUTH_CANCELLED;
}
