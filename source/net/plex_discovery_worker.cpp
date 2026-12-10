#include "plex_discovery_worker.h"
#include "plex_discovery_account.h"
#include "plex_discovery_core.h"
#include "plex_pms_probe.h"
#include "plex_https.h"
#include "plex_network.h"
#include "plex_art_cache.h"
#include "magnolia_paths.h"
#include "magnolia_log.h"
#include "http.h"
#include "monocypher.h"
#include <sys/thread.h>
#include <lv2/system.h>
#include <sys/file.h>
#include <stdio.h>
#include <string.h>

static const char ca[]=MAGNOLIA_CA_FILE;
static const char pref[]=MAGNOLIA_AUTH "/server.dat";
static PlexResourceList resources;
static PlexDiscoveryStatus statuses[PLEX_RESOURCES_MAX_SERVERS];
static char response[PLEX_RESOURCES_MAX_BYTES+1];
static PlexDiscoveryAccount account;
static volatile int state=PLEX_DISCOVERY_IDLE, cancel_flag=0;
static volatile int stage=PLEX_DISC_STAGE_IDLE;
static volatile unsigned progress_current=0, progress_total=0;
static volatile unsigned servers_found=0;
static volatile int probe_event=0, probe_code=0, resolver_async=-1, cancel_ack=0;
static volatile int probe_route=-1;
static volatile unsigned probe_ticks=0;
static int error_code=0;
static sys_ppu_thread_t thread_id;
static bool thread_joinable;
static char preference[97];
static char client_id[37];
static unsigned char cache_scope[32];
static int selected_index=-1;
static int connecting_index=-1;
static bool force_resources;

#ifdef __PPU__
static PlexArtKey resource_key;
static size_t live_resources_size;
static PlexDiscoveryIO fetch_cached_resources(void *ctx,char *out,size_t capacity,size_t *length) {
    live_resources_size=0;
    if(!force_resources) {
        const auto n=plex_detail_cache_read(MAGNOLIA_RESOURCE_CACHE,&resource_key,out,capacity-1);
        if(n) { *length=n; return PLEX_DISC_IO_OK; }
    }
    const auto io=plex_discovery_account_fetch(ctx,out,capacity,length);
    if(io==PLEX_DISC_IO_OK) live_resources_size=*length;
    return io;
}
#endif

static void probe_diagnostic(void *,int event,int code) {
    if(event==PLEX_PROBE_ROUTE) { __atomic_store_n(&probe_route,code,__ATOMIC_RELEASE); return; }
    if(event==PLEX_PROBE_PROGRESS) {
        unsigned ticks=__atomic_load_n(&probe_ticks,__ATOMIC_RELAXED);
        if(ticks<9999) __atomic_store_n(&probe_ticks,ticks+1,__ATOMIC_RELEASE);
        return;
    }
    magnolia_event(MAG_PROBE,event,code);
    if(event==PLEX_PROBE_CANCEL_ACK) { __atomic_store_n(&cancel_ack,1,__ATOMIC_RELEASE); return; }
    if(event==PLEX_PROBE_CURL_INITIALIZED) __atomic_store_n(&resolver_async,code,__ATOMIC_RELEASE);
    else if(event==PLEX_PROBE_NBIO_FAILED || event==PLEX_PROBE_PERFORM_RETURNED || event==PLEX_PROBE_HTTP_RECEIVED || event==PLEX_PROBE_IDENTITY_CHECKED || event==PLEX_PROBE_RESULT)
        __atomic_store_n(&probe_code,code,__ATOMIC_RELEASE);
    __atomic_store_n(&probe_event,event,__ATOMIC_RELEASE);
}

