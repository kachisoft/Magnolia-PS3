#include "magnolia_paths.h"
#include "plex_rebuffer.h"
#include "plex_playback_diag.h"
#include "scrub_motion.h"
#include "playback_memory_samples.h"
#include "statsovl.h"
#include "../source/api/plex_playback.h"
#include "plex_settings.h"
#include "native_audio_policy.h"
#include "vquality.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <string.h>
#ifdef PLEX_SETTINGS_TEST_LV2
#include <sys/file.h>
#include <errno.h>
#include <fcntl.h>

static constexpr int exists=(int)0x80010014u, missing=(int)0x80010006u;
static constexpr int injected=(int)0x8001002bu;
static bool fail_sync, fail_promote, short_writes;
int lv2error(int rc) {
    if(rc==exists) return EEXIST;
    if(rc==missing) return ENOENT;
    return rc==injected?EIO:rc;
}
static int native_error() { return errno==ENOENT?missing:errno==EEXIST?exists:errno; }
int sysLv2FsMkdir(const char *p,unsigned mode) { return mkdir(p,mode)?native_error():0; }
int sysLv2FsOpen(const char *p,int flags,s32 *fd,int mode,void *,int) {
    int host=flags&SYS_O_WRONLY?O_WRONLY:O_RDONLY;
    if(flags&SYS_O_CREAT) host|=O_CREAT;
    if(flags&SYS_O_EXCL) host|=O_EXCL;
    *fd=open(p,host,mode);
    return *fd<0?native_error():0;
}
int sysLv2FsRead(s32 fd,void *buf,u64 count,u64 *got) {
    ssize_t n=read(fd,buf,(size_t)count);
    *got=n<0?0:(u64)n;
    return n<0?native_error():0;
}
int sysLv2FsWrite(s32 fd,const void *buf,u64 count,u64 *sent) {
    ssize_t n=write(fd,buf,short_writes && count>2?2:(size_t)count);
    *sent=n<0?0:(u64)n;
    return n<0?native_error():0;
}
int sysLv2FsFsync(s32 fd) { return fail_sync?injected:fsync(fd)?native_error():0; }
int sysLv2FsClose(s32 fd) { return close(fd)?native_error():0; }
int sysLv2FsUnlink(const char *p) { return unlink(p)?native_error():0; }
int sysLv2FsRename(const char *from,const char *to) {
    if(access(to,F_OK)==0) return exists;
    if(fail_promote && strstr(from,"/playback.new")) return injected;
    return rename(from,to)?native_error():0;
}
#endif

const char *jf_data_path(const char *) { return "/dev/null"; }

static void runtime_storage() {
    char base[]="/tmp/magnolia-storage-XXXXXX";
    assert(mkdtemp(base));
    const std::string root=std::string(base)+"/data";
    const std::string legacy=std::string(base)+"/MAGNOLIA";
    assert(mkdir(legacy.c_str(),0700)==0);
    const char *failed=nullptr;
    assert(magnolia_storage_prepare(root.c_str(),&failed) && !failed);
    assert(magnolia_storage_prepare(root.c_str(),&failed) && !failed);
    const std::string probe=root+"/logs/.storage-check";
    assert(mkdir(probe.c_str(),0700)==0);
    assert(!magnolia_storage_prepare(root.c_str(),&failed));
    assert(failed && strcmp(failed,MAGNOLIA_LOGS)==0);
    assert(rmdir(probe.c_str())==0);
    assert(access(legacy.c_str(),F_OK)==0);
    const std::string settings=root+"/settings";
    assert(rmdir(settings.c_str())==0);
    FILE *conflict=fopen(settings.c_str(),"w");
    assert(conflict && fclose(conflict)==0);
    assert(!magnolia_storage_prepare(root.c_str(),&failed));
    assert(failed && strcmp(failed,MAGNOLIA_SETTINGS)==0);
    assert(unlink(settings.c_str())==0);
    assert(symlink(legacy.c_str(),settings.c_str())==0);
    assert(!magnolia_storage_prepare(root.c_str(),&failed));
    assert(failed && strcmp(failed,MAGNOLIA_SETTINGS)==0);
    assert(unlink(settings.c_str())==0);
    for(const char *dir:{"/logs","/cache/subtitles",
                         "/cache/posters","/cache/library","/cache","/auth/resources","/auth",""}) {
        assert(rmdir((root+dir).c_str())==0);
    }
    assert(rmdir(legacy.c_str())==0 && rmdir(base)==0);
}

