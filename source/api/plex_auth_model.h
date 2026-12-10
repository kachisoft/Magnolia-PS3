#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Transport-independent PIN lifecycle. This does not perform authentication. */
typedef enum {
    PLEX_AUTH_IDLE, PLEX_AUTH_REQUESTING, PLEX_AUTH_WAITING, PLEX_AUTH_VERIFYING,
    PLEX_AUTH_AUTHORIZED, PLEX_AUTH_EXPIRED, PLEX_AUTH_CANCELLED,
    PLEX_AUTH_ERROR
} PlexAuthState;

typedef struct {
    PlexAuthState state;
    uint64_t deadline_ms;
    uint64_t pin_id;
    char code[65]; /* supports Plex strong PINs as well as short codes */
    unsigned consecutive_errors;
} PlexAuthModel;

void plex_auth_begin(PlexAuthModel *m);
void plex_auth_pin(PlexAuthModel *m, uint64_t id, const char *code,
                   unsigned expires_seconds, uint64_t now_ms);
void plex_auth_poll(PlexAuthModel *m, int transport_ok, int response_valid,
                    int has_token, uint64_t now_ms);
/* A successful PIN only enters VERIFYING. 200 validates; 401 rejects. */
void plex_auth_validation_result(PlexAuthModel *m, int http_status);
void plex_auth_tick(PlexAuthModel *m, uint64_t now_ms);
void plex_auth_cancel(PlexAuthModel *m);

#ifdef __cplusplus
}
#endif
