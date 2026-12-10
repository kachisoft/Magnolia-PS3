#pragma once
#include <stddef.h>
enum PlexTokenLoadStatus {
    PLEX_TOKEN_LOAD_VALID,
    PLEX_TOKEN_LOAD_MISSING,
    PLEX_TOKEN_LOAD_CORRUPT,
    PLEX_TOKEN_LOAD_IO_ERROR,
    PLEX_TOKEN_LOAD_INVALID_ARGUMENT
};
/* Store only a token already validated against Plex. These files are plaintext;
   caller must serialize access and treat the token and temporary buffers as secrets. */
int plex_token_save(const char *path,const char *client_id,const char *token);
enum PlexTokenLoadStatus plex_token_load_status(const char *path,const char *client_id,
                                                char *token,size_t cap);
int plex_token_load(const char *path,const char *client_id,char *token,size_t cap);
/* Returns 1 only when an existing token file was removed successfully. */
int plex_token_remove(const char *path);
