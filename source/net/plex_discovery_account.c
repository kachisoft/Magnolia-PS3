#include "plex_discovery_account.h"
#include "plex_identity_store.h"
#include "plex_token_ps3.h"
#include "plex_https.h"
#include "monocypher.h"
#include <string.h>

int plex_discovery_account_load(PlexDiscoveryAccount *a,const char *ca,volatile int *cancelled) {
    if(!a || !ca || !*ca) return 0;
    memset(a,0,sizeof *a);
    a->ca_file=ca; a->cancelled=cancelled;
    if(cancelled && __atomic_load_n(cancelled,__ATOMIC_ACQUIRE)) return 0;
    if(!plex_identity_ps3_load_or_create(&a->identity) ||
       plex_token_ps3_load_status(a->identity.client_id,a->token,sizeof a->token)!=PLEX_TOKEN_LOAD_VALID) {
        plex_discovery_account_clear(a); return 0;
    }
    return 1;
}
PlexDiscoveryIO plex_discovery_account_fetch(void *ctx,char *buffer,size_t capacity,size_t *length) {
    PlexDiscoveryAccount *a=(PlexDiscoveryAccount *)ctx; long status=0;
    if(!a || !buffer || !length || capacity<2) return PLEX_DISC_IO_FAILED;
    size_t max=capacity-1;
    if(max>PLEX_RESOURCES_MAX_BYTES) max=PLEX_RESOURCES_MAX_BYTES;
    PlexHttpsResult r=plex_https_account_request("https://clients.plex.tv/api/v2/resources?includeHttps=1&includeRelay=1&includeIPv6=1",
        a->ca_file,a->identity.client_id,NULL,a->token,a->cancelled,buffer,capacity,max,&status,length);
    if(r==PLEX_HTTPS_CANCELLED) return PLEX_DISC_IO_CANCELLED;
    if(r==PLEX_HTTPS_TOO_LARGE) return PLEX_DISC_IO_TOO_LARGE;
    if(r!=PLEX_HTTPS_OK) return PLEX_DISC_IO_FAILED;
    if(status==401||status==498) return PLEX_DISC_IO_AUTH;
    return status==200?PLEX_DISC_IO_OK:PLEX_DISC_IO_FAILED;
}
void plex_discovery_account_clear(PlexDiscoveryAccount *a) { if(a) crypto_wipe(a,sizeof *a); }
