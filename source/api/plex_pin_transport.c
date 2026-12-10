#include "plex_pin_transport.h"
#include "plex_https.h"
PlexPinHttpResult plex_pin_https_request(void *ctx, const char *url, const char *client_id,
    const char *post_json, char *response, size_t cap, size_t *response_len, long *status) {
    PlexPinTransport *transport=(PlexPinTransport *)ctx;
    if (!transport) return PLEX_PIN_HTTP_ERROR;
    PlexHttpsResult r=plex_https_request(url,transport->ca_file,client_id,post_json,NULL,
        transport->cancelled,response,cap,status,response_len);
    if (r==PLEX_HTTPS_CANCELLED) return PLEX_PIN_HTTP_CANCELLED;
    return r==PLEX_HTTPS_OK ? PLEX_PIN_HTTP_OK : PLEX_PIN_HTTP_ERROR;
}
