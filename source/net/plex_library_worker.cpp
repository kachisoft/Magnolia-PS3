#include "plex_library_worker.h"
#include "plex_art_cache.h"
#include "plex_https.h"
#include "plex_network.h"
#include "plex_pms_probe.h"
#include "plex_discovery_account.h"
#include "magnolia_paths.h"
#include "magnolia_log.h"
#include "monocypher.h"
#include "stb_image.h"
#include <sys/time.h>
#include <net/net.h>
#include <sysmodule/sysmodule.h>
#include <sys/thread.h>
#include <lv2/system.h>
#include <string.h>
#include <stdlib.h>

static const char ca[]=MAGNOLIA_CA_FILE;
static const char art_dir[]=MAGNOLIA_POSTERS;
#ifdef __PPU__
static const char metadata_dir[]=MAGNOLIA_LIBRARY;
#else
static const char *metadata_dir=MAGNOLIA_LIBRARY;
#endif
static const char subtitle_dir[]=MAGNOLIA_SUBTITLES;
static char response[PLEX_LIBRARY_BODY+1];
static char subtitle_text[PLEX_SUBTITLE_BODY+1];
static char *bitmap_response;
static PlexLibraryServer server;
static PlexLibraryRequest request;
static PlexLibraryResult result;
static PlexLibraryPage cached_page;
static PlexWatchMembership cached_membership;
static int membership_preview;
struct CachedDetail {
    unsigned schema;
    PlexLibraryItem item;
    int part_count;
    PlexVersion parts[PLEX_MAX_MEDIA_PARTS];
};
static CachedDetail detail_record;
static constexpr unsigned detail_schema=6;
static bool cache_metadata, cache_watch;
static int cached_ready;
static volatile int cancelled, finished;
static bool active, join_started;
static sys_ppu_thread_t thread;

