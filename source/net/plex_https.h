#pragma once
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One request, intended for a worker thread after network initialization.
   No URL/response logging. Caller owns synchronization and cancellation flag. */
/* Call init once before starting any request workers; cleanup after joining them. */
int plex_https_init(void);
void plex_https_cleanup(void);
/* Initialize the flag to zero before starting a worker, then cancel atomically. */
void plex_https_cancel(volatile int *cancelled);

typedef enum {
    PLEX_HTTPS_OK, PLEX_HTTPS_INVALID, PLEX_HTTPS_CANCELLED,
    PLEX_HTTPS_FAILED, PLEX_HTTPS_TOO_LARGE
} PlexHttpsResult;
/* Caller supplies storage and a maximum body length, capped by this limit. */
#define PLEX_HTTPS_MAX_RESPONSE (512U * 1024U)
typedef enum { PLEX_WATCH_LIST, PLEX_WATCH_ADD, PLEX_WATCH_REMOVE } PlexWatchOperation;
int plex_watch_id_valid(const char *id);
PlexHttpsResult plex_https_watchlist(PlexWatchOperation operation,const char *id,int offset,const char *ca,
    const char *client_id,const char *token,volatile int *cancelled,char *response,size_t capacity,
    long *status,size_t *length);
PlexHttpsResult plex_https_account_request(const char *url, const char *ca_file,
    const char *client_id, const char *post_json, const char *plex_token, volatile int *cancelled,
    char *response, size_t response_cap, size_t max_response, long *http_status, size_t *response_len);
PlexHttpsResult plex_https_request(const char *url, const char *ca_file,
    const char *client_id, const char *post_json, const char *plex_token, volatile int *cancelled,
    char *response, size_t response_cap, long *http_status, size_t *response_len);

#ifdef __cplusplus
}
#endif
