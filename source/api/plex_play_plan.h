#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define PLEX_MAX_VERSIONS 24
#define PLEX_MAX_PARTS_PER_MEDIA 16
#define PLEX_MAX_MEDIA_PARTS 64
#define PLEX_MAX_SUBTITLES 8
#define PLEX_MAX_AUDIO_TRACKS 8

typedef enum { PLEX_SUB_TEXT=1, PLEX_SUB_PGS, PLEX_SUB_EXTRACT, PLEX_SUB_UNSUPPORTED } PlexSubtitleMode;
typedef enum { PLEX_EMBEDDED_NONE, PLEX_EMBEDDED_SRT, PLEX_EMBEDDED_ASS, PLEX_EMBEDDED_PGS } PlexEmbeddedSub;
typedef struct {
    int id, selected, forced, hearing_impaired;
    PlexSubtitleMode mode;
    char label[64], title[128];
    char language_code[8];
    int index_plus_one;
    PlexEmbeddedSub embedded;
    char format[20], language[24];
    int metadata_embedded;
} PlexSubtitleTrack;
typedef struct {
    int id, selected, channels, bitrate, index_plus_one, sample_rate;
    char label[64], language_code[8], codec[20];
    char title[64], language[24];
} PlexAudioTrack;

typedef enum { PLEX_PLAN_NONE, PLEX_PLAN_DIRECT, PLEX_PLAN_REMUX, PLEX_PLAN_AUDIO, PLEX_PLAN_VIDEO } PlexPlanMode;
typedef enum { PLEX_MEDIA_HTTPS, PLEX_MEDIA_HTTP } PlexMediaScheme;
typedef enum { PLEX_BITRATE_STANDARD, PLEX_BITRATE_LOW, PLEX_BITRATE_UNLIMITED } PlexBitrateMode;
enum { PLEX_HTTP_RANGE_KBPS=16000, PLEX_HTTP_HLS_VIDEO_KBPS=10000, PLEX_HTTP_LOW_VIDEO_KBPS=4000 };
typedef enum { PLEX_CODEC_UNKNOWN, PLEX_CODEC_AAC, PLEX_CODEC_AC3, PLEX_CODEC_EAC3,
               PLEX_CODEC_DTS, PLEX_CODEC_TRUEHD, PLEX_CODEC_MP3, PLEX_CODEC_FLAC, PLEX_CODEC_PCM } PlexAudioCodec;
typedef enum { PLEX_STAGE_NONE, PLEX_STAGE_IDENTITY, PLEX_STAGE_DECISION, PLEX_STAGE_START, PLEX_STAGE_PLAYLIST, PLEX_STAGE_SEGMENT, PLEX_STAGE_ORIGINAL, PLEX_STAGE_FORMAT } PlexPlayStage;
typedef enum { PLEX_REASON_NONE, PLEX_REASON_POLICY, PLEX_REASON_PERMISSION, PLEX_REASON_BUSY, PLEX_REASON_PROFILE, PLEX_REASON_NO_MEDIA, PLEX_REASON_NO_COPY, PLEX_REASON_PLAYLIST, PLEX_REASON_AUDIO, PLEX_REASON_BANDWIDTH, PLEX_REASON_STALE_VERSION, PLEX_REASON_LOCAL_SUBTITLE, PLEX_REASON_SUBTITLE,
    PLEX_REASON_HLS_BUDGET, PLEX_REASON_HLS_SEGMENT, PLEX_REASON_HLS_INIT,
    PLEX_REASON_HLS_BUFFER, PLEX_REASON_BUFFER_MEMORY } PlexPlayReason;
typedef enum { PLEX_DECISION_UNKNOWN, PLEX_DECISION_COPY, PLEX_DECISION_CONVERT, PLEX_DECISION_DIRECT, PLEX_DECISION_SKIP } PlexDecisionAction;
typedef struct {
    char video[20], audio[20], container[20], profile[24], chroma[12], part[256];
    int width,height,fps100,bitrate,video_bitrate,audio_bitrate,depth,level,refs,channels,media_index,part_index,media_id,audio_tracks,part_count;
    int hdr, rating_key, part_id, version_count;
    int rate_is_media_average; /* Multipart aggregate, not a measured Part rate. */
    int part_start_ms, part_duration_ms, media_duration_ms;
    int subtitle_count;
    PlexSubtitleTrack subtitles[PLEX_MAX_SUBTITLES];
    int audio_count;
    int audio_index_plus_one, audio_sample_rate;
    PlexAudioTrack audio_choices[PLEX_MAX_AUDIO_TRACKS];
} PlexVersion;
typedef struct {
    PlexPlanMode mode;
    PlexAudioCodec audio;
    int copy_audio;
    int source_channels, source_audio_rate, max_conversion_channels;
    int width,height,fps,kbps,source_kbps,channels,media_index,part_index,media_id;
    int source_height, rating_key, part_id, version_count;
    int offset_ms;
    int hls_start_ms_plus_one; /* Known full-playlist fallback segment start, or 0. */
    int part_start_ms, part_duration_ms, media_duration_ms, part_count;
    int range_transport, range_failed, dts_core_delivery;
    PlexMediaScheme media_scheme;
    int media_ceiling_kbps, http_video_target_kbps, source_video_kbps, source_container_kbps;
    PlexAudioCodec original_audio; /* Range candidate; audio still describes the PMS fallback. */
    int audio_index_plus_one, subtitle_index_plus_one;
    char subtitle_language_code[8];
    PlexEmbeddedSub embedded_subtitle;
    int selected_audio_id; /* Require explicit PMS confirmation for a selected alternative. */
    char source_video[20], source_audio[20], source_container[20], part[256];
} PlexPlayPlan;
typedef enum { PLEX_SUB_SOURCE_LOCAL, PLEX_SUB_SOURCE_PMS, PLEX_SUB_SOURCE_UNAVAILABLE } PlexSubtitleSource;
PlexSubtitleSource plex_subtitle_source(const PlexPlayPlan *plan,const PlexSubtitleTrack *track,
    int local_failed,int fetch_failed);
