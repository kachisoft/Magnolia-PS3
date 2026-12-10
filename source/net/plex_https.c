#include "plex_https.h"
#include <curl/curl.h>
#include <stdio.h>
#include <string.h>
#include "monocypher.h"

int plex_https_init(void) { return curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK; }
void plex_https_cleanup(void) { curl_global_cleanup(); }
void plex_https_cancel(volatile int *cancelled) { if (cancelled) __atomic_store_n(cancelled, 1, __ATOMIC_RELEASE); }
static int is_cancelled(volatile int *cancelled) { return cancelled && __atomic_load_n(cancelled, __ATOMIC_ACQUIRE); }

#define MAX_BODY 16384
#define MAX_POST 8192

typedef struct { char *data; size_t cap, used, max; int overflow; } Buffer;
static size_t collect(char *data, size_t size, size_t count, void *ctx) {
    Buffer *b = (Buffer *)ctx;
    if (size && count > (size_t)-1 / size) { b->overflow = 1; return 0; }
    size_t n = size * count;
    if (n > b->cap - 1 - b->used || n > b->max - b->used) { b->overflow = 1; return 0; }
    memcpy(b->data + b->used, data, n); b->used += n; b->data[b->used] = 0;
    return n;
}
static int progress(void *ctx, curl_off_t a, curl_off_t b, curl_off_t c, curl_off_t d) {
    volatile int *cancelled = (volatile int *)ctx;
    (void)a; (void)b; (void)c; (void)d;
    return is_cancelled(cancelled);
}
static int valid_id(const char *s) {
    size_t n = 0;
    if (!s) return 0;
    for (; *s; ++s, ++n) {
        unsigned char c = (unsigned char)*s;
        if (n >= 96 || !((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                         (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.')) return 0;
    }
    return n != 0;
}
static int valid_token(const char *s) {
    size_t n=0; if (!s) return 1;
    for (; *s; ++s,++n) {
        unsigned char c=(unsigned char)*s;
        if (n>=4096 || !((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'||c=='_'||c=='.')) return 0;
    }
    return n!=0;
}
static int allowed_url(const char *url) {
    const char *path;
    if (!url) return 0;
    if (!strncmp(url, "https://clients.plex.tv/", 24)) path = url + 24;
    else if (!strncmp(url, "https://plex.tv/", 16)) path = url + 16;
#ifdef PLEX_HTTPS_TEST
    else if (!strncmp(url, "https://localhost:", 18)) {
        path = url + 18;
        while (*path >= '0' && *path <= '9') ++path;
        if (*path++ != '/') return 0;
    }
#endif
    else return 0;
    if (strncmp(path, "api/v2/", 7)) return 0;
    for (const unsigned char *p = (const unsigned char *)path; *p; ++p)
        if (*p <= 0x20 || *p >= 0x7f || *p == '#' || *p == '\\') return 0;
    return 1;
}
static PlexHttpsResult request(const char *url, const char *ca_file,
    const char *client_id, const char *post_json, const char *plex_token, volatile int *cancelled,
    char *response, size_t response_cap, size_t max_response, long *http_status, size_t *response_len,
    int watch,int put) {
    CURL *curl = NULL; struct curl_slist *headers = NULL, *next;
    PlexHttpsResult result = PLEX_HTTPS_FAILED;
    Buffer buffer = {response, response_cap, 0, max_response, 0};
    char id_header[128], token_header[4112] = {0};
    if (response && response_cap) response[0] = 0;
    if (http_status) *http_status = 0;
    if (response_len) *response_len = 0;
    if ((!watch && !allowed_url(url)) || !ca_file || !*ca_file || !valid_id(client_id) ||
        !response || response_cap < 2 || !max_response || max_response > PLEX_HTTPS_MAX_RESPONSE ||
        max_response >= response_cap || !http_status || !response_len || !valid_token(plex_token) ||
        (post_json && strlen(post_json) > MAX_POST)) return PLEX_HTTPS_INVALID;
    if (!watch && plex_token && strcmp(url, "https://plex.tv/api/v2/user") != 0 &&
        strcmp(url, "https://clients.plex.tv/api/v2/resources?includeHttps=1&includeRelay=1&includeIPv6=1") != 0
#ifdef PLEX_HTTPS_TEST
        && !(strncmp(url, "https://localhost:", 18)==0 && strstr(url, "/api/v2/user"))
#endif
       ) return PLEX_HTTPS_INVALID;
    if (is_cancelled(cancelled)) return PLEX_HTTPS_CANCELLED;
    curl = curl_easy_init();
    if (!curl) return PLEX_HTTPS_FAILED;
#define SETOPT(k, v) do { if (curl_easy_setopt(curl, (k), (v)) != CURLE_OK) goto done; } while (0)
#define HEADER(v) do { next = curl_slist_append(headers, (v)); if (!next) goto done; headers = next; } while (0)
    snprintf(id_header, sizeof id_header, "X-Plex-Client-Identifier: %s", client_id);
    HEADER("Accept: application/json"); HEADER("X-Plex-Product: Magnolia for PS3");
    HEADER(id_header);
    if (plex_token) { snprintf(token_header,sizeof token_header,"X-Plex-Token: %s",plex_token); HEADER(token_header); }
    if (post_json) { HEADER("Content-Type: application/json"); }
    SETOPT(CURLOPT_URL, url);
    SETOPT(CURLOPT_HTTPHEADER, headers);
    SETOPT(CURLOPT_CAINFO, ca_file);
    SETOPT(CURLOPT_SSL_VERIFYPEER, 1L);
    SETOPT(CURLOPT_SSL_VERIFYHOST, 2L);
    SETOPT(CURLOPT_SSLVERSION, (long)CURL_SSLVERSION_TLSv1_2);
    SETOPT(CURLOPT_FOLLOWLOCATION, 0L);
    SETOPT(CURLOPT_PROTOCOLS, (long)CURLPROTO_HTTPS);
    SETOPT(CURLOPT_PROXY, "");
    SETOPT(CURLOPT_CONNECTTIMEOUT, 8L);
    SETOPT(CURLOPT_TIMEOUT, 15L);
    SETOPT(CURLOPT_NOSIGNAL, 1L);
    SETOPT(CURLOPT_WRITEFUNCTION, collect);
    SETOPT(CURLOPT_WRITEDATA, &buffer);
    SETOPT(CURLOPT_NOPROGRESS, 0L);
    SETOPT(CURLOPT_XFERINFOFUNCTION, progress);
    SETOPT(CURLOPT_XFERINFODATA, (void *)cancelled);
    if(put) SETOPT(CURLOPT_CUSTOMREQUEST,"PUT");
    if (post_json) {
        SETOPT(CURLOPT_POST, 1L);
        SETOPT(CURLOPT_POSTFIELDS, post_json);
        SETOPT(CURLOPT_POSTFIELDSIZE, (long)strlen(post_json));
    }
    {
        CURLcode rc = curl_easy_perform(curl);
        if (is_cancelled(cancelled)) result = PLEX_HTTPS_CANCELLED;
        else if (buffer.overflow) result = PLEX_HTTPS_TOO_LARGE;
        else if (rc == CURLE_OK && curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, http_status) == CURLE_OK)
            { *response_len = buffer.used; result = PLEX_HTTPS_OK; }
    }
done:
    if (result != PLEX_HTTPS_OK) { response[0] = 0; *http_status = 0; }
    curl_easy_cleanup(curl);
    for (struct curl_slist *h=headers; h; h=h->next) if (h->data) crypto_wipe(h->data,strlen(h->data));
    curl_slist_free_all(headers); crypto_wipe(token_header,sizeof token_header);
    return result;
#undef HEADER
#undef SETOPT
}
PlexHttpsResult plex_https_account_request(const char *url, const char *ca_file,
    const char *client_id, const char *post_json, const char *plex_token, volatile int *cancelled,
    char *response, size_t response_cap, size_t max_response, long *http_status, size_t *response_len) {
    return request(url,ca_file,client_id,post_json,plex_token,cancelled,response,response_cap,
        max_response,http_status,response_len,0,0);
}
int plex_watch_id_valid(const char *id) {
    return id && strnlen(id,25)==24 && strspn(id,"0123456789abcdef")==24;
}
static PlexHttpsResult watchlist(const char *origin,PlexWatchOperation op,const char *id,int offset,const char *ca,
    const char *client_id,const char *token,volatile int *cancelled,char *body,size_t capacity,
    long *status,size_t *length) {
    char url[200];
    if(!token || offset<0 || op<PLEX_WATCH_LIST || op>PLEX_WATCH_REMOVE) return PLEX_HTTPS_INVALID;
    if(op==PLEX_WATCH_LIST)
        snprintf(url,sizeof url,"%s/library/sections/watchlist/all?"
            "X-Plex-Container-Start=%d&X-Plex-Container-Size=20",origin,offset);
    else {
        if(!plex_watch_id_valid(id)) return PLEX_HTTPS_INVALID;
        snprintf(url,sizeof url,"%s/actions/%s?ratingKey=%s",
            origin,op==PLEX_WATCH_ADD?"addToWatchlist":"removeFromWatchlist",id);
    }
    if(capacity<2) return PLEX_HTTPS_INVALID;
    const size_t limit=capacity>PLEX_HTTPS_MAX_RESPONSE?PLEX_HTTPS_MAX_RESPONSE:capacity-1;
    return request(url,ca,client_id,NULL,token,cancelled,body,capacity,limit,
        status,length,1,op!=PLEX_WATCH_LIST);
}
PlexHttpsResult plex_https_watchlist(PlexWatchOperation op,const char *id,int offset,const char *ca,
    const char *client_id,const char *token,volatile int *cancelled,char *body,size_t capacity,
    long *status,size_t *length) {
    return watchlist("https://discover.provider.plex.tv",op,id,offset,ca,client_id,token,cancelled,
        body,capacity,status,length);
}
#ifdef PLEX_HTTPS_TEST
PlexHttpsResult plex_https_watchlist_fixture(unsigned port,PlexWatchOperation op,const char *id,int offset,
    const char *ca,const char *token,char *body,size_t capacity,long *status,size_t *length) {
    char origin[32];
    snprintf(origin,sizeof origin,"https://localhost:%u",port);
    return watchlist(origin,op,id,offset,ca,"test-device",token,NULL,body,capacity,status,length);
}
#endif
PlexHttpsResult plex_https_request(const char *url, const char *ca_file,
    const char *client_id, const char *post_json, const char *plex_token, volatile int *cancelled,
    char *response, size_t response_cap, long *http_status, size_t *response_len) {
    size_t max_response = response_cap > MAX_BODY ? MAX_BODY : response_cap ? response_cap - 1 : 0;
    return plex_https_account_request(url,ca_file,client_id,post_json,plex_token,cancelled,
                                      response,response_cap,max_response,http_status,response_len);
}
