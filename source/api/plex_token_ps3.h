#pragma once
#include <stddef.h>
#include "plex_token_store.h"
#ifdef __cplusplus
extern "C" {
#endif
int plex_token_ps3_save(const char *client_id,const char *token);
enum PlexTokenLoadStatus plex_token_ps3_load_status(const char *client_id,char *token,size_t cap);
int plex_token_ps3_load(const char *client_id,char *token,size_t cap);
int plex_token_ps3_remove(void);
#ifdef __cplusplus
}
#endif
