#pragma once
#include <stddef.h>
#include <stdint.h>

/* All output buffers are cleared on failure. No bearer token is accepted. */
int plex_refresh_request_body(char *out, size_t cap, const char *device_jwt);
/* strong=0 omits Plex's strong flag and requests its short, TV-friendly PIN. */
int plex_pin_request_body(char *out, size_t cap, const uint8_t public_key[32], const char *client_id, int strong);
int plex_pin_poll_url(char *out, size_t cap, uint64_t pin_id, const char *device_jwt);
int plex_pin_authorization_url(char *out, size_t cap, const char *client_id, const char *code);
