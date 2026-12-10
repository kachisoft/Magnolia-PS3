#include "plex_settings.h"
#include "magnolia_paths.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#if defined(__PPU__) || defined(PLEX_SETTINGS_TEST_LV2)
#include <sys/file.h>
#include <sys/lv2errno.h>
using SettingsFile=s32;
static int mkdir_dir(const char *path) { return sysLv2FsMkdir(path,0700); }
static int open_file(const char *path,bool write,SettingsFile *fd) {
    return sysLv2FsOpen(path,write?SYS_O_WRONLY|SYS_O_CREAT|SYS_O_EXCL:SYS_O_RDONLY,fd,write?0600:0,nullptr,0);
}
static int read_file(SettingsFile fd,char *text,size_t size,size_t *got) {
    u64 n=0;
    int rc=sysLv2FsRead(fd,text,size,&n);
    *got=(size_t)n;
    return rc;
}
static int write_file(SettingsFile fd,const char *text,size_t size,size_t *written) {
    u64 n=0;
    int rc=sysLv2FsWrite(fd,text,size,&n);
    *written=(size_t)n;
    return rc;
}
static int sync_file(SettingsFile fd) { return sysLv2FsFsync(fd); }
static int close_file(SettingsFile fd) { return sysLv2FsClose(fd); }
static int move_file(const char *from,const char *to) { return sysLv2FsRename(from,to); }
static int remove_file(const char *path) { return sysLv2FsUnlink(path); }
// lv2errno() returns -1 and sets errno. Compare the translated error itself.
static int error_kind(int rc) { return rc?lv2error(rc):0; }
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
using SettingsFile=int;
static int mkdir_dir(const char *path) { return mkdir(path,0700)?errno:0; }
static int open_file(const char *path,bool write,SettingsFile *fd) {
    *fd=open(path,write?O_WRONLY|O_CREAT|O_EXCL:O_RDONLY,0600);
    return *fd<0?errno:0;
}
static int read_file(SettingsFile fd,char *text,size_t size,size_t *got) {
    ssize_t n=read(fd,text,size);
    *got=n<0?0:(size_t)n;
    return n<0?errno:0;
}
static int write_file(SettingsFile fd,const char *text,size_t size,size_t *written) {
    ssize_t n=write(fd,text,size);
    *written=n<0?0:(size_t)n;
    return n<0?errno:0;
}
static int sync_file(SettingsFile fd) { return fsync(fd)?errno:0; }
static int close_file(SettingsFile fd) { return close(fd)?errno:0; }
static int move_file(const char *from,const char *to) { return rename(from,to)?errno:0; }
static int remove_file(const char *path) { return unlink(path)?errno:0; }
static int error_kind(int rc) { return rc; }
#endif

PlexSettings plex_settings;
const char *const plex_subtitle_codes[PLEX_SUBTITLE_LANGUAGES]={
    "en","hr","de","fr","es","it","pt","nl","pl","cs","sl","sv","tr","ja","ko","zh"
};
const char *const plex_subtitle_languages[PLEX_SUBTITLE_LANGUAGES]={
    "English","Croatian","German","French","Spanish","Italian","Portuguese","Dutch",
    "Polish","Czech","Slovenian","Swedish","Turkish","Japanese","Korean","Chinese"
};
static PlexSettingsError last_error{};
static const char directory[]=MAGNOLIA_SETTINGS;

struct SettingsPaths {
    char record[256], previous[256], temporary[256], damaged[256];
};

static bool path_for(char (&out)[256],const char *dir,const char *name) {
    const int n=snprintf(out,sizeof out,"%s/%s",dir,name);
    return n>0 && (size_t)n<sizeof out;
}
static bool paths_for(SettingsPaths &p,const char *dir) {
    return path_for(p.record,dir,"playback") && path_for(p.previous,dir,"playback.prev") &&
           path_for(p.temporary,dir,"playback.new") && path_for(p.damaged,dir,"playback.invalid");
}

