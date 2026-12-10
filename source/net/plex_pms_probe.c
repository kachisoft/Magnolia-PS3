#include "plex_pms_probe.h"
#include "plex_library_transport.h"
#include "plex_playback_transport.h"
#include "plex_playback.h"
#include "plex_play_plan.h"
#include <unistd.h>
#include "plex_discovery_account.h"
#include "plex_auth_json.h"
#include "plex_ipv4.h"
#include "magnolia_log.h"
#include <sys/time.h>
#include <curl/curl.h>
#include <errno.h>
#include <limits.h>
#include <strings.h>
#include <time.h>
#include "monocypher.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __PPU__
#include <lv2/systime.h>
#include <lv2/system.h>
#include <sys/thread.h>
#include <net/net.h>
#include <net/socket.h>
#else
#include <sys/random.h>
#include <sys/socket.h>
#include <pthread.h>
#endif
#ifdef PLEX_TEST_NBIO
extern int plex_test_set_nonblocking(int socket);
#endif

typedef struct { char *data; size_t capacity, used; int overflow; char *spill; size_t split;
    unsigned callbacks, callback_bytes, callback_max; } ProbeBuffer;
static size_t receive(char *ptr,size_t size,size_t count,void *ctx) {
    ProbeBuffer *b=ctx;
    if(size && count>(size_t)-1/size) { b->overflow=1; return 0; }
    size_t n=size*count;
    ++b->callbacks;
    b->callback_bytes+=(unsigned)n;
    if(n>b->callback_max) b->callback_max=(unsigned)n;
    if(n>b->capacity-1-b->used) { b->overflow=1; return 0; }
    size_t first=n;
    if(b->spill && b->used+n>b->split) first=b->used<b->split?b->split-b->used:0;
    if(first) memcpy(b->data+b->used,ptr,first);
    if(first<n) memcpy(b->spill+(b->used+first-b->split),ptr+first,n-first);
    b->used+=n;
    if(!b->spill) b->data[b->used]=0;
    return n;
}
static int progress(void *ctx,curl_off_t a,curl_off_t b,curl_off_t c,curl_off_t d) {
    PlexDiscoveryAccount *account=ctx; (void)a;(void)b;(void)c;(void)d;
    if(account->probe_diagnostic) account->probe_diagnostic(account->probe_diagnostic_context,PLEX_PROBE_PROGRESS,0);
    if(account->cancelled && __atomic_load_n(account->cancelled,__ATOMIC_ACQUIRE)) {
        if(account->probe_diagnostic) account->probe_diagnostic(account->probe_diagnostic_context,PLEX_PROBE_CANCEL_ACK,0);
        return 1;
    }
    return 0;
}
static void diagnostic(PlexDiscoveryAccount *a,int event,int code) {
    if(a && a->probe_diagnostic) a->probe_diagnostic(a->probe_diagnostic_context,event,code);
}
/* A cache miss must never fall through to target curl's synchronous resolver.
   This callback is called by curl immediately before starting a lookup. */
int plex_pms_dns_guard(void *resolver_state,void *reserved,void *ctx) {
    PlexPmsDnsGuard *guard=(PlexPmsDnsGuard *)ctx;
    (void)resolver_state; (void)reserved;
    if(guard) { guard->invoked=1; diagnostic((PlexDiscoveryAccount *)guard->account,PLEX_PROBE_DNS_BLOCKED,0); }
    return 1;
}
static int socket_created(void *ctx,curl_socket_t socket,curlsocktype purpose) {
    PlexDiscoveryAccount *account=ctx;
    (void)purpose;
    diagnostic((PlexDiscoveryAccount *)ctx,PLEX_PROBE_SOCKET,0);
#if defined(__PPU__) || defined(PLEX_TEST_NBIO)
    /* Pinned curl uses fcntl(F_SETFL), but this SDK's fcntl is an ENOSYS
       stub. Curl ignores that failure and can block in connect indefinitely.
       Configure the native socket before curl attempts its connect. */
#ifdef __PPU__
    int nonblocking=1;
    /* libc socket() returns a tagged descriptor. Its setsockopt wrapper
       converts to a native socket ID before calling netSetSockOpt. */
    int rc=setsockopt(socket,SOL_SOCKET,SO_NBIO,&nonblocking,sizeof nonblocking);
#else
    int rc=plex_test_set_nonblocking(socket);
#endif
    if(rc<0) {
        account->probe_socket_error=errno;
        if(!account->probe_socket_error) account->probe_socket_error=1;
        diagnostic(account,PLEX_PROBE_NBIO_FAILED,account->probe_socket_error);
        return CURL_SOCKOPT_ERROR;
    }
    diagnostic((PlexDiscoveryAccount *)ctx,PLEX_PROBE_NBIO_SET,0);
#else
    (void)socket;
#endif
    return CURL_SOCKOPT_OK;
}
/* curl debug text may contain addresses or request data; never store or print
   it. Only recognize fixed, non-sensitive state prefixes from the pinned curl. */
static int curl_stage(CURL *handle,curl_infotype type,char *data,size_t n,void *ctx) {
    (void)handle;
    if(type==CURLINFO_TEXT && n>=13 && !memcmp(data,"Connected to ",13))
        diagnostic((PlexDiscoveryAccount *)ctx,PLEX_PROBE_TCP,0);
    else if(type==CURLINFO_TEXT && n>=13 && !memcmp(data,"SSL connected",13))
        diagnostic((PlexDiscoveryAccount *)ctx,PLEX_PROBE_TLS,0);
    return 0;
}
static int safe_origin(const char *s) {
    if(!s || strncmp(s,"https://",8)) return 0;
    s+=8; if(!*s) return 0;
    for(;*s;s++) { unsigned char c=(unsigned char)*s;
        if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='.'||c=='-'||c==':'||c=='['||c==']'||(c=='/'&&!s[1]))) return 0;
    }
    return 1;
}
typedef struct { int offset, total; long http; } PageHeaders;
static size_t page_header(char *line,size_t size,size_t count,void *ctx) {
    if(size && count > (size_t)-1/size) return 0;
    size_t n=size*count;
    PageHeaders *page=ctx;
    if(n>=5 && !memcmp(line,"HTTP/",5)) *page=(PageHeaders){-1,-1,0};
    const char *keys[]={"X-Plex-Container-Start:","X-Plex-Container-Total-Size:"};
    for(unsigned key=0;key<2;key++) {
        size_t i=strlen(keys[key]);
        if(n<=i || strncasecmp(line,keys[key],i)) continue;
        while(i<n && (line[i]==' ' || line[i]=='\t')) i++;
        int number=0, seen=0;
        while(i<n && line[i]>='0' && line[i]<='9') {
            int digit=line[i++]-'0';
            if(number>(INT_MAX-digit)/10) return 0;
            number=number*10+digit;
            seen=1;
        }
        while(i<n && (line[i]==' ' || line[i]=='\t' || line[i]=='\r' || line[i]=='\n')) i++;
        if(!seen || i!=n) return 0;
        if(key==0) page->offset=number;
        else page->total=number;
    }
    return n;
}

static int append_header(struct curl_slist **headers,const char *value) {
    struct curl_slist *next=curl_slist_append(*headers,value);
    if(!next) return 0;
    *headers=next;
    return 1;
}

typedef struct {
    CURL *curl;
    unsigned recv_requested_kib, recv_before_kib, recv_after_kib, recv_option_error;
    uint64_t startup_deadline, startup_begin;
    const PlexTransportStats *startup_gate;
} MediaConnection;

#ifndef PLEX_HLS_STARTUP_MS
#define PLEX_HLS_STARTUP_MS 66000
#endif

static int startup_pending(const MediaConnection *connection) {
    return connection->startup_deadline &&
        (!connection->startup_gate || !connection->startup_gate->gate_ready);
}

typedef struct {
    uint64_t start,end,total;
    int headers,invalid;
    char etag[128];
} PartRange;

typedef struct {
    int stop, timeline, delegation, status, bad_ts;
    PlexMediaScheme scheme;
    PartRange *range;
    const char *range_spec;
    const char *range_etag;
    char *spill;
    uint64_t streamed;
    uint64_t stats_payload_base;
    const char *path, *session, *client_id;
    const PlexPlayPlan *plan;
    PlexMediaWrite write;
    void *context;
    PlexDiscoveryAccount *account;
    uint64_t activity;
    int timeout;
    MediaConnection *connection;
    PlexTransportStats *stats;
    uint64_t request_ms;
    uint64_t first_byte_ms;
    uint64_t sink_ms;
    unsigned new_connections;
    unsigned callback_count, callback_bytes, callback_max;
} MediaTransfer;

int plex_media_http_available(const PlexLibraryServer *server) {
    // PMS multiplexes HTTPS and HTTP on its direct service port.
    // Use the exact, IP-pinned route verified over HTTPS, never another origin.
    return server && server->allows_insecure_media && !server->connection.relay &&
        server->connection.https && safe_origin(server->connection.uri);
}