static void observe(void *,PlexDiscoveryEvent event,unsigned current,unsigned total) {
    if(event==PLEX_DISC_EVENT_PROBE_START) {
        __atomic_store_n(&probe_event,PLEX_PROBE_NONE,__ATOMIC_RELEASE);
        __atomic_store_n(&probe_code,0,__ATOMIC_RELEASE);
        __atomic_store_n(&probe_ticks,0,__ATOMIC_RELEASE);
        __atomic_store_n(&probe_route,-1,__ATOMIC_RELEASE);
    }
    if(event==PLEX_DISC_EVENT_PARSED) __atomic_store_n(&servers_found,current,__ATOMIC_RELEASE);
    if(event==PLEX_DISC_EVENT_PARSED || event==PLEX_DISC_EVENT_PROBE_START || event==PLEX_DISC_EVENT_PROBE_DONE) {
        __atomic_store_n(&progress_current,current,__ATOMIC_RELEASE);
        __atomic_store_n(&progress_total,total,__ATOMIC_RELEASE);
    }
    int next=event==PLEX_DISC_EVENT_FETCH_START?PLEX_DISC_STAGE_FETCH:
             event==PLEX_DISC_EVENT_FETCH_DONE?PLEX_DISC_STAGE_FETCH_DONE:
             event==PLEX_DISC_EVENT_PARSED?PLEX_DISC_STAGE_PARSED:
             event==PLEX_DISC_EVENT_PROBE_START?PLEX_DISC_STAGE_PROBE:PLEX_DISC_STAGE_PROBE_DONE;
    __atomic_store_n(&stage,next,__ATOMIC_RELEASE);
}

static void read_preference(void) {
    s32 fd; u64 got=0; preference[0]=0;
    const int open_result=sysLv2FsOpen(pref,SYS_O_RDONLY,&fd,0,NULL,0);
    if(!open_result) {
        char tmp[98]={0}; int rc=sysLv2FsRead(fd,tmp,sizeof tmp,&got); sysLv2FsClose(fd);
        if(!rc && got>0 && got<sizeof preference) {
            int valid=1; for(size_t i=0;i<(size_t)got;i++) { unsigned char c=(unsigned char)tmp[i]; if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'||c=='_')) valid=0; }
            if(valid) { memcpy(preference,tmp,(size_t)got); preference[got]=0; }
        }
    }
}
static void worker(void *) {
    int err=0; PlexDiscoveryResult result=PLEX_DISC_NETWORK;
    __atomic_store_n(&stage,PLEX_DISC_STAGE_ENTERED,__ATOMIC_RELEASE);
    __atomic_store_n(&stage,PLEX_DISC_STAGE_STORAGE,__ATOMIC_RELEASE);
    if(!plex_discovery_account_load(&account,ca,&cancel_flag)) err=1;
    else if((account.probe_diagnostic=probe_diagnostic, account.probe_diagnostic_context=NULL,
             __atomic_store_n(&stage,PLEX_DISC_STAGE_STORAGE_DONE,__ATOMIC_RELEASE),
             __atomic_load_n(&cancel_flag,__ATOMIC_ACQUIRE))) result=PLEX_DISC_CANCELLED;
    else if((__atomic_store_n(&stage,PLEX_DISC_STAGE_NETWORK,__ATOMIC_RELEASE),
#ifdef __PPU__
             !plex_network_ready())) err=2;
#else
             http_init()!=HTTP_SUCCESS)) err=2;
