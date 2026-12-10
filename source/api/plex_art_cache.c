#include "plex_art_cache.h"
#include "plex_library.h"
#include "sha256.h"
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <limits.h>
#include <errno.h>
#include <time.h>
#ifndef __PPU__
#include <utime.h>
#endif
#ifdef __PPU__
#include <sys/file.h>
#include <lv2/sysfs.h>
#include <sys/lv2errno.h>
#include <sysmodule/sysmodule.h>
extern void magnolia_cache_stage(int stage,int detail);
#define CACHE_TRACE(stage,detail) do { if(!metadata) magnolia_cache_stage(stage,detail); } while(0)
#else
#include <dirent.h>
#include <sys/statvfs.h>
#define CACHE_TRACE(stage,detail) ((void)0)
#endif
#ifdef PLEX_CACHE_TEST_FS
#include <sysmodule/sysmodule.h>
extern int sysFsGetFreeSize(const char *,uint32_t *,uint64_t *);
#endif

/* One transaction per cache. A contending operation returns immediately.
   Usage scans can run alongside a writer and ignore temporary records.
   The UI never calls this code. Two ways per bucket cap the cache on disk,
   and the older write is evicted without scanning or writing a hit's mtime. */
static int busy[3];
typedef struct { unsigned char key[32], digest[32]; } Header;
static void digest(const void *p,size_t n,unsigned char out[32]) {
    sha256_ctx ctx;
    sha256_init(&ctx);
    sha256_update(&ctx,p,n);
    sha256_final(&ctx,out);
}
static void image_key(PlexArtKey *out,const char *server,const char *path,const char *version) {
    sha256_ctx ctx;
    sha256_init(&ctx);
    sha256_update(&ctx,version,strlen(version)+1);
    sha256_update(&ctx,server,strlen(server)+1);
    sha256_update(&ctx,path,strlen(path)+1);
    sha256_final(&ctx,out->bytes);
}
void plex_art_key(PlexArtKey *out,const char *server,const char *path,int wide) {
    image_key(out,server,path,wide?"plex-jpg-v4-480x270":"plex-jpg-v4-480x720");
}
void plex_cache_scoped_key(PlexArtKey *out,const unsigned char scope[32],const char *server,
                           const PlexLibraryRequest *request) {
    PlexArtKey inner;
    if(request->kind!=PLEX_LIB_ART)
        image_key(&inner,server,request->thumb,request->landscape?"plex-jpg-v3-256x144":"plex-jpg-v3-320x480");
    else plex_art_key(&inner,server,request->thumb,request->landscape);
    sha256_ctx ctx;
    sha256_init(&ctx);
    sha256_update(&ctx,scope,32);
    sha256_update(&ctx,inner.bytes,sizeof inner.bytes);
    sha256_update(&ctx,&request->kind,sizeof request->kind);
    sha256_update(&ctx,&request->id,sizeof request->id);
    sha256_update(&ctx,&request->offset,sizeof request->offset);
    sha256_update(&ctx,&request->media_index,sizeof request->media_index);
    sha256_update(&ctx,&request->part_index,sizeof request->part_index);
    if(request->kind==PLEX_LIB_EXTRACT_SUBTITLE)
        sha256_update(&ctx,&request->subtitle_part_id,sizeof request->subtitle_part_id);
    sha256_update(&ctx,request->query,strnlen(request->query,sizeof request->query));
    sha256_final(&ctx,out->bytes);
}
static int name(char *out,size_t capacity,const char *dir,const PlexArtKey *key,int way,int metadata) {
    int n;
    if(metadata==1) {
        unsigned bucket=(key->bytes[1]<<2)|(key->bytes[2]&2);
        n=snprintf(out,capacity,"%s/%02x/%03x",dir,key->bytes[0],bucket|way);
    } else if(metadata==2 || metadata==3) {
        n=snprintf(out,capacity,"%s/%02x",dir,(key->bytes[0]&0x7e)|way);
    } else {
        unsigned bucket=(key->bytes[0]<<5)|(key->bytes[1]&0x1e);
        n=snprintf(out,capacity,"%s/%04x",dir,bucket|way);
    }
    return n>0 && (size_t)n<capacity;
}
static int lock(int metadata) { return !__atomic_exchange_n(&busy[metadata>=3?1:metadata],1,__ATOMIC_ACQUIRE); }
static void unlock(int metadata) { __atomic_store_n(&busy[metadata>=3?1:metadata],0,__ATOMIC_RELEASE); }
static int stopped(const volatile int *flag) { return flag && __atomic_load_n(flag,__ATOMIC_ACQUIRE); }
static int sync_cache(FILE *file) {
    if(fflush(file)!=0) return 0;
#ifdef __PPU__
    return sysLv2FsFsync(fileno(file))==0;
#else
    return fsync(fileno(file))==0;
#endif
}
static int replace(const char *temp,const char *target) {
#ifdef __PPU__
    int error=sysLv2FsRename(temp,target);
    if(error && lv2error(error)==EEXIST && !sysLv2FsUnlink(target))
        error=sysLv2FsRename(temp,target);
    return error==0;
#else
    return rename(temp,target)==0;
#endif
}