enum LibraryStage {
    ENTRY=1, CACHE_READ, CACHE_READ_DONE, NETWORK_INIT, FETCH, FETCH_DONE,
    JPEG_INFO, JPEG_DECODE, JPEG_DONE, CACHE_WRITE, CACHE_WRITE_DONE,
    CANCEL_OBSERVED, WIPE, EXIT, JOIN
};
static void stage(LibraryStage event) {
    magnolia_event(MAG_LIBRARY_STAGE,(int)result.generation,request.kind,event);
}
static bool stopping() { return __atomic_load_n(&cancelled,__ATOMIC_ACQUIRE)!=0; }
static bool account_job(PlexLibraryKind kind) {
    return (kind>=PLEX_LIB_WATCHLIST && kind<=PLEX_LIB_WATCH_REMOVE) || kind==PLEX_LIB_WATCH_MEMBERSHIP;
}
static bool valid_watch_id(const char *id) {
    return id && strnlen(id,25)==24 && strspn(id,"0123456789abcdef")==24;
}
static bool valid_watch_index(const PlexWatchMembership &index) {
    if(index.complete!=1 || index.count>index.capacity) return false;
    for(unsigned i=0;i<index.count;++i) if(!valid_watch_id(index.ids[i])) return false;
    return true;
}
int plex_watch_membership_find(const PlexWatchMembership &index,const char *id) {
    if(!valid_watch_id(id) || index.count>index.capacity) return -1;
    for(unsigned i=0;i<index.count;++i) if(!strcmp(index.ids[i],id)) return (int)i;
    return -1;
}
bool plex_watch_membership_update(PlexWatchMembership &index,const char *id,bool add) {
    if(!valid_watch_id(id) || index.count>index.capacity) return false;
    const int at=plex_watch_membership_find(index,id);
    if(!add && at>=0) memcpy(index.ids[at],index.ids[--index.count],25);
    if(add && at<0) {
        if(index.count==index.capacity) return false;
        memcpy(index.ids[index.count++],id,25);
    }
    return true;
}
static bool subtitle_job(PlexLibraryKind kind) {
    return kind==PLEX_LIB_SUBTITLE || kind==PLEX_LIB_EXTRACT_SUBTITLE;
}
static bool read_detail(const PlexArtKey &key) {
    if(plex_detail_cache_read_fresh(metadata_dir,&key,&detail_record,sizeof detail_record,6*3600)!=sizeof detail_record ||
       detail_record.schema!=detail_schema || detail_record.item.id!=request.id ||
       detail_record.part_count<0 || detail_record.part_count>PLEX_MAX_MEDIA_PARTS) return false;
    result.page.count=result.page.span=1;
    result.page.rows[0]=detail_record.item;
    if(request.kind==PLEX_LIB_DETAIL &&
       !plex_cache_progress_read(metadata_dir,&key,&result.page,0,nullptr)) {
        result.page={};
        return false;
    }
    result.cached_detail=true;
    result.part_count=detail_record.part_count;
    memcpy(result.parts,detail_record.parts,result.part_count*sizeof *result.parts);
    return true;
}
static void write_detail(const PlexArtKey &key) {
    detail_record.schema=detail_schema;
    detail_record.item=result.page.rows[0];
    plex_item_progress_reset(&detail_record.item);
    detail_record.part_count=result.part_count;
    const size_t count=result.part_count;
    memcpy(detail_record.parts,result.parts,count*sizeof *result.parts);
    memset(detail_record.parts+count,0,(PLEX_MAX_MEDIA_PARTS-count)*sizeof *result.parts);
    if(plex_detail_cache_write(metadata_dir,&key,&detail_record,sizeof detail_record,&cancelled))
        plex_cache_progress_write(metadata_dir,&key,&result.page,&cancelled);
}
static bool accept_subtitle(char *data,size_t size,bool bitmap) {
    if(!plex_subtitle_response_valid(data,size,bitmap)) return false;
    data[size]=0;
    if(!bitmap) memcpy(subtitle_text,data,size+1);
    result.subtitle=bitmap?bitmap_response:subtitle_text;
    result.subtitle_size=size;
    magnolia_event(MAG_SUBTITLE,0,(int)size,bitmap);
    return true;
}
static PlexDiscoveryIO watch_request(const PlexDiscoveryAccount &account,PlexWatchOperation operation,int offset,size_t &size) {
    long status=0;
    const auto io=plex_https_watchlist(operation,request.query,offset,ca,account.identity.client_id,
        account.token,&cancelled,response,sizeof response,&status,&size);
    magnolia_event(MAG_WATCHLIST,operation,io,(int)status);
    if(io==PLEX_HTTPS_CANCELLED) return PLEX_DISC_IO_CANCELLED;
    if(io==PLEX_HTTPS_TOO_LARGE) return PLEX_DISC_IO_TOO_LARGE;
    if(io!=PLEX_HTTPS_OK) return PLEX_DISC_IO_FAILED;
    if(status==401 || status==403) return PLEX_DISC_IO_AUTH;
    return status==200 || (operation!=PLEX_WATCH_LIST && status==204)?PLEX_DISC_IO_OK:PLEX_DISC_IO_HTTP;
}
static PlexDiscoveryIO fetch_watchlist(size_t &size) {
    PlexDiscoveryAccount account={};
    if(!plex_discovery_account_load(&account,ca,&cancelled)) return PLEX_DISC_IO_AUTH;
    PlexDiscoveryIO io=PLEX_DISC_IO_OK;
    PlexLibraryRequest index_request={};
    index_request.kind=PLEX_LIB_WATCH_MEMBERSHIP;
    PlexArtKey index_key;
    plex_cache_scoped_key(&index_key,server.cache_scope,"",&index_request);
    if(request.kind==PLEX_LIB_WATCH_MEMBERSHIP) {
        if(cache_watch && plex_detail_cache_read(metadata_dir,&index_key,&cached_membership,sizeof cached_membership)==sizeof cached_membership &&
           valid_watch_index(cached_membership))
            __atomic_store_n(&membership_preview,1,__ATOMIC_RELEASE);
        PlexLibraryRequest page={};
        page.kind=PLEX_LIB_WATCHLIST;
        for(unsigned attempt=0;attempt<64 && !stopping();++attempt) {
            io=watch_request(account,PLEX_WATCH_LIST,page.offset,size);
            if(io!=PLEX_DISC_IO_OK) break;
            if(!plex_library_parse(&page,response,size,page.offset,-1,&result.page)) {
                io=PLEX_DISC_IO_RESPONSE;
                break;
            }
            for(int i=0;i<result.page.count;++i)
                if(!plex_watch_membership_update(result.membership,result.page.rows[i].plex_id,true))
                    io=PLEX_DISC_IO_TOO_LARGE;
            if(io!=PLEX_DISC_IO_OK) break;
            if(!result.page.next || result.page.span<PLEX_LIBRARY_PAGE) {
                result.membership.complete=true;
                break;
            }
            page.offset=result.page.next;
        }
        if(io==PLEX_DISC_IO_OK && !result.membership.complete) io=PLEX_DISC_IO_TOO_LARGE;
    } else {
        const auto operation=static_cast<PlexWatchOperation>(request.kind-PLEX_LIB_WATCHLIST);
        io=watch_request(account,operation,request.offset,size);
        if(cache_watch && io==PLEX_DISC_IO_OK && operation!=PLEX_WATCH_LIST &&
           plex_detail_cache_read(metadata_dir,&index_key,&result.membership,sizeof result.membership)==sizeof result.membership &&
           valid_watch_index(result.membership)) {
            if(!plex_watch_membership_update(result.membership,request.query,operation==PLEX_WATCH_ADD))
                result.membership.complete=false;
        } else result.membership={};
    }
    if(cache_watch && io==PLEX_DISC_IO_OK && !stopping() && result.membership.complete)
        plex_detail_cache_write(metadata_dir,&index_key,&result.membership,sizeof result.membership,&cancelled);
    plex_discovery_account_clear(&account);
    return io;
}
static bool detail_job(PlexLibraryKind kind) {
    return kind==PLEX_LIB_DETAIL || kind==PLEX_LIB_GRID_PLAN;
}
static void trace_subtitle(void *context,int event,int code) {
    auto &phase=*static_cast<int *>(context);
    if(event==PLEX_PROBE_SUBTITLE_SELECT) phase=1;
    if(event==PLEX_PROBE_HTTP_RECEIVED && phase && code>=400) result.subtitle_http=code;
    if(event==PLEX_PROBE_SUBTITLE_ERROR)
        magnolia_event(MAG_SUBTITLE_ERROR,phase,code,request.subtitle_part_id);
    if(event==PLEX_PROBE_HTTP_RECEIVED && phase==1)
        magnolia_event(MAG_SUBTITLE,6,request.kind,code);
    if(event==PLEX_PROBE_LIBRARY_REQUEST) {
        phase=2;
        magnolia_event(MAG_SUBTITLE_TRACK,request.kind,
            request.kind==PLEX_LIB_EXTRACT_SUBTITLE?request.offset:request.id,
            request.kind==PLEX_LIB_EXTRACT_SUBTITLE?request.media_index*256+request.part_index:-1);
    }
    if(phase==2 && event==PLEX_PROBE_HTTP_RECEIVED)
        magnolia_event(MAG_SUBTITLE,5,request.kind,code);
}
static void make_detail_key(PlexArtKey &key,int item) {
    PlexLibraryRequest lookup={};
    lookup.kind=PLEX_LIB_DETAIL;
    lookup.id=item;
    plex_cache_scoped_key(&key,server.cache_scope,server.identifier,&lookup);
}
static void work(void *) {
    stage(ENTRY);
    result.error=PLEX_DISC_IO_SETUP;
    if(stopping()) goto finish;
    if(request.kind>=PLEX_LIB_CACHE_USAGE && request.kind<=PLEX_LIB_CLEAR_POSTERS) {
        uint64_t metadata=0,posters=0;
        const bool ok=(request.kind!=PLEX_LIB_CLEAR_POSTERS &&
                plex_cache_manage(metadata_dir,1,request.kind==PLEX_LIB_CLEAR_METADATA,&cancelled,&metadata)) ||
                request.kind==PLEX_LIB_CLEAR_POSTERS;
        if(ok && ((request.kind!=PLEX_LIB_CLEAR_METADATA &&
            plex_cache_manage(art_dir,0,request.kind==PLEX_LIB_CLEAR_POSTERS,&cancelled,&posters)) ||
            request.kind==PLEX_LIB_CLEAR_METADATA)) {
            result.cache_bytes=metadata+posters;
            result.error=PLEX_DISC_IO_OK;
        }
        goto finish;
    }
    {
    const bool bitmap=request.kind==PLEX_LIB_SUBTITLE && request.offset==PLEX_SUB_PGS;
    if(bitmap) {
        bitmap_response=(char *)malloc(PLEX_PGS_BODY+1);
        if(!bitmap_response) goto finish;
    }
    char *body=bitmap?bitmap_response:response;
    const size_t capacity=bitmap?PLEX_PGS_BODY+1:
        subtitle_job(request.kind)?PLEX_SUBTITLE_BODY+1:sizeof response;
    PlexArtKey key;
    if(cache_metadata || subtitle_job(request.kind)) plex_cache_scoped_key(&key,server.cache_scope,
        request.kind==PLEX_LIB_WATCHLIST?"":server.identifier,&request);
    if(detail_job(request.kind)) make_detail_key(key,request.id);
    if(cache_metadata && !request.refresh && detail_job(request.kind) && read_detail(key)) {
        result.error=PLEX_DISC_IO_OK;
        goto finish;
    }
    if(subtitle_job(request.kind) &&
       accept_subtitle(body,plex_subtitle_cache_read(subtitle_dir,&key,body,capacity-1),bitmap)) {
        result.error=PLEX_DISC_IO_OK;
        goto finish;
    }
    int fresh=0;
    const unsigned ttl=request.kind==PLEX_LIB_SECTIONS?3600:request.kind==PLEX_LIB_SEARCH?45:
        request.kind==PLEX_LIB_CONTINUE?30:request.kind==PLEX_LIB_RECENT?120:900;
    const bool hit=cache_metadata && !detail_job(request.kind) && !stopping() &&
        !request.refresh && plex_metadata_read_fresh(metadata_dir,&key,&request,&cached_page,ttl,&fresh);
    if(hit) {
        for(int i=0;i<cached_page.count;++i) plex_item_progress_reset(&cached_page.rows[i]);
        int recent_state=0;
        const bool has_state=plex_cache_progress_read(metadata_dir,&key,&cached_page,ttl,&recent_state);
        if(request.kind!=PLEX_LIB_SECTIONS) fresh=fresh && recent_state;
        if(has_state || request.kind!=PLEX_LIB_CONTINUE)
            __atomic_store_n(&cached_ready,1,__ATOMIC_RELEASE);
        if(fresh) {
            result.page=cached_page;
            result.error=PLEX_DISC_IO_OK;
            goto finish;
        }
    }
    if(!stopping()) {
        stage(NETWORK_INIT);
#ifdef __PPU__
        if(plex_network_ready()) {
#else
        if(sysModuleLoad(SYSMODULE_NET)<0) goto finish;
        const bool network=netInitialize()>=0;
        if(network && plex_https_init()) {
#endif
            size_t size=0;
            int offset=-1,total=-1;
            int subtitle_phase=0;
            stage(FETCH);
            result.error=account_job(request.kind)?fetch_watchlist(size):
                plex_library_fetch_observed(&server,ca,&cancelled,&request,body,capacity,&size,&offset,&total,
                    subtitle_job(request.kind)?trace_subtitle:nullptr,&subtitle_phase);
            if(request.kind==PLEX_LIB_WATCHLIST) offset=request.offset;
            stage(FETCH_DONE);
            if(result.error==PLEX_DISC_IO_OK && !stopping()) {
                if(request.kind==PLEX_LIB_FIND_SUBTITLES)
                    result.match_count=plex_subtitle_search_parse(response,size,result.matches,PLEX_SUBTITLE_MATCHES);
                bool valid=request.kind==PLEX_LIB_FIND_SUBTITLES?result.match_count>=0:
                    (request.kind==PLEX_LIB_GET_SUBTITLE || request.kind==PLEX_LIB_WATCH_ADD ||
                     request.kind==PLEX_LIB_WATCH_REMOVE || request.kind==PLEX_LIB_WATCH_MEMBERSHIP)?true:
                    request.kind==PLEX_LIB_SELECT_AUDIO?true:
                    subtitle_job(request.kind)?accept_subtitle(body,size,bitmap):
                    plex_library_parse(&request,response,size,offset,total,&result.page);
                if(valid && request.kind==PLEX_LIB_RECENT && !result.page.count && !stopping()) {
                    auto recent=request;
                    recent.id=1;
                    const auto fallback=plex_library_fetch(&server,ca,&cancelled,&recent,response,
                        sizeof response,&size,&offset,&total);
                    if(fallback==PLEX_DISC_IO_OK)
                        valid=plex_library_parse(&recent,response,size,offset,total,&result.page);
                    else result.error=fallback;
                }
                if(!valid) result.error=PLEX_DISC_IO_RESPONSE;
                else if(subtitle_job(request.kind))
                    plex_subtitle_cache_write(subtitle_dir,&key,body,size,&cancelled);
                else if(detail_job(request.kind)) {
                    result.part_count=plex_media_versions(response,size,request.id,result.parts,PLEX_MAX_MEDIA_PARTS);
                    if(cache_metadata && !stopping()) write_detail(key);
                }
                else if((request.kind==PLEX_LIB_SELECT_AUDIO || request.kind==PLEX_LIB_GET_SUBTITLE) &&
                        request.media_index>0) {
                    make_detail_key(key,request.media_index);
                    plex_detail_cache_invalidate(metadata_dir,&key);
                }
                else if(cache_metadata && !stopping() && result.error==PLEX_DISC_IO_OK) {
                    if(plex_metadata_save(metadata_dir,&key,&result.page,&cancelled) &&
                       request.kind!=PLEX_LIB_SECTIONS)
                        plex_cache_progress_write(metadata_dir,&key,&result.page,&cancelled);
                }
            }
#ifndef __PPU__
            plex_https_cleanup();
#endif
        }
#ifndef __PPU__
        if(network) netDeinitialize();
        sysModuleUnload(SYSMODULE_NET);
#endif
    }
    }
finish:
    if(stopping()) {
        stage(CANCEL_OBSERVED);
        result.error=PLEX_DISC_IO_CANCELLED;
    }
    if(subtitle_job(request.kind))
        magnolia_event(MAG_SUB_DELIVERY,request.kind==PLEX_LIB_EXTRACT_SUBTITLE?2:
            request.offset==PLEX_SUB_PGS?4:1,result.subtitle_http,result.error);
    if(result.error!=PLEX_DISC_IO_OK) {
        free(bitmap_response);
        bitmap_response=nullptr;
        result.subtitle=nullptr;
        result.subtitle_size=0;
    } else if(bitmap_response) {
        if(auto *smaller=(char *)realloc(bitmap_response,result.subtitle_size+1)) {
            bitmap_response=smaller;
            result.subtitle=smaller;
        }
    }
    stage(WIPE);
    crypto_wipe(&server,sizeof server);
    crypto_wipe(response,sizeof response);
    if(result.error==PLEX_DISC_IO_OK &&
       (request.kind==PLEX_LIB_CONTINUE || request.kind==PLEX_LIB_RECENT))
        magnolia_event(MAG_LIBRARY_ROWS,(int)result.generation,request.kind,result.page.count);
    magnolia_event(MAG_LIBRARY_DONE,(int)result.generation,request.kind,result.error);
    stage(EXIT);
    __atomic_store_n(&finished,1,__ATOMIC_RELEASE);
    sysThreadExit(0);
}

bool plex_library_start(const PlexLibraryServer &selected,const PlexLibraryRequest &wanted,unsigned generation,
                        bool use_metadata_cache) {
    if(active || wanted.kind==PLEX_LIB_ART) return false;
    free(bitmap_response);
    bitmap_response=nullptr;
#ifndef __PPU__
    const char *fixture=getenv("MAGNOLIA_TEST_CACHE_PATH");
    metadata_dir=fixture?fixture:MAGNOLIA_LIBRARY;
#endif
    server=selected;
    request=wanted;
    memset(&result,0,sizeof result);
    result.generation=generation;
    result.kind=request.kind;
    if(request.kind==PLEX_LIB_WATCH_ADD || request.kind==PLEX_LIB_WATCH_REMOVE)
        memcpy(result.watch_id,request.query,sizeof result.watch_id);
    cache_watch=use_metadata_cache && account_job(request.kind);
    cache_metadata=use_metadata_cache && (request.kind==PLEX_LIB_ITEMS || request.kind==PLEX_LIB_SECTIONS ||
        request.kind==PLEX_LIB_CHILDREN || request.kind==PLEX_LIB_EPISODES || request.kind==PLEX_LIB_SEARCH ||
        request.kind==PLEX_LIB_CONTINUE || request.kind==PLEX_LIB_RECENT ||
        detail_job(request.kind));
    __atomic_store_n(&cached_ready,0,__ATOMIC_RELAXED);
    __atomic_store_n(&membership_preview,0,__ATOMIC_RELAXED);
    __atomic_store_n(&cancelled,0,__ATOMIC_RELAXED);
    __atomic_store_n(&finished,0,__ATOMIC_RELAXED);
    char name[]="plex_library";
    const int rc=sysThreadCreate(&thread,work,nullptr,1500,128*1024,THREAD_JOINABLE,name);
    magnolia_event(MAG_LIBRARY_START,(int)generation,wanted.kind,rc);
    if(rc!=0) {
        crypto_wipe(&server,sizeof server);
        return false;
    }
    join_started=false;
    active=true;
    return true;
}
void plex_library_cancel() {
    if(active && !__atomic_load_n(&cancelled,__ATOMIC_ACQUIRE)) {
        magnolia_event(MAG_LIBRARY_CANCEL,(int)result.generation,request.kind);
        plex_https_cancel(&cancelled);
    }
}
bool plex_library_active() { return active; }
const PlexWatchMembership *plex_library_watch_preview(unsigned generation) {
    if(!active || request.kind!=PLEX_LIB_WATCH_MEMBERSHIP || result.generation!=generation) return nullptr;
    return __atomic_exchange_n(&membership_preview,0,__ATOMIC_ACQ_REL)?&cached_membership:nullptr;
}

const PlexLibraryPage *plex_library_take_cached(unsigned generation,PlexLibraryKind *kind) {
    if(!active || result.generation!=generation) return nullptr;
    if(kind) *kind=request.kind;
    return __atomic_exchange_n(&cached_ready,0,__ATOMIC_ACQ_REL)?&cached_page:nullptr;
}

const PlexLibraryResult *plex_library_poll() {
    if(!active || !__atomic_load_n(&finished,__ATOMIC_ACQUIRE)) return nullptr;
    u64 code;
    if(!join_started) {
        join_started=true;
        stage(JOIN);
    }
    const int rc=sysThreadJoin(thread,&code);
    static int last_error;
    if(rc!=last_error || !rc) magnolia_event(MAG_LIBRARY_JOIN,(int)result.generation,rc);
    last_error=rc;
    if(rc) return nullptr;
    active=false;
    return &result;
}

char *plex_library_take_bitmap(const PlexLibraryResult *ready) {
    if(active || ready!=&result || !bitmap_response || result.subtitle!=bitmap_response) return nullptr;
    char *owned=bitmap_response;
    bitmap_response=nullptr;
    result.subtitle=nullptr;
    return owned;
}

namespace {
PlexArtworkResult poster;
#ifdef __PPU__
static void *art_handle;
static unsigned char art_scope[32];
static void close_art_connection() { plex_art_close_handle(&art_handle); }
#else
static void close_art_connection() {}
#endif
PlexLibraryServer art_server;
char art_response[PLEX_ART_BODY+1];
volatile int art_cancelled,art_finished;
bool art_active,art_joining;
sys_ppu_thread_t art_thread;

void art_stage(LibraryStage event) {
    magnolia_event(MAG_LIBRARY_STAGE,(int)poster.generation,PLEX_LIB_ART,event);
}
bool art_stopping() { return __atomic_load_n(&art_cancelled,__ATOMIC_ACQUIRE)!=0; }
void trace_art(void *,int event,int code) {
    if(event!=PLEX_PROBE_PROGRESS && event!=PLEX_PROBE_ROUTE)
        magnolia_event(MAG_LIBRARY_NET,(int)poster.generation,event,code);
}

bool decode_art(size_t length) {
    const auto *bytes=reinterpret_cast<const unsigned char *>(art_response);
    if(length<3 || bytes[0]!=0xff || bytes[1]!=0xd8 || bytes[2]!=0xff) return false;
    int w,h,channels;
    const int max_w=poster.request.landscape?PLEX_ART_WIDE_WIDTH:PLEX_ART_WIDTH;
    const int max_h=poster.request.landscape?PLEX_ART_WIDE_HEIGHT:PLEX_ART_HEIGHT;
    art_stage(JPEG_INFO);
    if(!stbi_info_from_memory(bytes,(int)length,&w,&h,&channels) ||
       w<=0 || h<=0 || w>max_w || h>max_h || art_stopping()) return false;
    art_stage(JPEG_DECODE);
    unsigned char *rgba=stbi_load_from_memory(bytes,(int)length,&w,&h,&channels,4);
    art_stage(JPEG_DONE);
    if(!rgba) return false;
    if(w<=0 || h<=0 || w>max_w || h>max_h || art_stopping()) {
        stbi_image_free(rgba);
        return false;
    }
    // Reuse the decoder allocation as the native ARGB upload buffer.
    for(int i=0;i<w*h;i++) {
        unsigned char *p=rgba+i*4;
        const uint32_t argb=(uint32_t)p[3]<<24 | (uint32_t)p[0]<<16 | (uint32_t)p[1]<<8 | p[2];
        memcpy(p,&argb,sizeof argb);
    }
    magnolia_event(MAG_ART_DECODED,w,h,(int)length);
    poster.width=w;
    poster.height=h;
    poster.pixels=reinterpret_cast<const uint32_t *>(rgba);
    return true;
}

PlexDiscoveryIO resolve_art(PlexLibraryRequest &art) {
    if(!art.query[0]) return PLEX_DISC_IO_OK;
    PlexLibraryRequest lookup={};
    lookup.kind=PLEX_LIB_WATCH_RESOLVE;
    lookup.id=art.id;
    memcpy(lookup.query,art.query,sizeof lookup.query);
    size_t size=0;
    int offset=-1,total=-1;
    const auto io=plex_library_fetch(&art_server,ca,&art_cancelled,&lookup,
        art_response,sizeof art_response,&size,&offset,&total);
    if(io!=PLEX_DISC_IO_OK) return io;
    PlexLibraryPage page;
    if(!plex_library_parse(&lookup,art_response,size,offset,total,&page) ||
       !page.count || !page.rows[0].thumb[0]) return PLEX_DISC_IO_RESPONSE;
    memcpy(art.thumb,page.rows[0].thumb,sizeof art.thumb);
    return PLEX_DISC_IO_OK;
}

void fetch_art(const PlexArtKey &key) {
    if(art_stopping()) return;
    size_t size=0;
    int offset=-1,total=-1;
    art_stage(NETWORK_INIT);
#ifdef __PPU__
    if(!plex_network_ready()) return;
#else
    if(sysModuleLoad(SYSMODULE_NET)<0) return;
    const bool network=netInitialize()>=0;
    const bool https=network && plex_https_init();
    if(https) {
#endif
        art_stage(FETCH);
        auto request=poster.request;
        poster.error=resolve_art(request);
        if(poster.error==PLEX_DISC_IO_OK)
#ifdef __PPU__
            poster.error=plex_art_fetch_reused(&art_handle,&art_server,ca,&art_cancelled,&request,
                art_response,sizeof art_response,&size,&offset,&total,trace_art,nullptr);
#else
            poster.error=plex_library_fetch_observed(&art_server,ca,&art_cancelled,&request,
                art_response,sizeof art_response,&size,&offset,&total,trace_art,nullptr);
#endif
        art_stage(FETCH_DONE);
#ifndef __PPU__
        plex_https_cleanup();
    }
    if(network) netDeinitialize();
    sysModuleUnload(SYSMODULE_NET);
#endif
    if(poster.error!=PLEX_DISC_IO_OK || art_stopping()) return;
    if(!decode_art(size)) {
        poster.error=PLEX_DISC_IO_RESPONSE;
        return;
    }
    if(!art_stopping()) {
        art_stage(CACHE_WRITE);
        const int saved=plex_art_write_cancellable(art_dir,&key,art_response,size,&art_cancelled);
        magnolia_event(MAG_CACHE_STAGE,13,saved,0);
        art_stage(CACHE_WRITE_DONE);
    }
}

void work_art(void *) {
    art_stage(ENTRY);
    if(!art_stopping()) {
        PlexArtKey key;
        plex_cache_scoped_key(&key,art_server.cache_scope,art_server.identifier,&poster.request);
        art_stage(CACHE_READ);
        const size_t size=plex_art_read(art_dir,&key,art_response,PLEX_ART_BODY);
        art_stage(CACHE_READ_DONE);
        if(size && decode_art(size)) poster.error=PLEX_DISC_IO_OK;
        else fetch_art(key);
    }
    if(art_stopping()) {
        art_stage(CANCEL_OBSERVED);
        poster.error=PLEX_DISC_IO_CANCELLED;
    }
    art_stage(WIPE);
    crypto_wipe(&art_server,sizeof art_server);
    crypto_wipe(art_response,sizeof art_response);
    magnolia_event(MAG_LIBRARY_DONE,(int)poster.generation,PLEX_LIB_ART,poster.error);
    art_stage(EXIT);
    __atomic_store_n(&art_finished,1,__ATOMIC_RELEASE);
    sysThreadExit(0);
}
}

void plex_artwork_release() {
    if(art_active) return;
    stbi_image_free(const_cast<uint32_t *>(poster.pixels));
    poster.pixels=nullptr;
}
bool plex_artwork_start(const PlexLibraryServer &selected,const PlexLibraryRequest &wanted,unsigned generation) {
    if(art_active || wanted.kind!=PLEX_LIB_ART) return false;
    plex_artwork_release();
    poster={generation,PLEX_DISC_IO_SETUP,wanted,0,0,nullptr};
#ifdef __PPU__
    unsigned char scope[32];
    crypto_blake2b(scope,sizeof scope,reinterpret_cast<const unsigned char *>(&selected),sizeof selected);
    if(memcmp(art_scope,scope,sizeof scope)) close_art_connection();
    memcpy(art_scope,scope,sizeof scope);
#endif
    art_server=selected;
    __atomic_store_n(&art_cancelled,0,__ATOMIC_RELAXED);
    __atomic_store_n(&art_finished,0,__ATOMIC_RELAXED);
    char name[]="plex_artwork";
    const int rc=sysThreadCreate(&art_thread,work_art,nullptr,1700,128*1024,THREAD_JOINABLE,name);
    magnolia_event(MAG_LIBRARY_START,(int)generation,PLEX_LIB_ART,rc);
    if(rc) {
        crypto_wipe(&art_server,sizeof art_server);
        return false;
    }
    art_joining=false;
    art_active=true;
    return true;
}
void plex_artwork_cancel() {
    if(!art_active) close_art_connection();
    if(art_active && !art_stopping()) {
        magnolia_event(MAG_LIBRARY_CANCEL,(int)poster.generation,PLEX_LIB_ART);
        plex_https_cancel(&art_cancelled);
    }
}
bool plex_artwork_active() { return art_active; }
const PlexArtworkResult *plex_artwork_poll() {
    if(!art_active || !__atomic_load_n(&art_finished,__ATOMIC_ACQUIRE)) return nullptr;
    if(!art_joining) {
        art_joining=true;
        art_stage(JOIN);
    }
    u64 code;
    const int rc=sysThreadJoin(art_thread,&code);
    if(rc) return nullptr;
    magnolia_event(MAG_LIBRARY_JOIN,(int)poster.generation,rc);
    art_active=false;
    if(art_stopping()) close_art_connection();
    return &poster;
}