#endif
    else {
        __atomic_store_n(&stage,PLEX_DISC_STAGE_TLS,__ATOMIC_RELEASE);
#ifdef __PPU__
        PlexLibraryRequest key={};
        snprintf(key.query,sizeof key.query,"authorized-resources-v1");
        unsigned char scope[32];
        crypto_blake2b(scope,sizeof scope,reinterpret_cast<const unsigned char *>(account.token),strlen(account.token));
        plex_cache_scoped_key(&resource_key,scope,"",&key);
        // One bucket keeps at most the current and preceding account session.
        resource_key.bytes[0]&=1;
        crypto_wipe(scope,sizeof scope);
        result=plex_discovery_list(&resources,statuses,PLEX_RESOURCES_MAX_SERVERS,response,sizeof response,&cancel_flag,fetch_cached_resources,&account,observe);
        if(result==PLEX_DISC_RESPONSE && !live_resources_size && !force_resources) {
            plex_detail_cache_invalidate(MAGNOLIA_RESOURCE_CACHE,&resource_key);
            result=plex_discovery_list(&resources,statuses,PLEX_RESOURCES_MAX_SERVERS,response,
                sizeof response,&cancel_flag,plex_discovery_account_fetch,&account,observe);
        }
        if(result==PLEX_DISC_OK && live_resources_size)
            plex_detail_cache_write(MAGNOLIA_RESOURCE_CACHE,&resource_key,response,live_resources_size,&cancel_flag);
        if(result==PLEX_DISC_AUTH || result==PLEX_DISC_RESPONSE)
            plex_detail_cache_invalidate(MAGNOLIA_RESOURCE_CACHE,&resource_key);
#else
        if(!plex_https_init()) err=3;
        else { result=plex_discovery_list(&resources,statuses,PLEX_RESOURCES_MAX_SERVERS,response,sizeof response,&cancel_flag,plex_discovery_account_fetch,&account,observe); plex_https_cleanup(); }
        http_end();
#endif
    }
    __atomic_store_n(&stage,PLEX_DISC_STAGE_CLEANUP,__ATOMIC_RELEASE);
    if(__atomic_load_n(&cancel_flag,__ATOMIC_ACQUIRE)) __atomic_store_n(&cancel_ack,1,__ATOMIC_RELEASE);
    if(!err && result==PLEX_DISC_OK) {
        memcpy(client_id,account.identity.client_id,sizeof client_id);
        crypto_blake2b(cache_scope,sizeof cache_scope,
            reinterpret_cast<const unsigned char *>(account.token),strlen(account.token));
    }
    plex_discovery_account_clear(&account); crypto_wipe(response,sizeof response);
    int final_state=(err || result!=PLEX_DISC_OK)?PLEX_DISCOVERY_ERROR:PLEX_DISCOVERY_READY;
    if(err || result!=PLEX_DISC_OK) { plex_resources_clear(&resources); error_code=err?err:100+(int)result; }
    if(__atomic_load_n(&cancel_flag,__ATOMIC_ACQUIRE) || result==PLEX_DISC_CANCELLED) final_state=PLEX_DISCOVERY_CANCELLED;
    if(final_state==PLEX_DISCOVERY_CANCELLED) plex_resources_clear(&resources);
    __atomic_store_n(&stage,PLEX_DISC_STAGE_EXITED,__ATOMIC_RELEASE);
    int expected=PLEX_DISCOVERY_RUNNING;
    if(!__atomic_compare_exchange_n(&state,&expected,final_state,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE) && expected==PLEX_DISCOVERY_CANCELLING) {
        plex_resources_clear(&resources);
        __atomic_store_n(&state,PLEX_DISCOVERY_CANCELLED,__ATOMIC_RELEASE);
    }
    sysThreadExit(0);
}
static bool reap_finished_worker() {
    int s=__atomic_load_n(&state,__ATOMIC_ACQUIRE);
    if(s==PLEX_DISCOVERY_RUNNING || s==PLEX_DISCOVERY_CANCELLING) return false;
    if(thread_joinable) {
        /* Terminal publication is immediately followed by sysThreadExit.
           No network, filesystem or cleanup work remains at this point. */
        u64 result;
        if(sysThreadJoin(thread_id,&result)!=0) return false;
        thread_joinable=false;
    }
    return true;
}
static int start_discovery(bool refresh) {
    if(!reap_finished_worker()) return 0;
    force_resources=refresh;
    plex_resources_clear(&resources); memset(statuses,0,sizeof statuses); selected_index=-1; read_preference();
    __atomic_store_n(&cancel_flag,0,__ATOMIC_RELEASE); error_code=0;
    __atomic_store_n(&progress_current,0,__ATOMIC_RELEASE); __atomic_store_n(&progress_total,0,__ATOMIC_RELEASE);
    __atomic_store_n(&servers_found,0,__ATOMIC_RELEASE);
    __atomic_store_n(&probe_event,0,__ATOMIC_RELEASE); __atomic_store_n(&probe_code,0,__ATOMIC_RELEASE);
    __atomic_store_n(&probe_ticks,0,__ATOMIC_RELEASE); __atomic_store_n(&resolver_async,-1,__ATOMIC_RELEASE);
    __atomic_store_n(&cancel_ack,0,__ATOMIC_RELEASE);
    __atomic_store_n(&probe_route,-1,__ATOMIC_RELEASE);
    __atomic_store_n(&stage,PLEX_DISC_STAGE_CREATE,__ATOMIC_RELEASE);
    __atomic_store_n(&state,PLEX_DISCOVERY_RUNNING,__ATOMIC_RELEASE);
    char name[]="plex_discovery";
    s32 rc=sysThreadCreate(&thread_id,worker,NULL,1500,128*1024,THREAD_JOINABLE,name);
    if(rc) { error_code=(int)rc; __atomic_store_n(&stage,PLEX_DISC_STAGE_CREATE_FAILED,__ATOMIC_RELEASE); __atomic_store_n(&state,PLEX_DISCOVERY_ERROR,__ATOMIC_RELEASE); return 0; }
    thread_joinable=true;
    int expected=PLEX_DISC_STAGE_CREATE;
    __atomic_compare_exchange_n(&stage,&expected,PLEX_DISC_STAGE_CREATED,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
    return 1;
}
int plex_discovery_start(void) { return start_discovery(false); }
int plex_discovery_refresh(void) { return start_discovery(true); }

static PlexDiscoveryIO connect_route(void *ctx,const PlexDiscoveredServer *resource,size_t candidate) {
    auto *probe=static_cast<PlexDiscoveryAccount *>(ctx);
    PlexLibraryServer server={};
    server.connection=resource->connections[candidate];
    memcpy(server.identifier,resource->identifier,sizeof server.identifier);
    memcpy(server.token,resource->access_token,strlen(resource->access_token)+1);
    PlexLibraryRequest request={};
    request.kind=PLEX_LIB_SECTIONS;
    size_t length=0;
    int offset=-1,total=-1;
    const auto result=plex_library_fetch_observed(&server,ca,&cancel_flag,&request,response,sizeof response,
        &length,&offset,&total,probe->probe_diagnostic,nullptr);
    crypto_wipe(&server,sizeof server);
    crypto_wipe(response,length);
    return result;
}

static void connect_worker(void *) {
    PlexDiscoveryAccount probe={};
    probe.ca_file=ca;
    probe.cancelled=&cancel_flag;
    probe.probe_diagnostic=probe_diagnostic;
    auto &status=statuses[connecting_index];
    status={0,-1,PLEX_DISC_IO_SETUP,0};
    const bool ready=
#ifdef __PPU__
        plex_network_ready();
#else
        plex_https_init()!=0;
#endif
    if(ready)
        plex_discovery_connect(&resources.servers[connecting_index],&status,&cancel_flag,connect_route,&probe,observe);
#ifndef __PPU__
    if(ready) plex_https_cleanup();
#endif
    if(__atomic_load_n(&cancel_flag,__ATOMIC_ACQUIRE)) status={0,-1,PLEX_DISC_IO_OK,0};
    magnolia_event(MAG_SERVER,connecting_index,status.online,status.failure);
    __atomic_store_n(&stage,PLEX_DISC_STAGE_EXITED,__ATOMIC_RELEASE);
    __atomic_store_n(&state,PLEX_DISCOVERY_READY,__ATOMIC_RELEASE);
    sysThreadExit(0);
}

int plex_discovery_connect_selected(size_t index) {
    if(!reap_finished_worker() || __atomic_load_n(&state,__ATOMIC_ACQUIRE)!=PLEX_DISCOVERY_READY ||
       index>=resources.count) return 0;
    connecting_index=(int)index;
    __atomic_store_n(&cancel_flag,0,__ATOMIC_RELEASE);
    __atomic_store_n(&stage,PLEX_DISC_STAGE_CREATE,__ATOMIC_RELEASE);
    __atomic_store_n(&state,PLEX_DISCOVERY_RUNNING,__ATOMIC_RELEASE);
    char name[]="plex_connect";
    const int rc=sysThreadCreate(&thread_id,connect_worker,nullptr,1500,128*1024,THREAD_JOINABLE,name);
    if(rc) {
        statuses[index]={0,-1,PLEX_DISC_IO_SETUP,0};
        __atomic_store_n(&state,PLEX_DISCOVERY_READY,__ATOMIC_RELEASE);
        return 0;
    }
    thread_joinable=true;
    return 1;
}
void plex_discovery_cancel(void) {
    int s=PLEX_DISCOVERY_RUNNING;
    if(__atomic_compare_exchange_n(&state,&s,PLEX_DISCOVERY_CANCELLING,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))
        __atomic_store_n(&cancel_flag,1,__ATOMIC_RELEASE);
}
void plex_discovery_snapshot(PlexDiscoverySnapshot *out) {
    if(!out) return;
    memset(out,0,sizeof *out);
    int s=__atomic_load_n(&state,__ATOMIC_ACQUIRE); out->state=s;
    out->stage=__atomic_load_n(&stage,__ATOMIC_ACQUIRE);
    out->current=__atomic_load_n(&progress_current,__ATOMIC_ACQUIRE); out->total=__atomic_load_n(&progress_total,__ATOMIC_ACQUIRE);
    out->servers_found=__atomic_load_n(&servers_found,__ATOMIC_ACQUIRE);
    out->probe_event=__atomic_load_n(&probe_event,__ATOMIC_ACQUIRE); out->probe_code=__atomic_load_n(&probe_code,__ATOMIC_ACQUIRE);
    out->probe_ticks=__atomic_load_n(&probe_ticks,__ATOMIC_ACQUIRE); out->resolver_async=__atomic_load_n(&resolver_async,__ATOMIC_ACQUIRE);
    out->cancel_ack=__atomic_load_n(&cancel_ack,__ATOMIC_ACQUIRE);
    out->probe_route=__atomic_load_n(&probe_route,__ATOMIC_ACQUIRE);
    if(s==PLEX_DISCOVERY_ERROR) out->error=error_code;
    if(s!=PLEX_DISCOVERY_READY) return;
    out->count=resources.count;
    for(size_t i=0;i<out->count;i++) {
        memcpy(out->items[i].name,resources.servers[i].name,sizeof out->items[i].name);
        memcpy(out->items[i].identifier,resources.servers[i].identifier,sizeof out->items[i].identifier);
        out->items[i].owned=resources.servers[i].owned;
        out->items[i].online=statuses[i].online;
        out->items[i].attempts=statuses[i].attempts;
        out->items[i].failure=statuses[i].failure;
    }
}
int plex_discovery_select(size_t index) {
    if(__atomic_load_n(&state,__ATOMIC_ACQUIRE)!=PLEX_DISCOVERY_READY||index>=resources.count||!statuses[index].online) return 0;
    const char *id=resources.servers[index].identifier; size_t len=strlen(id); s32 fd; u64 written=0;
    const int opened=sysLv2FsOpen(pref,SYS_O_WRONLY|SYS_O_CREAT|SYS_O_TRUNC,&fd,0600,NULL,0);
    if(!opened) {
        const int rc=sysLv2FsWrite(fd,id,len,&written);
        const int closed=sysLv2FsClose(fd);
        if(!rc && !closed && written==len) memcpy(preference,id,len+1);
        else magnolia_event(MAG_STORAGE,0,2,rc?rc:closed);
    } else magnolia_event(MAG_STORAGE,0,2,opened);
    selected_index=(int)index;
    magnolia_event(MAG_SERVER,selected_index);
    return 1;
}
int plex_discovery_selected(char *uri,size_t uri_cap,char *token,size_t token_cap) {
    if(uri && uri_cap) uri[0]=0;
    if(token && token_cap) token[0]=0;
    if(!uri || !token || __atomic_load_n(&state,__ATOMIC_ACQUIRE)!=PLEX_DISCOVERY_READY ||
       selected_index<0 || (size_t)selected_index>=resources.count) return 0;
    size_t i=(size_t)selected_index; int c=statuses[i].selected_connection;
    if(c<0 || (size_t)c>=resources.servers[i].connection_count) return 0;
    const char *u=resources.servers[i].connections[c].uri, *t=resources.servers[i].access_token;
    size_t un=strlen(u), tn=strlen(t);
    if(un>=uri_cap || tn>=token_cap) return 0;
    memcpy(uri,u,un+1); memcpy(token,t,tn+1); return 1;
}
int plex_discovery_library_server(PlexLibraryServer *out) {
    if(!out) return 0;
    memset(out,0,sizeof *out);
    if(!plex_discovery_selected(out->connection.uri,sizeof out->connection.uri,out->token,sizeof out->token)) return 0;
    const PlexDiscoveredServer &server=resources.servers[selected_index];
    out->connection=server.connections[statuses[selected_index].selected_connection];
    out->allows_insecure_media=server.allows_insecure_media;
    memcpy(out->identifier,server.identifier,sizeof out->identifier);
    memcpy(out->client_id,client_id,sizeof out->client_id);
    memcpy(out->cache_scope,cache_scope,sizeof out->cache_scope);
    return 1;
}
const char *plex_discovery_preferred(void) { return preference; }
const char *plex_discovery_current_name(void) {
    if(__atomic_load_n(&state,__ATOMIC_ACQUIRE)!=PLEX_DISCOVERY_READY ||
       selected_index<0 || (size_t)selected_index>=resources.count) return "";
    return resources.servers[selected_index].name;
}
int plex_discovery_stop(void) {
    if(!reap_finished_worker()) return 0;
    plex_resources_clear(&resources);
    crypto_wipe(cache_scope,sizeof cache_scope);
    selected_index=-1;
    __atomic_store_n(&state,PLEX_DISCOVERY_IDLE,__ATOMIC_RELEASE);
    return 1;
}
