#include "native_audio.h"
#include "native_port.h"
#include <stddef.h>
#include "native_iec.h"
#include "native_silence.inc"
#include "audio.h"
#include "audio_out.h"
#include "magnolia_paths.h"
#include "magnolia_log.h"
#include <ppu-asm.h>
#include <sys/systime.h>
#include <audio/audio.h>
#include <sys/prx.h>
#include <sys/file.h>
#include <sys/memory.h>
#include <lv2/syscalls.h>
#include <sysmodule/sysmodule.h>
#include <sys/event_queue.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <initializer_list>
#include <new>

extern "C" sysPrxId sysPrxGetModuleIdByName(const char *,sysPrxFlags,sysPrxGetModuleIdByNameOption *);
extern "C" s32 sysPrxGetModuleInfo(sysPrxId,sysPrxFlags,sysPrxModuleInfo *);

namespace {
struct Descriptor { uint64_t code,toc,env; };
struct Module { sysPrxSegmentInfo segment[16]; unsigned count; };
constexpr sysModuleId avconf=(sysModuleId)0x0031;
constexpr unsigned slots=128, cycle_us=5333;
constexpr char journal[]=MAGNOLIA_ROOT "/native-audio-restore";
struct Chunk { uint8_t bytes[4096]; uint64_t end; bool final; };
static Chunk *queue;
static NativeIec parser;
static uint8_t silence[NIEC_MAX_BURST];

static struct {
    Descriptor special,configure2;
    audioOutConfiguration saved;
    audioOutState baseline;
    audioPortConfig ring, companion;
    sys_event_queue_t events;
    u64 key;
    u32 special_id,pcm_id;
    bool module,changed,sys,special_open,pcm_open,event_open,registered,pcm_started,special_started,drained,quiet;
    unsigned mode,stride,chunk,silence_size;
    unsigned index,silence_at;
    uint64_t frequency,last_event,last_poll,wait_at,ring_stamp[32];
    bool in_media, media_started;
    NativeRoute route;
    PlexAudioCodec source;
} driver;
static unsigned rpos,wpos,fault,unsafe,observed_channels,in_flight;
static uint64_t playout;
enum AudioStage {
    AudioReady=1, AudioConnector, AudioCapability, AudioTimebase, AudioLookup, AudioModuleInfo,
    AudioFingerprint, AudioAvconf, AudioSilence, AudioQueue, AudioBaseline, AudioConfigure,
    AudioReadback, AudioInit, AudioSpecialPort, AudioCompanion, AudioGeometry, AudioEvent,
    AudioRegister, AudioRuntime, AudioPcmPort, AudioRetryPcm, AudioUnsupported, AudioUnsafe,
    // Keep the existing event ids in physical console logs.
    AudioStarted = 26, AudioSelected
};
static NativeRequest requested;
static unsigned fallback_stage, fallback_code;
bool reject(AudioStage stage,int code=0,int detail=0) {
    __atomic_store_n(&fallback_code,(unsigned)code,__ATOMIC_RELAXED);
    __atomic_store_n(&fallback_stage,(unsigned)stage,__ATOMIC_RELEASE);
    magnolia_event(MAG_AUDIO_NATIVE,stage,code,detail);
    return false;
}
uint64_t clock_us() {
    const uint64_t ticks=__gettime(),freq=driver.frequency;
    return ticks/freq*1000000+(ticks%freq)*1000000/freq;
}

bool range(uint64_t base,uint64_t span,uint64_t at,unsigned length) {
    return base>=0x10000 && base<=UINT32_MAX && span<=0x100000000ULL-base &&
        at>=base && at-base<=span && length<=span-(at-base);
}
bool in(const Module &m,uint64_t at,unsigned length) {
    for(unsigned i=0;i<m.count;++i)
        if(range(m.segment[i].base,m.segment[i].memsize,at,length)) return true;
    return false;
}
uint32_t word(uint64_t at) {
    uint32_t n;
    memcpy(&n,reinterpret_cast<const void *>((uintptr_t)at),sizeof n);
    return n;
}
bool lookup(const char *name,Module &m,int component) {
    const auto id=sysPrxGetModuleIdByName(name,0,nullptr);
    if(id<0) return reject(AudioLookup,id,component);
    sysPrxModuleInfo info={};
    char filename[512]={};
    info.size=sizeof info;
    info.filename=(sysPrxUserPchar)(uintptr_t)filename;
    info.filename_size=sizeof filename;
    info.segments=(sysPrxUserSegmentVector)(uintptr_t)m.segment;
    info.segments_num=16;
    const int rc=sysPrxGetModuleInfo(id,0,&info);
    if(rc || info.all_segments_num!=2 || strncmp(info.name,name,sizeof info.name))
        return reject(AudioModuleInfo,rc,component);
    m.count=2;
    return true;
}
bool resolve_known(const Module &m,const char *library,uint32_t nid,unsigned off,
                   unsigned code_offset,unsigned toc_delta,Descriptor &fn) {
    const auto base=m.segment[0].base, descriptor=base+off;
    if(!in(m,descriptor,28) || word(descriptor)>>24!=0x1c) return false;
    const unsigned count=word(descriptor+4)&65535;
    const auto name=word(descriptor+16), ids=word(descriptor+20), opds=word(descriptor+24);
    const unsigned length=strlen(library)+1;
    if(!count || count>512 || !in(m,name,length) ||
       memcmp(reinterpret_cast<const void *>((uintptr_t)name),library,length) ||
       (ids&3) || (opds&3) || !in(m,ids,count*4) || !in(m,opds,count*4)) return false;
    for(unsigned i=0;i<count;++i) {
        if(word(ids+4*i)!=nid) continue;
        const auto opd=word(opds+4*i);
        if((opd&3) || !in(m,opd,8)) return false;
        const auto code=word(opd),toc=word(opd+4);
        if(code!=base+code_offset || (code&3) ||
           !range(base,m.segment[0].memsize,code,4) ||
           toc!=m.segment[1].base+toc_delta || !in(m,toc-0x8000,4)) return false;
        fn={code,toc,0};
        return true;
    }
    return false;
}
bool avconf_imports(const Module &m) {
    for(unsigned i=0;i<2;++i) {
        const auto descriptor=m.segment[0].base+0x37c4+44*i;
        const char *name=i?"sysPrxForUser":"cellSysutil";
        if(!in(m,descriptor,44) || word(descriptor)>>24!=44) return false;
        const unsigned n=word(descriptor+4)&65535;
        const auto string=word(descriptor+16), ids=word(descriptor+20), slots=word(descriptor+24);
        if(n!=(i?10:26) || !in(m,string,strlen(name)+1) ||
           memcmp(reinterpret_cast<const void *>((uintptr_t)string),name,strlen(name)+1) ||
           (ids&3) || (slots&3) || !in(m,ids,n*4) || !in(m,slots,n*4)) return false;
        for(unsigned j=0;j<n;++j) {
            const auto stub=word(slots+4*j);
            if(stub<0x10000 || in(m,stub,4)) return false;
        }
    }
    return true;
}
bool resolve_driver() {
    Module a={},e={};
    if(!lookup("cellAudio_Library",a,1)) return false;
    if(a.segment[0].memsize!=0x57e0 || a.segment[1].memsize!=0xa28 ||
       !resolve_known(a,"cellAudio",0xb8c3bb95,0x5290,0x10ec,0x8250,driver.special))
        return reject(AudioFingerprint,0,1);
    auto rc=sysModuleIsLoaded(avconf);
    if((uint32_t)rc==SYSMODULE_ERR_UNLOADED) {
        rc=sysModuleLoad(avconf);
        driver.module=rc==0;
    }
    if(rc) return reject(AudioAvconf,rc);
    if(!lookup("cellAvconfExt_Library",e,2)) return false;
    if(e.segment[0].memsize!=0x3b84 || e.segment[1].memsize!=0x1dc ||
       !resolve_known(e,"cellSysutilAvconfExt",0xfa611df4,0x37a0,0xc68,0x8190,driver.configure2) ||
       !avconf_imports(e)) return reject(AudioFingerprint,0,2);
    return true;
}

bool read_state(audioOutState &state,int *error=nullptr) {
    struct StateBuffer { audioOutState state; uint8_t extra[8]; uint32_t guard; };
    static_assert(sizeof(StateBuffer)==32,"AudioOut ABI");
    StateBuffer out={};
    out.guard=0x9efdba44;
    const int rc=audioOutGetState(AUDIO_OUT_PRIMARY,0,&out.state);
    if(error) *error=rc;
    if(rc || out.guard!=0x9efdba44) return false;
    state=out.state;
    return true;
}
bool wait_state(unsigned encoder,unsigned mode,unsigned rate,unsigned channels,int *error=nullptr) {
    for(unsigned i=0;i<25;++i) {
        audioOutState state;
        if(!read_state(state,error)) return false;
        if(state.state==AUDIO_OUT_STATE_ENABLED)
            return state.encoder==encoder && state.soundMode.type==mode && state.soundMode.fs==rate &&
            (channels?state.soundMode.channel==channels:
                state.soundMode.channel==2 || state.soundMode.channel==6 || state.soundMode.channel==8);
        usleep(100000);
    }
    return false;
}
bool restored_pcm() {
    audioOutConfiguration current={};
    return wait_state(driver.baseline.encoder,driver.baseline.soundMode.type,
                      driver.baseline.soundMode.fs,driver.baseline.soundMode.channel) &&
        !audioOutGetConfiguration(AUDIO_OUT_PRIMARY,&current,nullptr) &&
        current.encoder==driver.saved.encoder && current.channel==driver.saved.channel &&
        current.downMixer==driver.saved.downMixer;
}
bool save_baseline() {
    if(audioOutGetConfiguration(AUDIO_OUT_PRIMARY,&driver.saved,nullptr) ||
       !read_state(driver.baseline) || driver.baseline.state!=AUDIO_OUT_STATE_ENABLED ||
       driver.saved.encoder!=0 || driver.baseline.encoder!=0 ||
       driver.baseline.soundMode.type!=0 || driver.saved.downMixer>2 ||
       (driver.saved.channel!=2 && driver.saved.channel!=4 && driver.saved.channel!=6 && driver.saved.channel!=8))
        return false;
    constexpr char staging[]=MAGNOLIA_ROOT "/native-audio-restore.new";
    s32 fd;
    u64 length=0;
    if(sysLv2FsOpen(staging,SYS_O_WRONLY|SYS_O_CREAT|SYS_O_TRUNC,&fd,0600,nullptr,0)) return false;
    const bool saved=!sysLv2FsWrite(fd,&driver.saved,sizeof driver.saved,&length) &&
        length==sizeof driver.saved && !sysLv2FsFsync(fd);
    const bool closed=sysLv2FsClose(fd)==0;
    if(saved && closed && sysLv2FsRename(staging,journal)==0) return true;
    sysLv2FsUnlink(staging);
    return false;
}
static_assert(sizeof(audioPortConfig)==32 && offsetof(audioPortConfig,status)==4 &&
    offsetof(audioPortConfig,channelCount)==8 && offsetof(audioPortConfig,numBlocks)==16 &&
    offsetof(audioPortConfig,portSize)==24 && offsetof(audioPortConfig,audioDataStart)==28,"port config ABI");
bool port_failure(u32 id,NativePortCheck check) {
    magnolia_event(MAG_AUDIO_PORT_CHECK,check.predicate,check.expected,check.actual);
    return reject(AudioGeometry,check.predicate,id);
}
struct PortPageAttributes {
    u64 protection,access;
    u32 size,padding;
};
static_assert(sizeof(PortPageAttributes)==24 && offsetof(PortPageAttributes,size)==16,"LV2 page attribute ABI");
LV2_SYSCALL get_port_page(u32 address,PortPageAttributes *page) {
    lv2syscall2(SYSCALL_MEMORY_GET_PAGE_ATTRIBUTE,address,(u64)(uintptr_t)page);
    return_to_user_prog(s32);
}
u32 port_page_size(u32 address,bool writable) {
    PortPageAttributes page={};
    const int rc=get_port_page(address,&page);
    if(rc) {
        magnolia_event(MAG_AUDIO_PORT_CHECK,16,address,rc);
        return 0;
    }
    const u64 protection=page.protection&0x000f0000ULL;
    if(!(page.access&SYS_MEMORY_ACCESS_RIGHT_PPU_THR) ||
       (protection!=SYS_MEMORY_PROT_READ_WRITE &&
        (writable || protection!=SYS_MEMORY_PROT_READ_ONLY))) {
        magnolia_event(MAG_AUDIO_PORT_CHECK,17,(u32)page.protection,(u32)page.access);
        return 0;
    }
    if(page.size!=0x1000 && page.size!=0x10000 && page.size!=0x100000)
        magnolia_event(MAG_AUDIO_PORT_CHECK,18,address,page.size);
    return page.size;
}
bool port_geometry(u32 id,unsigned channels,audioPortConfig &cfg) {
    const int rc=audioGetPortConfig(id,&cfg);
    if(rc) return port_failure(id,{2,0,(u32)rc});
    const auto check=native_port_check(cfg,channels,AUDIO_STATUS_READY,port_page_size);
    if(check.predicate) return port_failure(id,check);
    return true;
}
bool disjoint_ports() {
    const auto &a=driver.ring,&b=driver.companion;
    if(a.audioDataStart<(uint64_t)b.audioDataStart+b.portSize &&
       b.audioDataStart<(uint64_t)a.audioDataStart+a.portSize)
        return port_failure(driver.pcm_id,{12,a.audioDataStart,b.audioDataStart});
    if(a.readIndex==b.readIndex)
        return port_failure(driver.pcm_id,{13,a.readIndex,b.readIndex});
    if(range(a.audioDataStart,a.portSize,b.readIndex,8))
        return port_failure(driver.pcm_id,{15,a.audioDataStart,b.readIndex});
    if(range(b.audioDataStart,b.portSize,a.readIndex,8))
        return port_failure(driver.special_id,{15,b.audioDataStart,a.readIndex});
    for(const auto cfg:{&a,&b}) {
        const volatile uint32_t *p=(const volatile uint32_t *)(uintptr_t)cfg->audioDataStart;
        for(unsigned i=0;i<cfg->portSize/4;++i)
            if(p[i]) return port_failure(cfg==&a?driver.special_id:driver.pcm_id,{14,0,i+1});
    }
    return true;
}
uint64_t read_index() {
    return *(const volatile uint64_t *)(uintptr_t)driver.ring.readIndex;
}

int next_cycle(unsigned timeout) {
    sys_event_t event;
    if(sysEventQueueReceive(driver.events,&event,timeout)) return -1;
    const auto now=clock_us(), index=read_index();
    const auto cycle=native_audio_cycle(driver.index,index,driver.stride,now-driver.last_event);
    if(cycle==NativeCycle::Invalid) return -1;
    if(cycle==NativeCycle::Duplicate) return 0;
    driver.index=(unsigned)index;
    driver.last_event=now;
    return 1;
}
bool ring_write(const void *p) {
    audioOutState state;
    if(!read_state(state) || state.state!=0 || state.encoder!=0xff ||
       state.soundMode.type!=driver.mode || state.soundMode.fs!=(driver.mode==NIEC_EAC3?0x40:4) ||
       (driver.mode==NIEC_EAC3?state.soundMode.channel!=8:
        (state.soundMode.channel!=2 && state.soundMode.channel!=6 && state.soundMode.channel!=8)) ||
       read_index()!=driver.index) return false;
    void *slot=reinterpret_cast<void *>((uintptr_t)driver.ring.audioDataStart+driver.index*1024);
    if(p) memcpy(slot,p,driver.chunk);
    else memset(slot,0,driver.chunk);
    asm volatile("sync" ::: "memory");
    return read_index()==driver.index;
}
bool drain_ticks(unsigned count,bool encoded) {
    unsigned sent=0,offset=0;
    const auto start=clock_us();
    while(sent<count && clock_us()-start<(uint64_t)count*cycle_us+300000) {
        const int next=next_cycle(20000);
        if(next<0) return false;
        if(!next) continue;
        if(!ring_write(encoded?silence+offset:nullptr)) return false;
        if(encoded) offset=(offset+driver.chunk)%driver.silence_size;
        ++sent;
    }
    return sent==count;
}
int silence_sink(void *,const uint8_t *bytes,size_t n,uint64_t,unsigned) {
    memcpy(silence,bytes,n);
    driver.silence_size=(unsigned)n;
    return 1;
}
bool make_silence() {
    NativeIec &p=parser;
    memset(&p,0,sizeof p);
    const uint8_t *raw=driver.mode==NIEC_AC3?silence_ac3:driver.mode==NIEC_DTS?silence_dca:silence_eac3;
    const size_t n=driver.mode==NIEC_AC3?sizeof silence_ac3:driver.mode==NIEC_DTS?sizeof silence_dca:sizeof silence_eac3;
    const bool ok=native_iec_feed(&p,driver.mode,raw,n,1,1,silence_sink,nullptr) &&
        (driver.mode!=NIEC_EAC3 || native_iec_feed(&p,driver.mode,raw,n,0,0,silence_sink,nullptr));
    memset(&p,0,sizeof p);
    return ok && driver.silence_size && driver.silence_size%driver.chunk==0;
}
int enqueue(void *,const uint8_t *bytes,size_t n,uint64_t pts,unsigned frames) {
    const unsigned count=(unsigned)(n/driver.chunk);
    unsigned write=__atomic_load_n(&wpos,__ATOMIC_RELAXED);
    if(!count || n%driver.chunk || count!=frames/256 ||
       count>slots-(write-__atomic_load_n(&rpos,__ATOMIC_ACQUIRE))) return 0;
    for(unsigned i=0;i<count;++i) {
        auto &slot=queue[write++&(slots-1)];
        memcpy(slot.bytes,bytes+i*driver.chunk,driver.chunk);
        slot.end=pts+(uint64_t)(i+1)*256*1000000/48000;
        slot.final=i+1==count;
    }
    __atomic_store_n(&wpos,write,__ATOMIC_RELEASE);
    if(parser.program_channels) __atomic_store_n(&observed_channels,parser.program_channels,__ATOMIC_RELEASE);
    return 1;
}
}