int plex_plan_uses_hls(const PlexPlayPlan *plan);
int plex_subtitle_excluded_on_hls(const PlexSubtitleTrack *track);
/* Iterate deliverable tracks by metadata index, ending at -1 (Off). */
int plex_subtitle_next(const PlexPlayPlan *plan,const PlexSubtitleTrack *tracks,int count,int current);
int plex_dts_hd(const char *codec);
void plex_hls_prepare_video(PlexPlayPlan *plan);
int plex_plan_media_ceiling(const PlexPlayPlan *plan);
void plex_plan_policy_label(PlexMediaScheme scheme,int total_kbps,int video_kbps,int range,char *out,size_t cap);
int plex_plan_video_target(const PlexPlayPlan *plan);
int plex_hls_lossless_trial(const PlexPlayPlan *plan);
void plex_hls_prepare_audio(PlexPlayPlan *plan);
int plex_hls_audio_retryable(const PlexPlayPlan *plan);
int plex_plan_seek(PlexPlayPlan *plan,int target_ms,int duration_ms);
typedef struct {
    int stage,http,code,reason,confirmed;
    int general_code,direct_code,direct_reason,transcode_code,part_code,video_code,audio_code;
    int part_action,video_action,audio_action;
    int fallback_stage,fallback_result;
    PlexAudioCodec accepted_audio;
    int accepted_channels;
    char hint[56]; /* Canonical excerpt from a finite set of recognized PMS reasons. */
} PlexPlayDiagnostic;

/* Output one row per Part in complete, contiguous Media groups. */
int plex_media_versions(const char *json,size_t length,int rating_key,PlexVersion *out,int capacity);
typedef struct {
    const PlexAudioTrack *audio;
    const PlexSubtitleTrack *subtitle;
    int subtitles_off;
} PlexTrackPreference;
typedef struct {
    PlexPlayPlan plan;
    int entry, audio, subtitle; /* -1 means no matching row. */
} PlexMediaChoice;
PlexMediaChoice plex_choose_item(const PlexVersion *parts,int count,int display_lines,int aspect_4_3,
    PlexMediaScheme scheme,int movie_ms,int movie_duration_ms,int media_index,int bitrate_mode,PlexTrackPreference preference);
int plex_playback_start_ms(int saved_ms,int duration_ms,int from_start);
int plex_clamp_seek_ms(int64_t target_ms,int duration_ms);
int plex_movie_position(const PlexPlayPlan *plan,int64_t part_ms);
int plex_next_part_offset(const PlexPlayPlan *plan);
PlexPlayPlan plex_choose_plan(const PlexVersion *versions,int count,int display_lines);
PlexPlayPlan plex_choose_plan_for_output(const PlexVersion *versions,int count,int display_lines,int aspect_4_3);
PlexPlayPlan plex_choose_media_plan(const PlexVersion *versions,int count,int display_lines,int aspect_4_3,
                                  PlexMediaScheme scheme,int bitrate_mode);
int plex_h264_limits(int width,int height,int fps100,int level,int refs);
int plex_part_path(const char *path);
const char *plex_plan_label(PlexPlanMode mode);
const char *plex_audio_name(PlexAudioCodec codec);
const char *plex_codec_label(const char *codec);
const char *plex_action_label(int action);
int plex_hls_profile(const PlexPlayPlan *plan,char *out,size_t capacity);
/* Return true only when PMS confirms compatible decision fields. */
int plex_decision(const char *json,size_t length,const PlexPlayPlan *plan,PlexPlayDiagnostic *diag);
void plex_error_decision(const char *json,size_t length,PlexPlayDiagnostic *diag);
int plex_plan_request(const PlexPlayPlan *plan,int id,const char *session,int stage,char *out,size_t cap);
int plex_hls_path(const char *base,const char *reference,size_t length,char *out,size_t cap);
/* One non-encrypted MPEG-TS media segment or variant at a time. */
typedef struct {
    int master,end,sequence,count,resume_sequence,resume_start_ms;
    char path[512];
    unsigned media_ms;
} PlexHlsEntry;
int plex_hls_parse(const char *body,size_t size,const char *base,int sequence,int resume_ms,int part_ms,PlexHlsEntry *out);
#ifdef __cplusplus
}
#endif