static size_t cache_read(const char *dir,const PlexArtKey *key,void *body,size_t cap,int metadata,time_t *mtime) {
    if(!lock(metadata)) return 0;
    CACHE_TRACE(1,0);
    size_t length=0;
    for(int way=0;way<2;way++) {
        char path[512];
        if(!name(path,sizeof path,dir,key,way,metadata)) break;
        FILE *f=fopen(path,"rb");
        if(!f) continue;
        Header header;
        int match=fread(&header,1,sizeof header,f)==sizeof header &&
            !memcmp(header.key,key->bytes,sizeof header.key);
        if(match) {
            unsigned char sum[32];
            length=fread(body,1,cap,f);
            int complete=fgetc(f)==EOF && !ferror(f);
            digest(body,length,sum);
            if(!length || !complete || memcmp(sum,header.digest,sizeof sum)) length=0;
            if(length && mtime) {
                struct stat info;
                if(!fstat(fileno(f),&info)) *mtime=info.st_mtime;
            }
        }
        fclose(f);
        if(length) break;
    }
    unlock(metadata);
    CACHE_TRACE(2,(int)length);
    return length;
}

static int disk_available(const char *dir,int metadata) {
    const unsigned reserve=64u*1024u*1024u;
#if defined(__PPU__) || defined(PLEX_CACHE_TEST_FS)
    uint32_t block;
    uint64_t count;
    const char *mount=strncmp(dir,"/dev_hdd0/",10)==0?"/dev_hdd0":dir;
    // sysFsGetFreeSize is a cellFs module import, unlike sysLv2Fs* syscalls.
    // Keep the module loaded for the process as the upstream download service does.
    static int fs_state;
    int expected=0;
    if(__atomic_compare_exchange_n(&fs_state,&expected,1,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)) {
        int status=sysModuleIsLoaded(SYSMODULE_FS);
        CACHE_TRACE(9,status);
        if(status!=SYSMODULE_LOADED) status=sysModuleLoad(SYSMODULE_FS);
        CACHE_TRACE(10,status);
        __atomic_store_n(&fs_state,status==0?2:0,__ATOMIC_RELEASE);
        if(status!=0) return 0;
    } else if(expected!=2) return 0;
    CACHE_TRACE(11,0);
    const int rc=sysFsGetFreeSize(mount,&block,&count);
    CACHE_TRACE(12,rc);
    (void)metadata;
    return rc==0 && block && count>reserve/block;
#else
    (void)metadata;
    struct statvfs info;
    return statvfs(dir,&info)==0 && info.f_frsize && info.f_bavail>reserve/info.f_frsize;
#endif
}
static int cache_write(const char *dir,const PlexArtKey *key,const void *body,size_t size,
                      int metadata,const volatile int *cancelled) {
    if(!size || stopped(cancelled)) return 0;
    char paths[2][512],temp[512];
    int n=snprintf(temp,sizeof temp,"%s/.poster.tmp",dir);
    if(n<0 || (size_t)n>=sizeof temp || !name(paths[0],sizeof paths[0],dir,key,0,metadata) ||
       !name(paths[1],sizeof paths[1],dir,key,1,metadata)) return 0;
    mkdir(dir,0700);
    CACHE_TRACE(4,0);
    const int available=disk_available(dir,metadata);
    CACHE_TRACE(5,available);
    if(!available || stopped(cancelled) || !lock(metadata)) return 0;
    CACHE_TRACE(3,0);
    if(metadata==1) {
        char shard[512];
        int m=snprintf(shard,sizeof shard,"%s/%02x",dir,key->bytes[0]);
        if(m<0 || (size_t)m>=sizeof shard) { unlock(metadata); return 0; }
        mkdir(shard,0700);
    }
    struct stat info[2];
    int way=0;
    if(!stat(paths[0],&info[0]))
        way=stat(paths[1],&info[1]) || info[1].st_mtime<=info[0].st_mtime?1:0;
    Header header;
    memcpy(header.key,key->bytes,sizeof header.key);
    digest(body,size,header.digest);
    for(int i=0;i<2;i++) {
        FILE *old=fopen(paths[i],"rb");
        if(!old) continue;
        Header existing;
        const int match=fread(&existing,1,sizeof existing,old)==sizeof existing &&
            !memcmp(existing.key,key->bytes,sizeof existing.key);
        int unchanged=metadata && match && !memcmp(existing.digest,header.digest,sizeof header.digest);
        for(size_t at=0;unchanged && at<size;) {
            unsigned char block[512];
            const size_t n=size-at<sizeof block?size-at:sizeof block;
            unchanged=fread(block,1,n,old)==n && !memcmp(block,(const unsigned char *)body+at,n);
            at+=n;
        }
        if(unchanged) unchanged=fgetc(old)==EOF && !ferror(old);
        fclose(old);
        if(unchanged && !stopped(cancelled)) {
#ifdef __PPU__
            sysFSUtimbuf stamp={time(NULL),time(NULL)};
            const int touched=sysFsUtime(paths[i],&stamp)==0;
#else
            const int touched=utime(paths[i],NULL)==0;
#endif
            unlock(metadata);
            return touched;
        }
        if(match) { way=i; break; }
    }
    FILE *f=fopen(temp,"wb");
    int ok=0;
    if(f) {
        ok=fwrite(&header,1,sizeof header,f)==sizeof header && fwrite(body,1,size,f)==size;
        if(ok && !stopped(cancelled)) {
            CACHE_TRACE(6,0);
            ok=sync_cache(f);
            CACHE_TRACE(7,ok);
        }
        if(fclose(f)!=0) ok=0;
        if(ok) ok=!stopped(cancelled) && replace(temp,paths[way]);
        if(!ok) unlink(temp);
    }
    unlock(metadata);
    CACHE_TRACE(8,ok);
    return ok;
}