void native_audio_recover() {
    FILE *f=fopen(journal,"rb");
    if(!f) return;
    audioOutConfiguration saved={};
    const bool loaded=fread(&saved,1,sizeof saved,f)==sizeof saved && fgetc(f)==EOF;
    fclose(f);
    if(!loaded || saved.encoder!=0 || saved.downMixer>2 ||
       (saved.channel!=2 && saved.channel!=4 && saved.channel!=6 && saved.channel!=8)) {
        unsafe=1;
        return;
    }
    if(!audioOutConfigure(AUDIO_OUT_PRIMARY,&saved,nullptr,1)) {
        audioOutState state;
        audioOutConfiguration current={};
        if(read_state(state) && state.state==0 && state.encoder==0 && state.soundMode.type==0 &&
           !audioOutGetConfiguration(AUDIO_OUT_PRIMARY,&current,nullptr) &&
           current.encoder==saved.encoder && current.channel==saved.channel &&
           current.downMixer==saved.downMixer) {
            remove(journal);
            return;
        }
    }
    unsafe=1;
}
static void audio_settle(unsigned duration_us,void (*pump)()) {
    if(!pump) { usleep(duration_us); return; }
    const uint64_t deadline=clock_us()+duration_us;
    for(uint64_t now=clock_us();now<deadline;now=clock_us()) {
        pump();
        now=clock_us();
        if(now<deadline) usleep(deadline-now>20000?20000:(unsigned)(deadline-now));
    }
}
static bool special_port_stopped(void (*pump)()) {
    const uint64_t deadline=clock_us()+150000;
    do {
        audioPortConfig stopped={};
        if(audioGetPortConfig(driver.special_id,&stopped)) return false;
        if(stopped.status==AUDIO_STATUS_READY) return true;
        if(stopped.status!=AUDIO_STATUS_RUN) return false;
        audio_settle(10000,pump);
    } while(clock_us()<deadline);
    return false;
}
bool native_audio_close(void (*pump)()) {
    bool clean=true;
    bool fast=false;
    if(driver.special_started) {
        native_audio_drain();
        clean=audioPortStop(driver.special_id)==0;
        fast=driver.quiet && clean && special_port_stopped(pump);
        if(!fast) audio_settle(2000000,pump);
    }
    if(driver.pcm_started) clean=(audioPortStop(driver.pcm_id)==0) && clean;
    if(driver.registered) clean=(audioRemoveNotifyEventQueue(driver.key)==0) && clean;
    if(driver.event_open) clean=(sysEventQueueDestroy(driver.events,0)==0) && clean;
    if(driver.pcm_open) clean=(audioPortClose(driver.pcm_id)==0) && clean;
    if(driver.special_open) clean=(audioPortClose(driver.special_id)==0) && clean;
    if(driver.sys) clean=(audio_sys_release()==0) && clean;
    if(driver.changed) {
        fast=fast && clean;
        if(driver.special_started && !fast) audio_settle(2000000,pump);
        int rc=audioOutConfigure(AUDIO_OUT_PRIMARY,&driver.saved,nullptr,1);
        bool restored=!rc && restored_pcm();
        if(fast && !restored) {
            // A failed immediate readback gets the conservative restore
            // interval and one retry. Leave the journal for recovery if needed.
            fast=false;
            audio_settle(2000000,pump);
            rc=audioOutConfigure(AUDIO_OUT_PRIMARY,&driver.saved,nullptr,1);
            restored=!rc && restored_pcm();
        }
        magnolia_event(MAG_AUDIO_RESTORE,restored,rc,clean);
        clean=clean && restored;
        if(restored) remove(journal);
        if(driver.special_started && !fast) audio_settle(3000000,pump);
    }
    if(driver.special_started) magnolia_event(MAG_AUDIO_DRAIN,4,driver.mode,fast);
    if(driver.module) sysModuleUnload(avconf);
    delete[] queue;
    queue=nullptr;
    driver={};
    __atomic_store_n(&fault,0,__ATOMIC_RELEASE);
    if(!clean) __atomic_store_n(&unsafe,1,__ATOMIC_RELEASE);
    return clean;
}
bool native_audio_open(NativeAudioPlan plan,bool optical,int channels,PlexAudioCodec source) {
    if(plan.route==NativeRoute::Pcm) return false;
    magnolia_event(MAG_AUDIO_NATIVE,AudioSelected,(int)plan.route,(int)plan.codec);
    if(!native_audio_safe()) return reject(AudioUnsafe);
    const int owners=audio_sys_owners();
    if(owners) return reject(AudioInit,0,owners);
    const auto output=audio_out_observe_primary();
    if(output.port_type!=(optical?AUDIO_OUT_PORT_SPDIF:AUDIO_OUT_PORT_HDMI))
        return reject(AudioConnector,0,output.port_type);
    int available=plan.codec==PLEX_CODEC_AC3?output.ac3:output.dts;
    if(plan.codec==PLEX_CODEC_EAC3) {
        // The 192 kHz carrier is checked after Configure2. Require positive
        // program-format evidence before changing the output configuration.
        magnolia_event(MAG_AUDIO_DDPLUS,output.eac3,output.advertised_eac3,channels);
        available=output.eac3;
        if(available==0) available=output.advertised_eac3;
    }
    const bool encode=plan.route==NativeRoute::Encode;
    const bool capable=native_audio_capable(plan,channels,available);
    magnolia_event(MAG_AUDIO_NATIVE,AudioCapability,available,(int)plan.codec);
    if(!capable) return reject(AudioCapability,available,channels);
    driver.frequency=sysGetTimebaseFrequency();
    if(driver.frequency<1000000 || driver.frequency>1000000000) return reject(AudioTimebase);
    driver.mode=plan.codec==PLEX_CODEC_AC3?NIEC_AC3:plan.codec==PLEX_CODEC_DTS?NIEC_DTS:NIEC_EAC3;
    driver.stride=driver.mode==NIEC_EAC3?4:1;
    driver.chunk=driver.stride*1024;
    rpos=wpos=fault=observed_channels=in_flight=0;
    playout=0;
    int rc=0;
#define AUDIO_TRY(stage,call) do { rc=(call); if(rc) { reject(stage,rc); goto fail; } } while(0)
    if(!encode) {
        if(!resolve_driver()) goto fail;
        if(!make_silence()) { reject(AudioSilence); goto fail; }
        queue=new(std::nothrow) Chunk[slots];
        if(!queue) { reject(AudioQueue); goto fail; }
    }
    if(!save_baseline()) { reject(AudioBaseline); goto fail; }
    driver.changed=true;
    if(encode) {
        AUDIO_TRY(AudioInit,audio_sys_acquire());
        driver.sys=true;
        audioOutConfiguration cfg={};
        cfg.channel=6; cfg.encoder=(u8)driver.mode;
        AUDIO_TRY(AudioConfigure,audioOutConfigure(AUDIO_OUT_PRIMARY,&cfg,nullptr,1));
        if(!wait_state(driver.mode,driver.mode,AUDIO_OUT_FS_48KHZ,6,&rc)) { reject(AudioReadback,rc); goto fail; }
    } else {
        const unsigned fs=driver.mode==NIEC_EAC3?0x40:AUDIO_OUT_FS_48KHZ;
        uint32_t cfg[4]={0x06ff0000u|(driver.mode<<8),0,0,0};
        using Configure=int (*)(uint32_t,void *,void *,uint32_t);
        AUDIO_TRY(AudioConfigure,reinterpret_cast<Configure>(&driver.configure2)(0,cfg,nullptr,0));
        if(!wait_state(0xff,driver.mode,fs,driver.mode==NIEC_EAC3?8:0,&rc)) { reject(AudioReadback,rc); goto fail; }
        AUDIO_TRY(AudioInit,audio_sys_acquire());
        driver.sys=true;
        audioPortParam sp={}; sp.numBlocks=32; sp.level=1.0f;
        using Open=int (*)(audioPortParam *,u32 *);
        driver.special_id=driver.pcm_id=UINT32_MAX;
        AUDIO_TRY(AudioSpecialPort,reinterpret_cast<Open>(&driver.special)(&sp,&driver.special_id));
        if(driver.special_id==UINT32_MAX) { reject(AudioSpecialPort,0,-1); goto fail; }
        driver.special_open=true;
        audioPortParam pcm={}; pcm.numChannels=8; pcm.numBlocks=16; pcm.level=1.0f;
        AUDIO_TRY(AudioCompanion,audioPortOpen(&pcm,&driver.pcm_id));
        magnolia_event(MAG_AUDIO_PORT_IDS,driver.special_id,driver.pcm_id,driver.sys);
        if(driver.pcm_id==UINT32_MAX) { reject(AudioCompanion,0,-1); goto fail; }
        if(driver.pcm_id==driver.special_id) { reject(AudioGeometry,0,1); goto fail; }
        driver.pcm_open=true;
        if(!port_geometry(driver.special_id,0,driver.ring) ||
           !port_geometry(driver.pcm_id,8,driver.companion) || !disjoint_ports()) goto fail;
        AUDIO_TRY(AudioEvent,audioCreateNotifyEventQueue(&driver.events,&driver.key));
        driver.event_open=true;
        AUDIO_TRY(AudioRegister,audioSetNotifyEventQueue(driver.key));
        driver.registered=true;

    }
    driver.route=plan.route;
    driver.source=source==PLEX_CODEC_UNKNOWN?plan.codec:source;
    parser.extract_ac3=plan.route==NativeRoute::Core && plan.codec==PLEX_CODEC_AC3;
    __atomic_store_n(&fallback_stage,0,__ATOMIC_RELEASE);
    magnolia_event(MAG_AUDIO_NATIVE,AudioReady,(int)plan.route,(int)plan.codec);
#undef AUDIO_TRY
    return true;
fail:
    native_audio_close();
    return false;
}
bool native_audio_encoded() { return driver.route==NativeRoute::Encode; }
void native_audio_begin_request(NativeRequest request,NativeAudioPlan plan,PlexAudioCodec codec,int channels,
                                bool retry_pcm) {
    requested=request;
    __atomic_store_n(&fallback_stage,0,__ATOMIC_RELAXED);
    __atomic_store_n(&fallback_code,0,__ATOMIC_RELAXED);
    magnolia_event(MAG_AUDIO_REQUEST,(int)request,(int)codec,channels);
    if(request!=NativeRequest::Pcm && (retry_pcm || plan.route==NativeRoute::Pcm))
        reject(retry_pcm?AudioRetryPcm:AudioUnsupported);
}
const char *native_audio_request_name() {
    return requested==NativeRequest::Hdmi?"HDMI bitstream":
        requested==NativeRequest::Optical?"Optical bitstream":"LPCM";
}
const char *native_audio_fallback_name() {
    static const char *const names[]={"","","Output mismatch","Sink capability","Timebase",
        "PRX lookup","PRX info","PRX validation","AVconf load","Carrier silence","Buffer allocation",
        "PCM save","Output configure","Mode readback","CellAudio init","Special port","Companion port",
        "Port validation","Event queue","Event registration","Carrier runtime","Encoder PCM port",
        "Previous attempt","Local decode","PCM restore unsafe","","",""};
    static_assert(sizeof names/sizeof *names==AudioSelected+1,"native audio stages");
    const unsigned stage=__atomic_load_n(&fallback_stage,__ATOMIC_ACQUIRE);
    return stage<=AudioSelected?names[stage]:"";
}
unsigned native_audio_error_code() { return __atomic_load_n(&fallback_code,__ATOMIC_RELAXED); }
void native_audio_report_pcm_failure(int rc) { reject(AudioPcmPort,rc); }
bool native_audio_core() { return driver.route==NativeRoute::Core; }
bool native_audio_raw() { return driver.route==NativeRoute::Original || driver.route==NativeRoute::Core; }
bool native_audio_faulted() { return __atomic_load_n(&fault,__ATOMIC_ACQUIRE)!=0; }
void native_audio_report_fault() {
    if(!__atomic_exchange_n(&fault,1,__ATOMIC_ACQ_REL)) reject(AudioRuntime);
}
bool native_audio_safe() { return __atomic_load_n(&unsafe,__ATOMIC_ACQUIRE)==0; }
void native_audio_cleanup_failed() { __atomic_store_n(&unsafe,1,__ATOMIC_RELEASE); }
uint64_t native_audio_clock() { return __atomic_load_n(&playout,__ATOMIC_ACQUIRE); }
unsigned native_audio_ready_frames() {
    const unsigned read=__atomic_load_n(&rpos,__ATOMIC_ACQUIRE);
    const unsigned count=__atomic_load_n(&wpos,__ATOMIC_ACQUIRE)-read;
    return 256*(count>slots?slots:count);
}
const char *native_audio_route_name() {
    return native_audio_encoded()?"Native encoder":driver.route==NativeRoute::Core?"Extracted core":
        native_audio_raw()?"Native passthrough":"LPCM";
}
PlexAudioCodec native_audio_output_codec() {
    if(!native_audio_raw() && !native_audio_encoded()) return PLEX_CODEC_PCM;
    return driver.mode==NIEC_AC3?PLEX_CODEC_AC3:driver.mode==NIEC_DTS?PLEX_CODEC_DTS:PLEX_CODEC_EAC3;
}
int native_audio_output_channels() {
    const unsigned actual=__atomic_load_n(&observed_channels,__ATOMIC_ACQUIRE);
    return native_audio_raw()?(int)actual:
        native_audio_encoded()?6:audio_pcm_program_channels();
}
void native_audio_feed(PlexAudioCodec codec,const void *bytes,unsigned size,uint64_t pts,bool valid) {
    if(native_audio_faulted()) return;
    if(codec!=driver.source ||
       !native_iec_feed(&parser,driver.mode,bytes,size,pts,valid,enqueue,nullptr))
        native_audio_report_fault();
}
void native_audio_finish() {
    if(!native_audio_faulted() &&
       (!native_iec_finish(&parser,driver.mode,enqueue,nullptr) ||
        (!__atomic_load_n(&wpos,__ATOMIC_RELAXED) &&
         !__atomic_load_n(&playout,__ATOMIC_ACQUIRE))))
        native_audio_report_fault();
}
bool native_audio_pending() {
    return native_audio_ready_frames() || __atomic_load_n(&in_flight,__ATOMIC_ACQUIRE);
}
static bool start_wire() {
    const unsigned fs=driver.mode==NIEC_EAC3?0x40:AUDIO_OUT_FS_48KHZ;
    if(!wait_state(0xff,driver.mode,fs,driver.mode==NIEC_EAC3?8:0) ||
       audioPortStart(driver.pcm_id)) return false;
    driver.pcm_started=true;
    if(audioPortStart(driver.special_id)) return false;
    driver.special_started=true;
    if(sysEventQueueDrain(driver.events)) return false;
    const auto index=read_index();
    if(index>=32 || index%driver.stride) return false;
    driver.index=(unsigned)index;
    const auto start=clock_us();
    driver.last_event=start;
    uint64_t first=0;
    for(unsigned i=0;i<25;) {
        if(clock_us()-start>2000000) return false;
        const int next=next_cycle(20000);
        if(next<0) return false;
        if(!next) continue;
        if(!i++) first=driver.last_event;
    }
    const auto elapsed=driver.last_event-first;
    const bool ready=elapsed>=24*cycle_us*9/10 && elapsed<=24*cycle_us*11/10 &&
        drain_ticks(188,false);
    if(ready) magnolia_event(MAG_AUDIO_NATIVE,AudioStarted,(int)driver.route,driver.mode);
    return ready;
}
bool native_audio_write(bool hold) {
    if(native_audio_faulted()) return false;
    if(!driver.special_started && !native_audio_ready_frames()) {
        const auto now=clock_us();
        if(!driver.wait_at) driver.wait_at=now;
        if(now-driver.wait_at>=3000000) native_audio_report_fault();
        return false;
    }
    if(!driver.special_started && !start_wire()) {
        native_audio_report_fault();
        return false;
    }
    const unsigned previous=driver.index;
    const int status=next_cycle(20000);
    if(status<0) { native_audio_report_fault(); return false; }
    if(!status) return true;
    // The cursor has just left the previous block. Waiting until it returns
    // to that slot reports audio nearly a full ring after it was consumed.
    const auto heard=native_audio_consumed_stamp(driver.ring_stamp,previous);
    if(heard>__atomic_load_n(&playout,__ATOMIC_RELAXED))
        __atomic_store_n(&playout,heard,__ATOMIC_RELEASE);
    if(heard) __atomic_sub_fetch(&in_flight,1,__ATOMIC_RELEASE);
    driver.ring_stamp[previous]=0;
    unsigned read=__atomic_load_n(&rpos,__ATOMIC_RELAXED);
    const bool ready=read!=__atomic_load_n(&wpos,__ATOMIC_ACQUIRE);
    bool wrote;
    if(native_audio_submit(hold,ready,driver.in_media,driver.silence_at)) {
        const auto &slot=queue[read&(slots-1)];
        wrote=ring_write(slot.bytes);
        if(wrote) {
            driver.ring_stamp[driver.index]=slot.end;
            __atomic_add_fetch(&in_flight,1,__ATOMIC_RELEASE);
            driver.in_media=!slot.final;
            __atomic_store_n(&rpos,read+1,__ATOMIC_RELEASE);
            if(!driver.media_started) {
                driver.media_started=true;
                magnolia_event(MAG_AUDIO_DELIVERY,native_audio_output_codec(),(int)driver.route,
                    native_audio_output_channels());
            }
        }
    } else {
        wrote=ring_write(silence+driver.silence_at);
        driver.silence_at=(driver.silence_at+driver.chunk)%driver.silence_size;
    }
    if(!wrote) native_audio_report_fault();
    return wrote;
}

