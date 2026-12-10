#include "plex_auth_protocol.h"
#include "plex_device_jwt.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static int safe_component(const char *s, size_t max, int allow_dot) {
    size_t n=0;
    if (!s) return 0;
    for (; *s; ++s,++n) {
        unsigned char c=(unsigned char)*s;
        if (n>=max || !((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||
                        c=='-'||c=='_'||(allow_dot&&c=='.'))) return 0;
    }
    return n!=0;
}
static int finish(char *out, size_t cap, int n) {
    if (n<0 || (size_t)n>=cap) { out[0]=0; return 0; }
    return 1;
}
int plex_pin_request_body(char *out, size_t cap, const uint8_t public_key[32], const char *client_id, int strong) {
    char jwk[256];
    if (!out || !cap) return 0;
    out[0]=0;
    if (!plex_device_jwk(jwk,sizeof jwk,public_key,client_id)) return 0;
    if (strong != 0 && strong != 1) return 0;
    return finish(out,cap,strong ? snprintf(out,cap,"{\"jwk\":%s,\"strong\":true}",jwk) :
                                  snprintf(out,cap,"{\"jwk\":%s}",jwk));
}
static int valid_jwt(const char *device_jwt) {
    if (!safe_component(device_jwt,1024,1)) return 0;
    const char *a=strchr(device_jwt,'.');
    const char *b=a ? strchr(a+1,'.') : NULL;
    return a && b && a!=device_jwt && b!=a+1 && b[1] && !strchr(b+1,'.');
}
int plex_refresh_request_body(char *out, size_t cap, const char *device_jwt) {
    if (!out || !cap) return 0;
    out[0]=0;
    if (!valid_jwt(device_jwt)) return 0;
    return finish(out,cap,snprintf(out,cap,"{\"jwt\":\"%s\"}",device_jwt));
}
int plex_pin_poll_url(char *out, size_t cap, uint64_t pin_id, const char *device_jwt) {
    if (!out || !cap) return 0;
    out[0]=0;
    if (!pin_id || !valid_jwt(device_jwt)) return 0;
    return finish(out,cap,snprintf(out,cap,"https://clients.plex.tv/api/v2/pins/%" PRIu64 "?deviceJWT=%s",pin_id,device_jwt));
}
int plex_pin_authorization_url(char *out, size_t cap, const char *client_id, const char *code) {
    if (!out || !cap) return 0;
    out[0]=0;
    if (!safe_component(client_id,96,1) || !safe_component(code,64,0) || strlen(code)<4) return 0;
    return finish(out,cap,snprintf(out,cap,"https://app.plex.tv/auth#?clientID=%s&code=%s&context%%5Bdevice%%5D%%5Bproduct%%5D=Magnolia%%20for%%20PS3",client_id,code));
}