size_t plex_art_read(const char *dir,const PlexArtKey *key,void *body,size_t cap) {
    return cache_read(dir,key,body,cap<PLEX_ART_BODY?cap:PLEX_ART_BODY,0,NULL);
}
int plex_art_write(const char *dir,const PlexArtKey *key,const void *body,size_t size) {
    return plex_art_write_cancellable(dir,key,body,size,NULL);
}
int plex_art_write_cancellable(const char *dir,const PlexArtKey *key,const void *body,size_t size,
                              const volatile int *cancelled) {
    return size<=PLEX_ART_BODY && cache_write(dir,key,body,size,0,cancelled);
}

/* Cache only the allowlisted fields already validated by the page parser.
   The versioned directory owns the fixed record layout. The hard slot
   limits bound combined storage without a full directory scan. */
typedef struct { char version[8]; PlexLibraryPage page; } Metadata;
static const char metadata_version[8]="PLEXMD2";
typedef struct { int id, views, resume, viewed_leaves; } ItemProgress;
typedef struct { ItemProgress rows[PLEX_LIBRARY_PAGE]; } PageProgress;
static int state_directory(const char *dir,char *out,size_t capacity) {
    const int n=snprintf(out,capacity,"%s/progress",dir);
    return n>0 && (size_t)n<capacity;
}
#if defined(__cplusplus)
static_assert((sizeof(Metadata)+sizeof(Header))*1ULL*PLEX_METADATA_CACHE_MAX_FILES +
    (PLEX_ART_BODY+sizeof(Header))*1ULL*PLEX_ART_CACHE_MAX_FILES +
    (PLEX_LIBRARY_BODY+sizeof(Header))*128ULL +
    (sizeof(PageProgress)+sizeof(Header))*PLEX_ART_CACHE_MAX_FILES < MAGNOLIA_CACHE_LIMIT_BYTES-200000000ULL,"Plex cache payload budget");
