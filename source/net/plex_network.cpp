#include "plex_network.h"
#include "plex_https.h"
#include <net/net.h>
#include <sysmodule/sysmodule.h>
#include <unistd.h>

static int state;
bool plex_network_ready() {
    for(;;) {
        int expected=0;
        if(__atomic_compare_exchange_n(&state,&expected,1,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)) break;
        if(expected==2) return true;
        usleep(1000);
    }
    bool ready=false;
    if(sysModuleLoad(SYSMODULE_NET)>=0) {
        if(netInitialize()>=0) {
            ready=plex_https_init();
            if(!ready) netDeinitialize();
        }
        if(!ready) sysModuleUnload(SYSMODULE_NET);
    }
    __atomic_store_n(&state,ready?2:0,__ATOMIC_RELEASE);
    return ready;
}
void plex_network_shutdown() {
    if(__atomic_exchange_n(&state,0,__ATOMIC_ACQ_REL)!=2) return;
    plex_https_cleanup();
    netDeinitialize();
    sysModuleUnload(SYSMODULE_NET);
}
