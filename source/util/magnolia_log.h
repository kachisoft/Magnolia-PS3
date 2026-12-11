#pragma once

enum MagnoliaEvent {
    MAG_START, MAG_STORAGE, MAG_AUTH, MAG_SERVER, MAG_LIBRARY_START, MAG_LIBRARY_CANCEL,
    MAG_LIBRARY_DONE, MAG_LIBRARY_JOIN, MAG_PLAY_START, MAG_PLAY_FALLBACK, MAG_PLAY_READY,
    MAG_PLAY_DONE, MAG_CLOSE, MAG_NETWORK_STOP, MAG_PROBE, MAG_PLAYER_STAGE, MAG_SETTINGS,
    MAG_PMS_REQUEST, MAG_LIBRARY_STAGE, MAG_LIBRARY_NET, MAG_CACHE_STAGE, MAG_LIBRARY_ROWS,
    MAG_SUBTITLE, MAG_REBUFFER, MAG_UI_FRAME, MAG_WATCHLIST, MAG_UI_ART,
    MAG_AUDIO_OUTPUT, MAG_AUDIO_CONFIG, MAG_AUDIO_CAPS, MAG_ART_DECODED, MAG_ART_DISPLAY,
    MAG_PREFILL, MAG_QUEUE_SAMPLE, MAG_COPY_DECISION, MAG_COPY_CODES, MAG_RANGE_TIME, MAG_RANGE_TRANSFER,
    MAG_STREAM_RATE, MAG_STREAM_CALLBACK, MAG_STREAM_BUFFER, MAG_STREAM_DECODE_BUFFER, MAG_STREAM_QUEUES,
    MAG_STREAM_STATE, MAG_STREAM_SUBTITLE, MAG_STREAM_ROUTE, MAG_STREAM_EXIT, MAG_LOGGER_STATUS,
    MAG_STREAM_BITRATE, MAG_STREAM_CONSUME, MAG_STREAM_SOCKET, MAG_STREAM_CEILING,
    MAG_AUDIO_REQUEST, MAG_AUDIO_NATIVE, MAG_AUDIO_RESTORE, MAG_AUDIO_DELIVERY,
    MAG_AUDIO_DECISION, MAG_AUDIO_STARTUP, MAG_SUBTITLE_TRACK, MAG_AUDIO_SETTING,
    MAG_AUDIO_DDPLUS, MAG_AUDIO_PORT_IDS, MAG_AUDIO_PORT_CHECK, MAG_SUBTITLE_ERROR, MAG_HLS_STARTUP,
    MAG_AUDIO_CLOCK, MAG_AUDIO_DRAIN, MAG_SUB_CONTEXT, MAG_SUB_ORIGIN,
    MAG_SUB_TIMING, MAG_SUB_CUE, MAG_SUB_SYNC, MAG_HLS_PHASE, MAG_HLS_SEGMENT,
    MAG_HLS_CLEANUP, MAG_SUB_DELIVERY, MAG_PLAY_GATE, MAG_HLS_PROBE, MAG_VIDEO_GEOMETRY,
    MAG_RANGE_STARTUP, MAG_RANGE_REQUEST, MAG_RANGE_SUBTITLE,
    MAG_HLS_POLICY, MAG_HLS_VIDEO, MAG_HLS_DECISION, MAG_HLS_PAYLOAD, MAG_HLS_AUDIO_RETRY, MAG_RANGE_CACHE, MAG_RANGE_CLOSE, MAG_RANGE_MEMORY, MAG_PLAY_CANCEL, MAG_PLAY_BUFFER, MAG_PLAY_MEMORY, MAG_RANGE_DELIVERY, MAG_RANGE_SCHEDULE
};
#ifdef __cplusplus
#ifdef __PPU__
void magnolia_event(MagnoliaEvent event,int a=0,int b=0,int c=0);
void magnolia_log_flush(bool sync=false);
bool magnolia_log_start(void);
void magnolia_log_stop(void);
extern "C" void magnolia_cache_stage(int stage,int detail);
#else
inline void magnolia_event(MagnoliaEvent,int=0,int=0,int=0) {}
inline void magnolia_log_flush(bool=false) {}
inline bool magnolia_log_start(void) { return true; }
inline void magnolia_log_stop(void) {}
#endif
extern "C" {
#endif
#ifdef __PPU__
void magnolia_audio_decision(int codec,int action,int result);
void magnolia_play_event(enum MagnoliaEvent event,int a,int b,int c);
#else
static inline void magnolia_play_event(enum MagnoliaEvent event,int a,int b,int c) {
    (void)event; (void)a; (void)b; (void)c;
}
static inline void magnolia_audio_decision(int codec,int action,int result) {
    (void)codec; (void)action; (void)result;
}
#endif
#ifdef __cplusplus
}
#endif