#else
_Static_assert((sizeof(Metadata)+sizeof(Header))*1ULL*PLEX_METADATA_CACHE_MAX_FILES +
    (PLEX_ART_BODY+sizeof(Header))*1ULL*PLEX_ART_CACHE_MAX_FILES +
    (PLEX_LIBRARY_BODY+sizeof(Header))*128ULL +
    (sizeof(PageProgress)+sizeof(Header))*PLEX_ART_CACHE_MAX_FILES < MAGNOLIA_CACHE_LIMIT_BYTES-200000000ULL,"Plex cache payload budget");
#endif
static int valid_page(const PlexLibraryPage *page,const PlexLibraryRequest *req) {
    if(page->offset!=req->offset || page->count<0 || page->count>PLEX_LIBRARY_PAGE ||
       page->span<page->count || page->span>PLEX_LIBRARY_PAGE ||
       page->offset>INT_MAX-page->span ||
       (page->next && page->next!=page->offset+page->span)) return 0;
    for(int i=0;i<page->count;i++) {
        const PlexLibraryItem *item=&page->rows[i];
        if(item->id<=0 || item->source_index<0 || item->source_index>=page->span ||
           item->type<PLEX_MEDIA_MOVIE || item->type>PLEX_MEDIA_EPISODE ||
           !memchr(item->title,0,sizeof item->title) || !memchr(item->summary,0,sizeof item->summary) ||
           !memchr(item->thumb,0,sizeof item->thumb) || !memchr(item->resolution,0,sizeof item->resolution) ||
           !memchr(item->container,0,sizeof item->container) || !memchr(item->video,0,sizeof item->video) ||
           !memchr(item->audio,0,sizeof item->audio) || !memchr(item->plex_id,0,sizeof item->plex_id) ||
           !memchr(item->content_rating,0,sizeof item->content_rating)) return 0;
    }
    return 1;
}
int plex_metadata_read_fresh(const char *dir,const PlexArtKey *key,const PlexLibraryRequest *req,
                            PlexLibraryPage *page,unsigned max_age,int *fresh) {
    Metadata record;
    time_t changed=0;
    if(fresh) *fresh=0;
    if(cache_read(dir,key,&record,sizeof record,1,fresh?&changed:NULL)!=sizeof record ||
       memcmp(record.version,metadata_version,sizeof record.version) || !valid_page(&record.page,req)) return 0;
    *page=record.page;
    if(fresh && changed>0) {
        const time_t now=time(NULL);
        *fresh=now>=changed && difftime(now,changed)<max_age;
    }
    return 1;
}
int plex_metadata_read(const char *dir,const PlexArtKey *key,const PlexLibraryRequest *req,PlexLibraryPage *page) {
    return plex_metadata_read_fresh(dir,key,req,page,0,NULL);
}
void plex_item_progress_reset(PlexLibraryItem *item) {
    item->views=-2;
    item->resume=item->viewed_leaves=-1;
}
int plex_cache_progress_read(const char *dir,const PlexArtKey *key,PlexLibraryPage *page,unsigned ttl,int *fresh) {
    char path[512];
    PageProgress state;
    time_t changed=0;
    if(fresh) *fresh=0;
    if(!state_directory(dir,path,sizeof path) ||
       cache_read(path,key,&state,sizeof state,4,&changed)!=sizeof state) return 0;
    const time_t now=time(NULL);
    if(changed<=0 || now<changed || difftime(now,changed)>=86400) return 0;
    for(int i=0;i<page->count && i<PLEX_LIBRARY_PAGE;++i)
        if(state.rows[i].id!=page->rows[i].id) return 0;
    for(int i=0;i<page->count && i<PLEX_LIBRARY_PAGE;++i) {
        page->rows[i].views=state.rows[i].views;
        page->rows[i].resume=state.rows[i].resume;
        page->rows[i].viewed_leaves=state.rows[i].viewed_leaves;
    }
    if(fresh) *fresh=difftime(now,changed)<ttl;
    return 1;
}
int plex_cache_progress_write(const char *dir,const PlexArtKey *key,const PlexLibraryPage *page,
                              const volatile int *cancelled) {
    char path[512];
    PageProgress state;
    memset(&state,0,sizeof state);
    if(!state_directory(dir,path,sizeof path)) return 0;
    for(int i=0;i<page->count && i<PLEX_LIBRARY_PAGE;++i) {
        const PlexLibraryItem *item=&page->rows[i];
        state.rows[i]=(ItemProgress){item->id,item->views,item->resume,item->viewed_leaves};
    }
    mkdir(dir,0700);
    return cache_write(path,key,&state,sizeof state,4,cancelled);
}
int plex_metadata_save(const char *dir,const PlexArtKey *key,const PlexLibraryPage *page,
                       const volatile int *cancelled) {
    Metadata record;
    memcpy(record.version,metadata_version,sizeof record.version);
    record.page=*page;
    for(int i=0;i<page->count && i<PLEX_LIBRARY_PAGE;++i)
        plex_item_progress_reset(&record.page.rows[i]);
    return cache_write(dir,key,&record,sizeof record,1,cancelled);
}
int plex_metadata_write(const char *dir,const PlexArtKey *key,const PlexLibraryPage *page) {
    return plex_metadata_save(dir,key,page,NULL);
}
size_t plex_subtitle_cache_read(const char *dir,const PlexArtKey *key,void *body,size_t cap) {
    time_t changed=0;
    const size_t length=cache_read(dir,key,body,cap,2,&changed);
    const time_t now=time(NULL);
    return changed>0 && now>=changed && difftime(now,changed)<86400?length:0;
}
int plex_subtitle_cache_write(const char *dir,const PlexArtKey *key,const void *body,size_t size,
                             const volatile int *cancelled) {
    return size<=PLEX_SUBTITLE_BODY && cache_write(dir,key,body,size,2,cancelled);
}
static int detail_directory(const char *library,char *out,size_t capacity) {
    const int n=snprintf(out,capacity,"%s/details",library);
    return n>0 && (size_t)n<capacity;
}
size_t plex_detail_cache_read_fresh(const char *library,const PlexArtKey *key,void *body,size_t cap,unsigned max_age) {
    char detail[512];
    if(!detail_directory(library,detail,sizeof detail)) return 0;
    time_t changed=0;
    const size_t length=cache_read(detail,key,body,cap,3,&changed);
    const time_t now=time(NULL);
    return changed>0 && now>=changed && difftime(now,changed)<max_age?length:0;
}
size_t plex_detail_cache_read(const char *library,const PlexArtKey *key,void *body,size_t cap) {
    return plex_detail_cache_read_fresh(library,key,body,cap,900);
}
int plex_detail_cache_write(const char *library,const PlexArtKey *key,const void *body,size_t size,
                            const volatile int *cancelled) {
    char detail[512];
    if(size>PLEX_LIBRARY_BODY || !detail_directory(library,detail,sizeof detail)) return 0;
    mkdir(library,0700);
    return cache_write(detail,key,body,size,3,cancelled);
}
static void invalidate(const char *directory,const PlexArtKey *key,int kind) {
    char path[512];
    if(!lock(kind)) return;
    for(int way=0;way<2;way++) {
        if(!name(path,sizeof path,directory,key,way,kind)) continue;
        FILE *file=fopen(path,"rb");
        if(!file) continue;
        Header header;
        const int matches=fread(&header,1,sizeof header,file)==sizeof header &&
            !memcmp(header.key,key->bytes,sizeof header.key);
        fclose(file);
        if(matches) unlink(path);
    }
    unlock(kind);
}
void plex_detail_cache_invalidate(const char *library,const PlexArtKey *key) {
    char path[512];
    if(detail_directory(library,path,sizeof path)) invalidate(path,key,3);
}
void plex_cache_progress_invalidate(const char *library,const PlexArtKey *key) {
    char path[512];
    if(state_directory(library,path,sizeof path)) invalidate(path,key,4);
}