static void seek_and_metrics() {
    constexpr uint64_t delay=350000, interval=140000;
    PlexSeekRepeat slow,fast;
    assert(slow.tick(1,0,delay,interval)==1 && fast.tick(1,0,delay,interval)==1);
    assert(slow.tick(1,delay-1,delay,interval)==0);
    int regular=0;
    for(uint64_t t=20000;t<=4000000;t+=20000) regular+=fast.tick(1,t,delay,interval);
    assert(slow.tick(1,4000000,delay,interval)==regular);
    assert(regular==1+(int)((3*650000+6*2000000+12*1000000)/interval));
    assert(slow.tick(-1,4010000,delay,interval)==-1);
    assert(!slow.tick(-1,4020000,delay,interval));
    assert(!slow.tick(0,4030000,delay,interval));
    assert(slow.tick(-1,4040000,delay,interval)==-1);

    constexpr unsigned mib=1048576;
    auto buffer=PlexBufferStatus::range(12*mib,10*mib,(uint64_t)(8*mib)<<32 | 9*mib);
    assert(buffer.capacity==12*mib && buffer.target==10*mib && buffer.percent()==90);
    assert(buffer.seconds(8)>9 && buffer.seconds(0)==0);
    buffer=PlexBufferStatus::range(0,10*mib,9*mib);
    assert(!buffer.available && !buffer.percent());
    buffer=PlexBufferStatus::hls(PLEX_HLS_ALLOC,PLEX_HLS_TARGET,PLEX_HLS_TARGET);
    assert(buffer.percent()==100 && buffer.target<buffer.capacity);
    assert(!PlexBufferStatus::hls(PLEX_HLS_ALLOC,PLEX_HLS_TARGET,PLEX_HLS_ALLOC).available);

    PlexRangeRate range;
    range.sample(1000,100,true);
    range.sample(4001000,4100,true);
    assert(range.mbps==8);
    range.sample(0,1000,true);
    assert(!range.mbps);
    range.sample(2000000,5000,true);
    assert(range.mbps==4);
    range.sample(3000000,5100,false);
    assert(range.mbps==4);

    PlaybackMemorySamples memory;
    unsigned current,lowest;
    assert(!memory.read(&current,&lowest) && lowest==UINT32_MAX);
    memory.record(true,28672);
    memory.record(true,12288);
    memory.record(true,20000);
    assert(memory.read(&current,&lowest) && current==20000 && lowest==12288);
    memory.record(false,0);
    assert(!memory.read(&current,&lowest) && lowest==12288);
    memory.record(true,0);
    assert(memory.read(&current,&lowest) && !current && !lowest);
    memory.reset();
    assert(!memory.read(&current,&lowest) && lowest==UINT32_MAX);

    statsovl_session_begin(false);
    assert(!statsovl_shown());
    statsovl_toggle_shown();
    assert(statsovl_shown());
    statsovl_session_end();
    assert(!statsovl_shown());
    statsovl_session_begin(true);
    statsovl_toggle_shown();
    assert(!statsovl_shown());
    statsovl_session_begin(true);
    assert(statsovl_shown());
    statsovl_session_end();
}

