#pragma once
#include "plex_library.h"
#include "plex_discovery_core.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef enum { PLEX_HTTP_ASK, PLEX_HTTP_ALLOW, PLEX_HTTP_DENY } PlexHttpConsent;
enum { PLEX_DELEGATION_TOKEN_SIZE=47 };

typedef struct {
    PlexResourceConnection connection;
    int allows_insecure_media;
    char identifier[97], token[4097], client_id[37];
    unsigned char cache_scope[32];
    PlexHttpConsent http_consent;
    char http_delegation[PLEX_DELEGATION_TOKEN_SIZE];
} PlexLibraryServer;

/* The caller owns curl/network initialization and the bounded output buffer. */
PlexDiscoveryIO plex_library_fetch(const PlexLibraryServer *server,const char *ca,
    volatile int *cancelled,const PlexLibraryRequest *request,char *body,size_t capacity,
    size_t *length,int *offset,int *total);
PlexDiscoveryIO plex_library_fetch_observed(const PlexLibraryServer *server,const char *ca,
    volatile int *cancelled,const PlexLibraryRequest *request,char *body,size_t capacity,
    size_t *length,int *offset,int *total,void (*trace)(void *,int,int),void *context);

PlexDiscoveryIO plex_art_fetch_reused(void **handle,const PlexLibraryServer *server,const char *ca,
    volatile int *cancelled,const PlexLibraryRequest *request,char *body,size_t capacity,
    size_t *length,int *offset,int *total,void (*trace)(void *,int,int),void *context);
void plex_art_close_handle(void **handle);
#ifdef __cplusplus
}
#endif