enum class Record { Valid, Missing, Invalid, Unreadable };
static Record read_settings(const char *path,PlexSettings &settings,int *error=nullptr) {
    SettingsFile file;
    int rc=open_file(path,false,&file);
    if(rc) {
        if(error) *error=rc;
        return error_kind(rc)==ENOENT?Record::Missing:Record::Unreadable;
    }
    char text[64]={};
    size_t used=0;
    while(used<sizeof text-1) {
        size_t got=0;
        rc=read_file(file,text+used,sizeof text-1-used,&got);
        if(rc || !got) break;
        used+=got;
    }
    int closed=close_file(file);
    if(rc || closed) {
        if(error) *error=rc?rc:closed;
        return Record::Unreadable;
    }
    if(!used || used==sizeof text-1) return Record::Invalid;
    char *next=text;
    unsigned long values[3];
    for(auto &value:values) {
        while(isspace((unsigned char)*next)) ++next;
        if(!isdigit((unsigned char)*next)) return Record::Invalid;
        value=strtoul(next,&next,10);
        if(*next && !isspace((unsigned char)*next)) return Record::Invalid;
    }
    while(isspace((unsigned char)*next)) ++next;
    const auto version=values[0], audio=version>=6?values[1]:0, flags=values[2];
    const bool extended=version==7;
    if(*next || (size_t)(next-text)!=used || version<1 || version>7 ||
       audio>15 || (version<6 && values[1]>63) ||
       flags>=(extended?16777216u:version>=5?4194304u:version==4?131072u:version==3?32u:16u))
        return Record::Invalid;
    int size=version>=4?(int)((flags>>5)&3):1;
    int delay=extended?(int)((flags>>7)&255)-SUBTITLE_MAX_STEPS:version>=4?(int)((flags>>7)&63)-20:0;
    int language=version>=4?(int)((flags>>(extended?15:13))&15):0;
    int safe_area=version>=5?(int)(flags>>(extended?19:17))-1:-1;
    const int limit=extended?SUBTITLE_MAX_STEPS:20;
    if(size>2 || delay<-limit || delay>limit || language>=PLEX_SUBTITLE_LANGUAGES ||
       safe_area>PLEX_SAFE_AREA_STEPS) return Record::Invalid;
    const bool saved_bit=(flags&1)!=0;
    settings={version==1?!saved_bit:saved_bit,bool(flags&2),bool(flags&4),bool(flags&8),
              !(flags&16),size,delay,language,safe_area};
    settings.bitstream=audio&1;
    settings.optical=audio&2;
    settings.encode=audio&4;
    settings.dts_encoder=audio&8;
    return Record::Valid;
}

PlexSettings plex_settings_read(const char *dir) {
    PlexSettings settings;
    SettingsPaths p;
    if(paths_for(p,dir) && read_settings(p.record,settings)!=Record::Valid)
        read_settings(p.previous,settings);
    return settings;
}

bool plex_settings_write(const char *dir,const PlexSettings &settings,PlexSettingsError *error) {
    last_error={};
    auto fail=[&](const char *stage,int rc) {
        last_error={stage,(unsigned)rc};
        if(error) *error=last_error;
        return false;
    };
    if(error) *error={};
    SettingsPaths p;
    if(!paths_for(p,dir) ||
       settings.subtitle_size<0 || settings.subtitle_size>2 ||
       settings.subtitle_delay<-SUBTITLE_MAX_STEPS || settings.subtitle_delay>SUBTITLE_MAX_STEPS ||
       settings.subtitle_language<0 || settings.subtitle_language>=PLEX_SUBTITLE_LANGUAGES ||
       settings.safe_area_steps< -1 || settings.safe_area_steps>PLEX_SAFE_AREA_STEPS)
        return fail("validate",EINVAL);
    int rc=mkdir_dir(dir);
    if(rc && error_kind(rc)!=EEXIST) return fail("mkdir",rc);

    // Treat unreadable files as a filesystem failure, not corrupt data.
    PlexSettings existing;
    const Record prior=read_settings(p.record,existing,&rc);
    if(prior==Record::Unreadable) return fail("read previous",rc);
    const bool extended=settings.subtitle_delay<-20 || settings.subtitle_delay>20;
    const unsigned flags=unsigned(settings.auto_24hz) | (unsigned(settings.stereo)<<1) |
        (unsigned(settings.stats)<<2) | (unsigned(settings.advanced)<<3) |
        (unsigned(!settings.library_cache)<<4) | (unsigned(settings.subtitle_size)<<5) |
        (unsigned(settings.subtitle_delay+(extended?SUBTITLE_MAX_STEPS:20))<<7) |
        (unsigned(settings.subtitle_language)<<(extended?15:13)) |
        (unsigned(settings.safe_area_steps+1)<<(extended?19:17));
    char text[32];
    const unsigned audio=unsigned(settings.bitstream) | (unsigned(settings.optical)<<1) |
        (unsigned(settings.encode)<<2) | (unsigned(settings.dts_encoder)<<3);
    const size_t length=(size_t)snprintf(text,sizeof text,"%d %u %u\n",extended?7:6,audio,flags);
    SettingsFile file;
    rc=open_file(p.temporary,true,&file);
    if(rc && error_kind(rc)==EEXIST) {
        rc=remove_file(p.temporary);
        if(rc) return fail("clear staging",rc);
        rc=open_file(p.temporary,true,&file);
    }
    if(rc) return fail("open",rc);
    const char *stage="write";
    for(size_t offset=0;offset<length;) {
        size_t done=0;
        rc=write_file(file,text+offset,length-offset,&done);
        if(rc || !done) { if(!rc) rc=EIO; break; }
        offset+=done;
    }
    if(!rc) { stage="sync"; rc=sync_file(file); }
    const int closed=close_file(file);
    if(!rc && closed) { stage="close"; rc=closed; }
    if(!rc) {
        stage="promote";
        rc=move_file(p.temporary,p.record);
        if(rc && error_kind(rc)==EEXIST && prior!=Record::Missing) {
            const char *saved=prior==Record::Valid?p.previous:p.damaged;
            if(prior==Record::Valid) {
                rc=remove_file(saved);
                if(error_kind(rc)==ENOENT) rc=0;
                stage="clear backup";
            } else rc=0;
            if(!rc) { stage="backup"; rc=move_file(p.record,saved); }
            if(!rc) {
                stage="promote";
                rc=move_file(p.temporary,p.record);
                if(rc) move_file(saved,p.record); // The backup remains readable if rollback fails.
            }
        }
    }
    if(!rc) return true;
    remove_file(p.temporary);
    return fail(stage,rc);
}

