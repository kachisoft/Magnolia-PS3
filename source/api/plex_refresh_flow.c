#include "plex_refresh_flow.h"
#include "plex_auth_json.h"
#include "plex_auth_protocol.h"
#include "plex_device_jwt.h"
#include "monocypher.h"
#include <string.h>
#define CLOCK_MIN 1577836800ULL
#define CLOCK_MAX 4102444800ULL
PlexRefreshResult plex_refresh_run(const PlexIdentity *id, uint64_t now,
    PlexPinRequest request, void *ctx, char *token, size_t cap) {
    char response[16385], nonce[97], jwt[1024], body[1100];
    PlexPollResponse parsed; size_t len=0; long status=0;
    PlexRefreshResult result=PLEX_REFRESH_BAD_RESPONSE;
    if (!token || !cap) return result;
    token[0]=0; memset(&parsed,0,sizeof parsed);
    if (!id || !request) goto done;
    if (now<CLOCK_MIN || now>CLOCK_MAX) { result=PLEX_REFRESH_CLOCK_ERROR; goto done; }
    PlexPinHttpResult rc=request(ctx,"https://clients.plex.tv/api/v2/auth/nonce",id->client_id,NULL,response,sizeof response,&len,&status);
    if (rc==PLEX_PIN_HTTP_CANCELLED) { result=PLEX_REFRESH_CANCELLED; goto done; }
    if (rc!=PLEX_PIN_HTTP_OK) { result=PLEX_REFRESH_NETWORK_ERROR; goto done; }
    if (status!=200 || len>=sizeof response || !plex_auth_parse_nonce(response,len,nonce,sizeof nonce) ||
        !plex_device_jwt(jwt,sizeof jwt,id->secret_key,id->client_id,id->client_id,nonce,now,now+300) ||
        !plex_refresh_request_body(body,sizeof body,jwt)) goto done;
    crypto_wipe(response,sizeof response); len=0; status=0;
    rc=request(ctx,"https://clients.plex.tv/api/v2/auth/token",id->client_id,body,response,sizeof response,&len,&status);
    if (rc==PLEX_PIN_HTTP_CANCELLED) { result=PLEX_REFRESH_CANCELLED; goto done; }
    if (rc!=PLEX_PIN_HTTP_OK) { result=PLEX_REFRESH_NETWORK_ERROR; goto done; }
    if (status!=200 || len>=sizeof response || !plex_auth_parse_refresh(response,len,&parsed)) goto done;
    size_t n=strlen(parsed.token);
    if (n>=cap) goto done;
    memcpy(token,parsed.token,n+1); result=PLEX_REFRESH_OK;
done:
    crypto_wipe(response,sizeof response); crypto_wipe(nonce,sizeof nonce);
    crypto_wipe(jwt,sizeof jwt); crypto_wipe(body,sizeof body); crypto_wipe(&parsed,sizeof parsed);
    return result;
}
