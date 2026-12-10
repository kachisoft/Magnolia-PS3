#include "native_iec.h"
#include "dts_exss.h"
#include <string.h>

static void be16(uint8_t *p,unsigned n) { p[0]=n>>8; p[1]=n; }

static int emit(NativeIec *s,unsigned type,const uint8_t *p,size_t n,size_t bytes,
                uint64_t pts,unsigned frames,int length_bytes,NativeIecSink sink,void *ctx) {
    if(n>bytes-8 || n>(length_bytes?UINT16_MAX:UINT16_MAX/8)) return 0;
    memset(s->burst,0,bytes);
    be16(s->burst,0xf872); be16(s->burst+2,0x4e1f);
    be16(s->burst+4,type); be16(s->burst+6,length_bytes?n:8*n);
    memcpy(s->burst+8,p,n);
    return sink(ctx,s->burst,bytes,pts,frames);
}

/* Parse only the 48 kHz carriers qualified by the lab. For other source
 * rates the caller retains the existing decode/resample path. */
static unsigned ac3_size(const uint8_t *p) {
    static const unsigned rates[]={32,40,48,56,64,80,96,112,128,160,192,224,256,320,384,448,512,576,640};
    const unsigned code=p[4]&63;
    return (p[4]>>6)==0 && code<38?4*rates[code/2]:0;
}
static int ac3_crc_ok(const uint8_t *p,unsigned n) {
    unsigned crc=0;
    for(unsigned i=2;i<n;++i) {
        crc^=(unsigned)p[i]<<8;
        for(unsigned j=0;j<8;++j)
            crc=((crc<<1)^((crc&0x8000)?0x8005:0))&65535;
        if(i+1==n*5/8 && crc) return 0;
    }
    return !crc;
}
static void consume(NativeIec *s,size_t n) {
    s->input_size-=n;
    memmove(s->input,s->input+n,s->input_size);
}