int main() {
    seek_and_metrics();
    runtime_storage();
    char dir[]="/tmp/plex-settings-test.XXXXXX";
    assert(mkdtemp(dir));
    const std::string path=std::string(dir)+"/playback";
    const std::string temp=path+".new";
    const std::string backup=path+".prev";
    assert(!plex_settings_read(dir).bitstream && !plex_settings_read(dir).auto_24hz &&
           !plex_settings_read(dir).stats && plex_settings_read(dir).library_cache);
    char hdmi_dir[]="/tmp/magnolia-hdmi-settings.XXXXXX";
    assert(mkdtemp(hdmi_dir));
    PlexSettings hdmi;
    hdmi.bitstream=true;
    assert(plex_settings_write(hdmi_dir,hdmi));
    assert(native_audio_request(plex_settings_read(hdmi_dir))==NativeRequest::Hdmi);
    assert(unlink((std::string(hdmi_dir)+"/playback").c_str())==0 && rmdir(hdmi_dir)==0);
    PlexSettings chosen{false,true,true,false,2,-5,1,12};
    chosen.bitstream=chosen.optical=chosen.encode=chosen.dts_encoder=true;
    assert(plex_settings_write(dir,chosen));
    auto loaded=plex_settings_read(dir);
    assert(loaded.subtitle_size==2 && loaded.subtitle_delay==-5 && loaded.subtitle_language==1 &&
           loaded.safe_area_steps==12);
    for(int steps:{-120,120}) {
        auto extended=chosen;
        extended.subtitle_delay=steps;
        assert(plex_settings_write(dir,extended));
        const auto persisted=plex_settings_read(dir);
        assert(persisted.subtitle_delay==steps && persisted.subtitle_language==1 &&
               persisted.safe_area_steps==12 && persisted.bitstream && persisted.optical);
    }
    assert(plex_settings_write(dir,chosen));
    auto out_of_bounds=chosen;
    out_of_bounds.safe_area_steps=PLEX_SAFE_AREA_STEPS+1;
    assert(!plex_settings_write(dir,out_of_bounds));
    assert(loaded.bitstream && loaded.optical && loaded.encode && loaded.dts_encoder && loaded.stereo && loaded.stats &&
           !loaded.auto_24hz && !loaded.library_cache);
#ifdef PLEX_SETTINGS_TEST_LV2
    PlexSettingsError error;
    fail_sync=true;
    assert(!plex_settings_write(dir,{true,false,false,true},&error));
    assert(!strcmp(error.stage,"sync") && error.code==(unsigned)injected);
    fail_sync=false;
    fail_promote=true;
    assert(!plex_settings_write(dir,{true,false,false,true},&error));
    assert(!strcmp(error.stage,"promote") && error.code==(unsigned)injected);
    assert(native_audio_request(plex_settings_read(dir))==NativeRequest::Optical);
    fail_promote=false;
    short_writes=true;
    assert(plex_settings_write(dir,{true,false,false,true}));
    assert(!plex_settings_read(dir).bitstream && plex_settings_read(dir).auto_24hz);
    assert(plex_settings_write(dir,chosen));
    assert(unlink(backup.c_str())==0);
#endif
    assert(mkdir(temp.c_str(),0700)==0);
    assert(!plex_settings_write(dir,{false,false,false,true}));
    assert(plex_settings_read(dir).bitstream && rmdir(temp.c_str())==0);
    assert(rename(path.c_str(),backup.c_str())==0);
    assert(plex_settings_read(dir).bitstream);
    assert(plex_settings_write(dir,{false,false,false,true}));
    assert(!plex_settings_read(dir).bitstream);
    assert(unlink(backup.c_str())==0);
    FILE *file=fopen(path.c_str(),"w");
    assert(file);
    fputs("1 4 0\n",file);
    assert(fclose(file)==0 && !plex_settings_read(dir).bitstream && plex_settings_read(dir).auto_24hz);
    file=fopen(path.c_str(),"w");
    assert(file);
    fputs("1 4 1\n",file);
    assert(fclose(file)==0 && !plex_settings_read(dir).bitstream && !plex_settings_read(dir).auto_24hz);
    file=fopen(path.c_str(),"w");
    assert(file);
    fprintf(file,"4 4 %u\n",8u | 2u<<5 | 15u<<7 | 1u<<13);
    assert(fclose(file)==0);
    loaded=plex_settings_read(dir);
    assert(loaded.subtitle_size==2 && loaded.subtitle_delay==-5 && loaded.subtitle_language==1 &&
           loaded.safe_area_steps==-1 && loaded.stats);
    file=fopen(path.c_str(),"w");
    assert(file);
    fputs("1 4 7 damaged\n",file);
    assert(fclose(file)==0 && !plex_settings_read(dir).bitstream);
#ifdef PLEX_SETTINGS_TEST_LV2
    const std::string damaged=path+".invalid";
    file=fopen(backup.c_str(),"w");
    assert(file);
    fputs("1 4 1\n",file);
    assert(fclose(file)==0 && !plex_settings_read(dir).bitstream);
    assert(plex_settings_write(dir,chosen) && plex_settings_read(dir).bitstream);
    assert(unlink(damaged.c_str())==0 && unlink(backup.c_str())==0);
#endif
    const uint8_t allow_key[32]={};
    const uint8_t deny_key[32]={1};
    assert(!plex_http_choice_read(dir,allow_key) && !plex_http_choice_read(dir,deny_key));
    assert(plex_http_choice_write(dir,allow_key,'Y') && plex_http_choice_write(dir,deny_key,'N'));
    assert(plex_http_choice_read(dir,allow_key)=='Y' && plex_http_choice_read(dir,deny_key)=='N');
    assert(!plex_http_choice_write(dir,allow_key,'N') && plex_http_choice_read(dir,allow_key)=='Y');
    const std::string choice_path=std::string(dir)+"/http-media-";
    assert(unlink((choice_path+std::string(64,'0')).c_str())==0);
    assert(unlink((choice_path+"01"+std::string(62,'0')).c_str())==0);
    uint8_t low_a[32]={},low_b[32]={};
    low_b[0]=1;
    assert(plex_bitrate_read(dir,low_a)==PLEX_BITRATE_STANDARD);
    assert(plex_bitrate_read(dir,low_b)==PLEX_BITRATE_STANDARD);
    assert(plex_bitrate_write(dir,low_a,PLEX_BITRATE_LOW));
    assert(plex_bitrate_write(dir,low_b,PLEX_BITRATE_UNLIMITED));
    assert(plex_bitrate_read(dir,low_a)==PLEX_BITRATE_LOW);
    assert(plex_bitrate_read(dir,low_b)==PLEX_BITRATE_UNLIMITED);
    assert(plex_bitrate_write(dir,low_a,PLEX_BITRATE_STANDARD));
    assert(plex_bitrate_read(dir,low_a)==PLEX_BITRATE_STANDARD);
    const std::string bad_mode=std::string(dir)+"/bitrate-"+std::string(64,'0');
    FILE *invalid=fopen(bad_mode.c_str(),"w");
    assert(invalid && fputs("3",invalid)>=0 && fclose(invalid)==0);
    uint8_t zero[32]={};
    assert(plex_bitrate_read(dir,zero)==PLEX_BITRATE_STANDARD);
    assert(unlink(bad_mode.c_str())==0);
    assert(unlink((std::string(dir)+"/bitrate-01"+std::string(62,'0')).c_str())==0);
    const auto obsolete=std::string(dir)+"/low-bitrate-"+std::string(64,'0');
    FILE *old=fopen(obsolete.c_str(),"w");
    assert(old && fclose(old)==0);
    assert(plex_bitrate_read(dir,zero)==PLEX_BITRATE_STANDARD && unlink(obsolete.c_str())==0);

    assert(unlink(path.c_str())==0 && rmdir(dir)==0);

    PlexRebuffer buffer;
    constexpr unsigned reserve=300000;
    assert(!buffer.update(1000000,true,false,4*1024*1024,reserve,0));
    assert(!buffer.update(1200000,true,false,4*1024*1024,reserve,0));
    assert(!buffer.update(1300000,true,false,0,reserve,0));
    assert(buffer.update(1500000,true,false,0,reserve,0));
    assert(buffer.update(1650000,false,false,150000,reserve,2));
    assert(buffer.update(1750000,false,false,300000,reserve,3,false));
    assert(!buffer.update(1800000,false,false,300000,reserve,3));
    assert(!buffer.update(1810000,true,false,0,reserve,0));
    assert(!buffer.update(2800000,true,false,0,reserve,0));
    assert(buffer.update(3000000,true,false,0,reserve,0));
    assert(buffer.update(4500000,false,false,0,reserve,0));
    assert(buffer.update(6000000,false,false,0,reserve,0));
    assert(buffer.update(6100000,false,false,reserve,reserve,4,true,false));
    assert(!buffer.update(6200000,false,false,reserve,reserve,4,true,true));
    assert(!buffer.update(7500000,true,false,0,reserve,0));
    assert(buffer.update(7800000,true,false,0,reserve,0));
    assert(!buffer.update(8000000,false,true,0,reserve,0));
    assert(!buffer.update(14000000,true,true,0,reserve,0));
    assert(!buffer.update(14100000,false,false,0,reserve,0));
    // Round 9 Range trace: resume was possible with just the full adapter,
    // an empty decode ring, and two pictures. Keep the requested reserve.
    constexpr unsigned target=4095*1024, full_adapter=1024*1024;
    PlexRebuffer range;
    PlexRebuffer cache_gate;
    assert(!cache_gate.update(14000000,true,false,0,target,0));
    assert(cache_gate.update(14200000,true,false,0,target,0));
    assert(cache_gate.update(17400000,false,false,target,target,8,true,false));
    assert(!cache_gate.update(17500000,false,false,target,target,8,true,true));
    PlexRebuffer hls_gate;
    const auto hls_recovery=[&](uint64_t time,bool playing,bool eof,unsigned input,int pictures,bool pcm) {
        return hls_gate.update(time,playing,eof,input,target,pictures,pcm,input>=PLEX_HLS_TARGET);
    };
    assert(!hls_recovery(14000000,true,false,0,0,false));
    assert(hls_recovery(14200000,true,false,0,0,false));
    assert(hls_recovery(15200000,false,false,PLEX_HLS_TARGET-PLEX_TS_PACKET,8,true));
    assert(hls_recovery(15300000,false,false,PLEX_HLS_TARGET,1,true));
    assert(hls_recovery(15400000,false,false,PLEX_HLS_TARGET,8,false));
    assert(!hls_recovery(15500000,false,false,PLEX_HLS_TARGET,8,true));
    assert(!hls_recovery(17000000,true,false,0,0,false));
    assert(hls_recovery(17200000,true,false,0,0,false));
    assert(!hls_recovery(17300000,false,true,0,0,false));

    assert(!range.update(16000000,true,false,0,target,0));
    assert(range.update(16200000,true,false,0,target,0));
    unsigned goal=PlexRebuffer::recovery_reserve(target,full_adapter,true,false);
    assert(goal==target && range.update(18100000,false,false,full_adapter,goal,2));
    // An audio queue backed up behind a full picture queue can prevent
    // reaching the target. Permit recovery with the combined bytes available.
    constexpr unsigned backed_up=full_adapter+512*1024;
    goal=PlexRebuffer::recovery_reserve(target,backed_up,true,true);
    assert(goal==backed_up && !range.update(18500000,false,false,backed_up,goal,8));
    puts("Plex stability: runtime storage, settings defaults, failed writes, recovery, and bounded rebuffering passed");
}
