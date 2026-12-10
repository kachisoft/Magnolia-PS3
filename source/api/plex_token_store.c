#include "plex_token_store.h"
#include "monocypher.h"
#include <stdio.h>
#include <string.h>
#if defined(__PPU__) || defined(PLEX_TOKEN_TEST_LV2)
#include <sys/file.h>
#ifdef __PPU__
#include <lv2/sysfs.h>
#endif
#include <sys/lv2errno.h>
#include <errno.h>
typedef s32 File;
static enum PlexTokenLoadStatus ropen(const char *p,File *fd) {
    int r=sysLv2FsOpen(p,SYS_O_RDONLY,fd,0,NULL,0);
    if(!r) return PLEX_TOKEN_LOAD_VALID;
    return lv2error(r)==ENOENT ? PLEX_TOKEN_LOAD_MISSING : PLEX_TOKEN_LOAD_IO_ERROR;
}
static int wopen(const char *p,File *fd) { return sysLv2FsOpen(p,SYS_O_WRONLY|SYS_O_CREAT|SYS_O_EXCL,fd,0600,NULL,0); }
static int rd(File f,void *p,size_t n,size_t *got) { u64 z=0; int r=sysLv2FsRead(f,p,n,&z); *got=(size_t)z; return r; }
static int wr(File f,const void *p,size_t n,size_t *got) { u64 z=0; int r=sysLv2FsWrite(f,p,n,&z); *got=(size_t)z; return r; }
static int sync_file(File f) { return sysLv2FsFsync(f); }
static int close_file(File f) { return sysLv2FsClose(f); }
static int rename_file(const char *a,const char *b) { return sysLv2FsRename(a,b); }
static int remove_file(const char *p) { return sysLv2FsUnlink(p); }
#else
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
typedef int File;
static enum PlexTokenLoadStatus ropen(const char *p,File *fd) {
    *fd=open(p,O_RDONLY);
    if(*fd>=0) return PLEX_TOKEN_LOAD_VALID;
    return errno==ENOENT ? PLEX_TOKEN_LOAD_MISSING : PLEX_TOKEN_LOAD_IO_ERROR;
}
static int wopen(const char *p,File *fd) { *fd=open(p,O_WRONLY|O_CREAT|O_EXCL,0600); return *fd<0?-1:0; }
static int rd(File f,void *p,size_t n,size_t *got) { ssize_t z=read(f,p,n); *got=z<0?0:(size_t)z; return z<0?-1:0; }
static int wr(File f,const void *p,size_t n,size_t *got) { ssize_t z=write(f,p,n); *got=z<0?0:(size_t)z; return z<0?-1:0; }
static int sync_file(File f) { return fsync(f); }
static int close_file(File f) { return close(f); }
static int rename_file(const char *a,const char *b) { return rename(a,b); }
static int remove_file(const char *p) { return unlink(p); }
#endif
#define MAX_TOKEN 4096
#define HEADER_SIZE 46
static const unsigned char magic[8]={'P','X','H','T','O','K','0','1'};
static int valid_id(const char *id) {
    if(!id || strlen(id)!=36) return 0;
    for(int i=0;i<36;i++) {
        char c=id[i];
        if(i==8||i==13||i==18||i==23) { if(c!='-') return 0; }
        else if(!((c>='0'&&c<='9')||(c>='a'&&c<='f'))) return 0;
    }
    return 1;
}
static size_t token_len(const char *token) {
    size_t n=0; if(!token) return 0;
    for(;token[n];n++) {
        unsigned char c=(unsigned char)token[n];
        if(n>=MAX_TOKEN || !((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'||c=='_'||c=='.')) return 0;
    }
    return n;
}
int plex_token_save(const char *path,const char *id,const char *token) {
    unsigned char record[HEADER_SIZE+MAX_TOKEN]; char temp[256]; File fd; size_t n=token_len(token),pos=0,w=0; int ok=0,created=0;
    if(!path||!*path||!valid_id(id)||!n) return 0;
    int t=snprintf(temp,sizeof temp,"%s.new",path);
    if(t<0 || (size_t)t>=sizeof temp) return 0;
    memcpy(record,magic,8); memcpy(record+8,id,36); record[44]=(unsigned char)(n>>8); record[45]=(unsigned char)n; memcpy(record+HEADER_SIZE,token,n);
    if(wopen(temp,&fd)) goto done;
    created=1;
    while(pos<HEADER_SIZE+n) { if(wr(fd,record+pos,HEADER_SIZE+n-pos,&w)||!w) break; pos+=w; }
    ok=pos==HEADER_SIZE+n && !sync_file(fd);
    if(close_file(fd)) ok=0;
    if(ok) { ok=rename_file(temp,path)==0; if(ok) created=0; }
done:
    if(created) remove_file(temp);
    crypto_wipe(record,sizeof record);
    return ok;
}
enum PlexTokenLoadStatus plex_token_load_status(const char *path,const char *id,
                                                char *token,size_t cap) {
    unsigned char record[HEADER_SIZE+MAX_TOKEN+1]; File fd; size_t pos=0,n=0;
    enum PlexTokenLoadStatus result=PLEX_TOKEN_LOAD_CORRUPT;
    if(!token||!cap||!path||!*path||!valid_id(id)) return PLEX_TOKEN_LOAD_INVALID_ARGUMENT;
    token[0]=0;
    result=ropen(path,&fd);
    if(result!=PLEX_TOKEN_LOAD_VALID) return result;
    result=PLEX_TOKEN_LOAD_CORRUPT;
    while(pos<sizeof record) {
        if(rd(fd,record+pos,sizeof record-pos,&n)) { result=PLEX_TOKEN_LOAD_IO_ERROR; goto close; }
        if(!n) break;
        pos+=n;
    }
    if(pos<HEADER_SIZE||memcmp(record,magic,8)||memcmp(record+8,id,36)) goto close;
    n=((size_t)record[44]<<8)|record[45];
    if(!n||n>MAX_TOKEN||pos!=HEADER_SIZE+n||n>=cap) goto close;
    memcpy(token,record+HEADER_SIZE,n); token[n]=0;
    if(token_len(token)!=n) { crypto_wipe(token,cap); goto close; }
    result=PLEX_TOKEN_LOAD_VALID;
close:
    if(close_file(fd)) { crypto_wipe(token,cap); result=PLEX_TOKEN_LOAD_IO_ERROR; }
    crypto_wipe(record,sizeof record);
    return result;
}
int plex_token_load(const char *path,const char *id,char *token,size_t cap) {
    return plex_token_load_status(path,id,token,cap)==PLEX_TOKEN_LOAD_VALID;
}
int plex_token_remove(const char *path) { return path && *path && !remove_file(path); }
