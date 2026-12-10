#pragma once
#include "h264_sps.h"
#include <stddef.h>
#include <string.h>

struct Video420 {
    unsigned width,height,left,top;
};

// VDEC carries the AU's crop through decode reordering in its userdata.
// The coded dimensions are in macroblocks and crop amounts in chroma samples.
static inline uint64_t video_crop_tag(const H264SpsInfo &s) {
    if(s.chroma_format_idc!=1 || s.coded_width<=0 || s.coded_width>1920 ||
       s.coded_height<=0 || s.coded_height>1088) return 0;
    const unsigned right=s.coded_width-s.width-s.crop_left;
    const unsigned bottom=s.coded_height-s.height-s.crop_top;
    return (uint64_t)(s.crop_left/2) | ((uint64_t)(s.crop_top/2)<<10) |
        ((uint64_t)(right/2)<<20) | ((uint64_t)(bottom/2)<<30) |
        ((uint64_t)(s.coded_width/16)<<40) | ((uint64_t)(s.coded_height/16)<<48);
}

static inline Video420 video_visible(unsigned width,unsigned height,uint64_t tag) {
    Video420 v={width,height,0,0};
    // If VDEC already reports the visible dimension, leave that axis alone.
    const unsigned left=(unsigned)(tag&1023)*2,right=(unsigned)((tag>>20)&1023)*2;
    const unsigned top=(unsigned)((tag>>10)&1023)*2,bottom=(unsigned)((tag>>30)&1023)*2;
    if(width==((tag>>40)&255)*16 && left+right<width) {
        v.left=left;
        v.width-=left+right;
    }
    if(height==((tag>>48)&255)*16 && top+bottom<height) {
        v.top=top;
        v.height-=top+bottom;
    }
    return v;
}

// Repack only when the decoder returned a coded-size plane. RSX receives
// tight visible planes so bilinear chroma sampling cannot reach crop padding.
static inline void video_crop_yuv420(uint8_t *pixels,unsigned width,unsigned height,const Video420 &v) {
    if(v.width==width && v.height==height) return;
    size_t read=0,write=0;
    for(unsigned plane=0;plane<3;++plane) {
        const unsigned shift=plane?1:0;
        const unsigned stride=width>>shift, w=v.width>>shift, h=v.height>>shift;
        const size_t origin=read+(size_t)(v.top>>shift)*stride+(v.left>>shift);
        if(w==stride) {
            if(write!=origin) memmove(pixels+write,pixels+origin,(size_t)w*h);
        } else {
            for(unsigned row=0;row<h;++row)
                memmove(pixels+write+(size_t)row*w,pixels+origin+(size_t)row*stride,w);
        }
        read+=(size_t)stride*(height>>shift);
        write+=(size_t)w*h;
    }
}
