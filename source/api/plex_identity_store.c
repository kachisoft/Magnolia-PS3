#include "plex_identity_store.h"
#include "plex_device_jwt.h"
#include "monocypher.h"
#include <string.h>
#ifdef __PPU__
#include <sys/file.h>
#include <lv2/sysfs.h>
typedef s32 File;
static int rdopen(const char *p, File *fd) { return sysLv2FsOpen(p,SYS_O_RDONLY,fd,0,NULL,0); }
static int wropen(const char *p, File *fd) { return sysLv2FsOpen(p,SYS_O_WRONLY|SYS_O_CREAT|SYS_O_EXCL,fd,0600,NULL,0); }
static int rdb(File fd, void *p, size_t n, size_t *got) { u64 z=0; int r=sysLv2FsRead(fd,p,n,&z); *got=(size_t)z; return r; }
static int wrb(File fd, const void *p, size_t n, size_t *wrote) { u64 z=0; int r=sysLv2FsWrite(fd,p,n,&z); *wrote=(size_t)z; return r; }
static int syncf(File fd) { return sysLv2FsFsync(fd); }
static int closef(File fd) { return sysLv2FsClose(fd); }
#else
#include <fcntl.h>
#include <unistd.h>
typedef int File;
static int rdopen(const char *p, File *fd) { *fd=open(p,O_RDONLY); return *fd < 0 ? -1 : 0; }
static int wropen(const char *p, File *fd) { *fd=open(p,O_WRONLY|O_CREAT|O_EXCL,0600); return *fd < 0 ? -1 : 0; }
static int rdb(File fd, void *p, size_t n, size_t *got) { ssize_t z=read(fd,p,n); *got=z<0?0:(size_t)z; return z<0?-1:0; }
static int wrb(File fd, const void *p, size_t n, size_t *wrote) { ssize_t z=write(fd,p,n); *wrote=z<0?0:(size_t)z; return z<0?-1:0; }
static int syncf(File fd) { return fsync(fd); }
static int closef(File fd) { return close(fd); }
#endif

enum { RECORD_SIZE = 8 + 36 + 32 };
static const unsigned char magic[8] = {'P','X','H','I','D','0','0','1'};
static int uuid_valid(const unsigned char *p) {
    for (int i=0; i<36; ++i) {
        if (i==8 || i==13 || i==18 || i==23) { if (p[i]!='-') return 0; }
        else if (!((p[i]>='0' && p[i]<='9') || (p[i]>='a' && p[i]<='f'))) return 0;
    }
    return p[14]=='4' && (p[19]=='8'||p[19]=='9'||p[19]=='a'||p[19]=='b');
}
static int read_record(File fd, unsigned char record[RECORD_SIZE]) {
    size_t pos=0, n;
    while (pos < RECORD_SIZE) {
        if (rdb(fd,record+pos,RECORD_SIZE-pos,&n) || !n) return 0;
        pos += n;
    }
    unsigned char extra;
    return !rdb(fd,&extra,1,&n) && n==0;
}
int plex_identity_load_or_create(const char *path, PlexIdentity *id,
                                 PlexRandomBytes rng, void *context) {
    unsigned char record[RECORD_SIZE] = {0};
    File fd; size_t n, pos; int ok=0;
    if (!id || !path || !*path) return 0;
    plex_identity_clear(id);
    if (!rdopen(path,&fd)) {
        int valid=read_record(fd,record);
        if (closef(fd)) valid=0;
        if (!valid || memcmp(record,magic,8) || !uuid_valid(record+8)) goto done;
        memcpy(id->client_id,record+8,36); id->client_id[36]=0;
        plex_device_keypair(record+44,id->secret_key,id->public_key);
        ok=1; goto done;
    }
    if (!plex_identity_generate(id,rng,context)) goto done;
    memcpy(record,magic,8); memcpy(record+8,id->client_id,36);
    memcpy(record+44,id->secret_key,32);
    /* Exclusive creation refuses races and never replaces an existing identity.
       A partial write remains an explicit error on the next launch. */
    if (wropen(path,&fd)) goto done;
    pos=0;
    while (pos < sizeof record) {
        if (wrb(fd,record+pos,sizeof record-pos,&n) || !n) break;
        pos += n;
    }
    ok = pos == sizeof record && !syncf(fd);
    if (closef(fd)) ok=0;
done:
    crypto_wipe(record,sizeof record);
    if (!ok) plex_identity_clear(id);
    return ok;
}
