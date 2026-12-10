#include "plex_pin_flow.h"
#include "plex_auth_json.h"
#include "plex_auth_protocol.h"
#include "plex_device_jwt.h"
#include "monocypher.h"
#include <string.h>

#define LOCAL_PIN_TIMEOUT_SECONDS 900
#define VALID_CLOCK_MIN 1577836800ULL
#define VALID_CLOCK_MAX 4102444800ULL

int plex_pin_flow_begin(PlexPinFlow *f, const PlexIdentity *id, uint64_t now,
                        PlexPinRequest request, void *ctx, int strong_pin) {
    char body[512], response[16385];
    size_t len=0; long status=0; int ok=0;
    PlexPinResponse pin;
    if (!f) return 0;
    memset(f,0,sizeof *f);
    plex_auth_begin(&f->model);
    if (!id || !request || !plex_pin_request_body(body,sizeof body,id->public_key,id->client_id,strong_pin)) goto done;
    PlexPinHttpResult rc=request(ctx,"https://clients.plex.tv/api/v2/pins",id->client_id,body,response,sizeof response,&len,&status);
    if (rc==PLEX_PIN_HTTP_CANCELLED) { f->failure=PLEX_PIN_FAILURE_CANCELLED; plex_auth_cancel(&f->model); goto done; }
    if (rc!=PLEX_PIN_HTTP_OK) { f->failure=PLEX_PIN_FAILURE_NETWORK; goto done; }
    if (status==408 || status==502 || status==503 || status==504) {
        f->failure=PLEX_PIN_FAILURE_NETWORK;
        goto done;
    }
    if ((status!=200 && status!=201) || len>=sizeof response ||
        !plex_auth_parse_pin(response,len,&pin) || (!strong_pin && strlen(pin.code)!=4) ||
        !plex_pin_authorization_url(f->authorization_url,sizeof f->authorization_url,id->client_id,pin.code)) {
        f->failure=PLEX_PIN_FAILURE_RESPONSE; goto done;
    }
    plex_auth_pin(&f->model,pin.id,pin.code,LOCAL_PIN_TIMEOUT_SECONDS,now);
    if (f->model.state!=PLEX_AUTH_WAITING) goto done;
    f->identity=id; ok=1;
done:
    crypto_wipe(response,sizeof response);
    if (!ok && f->model.state!=PLEX_AUTH_CANCELLED) f->model.state=PLEX_AUTH_ERROR;
    return ok;
}
int plex_pin_flow_poll(PlexPinFlow *f, uint64_t now, uint64_t unix_seconds,
                       PlexPinRequest request, void *ctx, char *token, size_t cap) {
    char jwt[1024], url[1300], response[16385];
    PlexPollResponse parsed; size_t len=0; long status=0; int ok=0;
    if (!f || !token || !cap) return 0;
    token[0]=0;
    memset(&parsed,0,sizeof parsed);
    plex_auth_tick(&f->model,now);
    if (f->model.state!=PLEX_AUTH_WAITING) goto done;
    if (!f->identity || !request || unix_seconds<VALID_CLOCK_MIN || unix_seconds>VALID_CLOCK_MAX ||
        !plex_device_jwt(jwt,sizeof jwt,f->identity->secret_key,f->identity->client_id,
                         f->identity->client_id,NULL,unix_seconds,unix_seconds+300) ||
        !plex_pin_poll_url(url,sizeof url,f->model.pin_id,jwt)) { f->model.state=PLEX_AUTH_ERROR; goto done; }
    PlexPinHttpResult rc=request(ctx,url,f->identity->client_id,NULL,response,sizeof response,&len,&status);
    if (rc==PLEX_PIN_HTTP_CANCELLED) { f->failure=PLEX_PIN_FAILURE_CANCELLED; plex_auth_cancel(&f->model); goto done; }
    if (rc!=PLEX_PIN_HTTP_OK) { f->failure=PLEX_PIN_FAILURE_NETWORK; plex_auth_poll(&f->model,0,0,0,now); goto done; }
    if (status==404 || status==410) {
        f->failure=PLEX_PIN_FAILURE_EXPIRED;
        f->model.state=PLEX_AUTH_EXPIRED;
        goto done;
    }
    if (status!=200 || len>=sizeof response || !plex_auth_parse_poll(response,len,f->model.pin_id,&parsed)) {
        f->failure=PLEX_PIN_FAILURE_RESPONSE; plex_auth_poll(&f->model,1,0,0,now); goto done;
    }
    f->failure=PLEX_PIN_FAILURE_NONE;
    if (!parsed.pending) {
        size_t n=strlen(parsed.token);
        if (!plex_auth_token_is_jwt(parsed.token) || n>=cap) {
            f->failure=PLEX_PIN_FAILURE_RESPONSE;
            f->model.state=PLEX_AUTH_ERROR;
            goto done;
        }
        memcpy(token,parsed.token,n+1);
    }
    plex_auth_poll(&f->model,1,1,!parsed.pending,now);
    ok=1;
done:
    crypto_wipe(jwt,sizeof jwt); crypto_wipe(url,sizeof url);
    crypto_wipe(response,sizeof response); crypto_wipe(&parsed,sizeof parsed);
    return ok;
}
void plex_pin_flow_cancel(PlexPinFlow *f) { if (f) plex_auth_cancel(&f->model); }
