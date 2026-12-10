#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { NIEC_AC3=1, NIEC_DTS=6, NIEC_EAC3=9, NIEC_MAX_BURST=24576 };
typedef struct {
    uint8_t input[24576], aggregate[24568], burst[NIEC_MAX_BURST];
    size_t input_size, aggregate_size, skip_extension;
    unsigned samples, skipped, program_channels, pts_remainder;
    uint64_t next_pts, input_pts, aggregate_pts;
    int pts_valid, input_pts_valid, extract_ac3;
} NativeIec;
typedef int (*NativeIecSink)(void *,const uint8_t *,size_t,uint64_t,unsigned);
int native_iec_feed(NativeIec *,int mode,const void *,size_t,uint64_t,int,NativeIecSink,void *);
int native_iec_finish(NativeIec *,int mode,NativeIecSink,void *);
#ifdef __cplusplus
}
#endif