int native_iec_feed(NativeIec *s,int mode,const void *data,size_t size,uint64_t pts,int valid,
                    NativeIecSink sink,void *ctx) {
    if(size>sizeof s->input-s->input_size) return 0;
    // PES can split a frame. Keep that frame's original timestamp and apply
    // the new timestamp at the next complete sync boundary.
    if(valid && !s->input_size) {
        s->next_pts=pts;
        s->pts_remainder=0;
        s->pts_valid=1;
        s->input_pts_valid=0;
    } else if(valid) { s->input_pts=pts; s->input_pts_valid=1; }
    size_t previous=s->input_size;
    memcpy(s->input+previous,data,size);
    s->input_size+=size;
    while(s->input_size>=10) {
        uint8_t *p=s->input;
        unsigned n=0,frames=0,type=0,dependent=0,swap=0,channels=0;
        if(mode==NIEC_DTS) {
            if(s->skip_extension) {
                const size_t skip=s->skip_extension<s->input_size?s->skip_extension:s->input_size;
                consume(s,skip);
                s->skip_extension-=skip;
                previous=previous>skip?previous-skip:0;
                continue;
            }
            if(s->input_size<12) break;
            if(!memcmp(p,"\x64\x58\x20\x25",4)) {
                uint32_t extension;
                if(!dts_exss_size(p,(int)s->input_size,&extension)) return 0;
                s->skip_extension=extension;
                continue;
            }
            swap=!memcmp(p,"\xfe\x7f\x01\x80",4);
            if(swap || !memcmp(p,"\x7f\xfe\x80\x01",4)) {
                uint8_t h[10];
                for(unsigned i=0;i<sizeof h;i++) h[i]=p[i^swap];
                frames=32*((((h[4]&1)<<6)|(h[5]>>2))+1);
                n=(((h[5]&3)<<12)|(h[6]<<4)|(h[7]>>4))+1;
                if(((h[8]>>2)&15)!=13 || (frames!=512 && frames!=1024 && frames!=2048) ||
                   n<10 || n>frames*4-8 || (swap && (n&1))) return 0;
                type=frames==512?0xb:frames==1024?0xc:0xd;
                static const unsigned core_channels[]={1,2,2,2,2,3,3,4,4,5,6,6,6,7,8,8};
                const unsigned audio_mode=((h[7]&15)<<2)|(h[8]>>6);
                if(audio_mode<sizeof core_channels/sizeof *core_channels)
                    channels=core_channels[audio_mode]+((p[10^swap]&6)!=0);
            }
        } else if(p[0]==0x0b && p[1]==0x77) {
            const unsigned bsid=p[5]>>3;
            if(mode==NIEC_AC3 && bsid<=10) {
                n=ac3_size(p);
                if(!n && !s->extract_ac3) return 0;
                frames=1536;
                type=1|((p[5]&7)<<8);
                static const unsigned acmod_channels[]={2,1,2,3,3,4,4,5};
                const unsigned acmod=p[6]>>5;
                const unsigned lfe_bit=3+2*((acmod&1) && acmod!=1)+2*((acmod&4)!=0)+2*(acmod==2);
                channels=acmod_channels[acmod]+((p[6+lfe_bit/8]>>(7-lfe_bit%8))&1);
            } else if(mode==NIEC_EAC3 && bsid>=11 && bsid<=16) {
                const unsigned stream=p[2]>>6;
                if((p[4]>>6)!=0 || stream>2 || (stream!=1 && (p[2]&0x38))) return 0;
                n=2*((((p[2]&7)<<8)|p[3])+1);
                if(n<10) return 0;
                dependent=stream==1;
                static const unsigned blocks[]={1,2,3,6};
                frames=blocks[(p[4]>>4)&3]*256;
                type=0x15;
            } else if(!s->extract_ac3) return 0;
        }
        if(s->extract_ac3 && n && n<=s->input_size && !ac3_crc_ok(p,n)) n=0;
        if(!n) {
            size_t skip=1;
            while(skip+9<s->input_size &&
                  (mode==NIEC_DTS?(p[skip]!=0x7f && p[skip]!=0xfe && p[skip]!=0x64):
                   p[skip]!=0x0b)) ++skip;
            consume(s,skip);
            previous=previous>skip?previous-skip:0;
            s->skipped+=(unsigned)skip;
            if(s->skipped>(s->extract_ac3?32768u:8192u)) return 0;
            continue;
        }
        if(n>s->input_size) break;
        if(channels) s->program_channels=channels;
        s->skipped=0;
        if(!previous && s->input_pts_valid && !dependent) {
            s->next_pts=s->input_pts;
            s->pts_remainder=0;
            s->input_pts_valid=0;
            s->pts_valid=1;
        }
        if(!s->pts_valid) {
            // No media clock until a PES supplies a genuine timestamp.
            consume(s,n);
            previous=previous>n?previous-n:0;
            continue;
        }
        if(mode==NIEC_EAC3) {
            if(!dependent && s->samples==1536) {
                if(!emit(s,type,s->aggregate,s->aggregate_size,NIEC_MAX_BURST,s->aggregate_pts,1536,1,sink,ctx))
                    return 0;
                s->aggregate_size=s->samples=0;
            }
            if(dependent && !s->samples) return 0;
            if(!s->samples) s->aggregate_pts=s->next_pts;
            if(n>sizeof s->aggregate-s->aggregate_size) return 0;
            memcpy(s->aggregate+s->aggregate_size,p,n);
            s->aggregate_size+=n;
            if(!dependent) {
                s->samples+=frames;
                if(s->samples>1536) return 0;
            }
        } else {
            if(swap) for(unsigned i=0;i<n;i+=2) {
                const uint8_t first=p[i]; p[i]=p[i+1]; p[i+1]=first;
            }
            if(!emit(s,type,p,n,frames*4,s->next_pts,frames,0,sink,ctx)) return 0;
        }
        if(!dependent) {
            const uint64_t elapsed=(uint64_t)frames*1000000+s->pts_remainder;
            s->next_pts+=elapsed/48000;
            s->pts_remainder=elapsed%48000;
        }
        consume(s,n);
        previous=previous>n?previous-n:0;
    }
    return 1;
}

int native_iec_finish(NativeIec *s,int mode,NativeIecSink sink,void *ctx) {
    if(mode!=NIEC_EAC3 || s->samples!=1536) return 1;
    const int ok=emit(s,0x15,s->aggregate,s->aggregate_size,NIEC_MAX_BURST,s->aggregate_pts,1536,1,sink,ctx);
    s->samples=s->aggregate_size=0;
    return ok;
}
