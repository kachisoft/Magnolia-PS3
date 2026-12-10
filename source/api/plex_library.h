#pragma once
#include <stddef.h>
#include "plex_play_plan.h"
#ifdef __cplusplus
extern "C" {
#endif

#define PLEX_LIBRARY_PAGE 20
#define PLEX_LIBRARY_BODY (512u * 1024u)
#define PLEX_ART_BODY (160u * 1024u)
#define PLEX_ART_WIDTH 480
#define PLEX_ART_HEIGHT 720
#define PLEX_ART_WIDE_WIDTH 480
#define PLEX_ART_WIDE_HEIGHT 270
#define PLEX_SUBTITLE_BODY (256u * 1024u)
#define PLEX_PGS_BODY (2u * 1024u * 1024u)
#define PLEX_SUBTITLE_MATCHES 12

typedef enum { PLEX_LIB_SECTIONS, PLEX_LIB_ITEMS, PLEX_LIB_DETAIL, PLEX_LIB_CHILDREN,
               PLEX_LIB_ART, PLEX_LIB_SEARCH, PLEX_LIB_CONTINUE, PLEX_LIB_RECENT,
               PLEX_LIB_SUBTITLE, PLEX_LIB_SELECT_AUDIO, PLEX_LIB_CACHE_USAGE, PLEX_LIB_CLEAR_METADATA,
               PLEX_LIB_CLEAR_POSTERS, PLEX_LIB_FIND_SUBTITLES, PLEX_LIB_GET_SUBTITLE,
               PLEX_LIB_EXTRACT_SUBTITLE, PLEX_LIB_EPISODES, PLEX_LIB_WATCHLIST,
               PLEX_LIB_WATCH_ADD, PLEX_LIB_WATCH_REMOVE, PLEX_LIB_WATCH_RESOLVE,
               PLEX_LIB_WATCH_MEMBERSHIP, PLEX_LIB_GRID_PLAN, PLEX_LIB_SELECT_SUBTITLE } PlexLibraryKind;
typedef struct { int id; char title[128], language[32], provider[40]; } PlexSubtitleMatch;
int plex_library_subtitle_activation(const PlexVersion *version,const PlexSubtitleMatch *wanted,
                                    const PlexSubtitleTrack *previous,int previous_count,int previous_selected);
typedef enum { PLEX_MEDIA_UNKNOWN, PLEX_MEDIA_MOVIE, PLEX_MEDIA_SHOW, PLEX_MEDIA_SEASON, PLEX_MEDIA_EPISODE } PlexMediaKind;
typedef struct {
    PlexLibraryKind kind;
    int id, offset;
    char thumb[160];
    int landscape;
    char query[96];
    int media_index, part_index;
    int refresh;
    int subtitle_part_id;
    int subtitle_video_endpoint;
} PlexLibraryRequest;
int plex_library_subtitle_request(const PlexSubtitleTrack *track,const PlexPlayPlan *plan,
                                 int rating_key,PlexLibraryRequest *request);
typedef struct {
    PlexMediaKind type;
    int source_index;
    int id, year, duration, resume, views, index, parent_index;
    union { int leaf_count; int show_id; }; /* Counts for shows; parent series ID for episodes. */
    int viewed_leaves;
    char title[192], summary[1024], thumb[160];
    char resolution[20], container[20], video[20], audio[20];
    int channels, bitrate;
    char plex_id[25], content_rating[16];
} PlexLibraryItem;
typedef struct {
    int count, offset, next, span;
    PlexLibraryItem rows[PLEX_LIBRARY_PAGE];
} PlexLibraryPage;

int plex_library_path(const PlexLibraryRequest *request, char *out, size_t capacity);
int plex_library_parse(const PlexLibraryRequest *request, const char *body, size_t length, int header_offset, int header_total, PlexLibraryPage *out);
int plex_subtitle_search_parse(const char *body,size_t length,PlexSubtitleMatch *out,int capacity);
int plex_subtitle_response_valid(const void *body,size_t length,int bitmap);
typedef struct { int code; char text[192]; } PlexTimelineTermination;
int plex_timeline_termination(const char *body,size_t size,PlexTimelineTermination *out);
int plex_library_delegation_token(const char *body,size_t size,char *out,size_t capacity);
void plex_library_next_episode(const PlexLibraryItem *current, const PlexLibraryPage *page,
                               PlexLibraryItem *next);
#ifdef __cplusplus
}
#endif