static int valid_pms_token(const char *token,size_t capacity) {
    const size_t len=strnlen(token,capacity);
    return len && len<capacity &&
        strspn(token,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-")==len;
}

static int distinct_from_account(const PlexLibraryServer *server,const char *token) {
    const unsigned char unset[32]={0};
    unsigned char digest[32];
    crypto_blake2b(digest,sizeof digest,(const unsigned char *)token,strlen(token));
    const int safe=crypto_verify32(server->cache_scope,unset)!=0 &&
        crypto_verify32(server->cache_scope,digest)!=0;
    crypto_wipe(digest,sizeof digest);
    return safe;
}

PlexDiscoveryIO plex_media_http_server_fallback(const PlexLibraryServer *server) {
    if(!plex_media_http_available(server) || !valid_pms_token(server->token,sizeof server->token) ||
       !distinct_from_account(server,server->token) || plex_auth_token_is_jwt(server->token) ||
       server->http_consent==PLEX_HTTP_DENY) return PLEX_DISC_IO_UNSUPPORTED;
    return server->http_consent==PLEX_HTTP_ALLOW?PLEX_DISC_IO_OK:PLEX_DISC_IO_HTTP_CONSENT;
}

static const char *media_token(const PlexLibraryServer *server,PlexMediaScheme scheme) {
    if(scheme!=PLEX_MEDIA_HTTP) return server->token;
    if(strnlen(server->http_delegation,sizeof server->http_delegation)==PLEX_DELEGATION_TOKEN_SIZE-1 &&
       !strncmp(server->http_delegation,"transient-",10) &&
       valid_pms_token(server->http_delegation,sizeof server->http_delegation) &&
       distinct_from_account(server,server->http_delegation)) return server->http_delegation;
    return plex_media_http_server_fallback(server)==PLEX_DISC_IO_OK?server->token:NULL;
}

#ifndef PLEX_MEDIA_CURL_BUFFER
#define PLEX_MEDIA_CURL_BUFFER (64L*1024)
#endif
#if PLEX_MEDIA_CURL_BUFFER < (16L*1024) || PLEX_MEDIA_CURL_BUFFER > (256L*1024)
#error "PLEX_MEDIA_CURL_BUFFER must be between 16 KiB and 256 KiB"
#endif

static void publish_socket_stats(PlexTransportStats *stats,const MediaConnection *connection) {
    if(!stats || !connection) return;
    __atomic_store_n(&stats->recv_requested_kib,connection->recv_requested_kib,__ATOMIC_RELAXED);
    __atomic_store_n(&stats->recv_before_kib,connection->recv_before_kib,__ATOMIC_RELAXED);
    __atomic_store_n(&stats->recv_after_kib,connection->recv_after_kib,__ATOMIC_RELAXED);
    __atomic_store_n(&stats->recv_option_error,connection->recv_option_error,__ATOMIC_RELAXED);
}

static int range_number(const char **p,const char *end,uint64_t *out) {
    *out=0;
    const char *start=*p;
    while(*p<end && **p>='0' && **p<='9') {
        unsigned digit=(unsigned)(**p-'0');
        if(*out>((uint64_t)INT64_MAX-digit)/10) return 0;
        *out=*out*10+digit;
        ++*p;
    }
    return *p!=start;
}

static void range_header(PartRange *range,const char *line,size_t n) {
    const char *p=line,*end=line+n;
    while(end>p && (end[-1]=='\r' || end[-1]=='\n' || end[-1]==' ' || end[-1]=='\t')) --end;
    if(n>=14 && !strncasecmp(line,"Content-Range:",14)) {
        p+=14;
        while(p<end && (*p==' ' || *p=='\t')) ++p;
        if(range->headers++ || end-p<6 || strncasecmp(p,"bytes ",6)) { range->invalid=1; return; }
        p+=6;
        if(!range_number(&p,end,&range->start) || p==end || *p++!='-' ||
           !range_number(&p,end,&range->end) || p==end || *p++!='/' ||
           !range_number(&p,end,&range->total) || p!=end ||
           range->start>range->end || range->end>=range->total) range->invalid=1;
    } else if(n>=17 && !strncasecmp(line,"Content-Encoding:",17)) {
        p+=17;
        while(p<end && (*p==' ' || *p=='\t')) ++p;
        if(end-p!=8 || strncasecmp(p,"identity",8)) range->invalid=1;
    } else if(n>=5 && !strncasecmp(line,"ETag:",5)) {
        p+=5;
        while(p<end && (*p==' ' || *p=='\t')) ++p;
        const size_t size=(size_t)(end-p);
        if(size<2 || size>=sizeof range->etag || *p!='"' || end[-1]!='"') return;
        for(const char *ch=p+1;ch<end-1;++ch)
            if((unsigned char)*ch<0x21 || (unsigned char)*ch>0x7e || *ch=='"') return;
        if(range->etag[0]) { range->invalid=1; return; }
        memcpy(range->etag,p,size);
        range->etag[size]=0;
    }
}

static unsigned socket_receive_kib(curl_socket_t socket) {
    int size=0;
    socklen_t len=sizeof size;
    return getsockopt(socket,SOL_SOCKET,SO_RCVBUF,&size,&len)==0 && size>0?(unsigned)size/1024:0;
}

static int media_socket_created(void *ctx,curl_socket_t socket,curlsocktype purpose) {
    MediaTransfer *media=ctx;
    int rc=socket_created(media->account,socket,purpose);
    if(rc!=CURL_SOCKOPT_OK) return rc;
    // Reuse the pinned upstream's conservative fallback window. Set it
    // before connect so the handshake can negotiate the receive window.
    int wanted=128*1024;
    media->connection->recv_requested_kib=(unsigned)wanted/1024;
    media->connection->recv_before_kib=socket_receive_kib(socket);
    media->connection->recv_option_error=setsockopt(socket,SOL_SOCKET,SO_RCVBUF,&wanted,sizeof wanted)<0?
        (unsigned)errno:0;
    media->connection->recv_after_kib=socket_receive_kib(socket);
    publish_socket_stats(media->stats,media->connection);
    return CURL_SOCKOPT_OK;
}
uint64_t plex_media_micros(void) {
#ifdef __PPU__
    return (uint64_t)sysGetSystemTime();
#else
    struct timespec ts;
    if(clock_gettime(CLOCK_MONOTONIC,&ts)) return 0;
    return (uint64_t)ts.tv_sec*1000000+(uint64_t)ts.tv_nsec/1000;
#endif
}
static uint64_t media_millis(void) { return plex_media_micros()/1000; }
static size_t media_header(char *line,size_t size,size_t count,void *ctx) {
    size_t n=size*count;
    MediaTransfer *m=ctx;
    if(n>=9 && !memcmp(line,"HTTP/",5)) {
        if(m->range) memset(m->range,0,sizeof *m->range);
        const char *p=memchr(line,' ',n);
        if(p && line+n-p>=4 && p[1]>='1' && p[1]<='5' &&
           p[2]>='0' && p[2]<='9' && p[3]>='0' && p[3]<='9')
            m->status=(p[1]-'0')*100+(p[2]-'0')*10+p[3]-'0';
    } else if(m->range) range_header(m->range,line,n);
    return n;
}
static size_t media_body(char *bytes,size_t size,size_t count,void *ctx) {
    MediaTransfer *m=ctx;
    const unsigned callback_entry=(unsigned)media_millis();
    const unsigned previous_entry=m->stats?
        __atomic_load_n(&m->stats->body_entry_ms,__ATOMIC_RELAXED):0;
    const unsigned callback_seen=m->stats?
        __atomic_load_n(&m->stats->body_callback_seen,__ATOMIC_RELAXED):0;
    if(m->stats) {
        if(callback_seen) __atomic_store_n(&m->stats->body_gap_ms,callback_entry-previous_entry,__ATOMIC_RELAXED);
        __atomic_store_n(&m->stats->body_entry_ms,callback_entry,__ATOMIC_RELAXED);
        __atomic_store_n(&m->stats->body_callback_seen,1,__ATOMIC_RELEASE);
        __atomic_store_n(&m->stats->body_active_since_ms,callback_entry,__ATOMIC_RELAXED);
        __atomic_store_n(&m->stats->body_callback_active,1,__ATOMIC_RELEASE);
    }
    if(size && count>(size_t)-1/size) {
        if(m->stats) {
            __atomic_store_n(&m->stats->body_processing_ms,(unsigned)media_millis()-callback_entry,__ATOMIC_RELAXED);
            __atomic_store_n(&m->stats->body_active_since_ms,0,__ATOMIC_RELEASE);
            __atomic_store_n(&m->stats->body_callback_active,0,__ATOMIC_RELEASE);
        }
        return 0;
    }
    size_t n=size*count;
    ++m->callback_count;
    m->callback_bytes+=(unsigned)n;
    if(n>m->callback_max) m->callback_max=(unsigned)n;
    if(m->status!=200 && !(m->stop && m->status==204)) {
        if(m->stats) {
            __atomic_store_n(&m->stats->body_processing_ms,(unsigned)media_millis()-callback_entry,__ATOMIC_RELAXED);
            __atomic_store_n(&m->stats->body_active_since_ms,0,__ATOMIC_RELEASE);
            __atomic_store_n(&m->stats->body_callback_active,0,__ATOMIC_RELEASE);
        }
        return 0;
    }
    size_t written=n;
    if(!m->stop) {
        if(!m->first_byte_ms) m->first_byte_ms=media_millis();
        for(size_t i=(188-m->streamed%188)%188;i<n;i+=188) {
            if((unsigned char)bytes[i]!=0x47) {
                m->bad_ts=1;
                if(m->stats) {
                    __atomic_store_n(&m->stats->body_processing_ms,(unsigned)media_millis()-callback_entry,__ATOMIC_RELAXED);
                    __atomic_store_n(&m->stats->body_active_since_ms,0,__ATOMIC_RELEASE);
                    __atomic_store_n(&m->stats->body_callback_active,0,__ATOMIC_RELEASE);
                }
                return 0;
            }
        }
        const uint64_t before=media_millis();
        written=m->write(m->context,bytes,n);
        m->sink_ms+=media_millis()-before;
        m->streamed+=written;
        if(m->stats) __atomic_store_n(&m->stats->payload_bytes_total,
            m->stats_payload_base+m->streamed,__ATOMIC_RELAXED);
    }
    m->activity=media_millis();  /* excludes time stalled by the bounded consumer */
    if(m->stats) {
        __atomic_store_n(&m->stats->body_processing_ms,
            (unsigned)media_millis()-callback_entry,__ATOMIC_RELAXED);
        __atomic_store_n(&m->stats->body_active_since_ms,0,__ATOMIC_RELEASE);
        __atomic_store_n(&m->stats->body_callback_active,0,__ATOMIC_RELEASE);
    }
    return written;
}
static int media_progress(void *ctx,curl_off_t a,curl_off_t b,curl_off_t c,curl_off_t d) {
    MediaTransfer *m=ctx;
    if(progress(m->account,a,b,c,d)) return 1;
    const uint64_t now=media_millis();
    if(startup_pending(m->connection) && !m->stop) {
        if(now<m->connection->startup_deadline) return 0;
        m->timeout=1;
        return 1;
    }
    if(now-m->activity>=20000) { m->timeout=1; return 1; }
    return 0;
}
static int media_profile(CURL *curl,struct curl_slist **headers,const MediaTransfer *media,
    char *query_tail,size_t capacity) {
    char profile[760], session[80], client[80];
    if(!plex_hls_profile(media->plan,profile,sizeof profile)) return 0;
    /* Match Plex clients that pass the augmentation as a single URL parameter. */
    char *encoded=curl_easy_escape(curl,profile,0);
    if(!encoded) return 0;
    int n=snprintf(query_tail,capacity,"&X-Plex-Client-Profile-Extra=%s",encoded);
    curl_free(encoded);
    snprintf(session,sizeof session,"X-Plex-Session-Identifier: %s",media->session);
    snprintf(client,sizeof client,"X-Plex-Client-Identifier: %s",media->client_id);
    return n>0 && (size_t)n<capacity && append_header(headers,client) &&
           append_header(headers,session) &&
           append_header(headers,"X-Plex-Client-Profile-Name: Generic") &&
           append_header(headers,"X-Plex-Platform: Generic") &&
           append_header(headers,"X-Plex-Product: Magnolia for PS3");
}

static PlexDiscoveryIO pms_request(PlexDiscoveryAccount *account,const PlexResourceConnection *conn,
    const char *identifier,const PlexLibraryRequest *request,const char *token,
    char *body,size_t capacity,size_t *length,PageHeaders *page,MediaTransfer *media,CURL *reuse,
    MediaConnection *identity_connection) {
    CURL *curl=NULL;
    struct curl_slist *headers=NULL,*resolve=NULL;
    ProbeBuffer buf={body,capacity,0,0,NULL,0,0,0,0};
    if(media && media->spill) { buf.spill=media->spill; buf.split=capacity-1; buf.capacity+=buf.split; }
    char url[2304], path[600], token_header[4112]={0};
    long status=0;
    int failure_code=1;
    PlexDiscoveryIO result=PLEX_DISC_IO_SETUP;
    PlexPmsDnsGuard dns_guard={account,0};
    diagnostic(account,PLEX_PROBE_ENTERED,0);
    account->probe_socket_error=0;
    *length=0;
    body[0]=0;
    if(!conn->https||!safe_origin(conn->uri)||!identifier[0]) { diagnostic(account,PLEX_PROBE_RESULT,2); return result; }
    diagnostic(account,PLEX_PROBE_URL_VALID,0);
    if(account->cancelled && __atomic_load_n(account->cancelled,__ATOMIC_ACQUIRE)) { diagnostic(account,PLEX_PROBE_CANCEL_ACK,0); diagnostic(account,PLEX_PROBE_RESULT,0); return PLEX_DISC_IO_CANCELLED; }
    long startup_remaining=0;
    if(media && !media->stop && startup_pending(media->connection)) {
        const uint64_t now=media_millis(),deadline=media->connection->startup_deadline;
        if(now>=deadline) return PLEX_DISC_IO_TIMEOUT;
        startup_remaining=(long)(deadline-now);
    }
    const char *begin=conn->uri+8, *end=begin;
    if(*begin=='[') { diagnostic(account,PLEX_PROBE_ROUTE,(conn->local?1:0)|(conn->relay?2:0)|16); diagnostic(account,PLEX_PROBE_RESULT,9); return PLEX_DISC_IO_UNSUPPORTED; }
    while(*end && *end!=':' && *end!='/') end++;
    size_t host_len=(size_t)(end-begin); char host[256]; unsigned port=443;
    if(!host_len || host_len>=sizeof host) { diagnostic(account,PLEX_PROBE_RESULT,2); return result; }
    memcpy(host,begin,host_len); host[host_len]=0;
    if(*end==':') {
        const char *p=end+1; port=0; if(*p<'0'||*p>'9') { diagnostic(account,PLEX_PROBE_RESULT,2); return result; }
        while(*p>='0'&&*p<='9') { port=port*10+(unsigned)(*p++-'0'); if(port>65535) { diagnostic(account,PLEX_PROBE_RESULT,2); return result; } }
        if(!port || (*p && !(*p=='/'&&!p[1]))) { diagnostic(account,PLEX_PROBE_RESULT,2); return result; }
    }
    int literal=plex_ipv4_literal(host), mapped=plex_ipv4_literal(conn->ipv4);
    diagnostic(account,PLEX_PROBE_ROUTE,(conn->local?1:0)|(conn->relay?2:0)|(literal?4:0)|(mapped?8:0));
    /* The pinned PS3 curl uses a blocking resolver. Without a numeric address,
       do not enter a potentially uninterruptible DNS call. */
    if(!literal && !mapped) { diagnostic(account,PLEX_PROBE_RESULT,8); return PLEX_DISC_IO_UNSUPPORTED; }
    if(media) {
        int len=snprintf(path,sizeof path,"%s",media->path);
        if(len<=0 || (size_t)len>=sizeof path || path[0]!='/') return result;
    } else if(request) {
        if(!plex_library_path(request,path,sizeof path)) return result;
        if(request->kind==PLEX_LIB_EXTRACT_SUBTITLE) {
            const size_t used=strlen(path);
            if(!account->subtitle_session) return result;
            const int len=snprintf(path+used,sizeof path-used,"&transcodeSessionId=%s&session=%s",
                account->subtitle_session,account->subtitle_session);
            if(len<=0 || (size_t)len>=sizeof path-used) return result;
        }
    } else strcpy(path,"/identity");
    const int plaintext=media && media->scheme==PLEX_MEDIA_HTTP;
    if(plaintext) {
        // Only media bodies may use HTTP. Playlists can carry opaque query
        // credentials, so an unrecognized segment query stays off the wire.
        if(!token || media->stop || media->timeline || media->delegation ||
           (!media->write && !media->range) || conn->relay) return PLEX_DISC_IO_UNSUPPORTED;
        if(!media->plan && !plex_part_path(path)) {
            const char *query=strchr(path,'?');
            const size_t end=(size_t)((query?query:path+strlen(path))-path);
            if(end<3 || memcmp(path+end-3,".ts",3)) return PLEX_DISC_IO_UNSUPPORTED;
            if(query && (strncmp(query,"?session=",9) || strcmp(query+9,media->session)))
                return PLEX_DISC_IO_UNSUPPORTED;
        }
    }
    int n=plaintext?snprintf(url,sizeof url,"http://%s:%u%s",host,port,path):
        snprintf(url,sizeof url,"%s%s",conn->uri,path+(conn->uri[strlen(conn->uri)-1]=='/'));
    if(n<0||(size_t)n>=sizeof url) { diagnostic(account,PLEX_PROBE_RESULT,3); return result; }
    MediaTransfer identity_socket={0};
    if(identity_connection) {
        reuse=identity_connection->curl;
        identity_socket.account=account;
        identity_socket.connection=identity_connection;
    }
    MediaTransfer *socket_media=media?media:identity_connection?&identity_socket:NULL;
    curl=media?media->connection->curl:reuse?reuse:curl_easy_init();
    if(!curl) { diagnostic(account,PLEX_PROBE_RESULT,4); return result; }
    { const curl_version_info_data *v=curl_version_info(CURLVERSION_NOW);
      diagnostic(account,PLEX_PROBE_CURL_INITIALIZED,v && (v->features & CURL_VERSION_ASYNCHDNS) ? 1 : 0); }
    if(!append_header(&headers,media && media->range?"Accept: application/octet-stream, video/*":
        media && media->write?"Accept: video/mp2t, application/octet-stream":
        request && request->kind==PLEX_LIB_ART?"Accept: image/jpeg":
        request && (request->kind==PLEX_LIB_SUBTITLE || request->kind==PLEX_LIB_EXTRACT_SUBTITLE)?
            "Accept: text/srt, text/plain, application/x-subrip, application/octet-stream":
        media?"Accept: application/json, application/vnd.apple.mpegurl":"Accept: application/json")) { failure_code=5; goto done; }
    if(token) {
        int count=snprintf(token_header,sizeof token_header,"X-Plex-Token: %s",token);
        if(count<0 || (size_t)count>=sizeof token_header ||
           !append_header(&headers,token_header)) { failure_code=5; goto done; }
        if(request && (request->kind==PLEX_LIB_ITEMS || request->kind==PLEX_LIB_CHILDREN ||
                       request->kind==PLEX_LIB_EPISODES)) {
            char h[64];
            snprintf(h,sizeof h,"X-Plex-Container-Start: %d",request->offset);
            if(!append_header(&headers,h)) { failure_code=5; goto done; }
            snprintf(h,sizeof h,"X-Plex-Container-Size: %d",PLEX_LIBRARY_PAGE);
            if(!append_header(&headers,h)) { failure_code=5; goto done; }
        }
    }
    if(media && media->plan && !media_profile(curl,&headers,media,url+n,sizeof url-(size_t)n)) {
        failure_code=5; goto done;
    }
    if(request && request->kind==PLEX_LIB_EXTRACT_SUBTITLE) {
        char client[80],session[80];
        if(!account->subtitle_client_id) goto done;
        const char profile[]="add-transcode-target(type=subtitleProfile&context=all&protocol=http"
            "&container=srt&subtitleCodec=srt&replace=true)";
        char *encoded=curl_easy_escape(curl,profile,0);
        if(!encoded) goto done;
        const int chars=snprintf(url+n,sizeof url-(size_t)n,"&X-Plex-Client-Profile-Extra=%s",encoded);
        curl_free(encoded);
        if(chars<0 || (size_t)chars>=sizeof url-(size_t)n) goto done;
        snprintf(client,sizeof client,"X-Plex-Client-Identifier: %s",account->subtitle_client_id);
        snprintf(session,sizeof session,"X-Plex-Session-Identifier: %s",account->subtitle_session);
        if(!append_header(&headers,client) || !append_header(&headers,session) ||
           !append_header(&headers,"X-Plex-Client-Profile-Name: Generic") ||
           !append_header(&headers,"X-Plex-Platform: Generic") ||
           !append_header(&headers,"X-Plex-Product: Magnolia for PS3")) { failure_code=5; goto done; }
    }
    // Keep decision, manifest and body requests tied to the same PMS session.
    // The profile path already supplies these headers.
    if(media && media->session && !media->plan) {
        char client[80],session[80];
        snprintf(client,sizeof client,"X-Plex-Client-Identifier: %s",media->client_id);
        snprintf(session,sizeof session,"X-Plex-Session-Identifier: %s",media->session);
        if(!append_header(&headers,client) || !append_header(&headers,session)) {
            failure_code=5; goto done;
        }
    }
    if(media && media->range_etag && media->range_etag[0]) {
        char condition[160];
        snprintf(condition,sizeof condition,"If-Match: %s",media->range_etag);
        if(!append_header(&headers,condition)) { failure_code=5; goto done; }
    }
    {
        char rule[300]; int rn=snprintf(rule,sizeof rule,"%s:%u:%s",host,port,literal?host:conn->ipv4);
        if(rn<0 || (size_t)rn>=sizeof rule || !(resolve=curl_slist_append(NULL,rule))) { failure_code=5; goto done; }
    }
#define OPT(k,v) do { CURLcode option_result=curl_easy_setopt(curl,k,v); if(option_result!=CURLE_OK) { failure_code=1000+(int)option_result; goto done; } } while(0)
    OPT(CURLOPT_URL,url); OPT(CURLOPT_HTTPHEADER,headers); OPT(CURLOPT_CAINFO,account->ca_file);
    OPT(CURLOPT_SSL_VERIFYPEER,1L); OPT(CURLOPT_SSL_VERIFYHOST,2L); OPT(CURLOPT_SSLVERSION,(long)CURL_SSLVERSION_TLSv1_2);
    OPT(CURLOPT_FOLLOWLOCATION,0L);
    OPT(CURLOPT_PROTOCOLS,(long)(plaintext?CURLPROTO_HTTP:CURLPROTO_HTTPS)); OPT(CURLOPT_PROXY,"");
    OPT(CURLOPT_CONNECTTIMEOUT_MS,media && (media->stop || media->timeline || media->delegation)?2500L:
        media && media->range?5000L:8000L);
    long timeout=media?((media->stop || media->timeline || media->delegation)?4000L:
        media->range?12000L:media->write?0L:23000L):15000L;
    // The first segment can start feeding the consumer before it ends.
    // The progress callback enforces the startup deadline while the gate is
    // closed and stops applying it as soon as normal playback can begin.
    if(startup_remaining && !media->write) timeout=startup_remaining;
    OPT(CURLOPT_TIMEOUT_MS,timeout);
    OPT(CURLOPT_NOSIGNAL,1L);
    if(media && (media->timeline || media->delegation)) {
        OPT(CURLOPT_POST,1L); OPT(CURLOPT_POSTFIELDS,""); OPT(CURLOPT_POSTFIELDSIZE,0L);
    }
    if(media) {
        OPT(CURLOPT_BUFFERSIZE,PLEX_MEDIA_CURL_BUFFER);
    }
    if(media && media->range) {
        OPT(CURLOPT_RANGE,media->range_spec);
        OPT(CURLOPT_ACCEPT_ENCODING,"identity");
        OPT(CURLOPT_HTTP_CONTENT_DECODING,0L);
    }
    if(request && (request->kind==PLEX_LIB_SELECT_AUDIO || request->kind==PLEX_LIB_SELECT_SUBTITLE ||
                   request->kind==PLEX_LIB_GET_SUBTITLE))
        OPT(CURLOPT_CUSTOMREQUEST,"PUT");
    if(resolve) OPT(CURLOPT_RESOLVE,resolve);
    OPT(CURLOPT_RESOLVER_START_FUNCTION,plex_pms_dns_guard); OPT(CURLOPT_RESOLVER_START_DATA,(void *)&dns_guard);
    OPT(CURLOPT_WRITEFUNCTION,receive); OPT(CURLOPT_WRITEDATA,&buf); OPT(CURLOPT_NOPROGRESS,0L);
    OPT(CURLOPT_XFERINFOFUNCTION,progress); OPT(CURLOPT_XFERINFODATA,(void *)account);
    if(socket_media) {
        socket_media->account=account;
        OPT(CURLOPT_SOCKOPTFUNCTION,media_socket_created); OPT(CURLOPT_SOCKOPTDATA,socket_media);
    } else {
        OPT(CURLOPT_SOCKOPTFUNCTION,socket_created); OPT(CURLOPT_SOCKOPTDATA,(void *)account);
    }
    if(media) {
        media->activity=media_millis();
        if(media->write || media->stop) {
            OPT(CURLOPT_WRITEFUNCTION,media_body); OPT(CURLOPT_WRITEDATA,media);
        }
        OPT(CURLOPT_HEADERFUNCTION,media_header); OPT(CURLOPT_HEADERDATA,media);
        OPT(CURLOPT_XFERINFOFUNCTION,media_progress); OPT(CURLOPT_XFERINFODATA,media);
    } else if(request) {
        OPT(CURLOPT_HEADERFUNCTION,page_header); OPT(CURLOPT_HEADERDATA,page);
    }
    if(!media && account->probe_diagnostic) {
        OPT(CURLOPT_VERBOSE,1L); OPT(CURLOPT_DEBUGFUNCTION,curl_stage); OPT(CURLOPT_DEBUGDATA,(void *)account);
    }
    diagnostic(account,PLEX_PROBE_OPTIONS_SET,0);
    diagnostic(account,PLEX_PROBE_PERFORM_ENTERED,0);
    { CURLcode rc=curl_easy_perform(curl);
      if(media) {
          media->callback_count+=buf.callbacks;
          media->callback_bytes+=buf.callback_bytes;
          if(buf.callback_max>media->callback_max) media->callback_max=buf.callback_max;
      }
      if(media && (media->write || media->range)) {
          long connects=0;
          if(curl_easy_getinfo(curl,CURLINFO_NUM_CONNECTS,&connects)==CURLE_OK)
              media->new_connections=(unsigned)connects;
      }
      diagnostic(account,PLEX_PROBE_PERFORM_RETURNED,(int)rc);
      failure_code=dns_guard.invoked?10:(rc==CURLE_OK?0:1000+(int)rc);
      if(account->cancelled && __atomic_load_n(account->cancelled,__ATOMIC_ACQUIRE)) result=PLEX_DISC_IO_CANCELLED;
      else if(account->probe_socket_error) {
          failure_code=4000+account->probe_socket_error;
          result=PLEX_DISC_IO_SETUP;
      }
      else if(dns_guard.invoked) result=PLEX_DISC_IO_UNSUPPORTED;
      else if(buf.overflow) { failure_code=6; result=PLEX_DISC_IO_TOO_LARGE; }
      else if(media && media->status>=300) result=media->status==401 || media->status==403?
          (plaintext?PLEX_DISC_IO_HTTP_MEDIA_AUTH:PLEX_DISC_IO_AUTH):PLEX_DISC_IO_HTTP;
      else if(media && (media->bad_ts || (rc==CURLE_OK && media->write &&
              (!media->streamed || media->streamed%188)))) result=PLEX_DISC_IO_UNSUPPORTED;
      else if(rc==CURLE_OPERATION_TIMEDOUT || (media && media->timeout)) result=PLEX_DISC_IO_TIMEOUT;
      else if(rc==CURLE_PEER_FAILED_VERIFICATION || rc==CURLE_SSL_CONNECT_ERROR ||
              rc==CURLE_SSL_CACERT_BADFILE) result=PLEX_DISC_IO_TLS;
      else if(rc!=CURLE_OK) result=PLEX_DISC_IO_FAILED;
      else {
          CURLcode info=curl_easy_getinfo(curl,CURLINFO_RESPONSE_CODE,&status);
          if(info==CURLE_OK) {
              if(page) page->http=status;
              diagnostic(account,PLEX_PROBE_HTTP_RECEIVED,(int)status);
              if(media && (status==200 || (media->stop && status==204) ||
                           (media->range && status==206))) result=PLEX_DISC_IO_OK;
              else if(status==200 && request) { *length=buf.used; result=PLEX_DISC_IO_OK; }
              else if(status==200) {
                  int matches=plex_pms_identity_matches(buf.data,buf.used,identifier);
                  diagnostic(account,PLEX_PROBE_IDENTITY_CHECKED,matches?0:1);
                  if(matches) result=PLEX_DISC_IO_OK;
                  else { failure_code=7; result=PLEX_DISC_IO_IDENTITY; }
              } else {
                  if(request && (request->kind==PLEX_LIB_EXTRACT_SUBTITLE || request->kind==PLEX_LIB_SELECT_SUBTITLE)) {
                      PlexPlayDiagnostic detail={0};
                      if(buf.used && buf.used<=4096) plex_error_decision(buf.data,buf.used,&detail);
                      diagnostic(account,PLEX_PROBE_SUBTITLE_ERROR,detail.reason);
                  }
                  failure_code=3000+(int)status; result=(status==401 || status==403)?PLEX_DISC_IO_AUTH:PLEX_DISC_IO_HTTP;
              }
          } else failure_code=2000+(int)info;
      } }
done:
    if(media) *length=buf.used;
    // Drop request-local headers and callbacks before freeing them, while
    // keeping this playback's verified TLS connections available to libcurl.
    diagnostic(account,PLEX_PROBE_CLEANUP_START,0);
    if(media || reuse) curl_easy_reset(curl);
    else curl_easy_cleanup(curl);
    diagnostic(account,PLEX_PROBE_CLEANUP_DONE,0);
    if(token) {
        for(struct curl_slist *header=headers;header;header=header->next)
            crypto_wipe(header->data,strlen(header->data));
        crypto_wipe(token_header,sizeof token_header);
    }
    curl_slist_free_all(headers); curl_slist_free_all(resolve);
    diagnostic(account,PLEX_PROBE_RESULT,result==PLEX_DISC_IO_CANCELLED?0:failure_code); return result;
#undef OPT
}


PlexDiscoveryIO plex_media_timeline(const PlexLibraryServer *server,const char *ca,int id,
    const char *session,PlexTimelineState state,unsigned position,unsigned duration,
    PlexTimelineTermination *termination) {
    if(termination) *termination=(PlexTimelineTermination){0,{0}};
    const char *const states[]={"","playing","paused","buffering","stopped"};
    if(!server || !ca || id<=0 || state<PLEX_TIMELINE_PLAYING || state>PLEX_TIMELINE_STOPPED ||
       !duration || position>duration || !session || strlen(session)!=32 ||
       strspn(session,"0123456789abcdef")!=32 ||
       strnlen(server->client_id,sizeof server->client_id)!=36 ||
       strspn(server->client_id,"0123456789abcdef-")!=36)
        return PLEX_DISC_IO_SETUP;
    size_t token_len=strnlen(server->token,sizeof server->token);
    if(!token_len || token_len>=sizeof server->token ||
       strspn(server->token,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-")!=token_len)
        return PLEX_DISC_IO_AUTH;
    char path[256];
    int n=snprintf(path,sizeof path,
        "/:/timeline?key=%%2Flibrary%%2Fmetadata%%2F%d&ratingKey=%d&state=%s&time=%u&duration=%u",
        id,id,states[state],position,duration);
    if(n<=0 || (size_t)n>=sizeof path) return PLEX_DISC_IO_SETUP;
    MediaConnection connection={0};
    connection.curl=curl_easy_init();
    if(!connection.curl) return PLEX_DISC_IO_SETUP;
    PlexDiscoveryAccount account={0};
    account.ca_file=ca;
    MediaTransfer media={0};
    media.timeline=1;
    media.path=path;
    media.connection=&connection;
    media.client_id=server->client_id;
    media.session=session;
    char response[4096];
    size_t length=0;
    PlexDiscoveryIO result=pms_request(&account,&server->connection,server->identifier,NULL,
        server->token,response,sizeof response,&length,NULL,&media,NULL,NULL);
    if(result==PLEX_DISC_IO_OK && termination)
        plex_timeline_termination(response,length,termination);
    curl_easy_cleanup(connection.curl);
    return result;
}

static PlexDiscoveryIO verify_identity(PlexDiscoveryAccount *account,const PlexResourceConnection *conn,
                                       const char *identifier,MediaConnection *connection) {
    char identity[16385];
    size_t length;
    return pms_request(account,conn,identifier,NULL,NULL,identity,sizeof identity,&length,NULL,NULL,NULL,connection);
}

PlexDiscoveryIO plex_media_prepare_http(PlexLibraryServer *server,const char *ca,volatile int *cancelled) {
    if(!plex_media_http_available(server)) return PLEX_DISC_IO_UNSUPPORTED;
    crypto_wipe(server->http_delegation,sizeof server->http_delegation);
    if(!valid_pms_token(server->token,sizeof server->token)) return PLEX_DISC_IO_AUTH;
    PlexDiscoveryAccount account={0};
    account.ca_file=ca;
    account.cancelled=cancelled;
    MediaConnection connection={0};
    connection.curl=curl_easy_init();
    if(!connection.curl) return PLEX_DISC_IO_SETUP;
    PlexDiscoveryIO result=verify_identity(&account,&server->connection,server->identifier,&connection);
    if(result!=PLEX_DISC_IO_OK) {
        curl_easy_cleanup(connection.curl);
        return result;
    }
    MediaTransfer transfer={0};
    transfer.delegation=1;
    transfer.path="/security/token?type=delegation&scope=all";
    transfer.connection=&connection;
    char body[1024];
    size_t length=0;
    result=pms_request(&account,&server->connection,server->identifier,NULL,server->token,
        body,sizeof body,&length,NULL,&transfer,NULL,NULL);
    curl_easy_cleanup(connection.curl);
    const int granted=result==PLEX_DISC_IO_OK &&
        plex_library_delegation_token(body,length,server->http_delegation,sizeof server->http_delegation) &&
        distinct_from_account(server,server->http_delegation);
    crypto_wipe(body,sizeof body);
    if(granted) return PLEX_DISC_IO_OK;
    crypto_wipe(server->http_delegation,sizeof server->http_delegation);
    if(result==PLEX_DISC_IO_TLS || result==PLEX_DISC_IO_CANCELLED) return result;
    return plex_media_http_server_fallback(server);
}

enum { PART_BLOCK=512*1024, PART_WINDOW=2*PART_BLOCK, PART_WINDOWS=3, PART_OPEN_LIMIT=128 };
typedef struct {
    uint64_t offset,used_at;
    size_t length;
    char data[PART_WINDOW+1];
} PartWindow;
struct PlexPartReader {
    const PlexLibraryServer *server;
    PlexTransportStats *stats;
    MediaConnection connection;
    PlexDiscoveryAccount account;
    const char *path,*session;
    PlexMediaScheme scheme;
    uint64_t size,reads,touches,opening_at;
    char etag[128];
    uint64_t payload,previous_end;
    int opening;
    PlexDiscoveryIO error;
    // Only the fetch thread accesses curl while its destination is reserved.
    PartWindow *pending,*spill;
    unsigned last_fill_ms;
    uint64_t pending_offset, dispatch_at, read_wait_us;
    int async_failed, fetch_finished;
#ifdef __PPU__
    sys_ppu_thread_t fetch_thread;
#else
    pthread_t fetch_thread;
#endif
    PartWindow windows[PART_WINDOWS];
};

static int part_window_fill(PlexPartReader *reader,PartWindow *window,uint64_t position,size_t span) {
    if(reader->opening) {
        const uint64_t elapsed=media_millis()-reader->opening_at;
        if(elapsed>=20000 || reader->reads>=PART_OPEN_LIMIT) {
            reader->error=elapsed>=20000?PLEX_DISC_IO_TIMEOUT:PLEX_DISC_IO_TOO_LARGE;
            magnolia_play_event(MAG_RANGE_REQUEST,-(int)(reader->reads+1),reader->error,(int)elapsed);
            return 0;
        }
    }
    const uint64_t last_possible=position<=INT64_MAX-span?
        position+span-1:INT64_MAX-1;
    const uint64_t last=reader->size && last_possible>=reader->size?reader->size-1:last_possible;
    char spec[48];
    snprintf(spec,sizeof spec,"%llu-%llu",(unsigned long long)position,(unsigned long long)last);
    PartRange range={0};
    MediaTransfer transfer={0};
    transfer.path=reader->path;
    transfer.client_id=reader->server->client_id;
    transfer.session=reader->session;
    transfer.scheme=reader->scheme;
    transfer.connection=&reader->connection;
    transfer.stats=reader->stats;
    transfer.range=&range;
    transfer.range_spec=spec;
    transfer.spill=reader->spill?reader->spill->data:NULL;
    transfer.range_etag=reader->etag;
    size_t length=0;
    ++reader->reads;
    const uint64_t began=media_millis();
    reader->error=pms_request(&reader->account,&reader->server->connection,
        reader->server->identifier,NULL,media_token(reader->server,reader->scheme),
        window->data,sizeof window->data,
        &length,NULL,&transfer,NULL,NULL);
    publish_socket_stats(reader->stats,&reader->connection);
    if(reader->stats) {
        __atomic_add_fetch(&reader->stats->callback_count,transfer.callback_count,__ATOMIC_RELAXED);
        __atomic_add_fetch(&reader->stats->callback_bytes,transfer.callback_bytes,__ATOMIC_RELAXED);
        unsigned maximum=__atomic_load_n(&reader->stats->callback_max_bytes,__ATOMIC_RELAXED);
        while(maximum<transfer.callback_max && !__atomic_compare_exchange_n(&reader->stats->callback_max_bytes,
            &maximum,transfer.callback_max,0,__ATOMIC_RELAXED,__ATOMIC_RELAXED)) {}
    }
    if(reader->error==PLEX_DISC_IO_OK && (transfer.status!=206 || range.invalid || range.headers!=1 || range.start!=position ||
       (reader->size && reader->size!=range.total) ||
       (reader->etag[0] && range.etag[0] && strcmp(reader->etag,range.etag)) ||
       range.end!=(last<range.total?last:range.total-1) || length!=range.end-range.start+1))
        reader->error=PLEX_DISC_IO_RESPONSE;
    if(reader->error!=PLEX_DISC_IO_OK) {
        if(reader->opening) magnolia_play_event(MAG_RANGE_REQUEST,(int)reader->reads,
            reader->error,(int)(media_millis()-began));
        return 0;
    }
    if(!reader->size) reader->size=range.total;
    if(reader->reads==1) strcpy(reader->etag,range.etag);
    reader->last_fill_ms=(unsigned)(media_millis()-began);
    if(reader->stats) {
        const uint64_t end=media_millis();
        reader->payload+=length;
        const uint64_t elapsed=end-reader->opening_at;
        __atomic_store_n(&reader->stats->payload_kbps,elapsed?(unsigned)(reader->payload*8/elapsed):0,__ATOMIC_RELAXED);
        __atomic_store_n(&reader->stats->request_gap_ms,reader->previous_end?(unsigned)(began-reader->previous_end):0,__ATOMIC_RELAXED);
        __atomic_store_n(&reader->stats->new_connections,transfer.new_connections,__ATOMIC_RELAXED);
        reader->previous_end=end;
        __atomic_store_n(&reader->stats->range_last_ms,(unsigned)(media_millis()-began),__ATOMIC_RELAXED);
        __atomic_store_n(&reader->stats->range_last_bytes,(unsigned)length,__ATOMIC_RELAXED);
        __atomic_store_n(&reader->stats->range_requests,(unsigned)reader->reads,__ATOMIC_RELEASE);
    }
    window->offset=position;
    window->length=length>PART_WINDOW?PART_WINDOW:length;
    if(reader->spill) {
        reader->spill->offset=position+window->length;
        reader->spill->length=length-window->length;
    }

    return 1;
}

PlexDiscoveryIO plex_part_open(const PlexLibraryServer *server,const char *ca,volatile int *cancelled,
    const char *path,const char *session,PlexMediaScheme scheme,PlexTransportStats *stats,
    PlexPartReader **out,uint64_t *size) {
    if(!out || !size) return PLEX_DISC_IO_SETUP;
    *out=NULL;
    *size=0;
    if(!server || !ca || !plex_part_path(path) || !session || strlen(session)!=32 ||
       strspn(session,"0123456789abcdef")!=32 ||
       strnlen(server->client_id,sizeof server->client_id)!=36 ||
       strspn(server->client_id,"0123456789abcdef-")!=36) return PLEX_DISC_IO_SETUP;
    if(scheme==PLEX_MEDIA_HTTP && !plex_media_http_available(server)) return PLEX_DISC_IO_UNSUPPORTED;
    size_t token=strnlen(server->token,sizeof server->token);
    if(!token || token>=sizeof server->token ||
       strspn(server->token,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-")!=token)
        return PLEX_DISC_IO_AUTH;
    PlexDiscoveryAccount account={0};
    account.ca_file=ca;
    account.cancelled=cancelled;
    const uint64_t verify_started=media_millis();
    PlexDiscoveryIO rc=verify_identity(&account,&server->connection,server->identifier,NULL);
    magnolia_play_event(MAG_RANGE_STARTUP,PLEX_RANGE_IDENTITY,rc,(int)(media_millis()-verify_started));
    if(rc!=PLEX_DISC_IO_OK) return rc;
    PlexPartReader *reader=calloc(1,sizeof *reader);
    if(!reader) return PLEX_DISC_IO_SETUP;
    reader->account=account;
    reader->server=server;
    reader->stats=stats;
    reader->path=path;
    reader->session=session;
    reader->scheme=scheme;
    reader->opening=1;
    reader->opening_at=media_millis();
    reader->connection.curl=curl_easy_init();
    if(!reader->connection.curl || !part_window_fill(reader,&reader->windows[0],0,PART_BLOCK)) {
        rc=reader->connection.curl?reader->error:PLEX_DISC_IO_SETUP;
        plex_part_close(reader);
        return rc;
    }
    *out=reader;
    *size=reader->size;
    return PLEX_DISC_IO_OK;
}

#ifdef __PPU__
static void fetch_next_window(void *context) {
#else
static void *fetch_next_window(void *context) {
#endif
    PlexPartReader *reader=context;
    if(reader->stats) __atomic_store_n(&reader->stats->dispatch_us,
        (unsigned)(plex_media_micros()-reader->dispatch_at),__ATOMIC_RELAXED);
    if(!part_window_fill(reader,reader->pending,reader->pending_offset,reader->spill?2*PART_WINDOW:PART_WINDOW))
        reader->pending->length=0;
    // Last access by this thread, including the cancellation and error paths.
    __atomic_store_n(&reader->fetch_finished,1,__ATOMIC_RELEASE);
#ifdef __PPU__
    sysThreadExit(0);
#else
    return NULL;
#endif
}

static void finish_prefetch(PlexPartReader *reader) {
    if(!reader->pending) return;
#ifdef __PPU__
    uint64_t status;
    int joined=sysThreadJoin(reader->fetch_thread,&status);
#else
    int joined=pthread_join(reader->fetch_thread,NULL);
#endif
    if(joined) {
        // A join error alone cannot release curl or the reserved window.
        while(!__atomic_load_n(&reader->fetch_finished,__ATOMIC_ACQUIRE)) usleep(1000);
        reader->async_failed=1;
    }
    if(reader->spill) reader->spill->used_at=++reader->touches;
    reader->spill=NULL;
    reader->pending->used_at=++reader->touches;
    reader->pending=NULL;
}

static void prefetch_after(PlexPartReader *reader,PartWindow *current) {
    if(reader->opening || reader->async_failed) return;
    if(reader->pending) {
        if(!__atomic_load_n(&reader->fetch_finished,__ATOMIC_ACQUIRE)) return;
        finish_prefetch(reader);
        if(reader->async_failed || reader->error!=PLEX_DISC_IO_OK) return;
    }
    if(reader->error!=PLEX_DISC_IO_OK) return;
    uint64_t next=current->offset+current->length;
    if(next>=reader->size) return;
    PartWindow *ahead=NULL;
    for(int i=0;i<PART_WINDOWS;++i) {
        PartWindow *w=&reader->windows[i];
        if(w->offset==next && w->length) {
            ahead=w;
            next+=w->length;
            break;
        }
    }
    if(next>=reader->size) return;
    PartWindow *victim=NULL;
    for(int i=0;i<PART_WINDOWS;++i) {
        PartWindow *w=&reader->windows[i];
        if(w->offset==next && w->length) return;
        if(w!=current && w!=ahead && (!victim || w->used_at<victim->used_at)) victim=w;
    }
    __atomic_store_n(&reader->fetch_finished,0,__ATOMIC_RELAXED);
    reader->pending=victim;
    // A sequential request can span both free windows. Keep the current
    // window readable and publish neither destination until 206 validation.
    if(!ahead && current->length==PART_WINDOW && reader->last_fill_ms<3000 &&
       reader->size-next>PART_WINDOW) {
        for(int i=0;i<PART_WINDOWS;++i)
            if(&reader->windows[i]!=current && &reader->windows[i]!=victim)
                reader->spill=&reader->windows[i];
    }
    reader->pending_offset=next;
    reader->dispatch_at=plex_media_micros();
#ifdef __PPU__
    char name[]="magnolia_range";
    int rc=sysThreadCreate(&reader->fetch_thread,fetch_next_window,reader,1500,96*1024,THREAD_JOINABLE,name);
#else
    int rc=pthread_create(&reader->fetch_thread,NULL,fetch_next_window,reader);
#endif
    if(rc) { reader->spill=NULL; reader->pending=NULL; reader->async_failed=1; }
}

uint64_t plex_part_wait_us(const PlexPartReader *reader) { return reader->read_wait_us; }

static void record_read_wait(PlexPartReader *reader,uint64_t began) {
    reader->read_wait_us+=plex_media_micros()-began;
    if(reader->stats) __atomic_store_n(&reader->stats->read_wait_ms,
        (unsigned)(reader->read_wait_us/1000),__ATOMIC_RELAXED);
}

int plex_part_read(void *context,uint64_t position,uint8_t *out,int count) {
    PlexPartReader *reader=context;
    if(!reader || !out || count<0 || (!reader->pending && reader->error!=PLEX_DISC_IO_OK)) return -1;
    if(reader->account.cancelled && __atomic_load_n(reader->account.cancelled,__ATOMIC_ACQUIRE)) {
        finish_prefetch(reader);
        reader->error=PLEX_DISC_IO_CANCELLED;
        return -1;
    }
    int copied=0;
    while(copied<count && position<reader->size) {
        const uint64_t aligned=position-position%PART_BLOCK;
        PartWindow *entry=NULL,*victim=&reader->windows[0];
        int sequential=0;
        for(int i=0;i<PART_WINDOWS;++i) {
            PartWindow *window=&reader->windows[i];
            if(window==reader->pending || window==reader->spill) continue;
            if(position>=window->offset && position-window->offset<window->length) { entry=window; break; }
            if(window->length && window->offset+window->length==aligned) sequential=1;
            if(!reader->pending && window->used_at<victim->used_at) victim=window;
        }
        if(!entry && reader->pending) {
            const uint64_t began=plex_media_micros();
            finish_prefetch(reader);
            record_read_wait(reader,began);
            if(reader->error!=PLEX_DISC_IO_OK) return -1;
            continue;
        }
        if(!entry) {
            // Sparse headers and seek probes keep a small read; sustained
            // streaming amortizes HTTP latency on the already reused TLS link.
            const size_t span=!reader->opening && sequential?PART_WINDOW:PART_BLOCK;
            const uint64_t began=plex_media_micros();
            int ok=part_window_fill(reader,victim,aligned,span);
            record_read_wait(reader,began);
            if(!ok) return -1;
            entry=victim;
        }
        size_t offset=(size_t)(position-entry->offset), bytes=entry->length-offset;
        if(bytes>(size_t)(count-copied)) bytes=(size_t)(count-copied);
        if(offset+bytes>=entry->length/4) prefetch_after(reader,entry);
        memcpy(out+copied,entry->data+offset,bytes);
        entry->used_at=++reader->touches;
        copied+=(int)bytes;
        position+=bytes;
    }
    return copied;
}
void plex_part_started(PlexPartReader *reader) {
    if(!reader) return;
    reader->opening=0;
#ifdef PLEX_TEST_NBIO
    reader->async_failed=getenv("MAGNOLIA_TEST_SERIAL")!=NULL;
#endif
}
PlexDiscoveryIO plex_part_error(const PlexPartReader *reader) { return reader->pending?PLEX_DISC_IO_OK:reader->error; }
void plex_part_close(PlexPartReader *reader) {
    if(!reader) return;
    finish_prefetch(reader);
    if(reader->connection.curl) curl_easy_cleanup(reader->connection.curl);
    free(reader);
}

PlexDiscoveryIO plex_pms_probe(void *ctx,const PlexDiscoveredServer *server,size_t candidate) {
    PlexDiscoveryAccount *account=ctx;
    if(!account || !account->ca_file || !server || candidate>=server->connection_count) {
        diagnostic(account,PLEX_PROBE_RESULT,1);
        return PLEX_DISC_IO_SETUP;
    }
    return verify_identity(account,&server->connections[candidate],server->identifier,NULL);
}

static int subtitle_session_id(char out[37]) {
    unsigned char bytes[16];
#ifdef __PPU__
    if(sysGetRandomNumber(bytes,sizeof bytes)!=0) return 0;
#else
    if(getrandom(bytes,sizeof bytes,0)!=(ssize_t)sizeof bytes) return 0;
#endif
    static const char hex[]="0123456789abcdef";
    bytes[6]=(bytes[6]&15)|0x40;
    bytes[8]=(bytes[8]&63)|0x80;
    unsigned used=0;
    for(unsigned i=0;i<sizeof bytes;++i) {
        if(i==4 || i==6 || i==8 || i==10) out[used++]='-';
        out[used++]=hex[bytes[i]>>4];
        out[used++]=hex[bytes[i]&15];
    }
    out[used]=0;
    return 1;
}

PlexDiscoveryIO plex_art_fetch_reused(void **handle,const PlexLibraryServer *server,const char *ca,
    volatile int *cancelled,const PlexLibraryRequest *request,char *body,size_t capacity,
    size_t *length,int *offset,int *total,void (*trace)(void *,int,int),void *context) {
    if(!server || !ca || !request || !body || capacity<2 || !length || !offset || !total)
        return PLEX_DISC_IO_SETUP;
    *length=0;
    size_t token_len=strnlen(server->token,sizeof server->token);
    if(!token_len || token_len>=sizeof server->token ||
       strspn(server->token,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-")!=token_len)
        return PLEX_DISC_IO_AUTH;
    /* Recheck identity whenever a job opens a new transfer. The same verified
       hostname and numeric route are used for the credentialed request. */
    PlexDiscoveryAccount account={0};
    char subtitle_session[37];
    account.ca_file=ca;
    account.cancelled=cancelled;
    if(request->kind==PLEX_LIB_EXTRACT_SUBTITLE) {
        if(request->subtitle_part_id<=0 || request->offset<=0 || strnlen(server->client_id,sizeof server->client_id)!=36 ||
           strspn(server->client_id,"0123456789abcdef-")!=36 ||
           !subtitle_session_id(subtitle_session)) return PLEX_DISC_IO_SETUP;
        account.subtitle_client_id=server->client_id;
        account.subtitle_session=subtitle_session;
    }
    account.probe_diagnostic=trace;
    account.probe_diagnostic_context=context;
    CURL *connection=handle && *handle?(CURL *)*handle:curl_easy_init();
    if(handle) *handle=connection;
    if(!connection) return PLEX_DISC_IO_SETUP;
    char identity[16385];
    size_t identity_length=0;
    diagnostic(&account,PLEX_PROBE_LIBRARY_IDENTITY,0);
    PlexDiscoveryIO result=pms_request(&account,&server->connection,server->identifier,
        NULL,NULL,identity,sizeof identity,&identity_length,NULL,NULL,connection,NULL);
    if(result!=PLEX_DISC_IO_OK) {
        if(handle) *handle=NULL;
        curl_easy_cleanup(connection);
        return result;
    }
    PageHeaders page={-1,-1,0};
    const size_t limit=request->kind==PLEX_LIB_ART?PLEX_ART_BODY:
        request->kind==PLEX_LIB_SUBTITLE && request->offset==PLEX_SUB_PGS?PLEX_PGS_BODY:
        request->kind==PLEX_LIB_SUBTITLE || request->kind==PLEX_LIB_EXTRACT_SUBTITLE?
        PLEX_SUBTITLE_BODY:PLEX_LIBRARY_BODY;
    if(capacity>limit+1) capacity=limit+1;
    if(request->kind==PLEX_LIB_EXTRACT_SUBTITLE) {
        // The subtitle-only endpoint serves the Part's selected track.
        // Bind the user's explicit selection before asking for its text.
        PlexLibraryRequest select={.kind=PLEX_LIB_SELECT_SUBTITLE,.id=request->subtitle_part_id,.offset=request->offset};
        diagnostic(&account,PLEX_PROBE_SUBTITLE_SELECT,0);
        result=pms_request(&account,&server->connection,server->identifier,&select,
            server->token,body,capacity,length,&page,NULL,connection,NULL);
        *length=0;
    }
    if(result==PLEX_DISC_IO_OK) {
        diagnostic(&account,PLEX_PROBE_LIBRARY_REQUEST,0);
        result=pms_request(&account,&server->connection,server->identifier,request,
            server->token,body,capacity,length,&page,NULL,connection,NULL);
        if(request->kind==PLEX_LIB_EXTRACT_SUBTITLE && result==PLEX_DISC_IO_HTTP &&
           (page.http==400 || page.http==404) &&
           !(cancelled && __atomic_load_n(cancelled,__ATOMIC_ACQUIRE))) {
            // Some PMS versions expose subtitle-only output under the video namespace.
            PlexLibraryRequest alternate=*request;
            alternate.subtitle_video_endpoint=1;
            result=pms_request(&account,&server->connection,server->identifier,&alternate,
                server->token,body,capacity,length,&page,NULL,connection,NULL);
        }
    }
    if(!handle || result!=PLEX_DISC_IO_OK) {
        if(handle) *handle=NULL;
        curl_easy_cleanup(connection);
    }
    *offset=page.offset;
    *total=page.total;
    return result;
}

void plex_art_close_handle(void **handle) {
    if(*handle) curl_easy_cleanup(*handle);
    *handle=NULL;
}
PlexDiscoveryIO plex_library_fetch_observed(const PlexLibraryServer *server,const char *ca,
    volatile int *cancelled,const PlexLibraryRequest *request,char *body,size_t capacity,
    size_t *length,int *offset,int *total,void (*trace)(void *,int,int),void *context) {
    return plex_art_fetch_reused(NULL,server,ca,cancelled,request,body,capacity,length,offset,total,trace,context);
}

PlexDiscoveryIO plex_library_fetch(const PlexLibraryServer *server,const char *ca,
    volatile int *cancelled,const PlexLibraryRequest *request,char *body,size_t capacity,
    size_t *length,int *offset,int *total) {
    return plex_library_fetch_observed(server,ca,cancelled,request,body,capacity,length,
        offset,total,NULL,NULL);
}

enum { MEDIA_MANIFEST_CAP=192*1024 };
static char media_text[MEDIA_MANIFEST_CAP+1];

static void media_identity_diagnostic(void *context,int event,int code) {
    if(event==PLEX_PROBE_HTTP_RECEIVED) ((PlexPlayDiagnostic *)context)->http=code;
}

static PlexDiscoveryIO media_request(MediaConnection *connection,PlexDiscoveryAccount *account,const PlexLibraryServer *server,
    const char *path,const PlexPlayPlan *profile,const char *session,int stop,PlexMediaScheme scheme,
    PlexMediaWrite sink,void *context,int stage,PlexPlayDiagnostic *diag,size_t *length,
    PlexTransportStats *stats,int sequence,unsigned media_ms,uint64_t previous_end) {
    MediaTransfer media={0};
    media.path=path; media.plan=profile; media.session=session; media.client_id=server->client_id;
    media.write=sink; media.context=context; media.stop=stop;
    media.scheme=scheme;
    media.connection=connection;
    media.stats=stats;
    if(stats) media.stats_payload_base=__atomic_load_n(&stats->payload_bytes_total,__ATOMIC_RELAXED);
    media.request_ms=media_millis();
    if(stats) __atomic_store_n(&stats->active_segment,(unsigned)sequence,__ATOMIC_RELAXED);
    // Negotiation may have already opened the socket used for the body.
    publish_socket_stats(stats,connection);
    char unused[1];
    char *body=sink || stop?unused:media_text;
    size_t capacity=sink || stop?sizeof unused:sizeof media_text;
    PlexDiscoveryIO rc=pms_request(account,&server->connection,server->identifier,NULL,
        media_token(server,scheme),
        body,capacity,length,NULL,&media,NULL,NULL);
    publish_socket_stats(stats,connection);
    if(stats) {
        __atomic_add_fetch(&stats->callback_count,media.callback_count,__ATOMIC_RELAXED);
        __atomic_add_fetch(&stats->callback_bytes,media.callback_bytes,__ATOMIC_RELAXED);
        unsigned maximum=__atomic_load_n(&stats->callback_max_bytes,__ATOMIC_RELAXED);
        while(maximum<media.callback_max && !__atomic_compare_exchange_n(&stats->callback_max_bytes,
            &maximum,media.callback_max,0,__ATOMIC_RELAXED,__ATOMIC_RELAXED)) {}
    }
    if(stats && stage==PLEX_STAGE_SEGMENT) {
        uint64_t elapsed=media_millis()-media.request_ms;
        __atomic_store_n(&stats->segment,(unsigned)sequence,__ATOMIC_RELAXED);
        __atomic_store_n(&stats->bytes,media.streamed>UINT_MAX?UINT_MAX:(unsigned)media.streamed,__ATOMIC_RELAXED);
        __atomic_store_n(&stats->duration_ms,(unsigned)elapsed,__ATOMIC_RELAXED);
        __atomic_store_n(&stats->segment_sink_ms,(unsigned)media.sink_ms,__ATOMIC_RELAXED);
        // A short or cancelled response cannot be counted as playable time.
        __atomic_store_n(&stats->media_ms,rc==PLEX_DISC_IO_OK?media_ms:0,__ATOMIC_RELAXED);
        __atomic_store_n(&stats->first_body_ms,media.first_byte_ms?(unsigned)(media.first_byte_ms-media.request_ms):0,__ATOMIC_RELAXED);
        __atomic_store_n(&stats->request_gap_ms,previous_end?(unsigned)(media.request_ms-previous_end):0,__ATOMIC_RELAXED);
        __atomic_store_n(&stats->new_connections,media.new_connections,__ATOMIC_RELAXED);
        __atomic_store_n(&stats->wait_ms,media.first_byte_ms?(unsigned)(media.first_byte_ms-
            (previous_end?previous_end:media.request_ms)):(unsigned)elapsed,__ATOMIC_RELAXED);
        if(rc!=PLEX_DISC_IO_OK && rc!=PLEX_DISC_IO_CANCELLED)
            __atomic_add_fetch(&stats->failures,1,__ATOMIC_RELAXED);
    }
    if(diag) {
        diag->stage=stage;
        diag->http=media.status;
        if(rc!=PLEX_DISC_IO_OK && !sink) {
            PlexPlayDiagnostic error={0};
            error.http=media.status;
            plex_error_decision(body,*length,&error);
            if(!diag->confirmed) *diag=error;
            else {
                diag->reason=error.reason;
                memcpy(diag->hint,error.hint,sizeof diag->hint);
            }
            diag->stage=stage;
        }
    }
    return rc;
}

static PlexDiscoveryIO negotiate_media(MediaConnection *connection,PlexDiscoveryAccount *account,
    const PlexLibraryServer *server,int id,const char *session,PlexPlayPlan *plan,PlexPlayDiagnostic *diag,
    PlexHlsAudioAttempt audio_attempt) {
    char path[600];
    size_t length;
    const struct { PlexAudioCodec codec; int channels; } alternatives[]={
        {PLEX_CODEC_EAC3,8},{PLEX_CODEC_EAC3,6},{PLEX_CODEC_AAC,8},
        {PLEX_CODEC_AAC,6},{PLEX_CODEC_AC3,6}};
    const int surround=plan->source_channels>=6 && !plan->copy_audio &&
        (plan->mode==PLEX_PLAN_AUDIO || plan->mode==PLEX_PLAN_VIDEO);
    const unsigned count=sizeof alternatives/sizeof *alternatives;
    for(unsigned i=surround?0:count;i<=count;++i) {
        PlexPlayPlan proposal=*plan;
        const int alternate=i<count;
        if(alternate) {
            if(audio_attempt==PLEX_HLS_AUDIO_AAC && alternatives[i].codec!=PLEX_CODEC_AAC) continue;
            if(audio_attempt==PLEX_HLS_AUDIO_SURROUND && alternatives[i].codec==PLEX_CODEC_AC3) continue;
            if(alternatives[i].channels>plan->source_channels) continue;
            if(plan->max_conversion_channels && alternatives[i].channels>plan->max_conversion_channels)
                continue;
            proposal.audio=alternatives[i].codec;
            proposal.channels=alternatives[i].channels;
        }
        if(!plex_plan_request(&proposal,id,session,PLEX_STAGE_DECISION,path,sizeof path)) return PLEX_DISC_IO_SETUP;
        memset(diag,0,sizeof *diag);
        PlexDiscoveryIO rc=media_request(connection,account,server,path,&proposal,session,0,PLEX_MEDIA_HTTPS,NULL,NULL,
            PLEX_STAGE_DECISION,diag,&length,NULL,0,0,0);
        if(rc!=PLEX_DISC_IO_OK) {
            magnolia_audio_decision(proposal.audio,diag->audio_action,-(int)rc);
            magnolia_play_event(MAG_HLS_DECISION,proposal.audio,diag->video_action,diag->audio_action);
            if(alternate && rc==PLEX_DISC_IO_HTTP &&
               (diag->http==400 || diag->reason==PLEX_REASON_AUDIO || diag->reason==PLEX_REASON_PROFILE))
                continue;
            return rc;
        }
        const int confirmed=plex_decision(media_text,length,&proposal,diag);
        magnolia_audio_decision(proposal.audio,diag->audio_action,diag->reason);
        magnolia_play_event(MAG_HLS_DECISION,proposal.audio,diag->video_action,diag->audio_action);
        if(!confirmed) magnolia_play_event(MAG_COPY_CODES,diag->general_code,diag->transcode_code,diag->direct_code);
        if(confirmed &&
           (!alternate || diag->accepted_channels==proposal.channels)) {
            *plan=proposal;
            return PLEX_DISC_IO_OK;
        }
        if(!alternate || (diag->reason && diag->reason!=PLEX_REASON_AUDIO && diag->reason!=PLEX_REASON_PROFILE))
            return diag->reason?PLEX_DISC_IO_HTTP:PLEX_DISC_IO_RESPONSE;
    }
    return PLEX_DISC_IO_UNSUPPORTED;
}

static void hls_phase(const MediaConnection *connection,int phase) {
    const uint64_t elapsed=media_millis()-connection->startup_begin;
    magnolia_play_event(MAG_HLS_PHASE,phase,elapsed>INT_MAX?INT_MAX:(int)elapsed,
        elapsed<PLEX_HLS_STARTUP_MS?PLEX_HLS_STARTUP_MS-(int)elapsed:0);
}

static PlexDiscoveryIO fetch_media(MediaConnection *connection,PlexDiscoveryAccount *account,
    const PlexLibraryServer *server,int id,const char *session,PlexPlayPlan *plan,
    PlexMediaWrite sink,void *context,PlexPlayDiagnostic *diag,PlexTransportStats *stats) {
    volatile int *cancelled=account->cancelled;
    char path[600];
    size_t length=0;
    if(stats) __atomic_store_n(&stats->startup_stage,PLEX_STAGE_DECISION,__ATOMIC_RELAXED);
    // The accepted HLS route cannot supply embedded tracks from the original Part.
    plan->range_failed=1;
    plan->hls_start_ms_plus_one=0;
    plex_hls_prepare_video(plan);
    // Share the existing decision, manifest and initial data time budgets
    // across HLS startup. Extra proposals and playlist polls cannot renew them.
    const int gated=stats && stats->gate_required;
    if(gated && !stats->hls_began_ms) stats->hls_began_ms=media_millis();
    connection->startup_begin=gated?stats->hls_began_ms:media_millis();
    const uint64_t startup_limit=connection->startup_begin+PLEX_HLS_STARTUP_MS;
    connection->startup_deadline=startup_limit;
    connection->startup_gate=gated?stats:NULL;
    const int trial=plex_hls_lossless_trial(plan);
    const PlexHlsAudioAttempt audio_attempt=stats?stats->hls_audio_attempt:PLEX_HLS_AUDIO_INITIAL;
    if(gated && trial)
        connection->startup_deadline=connection->startup_begin+PLEX_HLS_STARTUP_MS/3;
    else if(gated && audio_attempt==PLEX_HLS_AUDIO_SURROUND)
        connection->startup_deadline=connection->startup_begin+2*PLEX_HLS_STARTUP_MS/3;
    magnolia_play_event(MAG_HLS_POLICY,plan->mode==PLEX_PLAN_VIDEO,plan->media_scheme,
        plan->media_ceiling_kbps);
    if(plan->http_video_target_kbps || plan->mode==PLEX_PLAN_VIDEO)
        magnolia_play_event(MAG_HLS_VIDEO,plan->width,plan->height,
            plan->http_video_target_kbps?plan->http_video_target_kbps:plan->kbps);
    if(audio_attempt==PLEX_HLS_AUDIO_INITIAL) plex_hls_prepare_audio(plan);
    hls_phase(connection,PLEX_STAGE_DECISION);
    PlexDiscoveryIO result=negotiate_media(connection,account,server,id,session,plan,diag,audio_attempt);
    if(result!=PLEX_DISC_IO_OK) {
        if(trial || audio_attempt!=PLEX_HLS_AUDIO_INITIAL) goto hls_finished;
        const int lossless_copy=plan->copy_audio &&
            (plan->audio==PLEX_CODEC_TRUEHD || (plan->audio==PLEX_CODEC_DTS && plex_dts_hd(plan->source_audio)));
        const int refused_lossless=result==PLEX_DISC_IO_HTTP && lossless_copy &&
            (diag->reason==PLEX_REASON_AUDIO || diag->reason==PLEX_REASON_PROFILE);
        if((plan->mode!=PLEX_PLAN_VIDEO && plan->mode!=PLEX_PLAN_REMUX) ||
           (!plan->copy_audio && plan->mode!=PLEX_PLAN_REMUX) ||
           (!refused_lossless && (diag->reason!=PLEX_REASON_AUDIO || diag->general_code!=1001 ||
           (diag->transcode_code && diag->transcode_code!=1001) ||
           diag->audio_action!=PLEX_DECISION_CONVERT)))
            goto hls_finished;
        if(plan->mode==PLEX_PLAN_REMUX) plan->mode=PLEX_PLAN_AUDIO;
        plan->audio=PLEX_CODEC_AAC;
        plan->channels=2;
        plan->copy_audio=0;
        result=negotiate_media(connection,account,server,id,session,plan,diag,audio_attempt);
        if(result!=PLEX_DISC_IO_OK) goto hls_finished;
    }

    if(gated && !trial && audio_attempt==PLEX_HLS_AUDIO_INITIAL && plex_hls_audio_retryable(plan))
        connection->startup_deadline=connection->startup_begin+PLEX_HLS_STARTUP_MS/2;
    if(!plex_plan_request(plan,id,session,PLEX_STAGE_START,path,sizeof path)) return PLEX_DISC_IO_SETUP;
    if(stats) __atomic_store_n(&stats->startup_stage,PLEX_STAGE_START,__ATOMIC_RELAXED);
    hls_phase(connection,PLEX_STAGE_START);
    result=media_request(connection,account,server,path,plan,session,0,PLEX_MEDIA_HTTPS,NULL,NULL,
        PLEX_STAGE_START,diag,&length,NULL,0,0,0);
    magnolia_play_event(MAG_HLS_STARTUP,PLEX_STAGE_START,diag->http,result);
    if(result==PLEX_DISC_IO_OK) {
        int wanted=-1, followed=0, refreshed=0, missing_segment=-1, missing_attempts=0;
        int announced_wait=0;
        uint64_t idle=media_millis();
        uint64_t previous_end=0;
        for(;;) {
            if(cancelled && __atomic_load_n(cancelled,__ATOMIC_ACQUIRE)) { result=PLEX_DISC_IO_CANCELLED; break; }
            if(startup_pending(connection) && media_millis()>=connection->startup_deadline) {
                result=PLEX_DISC_IO_TIMEOUT;
                break;
            }
            PlexHlsEntry entry;
            if(!plex_hls_parse(media_text,length,path,wanted,plan->offset_ms,plan->part_duration_ms,&entry) || (entry.master && followed)) {
                diag->reason=PLEX_REASON_PLAYLIST;
                result=PLEX_DISC_IO_UNSUPPORTED;
                break;
            }
            if(entry.master) {
                strcpy(path,entry.path);
                followed=1;
                hls_phase(connection,PLEX_STAGE_PLAYLIST);
            } else if(entry.path[0]) {
                size_t ignored;
                const int preparing=startup_pending(connection);
                if(wanted<0 || preparing) {
                    if(stats && __atomic_load_n(&stats->startup_stage,__ATOMIC_RELAXED)!=PLEX_STAGE_FORMAT)
                        __atomic_store_n(&stats->startup_stage,PLEX_STAGE_SEGMENT,__ATOMIC_RELAXED);
                    if(wanted<0) magnolia_play_event(MAG_HLS_STARTUP,PLEX_STAGE_SEGMENT,0,entry.sequence);
                }
                result=media_request(connection,account,server,entry.path,NULL,session,0,plan->media_scheme,sink,context,
                    PLEX_STAGE_SEGMENT,diag,&ignored,stats,entry.sequence,entry.media_ms,previous_end);
                previous_end=media_millis();
                if(preparing && (result!=PLEX_DISC_IO_OK || wanted<0 || !startup_pending(connection)))
                    magnolia_play_event(MAG_HLS_SEGMENT,entry.sequence,diag->http,result);
                if(result==PLEX_DISC_IO_OK && preparing && stats && stats->startup_segment &&
                   !stats->startup_segment(entry.sequence,entry.media_ms,
                           __atomic_load_n(&stats->bytes,__ATOMIC_RELAXED))) {
                    diag->reason=PLEX_REASON_HLS_INIT;
                    result=PLEX_DISC_IO_UNSUPPORTED;
                    break;
                }
                if(result==PLEX_DISC_IO_OK) {
                    if(!gated) connection->startup_deadline=0;
                    wanted=entry.sequence+1;
                    if(preparing && entry.sequence==0 && entry.resume_sequence>0 && stats &&
                       __atomic_load_n(&stats->bytes,__ATOMIC_RELAXED)==PLEX_TS_PACKET) {
                        wanted=entry.resume_sequence;
                        plan->hls_start_ms_plus_one=entry.resume_start_ms+1;
                    }
                    refreshed=0;
                    missing_segment=-1;
                    missing_attempts=0;
                    announced_wait=0;
                    idle=media_millis();
                    /* Segment reads never overwrite the manifest buffer. */
                    continue;
                }
                if(result!=PLEX_DISC_IO_HTTP || diag->http!=404) {
                    if(diag->http==200 && result==PLEX_DISC_IO_UNSUPPORTED)
                        diag->reason=PLEX_REASON_HLS_SEGMENT;
                    break;
                }
                // Retry the same sequence, never a partial payload. Allow
                // up to three refreshes while the server is still starting.
                if(preparing && entry.sequence==0 && entry.resume_sequence>0) {
                    wanted=entry.resume_sequence;
                    plan->hls_start_ms_plus_one=entry.resume_start_ms+1;
                    continue;
                }
                if(missing_attempts++>=(preparing?3:1)) break;
                missing_segment=wanted=entry.sequence;
            } else {
                if(missing_segment>=0 && (!startup_pending(connection) || entry.end)) {
                    diag->stage=PLEX_STAGE_SEGMENT;
                    diag->http=404;
                    result=PLEX_DISC_IO_HTTP;
                    break;
                }
                if(entry.end) break;
                if(!startup_pending(connection) && media_millis()-idle>=20000) {
                    result=PLEX_DISC_IO_TIMEOUT; break;
                }
                if(!announced_wait && startup_pending(connection)) {
                    hls_phase(connection,PLEX_STAGE_PLAYLIST);
                    announced_wait=1;
                }
            }
            if(stats && startup_pending(connection) &&
               __atomic_load_n(&stats->startup_stage,__ATOMIC_RELAXED)!=PLEX_STAGE_FORMAT)
                __atomic_store_n(&stats->startup_stage,PLEX_STAGE_PLAYLIST,__ATOMIC_RELAXED);
            if(refreshed || missing_attempts>1)
                for(int i=0;i<5 && (!cancelled || !__atomic_load_n(cancelled,__ATOMIC_ACQUIRE));i++)
                    usleep(50000);
            refreshed=1;
            for(unsigned attempt=0;;++attempt) {
                result=media_request(connection,account,server,path,followed?NULL:plan,session,0,PLEX_MEDIA_HTTPS,
                    NULL,NULL,PLEX_STAGE_PLAYLIST,diag,&length,NULL,0,0,0);
                if(result!=PLEX_DISC_IO_HTTP || diag->http!=404 || !startup_pending(connection) || attempt>=2)
                    break;
                for(int i=0;i<5 && (!cancelled || !__atomic_load_n(cancelled,__ATOMIC_ACQUIRE));i++)
                    usleep(50000);
            }
            if(result!=PLEX_DISC_IO_OK) break;
        }
    }
    // Release the input consumer as soon as no more bytes can arrive.
    // The worker still owns the session and is joined only after cleanup.
    if(stats) {
        __atomic_store_n(&stats->input_complete,result==PLEX_DISC_IO_OK,__ATOMIC_RELEASE);
        __atomic_store_n(&stats->input_done,1,__ATOMIC_RELEASE);
    }
    if(trial || audio_attempt!=PLEX_HLS_AUDIO_INITIAL || result==PLEX_DISC_IO_OK ||
       diag->stage!=PLEX_STAGE_START || diag->http==200 || !diag->http) {
        account->cancelled=NULL;
        snprintf(path,sizeof path,"/video/:/transcode/universal/stop?session=%s",session);
        PlexPlayDiagnostic cleanup={0};
        const PlexDiscoveryIO stopped=media_request(connection,account,server,path,NULL,session,1,
            PLEX_MEDIA_HTTPS,NULL,NULL,0,&cleanup,&length,NULL,0,0,0);
        magnolia_play_event(MAG_HLS_CLEANUP,stopped,cleanup.http,result);
    }
hls_finished:
    if(result==PLEX_DISC_IO_TIMEOUT && startup_pending(connection)) {
        const uint64_t now=media_millis();
        if(now>=startup_limit)
            diag->reason=PLEX_REASON_HLS_BUDGET;
        else if(connection->startup_deadline!=startup_limit)
            diag->reason=PLEX_REASON_HLS_INIT;
    }
    connection->startup_deadline=startup_limit;
    if(stats && plan->media_scheme==PLEX_MEDIA_HTTP && plex_media_can_retry_https(result) &&
       diag->reason!=PLEX_REASON_HLS_BUDGET)
        __atomic_store_n(&stats->http_input_failed,1,__ATOMIC_RELEASE);
    hls_phase(connection,-(1+(int)result));
    return result;
}

PlexDiscoveryIO plex_media_fetch(const PlexLibraryServer *server,const char *ca,
    volatile int *cancelled,int id,const char *session,PlexPlayPlan *plan,
    PlexMediaWrite sink,void *context,PlexPlayDiagnostic *diag,PlexTransportStats *stats) {
    memset(diag,0,sizeof *diag);
    if(!plex_plan_uses_hls(plan)) return PLEX_DISC_IO_UNSUPPORTED;
    if(stats && stats->gate_required && stats->hls_began_ms && !stats->gate_ready &&
       media_millis()-stats->hls_began_ms>=PLEX_HLS_STARTUP_MS &&
       (!cancelled || !__atomic_load_n(cancelled,__ATOMIC_ACQUIRE))) {
        diag->stage=PLEX_STAGE_DECISION;
        diag->reason=PLEX_REASON_HLS_BUDGET;
        return PLEX_DISC_IO_TIMEOUT;
    }
    if(plan->media_scheme==PLEX_MEDIA_HTTP && !plex_media_http_available(server)) return PLEX_DISC_IO_UNSUPPORTED;
    size_t token_len=strnlen(server->token,sizeof server->token);
    if(!token_len || token_len>=sizeof server->token ||
       strspn(server->token,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-")!=token_len)
        return PLEX_DISC_IO_AUTH;
    if(strnlen(server->client_id,sizeof server->client_id)!=36 ||
       strspn(server->client_id,"0123456789abcdef-")!=36) return PLEX_DISC_IO_SETUP;
    PlexDiscoveryAccount account={0};
    account.ca_file=ca;
    account.cancelled=cancelled;
    account.probe_diagnostic=media_identity_diagnostic;
    account.probe_diagnostic_context=diag;
    diag->stage=PLEX_STAGE_IDENTITY;
    MediaConnection connection={0};
    connection.curl=curl_easy_init();
    if(!connection.curl) return PLEX_DISC_IO_SETUP;
    PlexDiscoveryIO result=verify_identity(&account,&server->connection,server->identifier,&connection);
    if(result==PLEX_DISC_IO_OK) {
        account.probe_diagnostic=NULL;
        result=fetch_media(&connection,&account,server,id,session,plan,sink,context,diag,stats);
    }
    curl_easy_cleanup(connection.curl);
    return result;
}
