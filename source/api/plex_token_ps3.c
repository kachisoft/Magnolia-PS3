#include "plex_token_ps3.h"
#include "plex_token_store.h"
#include "magnolia_paths.h"
#include <sys/file.h>
#define TOKEN_DIR MAGNOLIA_AUTH
#define TOKEN_FILE TOKEN_DIR "/token.dat"
int plex_token_ps3_save(const char *id,const char *token) {
    sysLv2FsMkdir(TOKEN_DIR,0700);
    return plex_token_save(TOKEN_FILE,id,token);
}
int plex_token_ps3_load(const char *id,char *token,size_t cap) {
    return plex_token_load(TOKEN_FILE,id,token,cap);
}
enum PlexTokenLoadStatus plex_token_ps3_load_status(const char *id,char *token,size_t cap) {
    return plex_token_load_status(TOKEN_FILE,id,token,cap);
}
int plex_token_ps3_remove(void) { return plex_token_remove(TOKEN_FILE); }
