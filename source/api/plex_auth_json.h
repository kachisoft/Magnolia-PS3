#pragma once
#include <stddef.h>
#include <stdint.h>

#define PLEX_TOKEN_CAP 4097
/* Output tokens are secrets: never log them and wipe after use. */
typedef struct { uint64_t id; char code[65]; } PlexPinResponse;
typedef struct { int pending; char token[PLEX_TOKEN_CAP]; } PlexPollResponse;
int plex_auth_parse_nonce(const char *json, size_t len, char *nonce, size_t cap);
int plex_auth_parse_refresh(const char *json, size_t len, PlexPollResponse *out);
int plex_auth_parse_pin(const char *json, size_t len, PlexPinResponse *out);
int plex_auth_parse_poll(const char *json, size_t len, uint64_t expected_id, PlexPollResponse *out);
/* Accepts only a three-segment compact JWT; this is a format gate, not signature validation. */
int plex_auth_token_is_jwt(const char *token);
/* Validate the complete PMS identity JSON and match the direct container ID. */
int plex_pms_identity_matches(const char *json, size_t len, const char *expected_id);
