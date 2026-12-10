#include "plex_token_validation.h"
#include "plex_https.h"
#include "monocypher.h"
PlexTokenStatus plex_token_validate(PlexPinTransport *t, const char *client_id, const char *token) {
    char response[16385]; size_t size=0; long status=0;
    PlexTokenStatus result=PLEX_TOKEN_RETRY;
    if (!t || !token || !*token) return PLEX_TOKEN_INVALID;
    PlexHttpsResult rc=plex_https_request("https://plex.tv/api/v2/user",t->ca_file,client_id,
        NULL,token,t->cancelled,response,sizeof response,&status,&size);
    if (rc==PLEX_HTTPS_CANCELLED) result=PLEX_TOKEN_CANCELLED;
    else if (rc==PLEX_HTTPS_OK && status==200) result=PLEX_TOKEN_VALID;
    else if (rc==PLEX_HTTPS_OK && (status==401 || status==498)) result=PLEX_TOKEN_INVALID;
    crypto_wipe(response,sizeof response);
    return result;
}
