#pragma once
#include <stddef.h>
#include <stdint.h>
#include "plex_library.h"
#ifdef __cplusplus
extern "C" {
#endif
#define PLEX_ART_CACHE_MAX_FILES 8192u
#define PLEX_METADATA_CACHE_MAX_FILES 262144u
#define MAGNOLIA_CACHE_LIMIT_BYTES UINT64_C(10000000000)
typedef struct { unsigned char bytes[32]; } PlexArtKey;
void plex_art_key(PlexArtKey *out,const char *server,const char *path,int landscape);
void plex_cache_scoped_key(PlexArtKey *out,const unsigned char scope[32],const char *server,
                          const PlexLibraryRequest *request);
size_t plex_art_read(const char *directory,const PlexArtKey *key,void *body,size_t capacity);
int plex_art_write(const char *directory,const PlexArtKey *key,const void *body,size_t size);
int plex_art_write_cancellable(const char *directory,const PlexArtKey *key,const void *body,
                              size_t size,const volatile int *cancelled);
int plex_metadata_read(const char *directory,const PlexArtKey *key,
                       const PlexLibraryRequest *request,PlexLibraryPage *page);
int plex_metadata_write(const char *directory,const PlexArtKey *key,const PlexLibraryPage *page);
int plex_metadata_save(const char *directory,const PlexArtKey *key,const PlexLibraryPage *page,
                       const volatile int *cancelled);
int plex_cache_progress_read(const char *directory,const PlexArtKey *key,PlexLibraryPage *page,unsigned ttl,int *fresh);
int plex_cache_progress_write(const char *directory,const PlexArtKey *key,const PlexLibraryPage *page,
                              const volatile int *cancelled);
int plex_metadata_read_fresh(const char *directory,const PlexArtKey *key,
    const PlexLibraryRequest *request,PlexLibraryPage *page,unsigned max_age,int *fresh);
size_t plex_subtitle_cache_read(const char *directory,const PlexArtKey *key,void *body,size_t capacity);
int plex_subtitle_cache_write(const char *directory,const PlexArtKey *key,const void *body,size_t length,
                             const volatile int *cancelled);
size_t plex_detail_cache_read(const char *library,const PlexArtKey *key,void *body,size_t capacity);
size_t plex_detail_cache_read_fresh(const char *library,const PlexArtKey *key,void *body,size_t cap,unsigned max_age);
int plex_detail_cache_write(const char *library,const PlexArtKey *key,const void *body,size_t length,
                            const volatile int *cancelled);
void plex_cache_progress_invalidate(const char *library,const PlexArtKey *key);
void plex_detail_cache_invalidate(const char *library,const PlexArtKey *key);
void plex_item_progress_reset(PlexLibraryItem *item);
/* Worker only. Scan owned records. Clear leaves unexpected files untouched. */
int plex_cache_manage(const char *directory,int metadata,int clear,const volatile int *cancelled,
                      uint64_t *total);
#ifdef __cplusplus
}
#endif
