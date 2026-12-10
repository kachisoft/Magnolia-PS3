#include "plex_discovery_core.h"
#include <string.h>
static int stopped(volatile int *cancelled) { return cancelled && __atomic_load_n(cancelled,__ATOMIC_ACQUIRE); }
static PlexDiscoveryResult map(PlexDiscoveryIO r) {
    switch(r) {
    case PLEX_DISC_IO_CANCELLED: return PLEX_DISC_CANCELLED;
    case PLEX_DISC_IO_AUTH: return PLEX_DISC_AUTH;
    case PLEX_DISC_IO_TOO_LARGE: return PLEX_DISC_SIZE;
    default: return PLEX_DISC_NETWORK;
    }
}
PlexDiscoveryResult plex_discovery_list(PlexResourceList *resources,PlexDiscoveryStatus *statuses,
    size_t status_count,char *buffer,size_t capacity,volatile int *cancelled,
    PlexDiscoveryFetch fetch,void *ctx,PlexDiscoveryObserver observer) {
    size_t length=0;
    if(!resources || !statuses || status_count!=PLEX_RESOURCES_MAX_SERVERS || !buffer ||
       capacity<2 || !fetch) return PLEX_DISC_RESPONSE;
    plex_resources_clear(resources);
    memset(statuses,0,status_count*sizeof *statuses);
    for(size_t i=0;i<status_count;i++) statuses[i].selected_connection=-1;
    if(stopped(cancelled)) return PLEX_DISC_CANCELLED;
    if(observer) observer(ctx,PLEX_DISC_EVENT_FETCH_START,0,0);
    PlexDiscoveryIO rc=fetch(ctx,buffer,capacity,&length);
    if(observer) observer(ctx,PLEX_DISC_EVENT_FETCH_DONE,(unsigned)rc,0);
    if(stopped(cancelled)) return PLEX_DISC_CANCELLED;
    if(rc!=PLEX_DISC_IO_OK) return map(rc);
    if(length>=capacity || length>PLEX_RESOURCES_MAX_BYTES) return PLEX_DISC_SIZE;
    PlexResourcesResult parsed=plex_resources_parse(buffer,length,resources);
    if(parsed!=PLEX_RESOURCES_OK) return parsed==PLEX_RESOURCES_LIMIT ? PLEX_DISC_SIZE : PLEX_DISC_RESPONSE;
    if(observer) observer(ctx,PLEX_DISC_EVENT_PARSED,(unsigned)resources->count,0);
    return PLEX_DISC_OK;
}

PlexDiscoveryIO plex_discovery_connect(const PlexDiscoveredServer *server,PlexDiscoveryStatus *status,
    volatile int *cancelled,PlexDiscoveryProbe probe,void *ctx,PlexDiscoveryObserver observer) {
    *status=(PlexDiscoveryStatus){0,-1,PLEX_DISC_IO_UNSUPPORTED,0};
    if(!server->access_token[0]) return status->failure=PLEX_DISC_IO_AUTH;
    for(int priority=0;priority<3;priority++) {
        for(size_t j=0;j<server->connection_count;j++) {
            const PlexResourceConnection *c=&server->connections[j];
            const int rank=c->relay?2:(c->local?(server->owned?0:1):(server->owned?1:0));
            if(rank!=priority || !c->https) continue;
            if(stopped(cancelled)) return PLEX_DISC_IO_CANCELLED;
            ++status->attempts;
            if(observer) observer(ctx,PLEX_DISC_EVENT_PROBE_START,status->attempts,server->connection_count);
            const PlexDiscoveryIO rc=probe(ctx,server,j);
            if(observer) observer(ctx,PLEX_DISC_EVENT_PROBE_DONE,status->attempts,server->connection_count);
            if(stopped(cancelled)||rc==PLEX_DISC_IO_CANCELLED) return PLEX_DISC_IO_CANCELLED;
            if(rc==PLEX_DISC_IO_OK) {
                status->online=1;
                status->selected_connection=(int)j;
                return status->failure=PLEX_DISC_IO_OK;
            }
            if(status->attempts==1) status->failure=rc;
        }
    }
    return status->failure;
}

PlexDiscoveryResult plex_discovery_run_observed(PlexResourceList *resources,PlexDiscoveryStatus *statuses,
    size_t status_count,char *buffer,size_t capacity,volatile int *cancelled,
    PlexDiscoveryFetch fetch,PlexDiscoveryProbe probe,void *ctx,PlexDiscoveryObserver observer) {
    if(!probe) return PLEX_DISC_RESPONSE;
    const PlexDiscoveryResult listed=plex_discovery_list(resources,statuses,status_count,buffer,
        capacity,cancelled,fetch,ctx,observer);
    if(listed!=PLEX_DISC_OK) return listed;
    for(size_t i=0;i<resources->count;i++) {
        if(plex_discovery_connect(&resources->servers[i],&statuses[i],cancelled,probe,ctx,observer)
           !=PLEX_DISC_IO_CANCELLED) continue;
        plex_resources_clear(resources);
        return PLEX_DISC_CANCELLED;
    }
    return PLEX_DISC_OK;
}
PlexDiscoveryResult plex_discovery_run(PlexResourceList *resources,PlexDiscoveryStatus *statuses,
    size_t status_count,char *buffer,size_t capacity,volatile int *cancelled,
    PlexDiscoveryFetch fetch,PlexDiscoveryProbe probe,void *ctx) {
    return plex_discovery_run_observed(resources,statuses,status_count,buffer,capacity,cancelled,fetch,probe,ctx,NULL);
}
