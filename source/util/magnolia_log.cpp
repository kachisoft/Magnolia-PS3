#include "magnolia_log.h"
#include "magnolia_paths.h"
#include <lv2/systime.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/thread.h>
#include <unistd.h>

namespace {
struct Entry { unsigned long long ms; MagnoliaEvent event; int a,b,c; };
constexpr unsigned capacity=256;
constexpr long log_limit=256*1024;
Entry pending[capacity];
unsigned read_at,write_at,dropped;
int lock;
int flush_lock;
volatile int logger_stop;
bool logger_started;
sys_ppu_thread_t logger_thread;
bool take_lock() { return !__atomic_exchange_n(&lock,1,__ATOMIC_ACQUIRE); }
void release() { __atomic_store_n(&lock,0,__ATOMIC_RELEASE); }
const char path[]=MAGNOLIA_LOGS "/magnolia.log";
const char previous[]=MAGNOLIA_LOGS "/magnolia.prev.log";
const char *const names[]={"start." MAGNOLIA_VERSION,"storage","auth","server","library.start","library.cancel",
    "library.done","library.join","play.start","play.fallback","play.ready","play.done",
    "close","net.stop","probe","player.stage","settings","pms.request","library.stage","library.net",
    "cache.stage","library.rows","subtitle","rebuffer","ui.frame","watchlist","ui.art",
    "audio.output","audio.config","audio.caps","art.decoded","art.display","play.prefill","play.queues","copy.decision","copy.codes","range.time","range.transfer",
    "stream.rate","stream.callback","stream.buffer","stream.decode_buffer","stream.queues","stream.state","stream.subtitle","stream.route","stream.exit","logger","stream.bitrate","stream.consume","stream.socket","stream.ceiling",
    "audio.request","audio.native","audio.restore","audio.delivery","audio.decision","audio.startup","subtitle.track","audio.setting",
    "audio.ddplus","audio.port.ids","audio.port.check","subtitle.error","hls.startup",
    "audio.clock","audio.drain","subtitle.context","subtitle.origin",
    "subtitle.timing","subtitle.cue","subtitle.sync","hls.phase","hls.segment",
    "hls.cleanup","subtitle.delivery","play.gate","hls.probe","video.geometry","range.startup","range.request","range.subtitle",
    "hls.policy","hls.video","hls.decision","hls.payload","hls.audio.retry","range.cache","range.close","range.memory","play.cancel","play.buffer","play.memory","range.delivery","range.schedule"};
}
extern "C" void magnolia_audio_decision(int codec,int action,int result) {
    magnolia_event(MAG_AUDIO_DECISION,codec,action,result);
}
extern "C" void magnolia_play_event(MagnoliaEvent event,int a,int b,int c) {
    magnolia_event(event,a,b,c);
}
void magnolia_event(MagnoliaEvent event,int a,int b,int c) {
    if(!take_lock()) { __atomic_add_fetch(&dropped,1,__ATOMIC_RELAXED); return; }
    if(write_at-read_at==capacity) { ++read_at; __atomic_add_fetch(&dropped,1,__ATOMIC_RELAXED); }
    pending[write_at++%capacity]={static_cast<unsigned long long>(sysGetSystemTime())/1000,event,a,b,c};
    release();
}
void magnolia_cache_stage(int stage,int detail) { magnolia_event(MAG_CACHE_STAGE,stage,detail); }
static void logger_worker(void *) {
    while(!__atomic_load_n(&logger_stop,__ATOMIC_ACQUIRE)) {
        usleep(250000);
        magnolia_log_flush();
    }
    sysThreadExit(0);
}
static int log_storage_ready;

bool magnolia_log_start(void) {
    __atomic_store_n(&log_storage_ready,1,__ATOMIC_RELEASE);
    if(logger_started) return true;
    __atomic_store_n(&logger_stop,0,__ATOMIC_RELEASE);
    char name[]="magnolia_log";
    const int rc=sysThreadCreate(&logger_thread,logger_worker,NULL,2200,32*1024,THREAD_JOINABLE,name);
    if(rc!=0) {
        magnolia_event(MAG_LOGGER_STATUS,1,rc,0);
        return false;
    }
    logger_started=true;
    return true;
}
void magnolia_log_stop(void) {
    if(!logger_started) return;
    __atomic_store_n(&logger_stop,1,__ATOMIC_RELEASE);
    u64 status=0;
    const int rc=sysThreadJoin(logger_thread,&status);
    if(rc==0) logger_started=false;
    else magnolia_event(MAG_LOGGER_STATUS,2,rc,0);
    magnolia_log_flush(true);
}
void magnolia_log_flush(bool sync) {
    if(!__atomic_load_n(&log_storage_ready,__ATOMIC_ACQUIRE)) return;
    if(__atomic_exchange_n(&flush_lock,1,__ATOMIC_ACQUIRE)) return;
    static unsigned long long last;
    const auto now=static_cast<unsigned long long>(sysGetSystemTime())/1000;
    if(!sync && now-last<500) {
        __atomic_store_n(&flush_lock,0,__ATOMIC_RELEASE);
        return;
    }
    last=now;
    static Entry batch[capacity];
    if(!take_lock()) {
        __atomic_store_n(&flush_lock,0,__ATOMIC_RELEASE);
        return;
    }
    unsigned n=0;
    while(read_at!=write_at) batch[n++]=pending[read_at++%capacity];
    const unsigned lost=__atomic_exchange_n(&dropped,0,__ATOMIC_RELAXED);
    release();
    if(!n && !lost) { __atomic_store_n(&flush_lock,0,__ATOMIC_RELEASE); return; }
    struct stat st;
    const bool rotate=stat(path,&st)==0 && st.st_size+(n+1)*96>=log_limit;
    if(rotate) {
        unlink(previous);
        if(rename(path,previous)!=0) {
            __atomic_fetch_add(&dropped,lost+n,__ATOMIC_RELAXED);
            __atomic_store_n(&flush_lock,0,__ATOMIC_RELEASE);
            return;
        }
    }
    FILE *out=fopen(path,"a");
    if(!out) {
        __atomic_fetch_add(&dropped,lost+n,__ATOMIC_RELAXED);
        __atomic_store_n(&flush_lock,0,__ATOMIC_RELEASE);
        return;
    }
    if(lost) fprintf(out,"%llu dropped %u\n",now,lost);
    for(unsigned i=0;i<n;++i) {
        const auto &e=batch[i];
        if(e.event==MAG_AUDIO_NATIVE || e.event==MAG_AUDIO_RESTORE)
            fprintf(out,"%llu %s %d 0x%08X %d\n",e.ms,names[e.event],e.a,(unsigned)e.b,e.c);
        else fprintf(out,"%llu %s %d %d %d\n",e.ms,names[e.event],e.a,e.b,e.c);
    }
    bool failed=ferror(out)!=0;
    if(sync && (fflush(out)!=0 || fsync(fileno(out))!=0)) failed=true;
    if(fclose(out)!=0 || failed) __atomic_fetch_add(&dropped,lost+n,__ATOMIC_RELAXED);
    __atomic_store_n(&flush_lock,0,__ATOMIC_RELEASE);
}
