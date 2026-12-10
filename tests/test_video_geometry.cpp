#include "video_geometry.h"
#include <cassert>

int main() {
    H264SpsInfo s={};
    s.coded_width=32; s.coded_height=16; s.chroma_format_idc=1;
    s.width=26; s.height=12; s.crop_left=2; s.crop_top=2;
    const uint64_t tag=video_crop_tag(s);
    const auto v=video_visible(32,16,tag);
    assert(v.width==26 && v.height==12 && v.left==2 && v.top==2);
    const auto already_visible=video_visible(26,12,tag);
    assert(already_visible.width==26 && already_visible.height==12 &&
          !already_visible.left && !already_visible.top);
    const auto cropped_horizontally=video_visible(26,16,tag);
    assert(cropped_horizontally.width==26 && !cropped_horizontally.left &&
          cropped_horizontally.height==12 && cropped_horizontally.top==2);
    uint8_t input[32*16*3/2], original[sizeof input];
    for(unsigned i=0;i<sizeof input;++i) input[i]=original[i]=(uint8_t)(i/128*17+i%37);
    video_crop_yuv420(input,32,16,v);
    size_t dst=0,src=0;
    for(int plane=0;plane<3;++plane) {
        const unsigned shift=plane?1:0;
        const unsigned stride=32>>shift, w=v.width>>shift;
        for(unsigned row=0;row<(v.height>>shift);++row) {
            const size_t start=src+(row+(v.top>>shift))*stride+(v.left>>shift);
            assert(!memcmp(input+dst,original+start,w));
            dst+=w;
        }
        src+=stride*(16>>shift);
    }
    assert(dst==26*12*3/2);
    // x264 1920x1080 high-profile stream with a coded height of 1088.
    const uint8_t sps[]={0x67,0x64,0x00,0x29,0xac,0xd9,0x40,0x78,0x02,0x27,0xe5,0xc0,0x44,
                         0x00,0x00,0x0f,0xa4,0x00,0x02,0xee,0x00,0x3c,0x60,0xc6,0x58};
    assert(h264_parse_sps(sps,sizeof sps,&s));
    assert(s.coded_width==1920 && s.coded_height==1088 && s.height==1080);
    for(size_t n=0;n<sizeof sps;++n) h264_parse_sps(sps,n,&s);
}