void plex_settings_load() {
    plex_settings=plex_settings_read(directory);
}
bool plex_settings_save(const PlexSettings &settings) {
    if(!plex_settings_write(directory,settings)) return false;
    plex_settings=settings;
    return true;
}
PlexSettingsError plex_settings_error() { return last_error; }

static bool server_setting_path(char (&path)[256],const char *dir,const char *prefix,const uint8_t key[32]) {
    const char hex[]="0123456789abcdef";
    char name[80]={};
    const int len=snprintf(name,sizeof name,"%s",prefix);
    if(len<0 || (size_t)len+64>=sizeof name) return false;
    for(size_t i=0;i<32;i++) {
        name[len+2*i]=hex[key[i]>>4];
        name[len+2*i+1]=hex[key[i]&15];
    }
    return path_for(path,dir,name);
}
char plex_http_choice_read(const char *dir,const uint8_t key[32]) {
    char path[256],choice[2]={};
    SettingsFile file;
    if(!server_setting_path(path,dir,"http-media-",key) || open_file(path,false,&file)) return 0;
    size_t got=0;
    const int rc=read_file(file,choice,sizeof choice,&got);
    const int closed=close_file(file);
    return !rc && !closed && got==1 && (choice[0]=='Y' || choice[0]=='N')?choice[0]:0;
}
bool plex_http_choice_write(const char *dir,const uint8_t key[32],char choice) {
    if(choice!='Y' && choice!='N') return false;
    char path[256];
    if(!server_setting_path(path,dir,"http-media-",key)) return false;
    const auto existing=plex_http_choice_read(dir,key);
    if(existing) return existing==choice;
    const int dir_result=mkdir_dir(dir);
    if(dir_result && error_kind(dir_result)!=EEXIST) return false;
    SettingsFile file;
    int rc=open_file(path,true,&file);
    if(error_kind(rc)==EEXIST) {
        rc=remove_file(path); // Recover an incomplete record only after an explicit choice.
        if(!rc) rc=open_file(path,true,&file);
    }
    if(rc) return false;
    size_t written=0;
    rc=write_file(file,&choice,1,&written);
    if(!rc && written==1) rc=sync_file(file);
    const int closed=close_file(file);
    if(!rc && !closed && written==1) return true;
    remove_file(path);
    return false;
}

static PlexBitrateMode read_bitrate(const char *path, bool &missing) {
    SettingsFile file;
    int rc=open_file(path,false,&file);
    missing=error_kind(rc)==ENOENT;
    if(rc) return PLEX_BITRATE_STANDARD;
    char data[2];
    size_t read=0;
    rc=read_file(file,data,sizeof data,&read);
    const int closed=close_file(file);
    if(rc || closed || read!=1 || data[0]<'0' || data[0]>'2') return PLEX_BITRATE_STANDARD;
    return static_cast<PlexBitrateMode>(data[0]-'0');
}

PlexBitrateMode plex_bitrate_read(const char *dir,const uint8_t key[32]) {
    char path[256];
    bool missing=false;
    if(!server_setting_path(path,dir,"bitrate-",key)) return PLEX_BITRATE_STANDARD;
    const auto value=read_bitrate(path,missing);
    if(!missing || !server_setting_path(path,dir,"bitrate-prev-",key)) return value;
    return read_bitrate(path,missing);
}

bool plex_bitrate_write(const char *dir,const uint8_t key[32],PlexBitrateMode mode) {
    char path[256], temporary[256], previous[256];
    if(mode<PLEX_BITRATE_STANDARD || mode>PLEX_BITRATE_UNLIMITED ||
       !server_setting_path(path,dir,"bitrate-",key) ||
       !server_setting_path(temporary,dir,"bitrate-new-",key) ||
       !server_setting_path(previous,dir,"bitrate-prev-",key)) return false;
    const int dir_result=mkdir_dir(dir);
    if(dir_result && error_kind(dir_result)!=EEXIST) return false;
    const int removed=remove_file(temporary);
    if(removed && error_kind(removed)!=ENOENT) return false;
    SettingsFile file;
    if(open_file(temporary,true,&file)) return false;
    const char data=(char)('0'+mode);
    size_t sent=0;
    int rc=write_file(file,&data,1,&sent);
    if(!rc && sent==1) rc=sync_file(file);
    const int closed=close_file(file);
    if(!rc && !closed && sent==1) {
        rc=move_file(temporary,path);
        if(error_kind(rc)==EEXIST) {
            rc=remove_file(previous);
            if(!rc || error_kind(rc)==ENOENT) rc=move_file(path,previous);
            if(!rc) {
                rc=move_file(temporary,path);
                if(rc) move_file(previous,path);
            }
        }
        if(!rc) {
            remove_file(previous);
            return true;
        }
    }
    remove_file(temporary);
    return false;
}
