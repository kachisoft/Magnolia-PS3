#include "magnolia_paths.h"
#include <errno.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
#ifdef __PPU__
#include <sys/file.h>
#endif

static bool ensure_directory(const char *path) {
    if(mkdir(path,0700)==0) return true;
    if(errno!=EEXIST) return false;
#ifdef __PPU__
    sysFSStat info;
    return sysLv2FsStat(path,&info)==0 && S_ISDIR(info.st_mode);
#else
    struct stat info;
    return lstat(path,&info)==0 && S_ISDIR(info.st_mode);
#endif
}

static bool check_writable(const char *directory) {
    char path[288];
    const int n=snprintf(path,sizeof path,"%s/.storage-check",directory);
    if(n<0 || (size_t)n>=sizeof path) return false;
    // Recover only our reserved probe if a previous power loss left it behind.
    if(unlink(path)!=0 && errno!=ENOENT) return false;
    const char marker='1';
#ifdef __PPU__
    s32 fd;
    if(sysLv2FsOpen(path,SYS_O_WRONLY|SYS_O_CREAT|SYS_O_EXCL,&fd,0600,nullptr,0)) return false;
    u64 sent=0;
    const bool saved=!sysLv2FsWrite(fd,&marker,1,&sent) && sent==1 && !sysLv2FsFsync(fd);
    const bool closed=sysLv2FsClose(fd)==0;
#else
    const int fd=open(path,O_WRONLY|O_CREAT|O_EXCL,0600);
    if(fd<0) return false;
    const bool saved=write(fd,&marker,1)==1 && fsync(fd)==0;
    const bool closed=close(fd)==0;
#endif
    const bool removed=unlink(path)==0;
    return saved && closed && removed;
}

bool magnolia_storage_prepare(const char *root,const char **failed_directory) {
    const char *const directories[]={
        MAGNOLIA_ROOT,MAGNOLIA_AUTH,MAGNOLIA_RESOURCE_CACHE,MAGNOLIA_SETTINGS,
        MAGNOLIA_CACHE,MAGNOLIA_LIBRARY,MAGNOLIA_POSTERS,MAGNOLIA_SUBTITLES,
        MAGNOLIA_LOGS,
    };
    for(const char *directory:directories) {
        char path[256];
        const char *suffix=directory+sizeof(MAGNOLIA_ROOT)-1;
        const int n=root ? snprintf(path,sizeof path,"%s%s",root,suffix) : -1;
        if(n<=0 || (size_t)n>=sizeof path || !ensure_directory(path) || !check_writable(path)) {
            if(failed_directory) *failed_directory=directory;
            return false;
        }
    }
    if(failed_directory) *failed_directory=nullptr;
    return true;
}