static int exact_hex(const char *s,size_t n) {
    return strlen(s)==n && strspn(s,"0123456789abcdef")==n;
}

static int scan(const char *dir,int shard_level,unsigned digits,int clear,
                const volatile int *cancelled,uint64_t *total) {
#ifdef __PPU__
    s32 fd;
    int rc=sysLv2FsOpenDir(dir,&fd);
    if(rc) return lv2error(rc)==ENOENT;
#else
    DIR *fd=opendir(dir);
    if(!fd) return errno==ENOENT;
#endif
    int ok=1;
    while(ok) {
        if(cancelled && __atomic_load_n(cancelled,__ATOMIC_ACQUIRE)) { ok=0; break; }
#ifdef __PPU__
        sysFSDirent entry;
        u64 got=0;
        if(sysLv2FsReadDir(fd,&entry,&got)!=0) { ok=0; break; }
        if(!got) break;
        entry.d_name[sizeof entry.d_name-1]=0;
        const char *name=entry.d_name;
#else
        errno=0;
        struct dirent *entry=readdir(fd);
        if(!entry) { ok=errno==0; break; }
        const char *name=entry->d_name;
#endif
        const int staging=!strcmp(name,".poster.tmp");
        if(staging && !clear) continue;
        if(!exact_hex(name,shard_level?2:digits) && !staging) continue;
        char path[512];
        int length=snprintf(path,sizeof path,"%s/%s",dir,name);
        if(length<0 || (size_t)length>=sizeof path) { ok=0; break; }
#ifdef __PPU__
        sysFSStat info;
        const int stat_rc=sysLv2FsStat(path,&info);
        if(stat_rc) { if(!clear && lv2error(stat_rc)==ENOENT) continue; ok=0; break; }
#else
        struct stat info;
        if(lstat(path,&info)!=0) { if(!clear && errno==ENOENT) continue; ok=0; break; }
#endif
        if(shard_level && !staging && S_ISDIR(info.st_mode)) {
            ok=scan(path,0,3,clear,cancelled,total);
            continue;
        }
        if(!S_ISREG(info.st_mode) || (shard_level && !staging)) continue;
        if(clear) {
#ifdef __PPU__
            ok=sysLv2FsUnlink(path)==0;
#else
            ok=unlink(path)==0;
#endif
        } else *total+=(uint64_t)info.st_size;
    }
#ifdef __PPU__
    if(sysLv2FsCloseDir(fd)!=0) ok=0;
#else
    if(closedir(fd)!=0) ok=0;
#endif
    return ok;
}

int plex_cache_manage(const char *dir,int metadata,int clear,const volatile int *cancelled,
                      uint64_t *total) {
    if(!total || (clear && !lock(metadata))) return 0;
    *total=0;
    int ok=scan(dir,metadata!=0,4,clear,cancelled,total);
    if(ok && metadata) {
        char detail[512];
        ok=detail_directory(dir,detail,sizeof detail) && scan(detail,0,2,clear,cancelled,total);
        if(ok) ok=state_directory(dir,detail,sizeof detail) && scan(detail,0,4,clear,cancelled,total);
    }
    if(clear) unlock(metadata);
    return ok;
}