void native_audio_drain() {
    if(!native_audio_raw() || !driver.special_started || driver.drained) return;
    driver.drained=true;
    if(native_audio_faulted()) return;
    // Finish a partially written burst before the qualified silence/drain.
    unsigned budget=16;
    while((driver.in_media || driver.silence_at) && budget--)
        if(!native_audio_write(true)) return;
    if(!driver.in_media && !driver.silence_at) {
        const auto cycles=native_audio_drain_cycles((unsigned)driver.ring.numBlocks,
            driver.stride,driver.silence_size/driver.chunk);
        if(!cycles.silence) return;
        magnolia_event(MAG_AUDIO_DRAIN,1,driver.mode,cycles.silence);
        const bool encoded=drain_ticks(cycles.silence,true);
        magnolia_event(MAG_AUDIO_DRAIN,2,driver.mode,encoded);
        if(encoded) {
            driver.quiet=drain_ticks(cycles.zero,false);
            magnolia_event(MAG_AUDIO_DRAIN,3,driver.mode,driver.quiet);
        }
    }
}

void native_audio_poll() {
    if(!native_audio_encoded() || clock_us()-driver.last_poll<1000000) return;
    driver.last_poll=clock_us();
    audioOutState state;
    if(!read_state(state) || state.state!=0 || state.encoder!=driver.mode ||
       state.soundMode.type!=driver.mode || state.soundMode.fs!=4 || state.soundMode.channel!=6)
        native_audio_report_fault();
}
