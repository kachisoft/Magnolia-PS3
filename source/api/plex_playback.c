#include "plex_playback.h"
#include "../video/h264_sps.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void plex_ring_reset(PlexStreamRing *r) {
    __atomic_store_n(&r->read_pos,0,__ATOMIC_RELAXED);
    __atomic_store_n(&r->write_pos,0,__ATOMIC_RELEASE);
}

size_t plex_ring_capacity(const PlexStreamRing *r) {
    return __atomic_load_n(&r->capacity,__ATOMIC_ACQUIRE);
}

void plex_ring_release(PlexStreamRing *r) {
    __atomic_store_n(&r->capacity,0,__ATOMIC_RELEASE);
    plex_ring_reset(r);
    free(r->bytes);
    r->bytes=NULL;
}

int plex_ring_allocate(PlexStreamRing *r,size_t allocation,size_t capacity) {
    if(r->bytes && plex_ring_capacity(r)==capacity) return 1;
    plex_ring_release(r);
    if(!capacity || capacity>allocation || capacity>UINT32_MAX/2) return 0;
    r->bytes=(unsigned char *)malloc(allocation);
    if(!r->bytes) return 0;
    __atomic_store_n(&r->capacity,capacity,__ATOMIC_RELEASE);
    return 1;
}

// Positions wrap at twice the capacity, so physical wrap is correct even
// for a capacity that doesn't divide 2^32, and full is distinct from empty.
static size_t distance(unsigned from,unsigned to,unsigned capacity) {
    return to>=from?to-from:2*capacity-from+to;
}
static unsigned advance(unsigned pos,size_t n,unsigned capacity) {
    const unsigned period=2u*capacity;
    return pos>=period-n?pos-(period-n):pos+n;
}
size_t plex_ring_size(const PlexStreamRing *r) {
    size_t capacity=plex_ring_capacity(r);
    unsigned read=__atomic_load_n(&r->read_pos,__ATOMIC_ACQUIRE);
    size_t size=distance(read,__atomic_load_n(&r->write_pos,__ATOMIC_ACQUIRE),capacity);
    // A stats observer can straddle cursor updates. Never over-report storage.
    return size<=capacity?size:0;
}
size_t plex_ring_put(PlexStreamRing *r,const void *data,size_t n) {
    const unsigned capacity=(unsigned)plex_ring_capacity(r);
    unsigned pos=__atomic_load_n(&r->write_pos,__ATOMIC_RELAXED);
    size_t available=capacity-distance(__atomic_load_n(&r->read_pos,__ATOMIC_ACQUIRE),pos,capacity);
    if(n>available) n=available;
    if(!n) return 0;
    size_t index=pos>=capacity?pos-capacity:pos, first=capacity-index;
    if(first>n) first=n;
    memcpy(r->bytes+index,data,first);
    if(first<n) memcpy(r->bytes,(const unsigned char *)data+first,n-first);
    __atomic_store_n(&r->write_pos,advance(pos,n,capacity),__ATOMIC_RELEASE);
    return n;
}
static void ring_copy_out(PlexStreamRing *r,void *out,unsigned pos,size_t n,unsigned capacity) {
    size_t index=pos>=capacity?pos-capacity:pos, first=capacity-index;
    if(first>n) first=n;
    memcpy(out,r->bytes+index,first);
    if(first<n) memcpy((unsigned char *)out+first,r->bytes,n-first);
    __atomic_store_n(&r->read_pos,advance(pos,n,capacity),__ATOMIC_RELEASE);
}
int plex_ring_get(PlexStreamRing *r,void *out,size_t n) {
    if(!n) return 1;
    const unsigned capacity=(unsigned)plex_ring_capacity(r);
    unsigned pos=__atomic_load_n(&r->read_pos,__ATOMIC_RELAXED);
    size_t available=distance(pos,__atomic_load_n(&r->write_pos,__ATOMIC_ACQUIRE),capacity);
    if(n>available) return 0;
    ring_copy_out(r,out,pos,n,capacity);
    return 1;
}
size_t plex_ring_get_packets(PlexStreamRing *r,void *out,size_t max_packets) {
    const unsigned capacity=(unsigned)plex_ring_capacity(r);
    unsigned pos=__atomic_load_n(&r->read_pos,__ATOMIC_RELAXED);
    size_t packets=distance(pos,__atomic_load_n(&r->write_pos,__ATOMIC_ACQUIRE),capacity)/PLEX_TS_PACKET;
    if(packets>max_packets) packets=max_packets;
    if(packets) ring_copy_out(r,out,pos,packets*PLEX_TS_PACKET,capacity);
    return packets;
}
static unsigned payload(const unsigned char *ts) {
    if(!(ts[3]&0x10)) return PLEX_TS_PACKET;
    unsigned off=4;
    if(ts[3]&0x20) off+=1+ts[4];
    return off;
}
static const unsigned char *section(const unsigned char *ts,int table,size_t *bytes) {
    if(!(ts[1]&0x40)) return NULL;
    unsigned off=payload(ts);
    if(off>=PLEX_TS_PACKET) return NULL;
    off+=1+ts[off];
    if(off+3>PLEX_TS_PACKET || ts[off]!=table) return NULL;
    const unsigned char *p=ts+off;
    *bytes=3+((p[1]&15)*256+p[2]);
    return *bytes<=PLEX_TS_PACKET-off?p:NULL;
}
static size_t annex_b(const unsigned char *bytes,size_t size,size_t cursor) {
    for(;cursor+3<=size;cursor++)
        if(!bytes[cursor] && !bytes[cursor+1] && bytes[cursor+2]==1) return cursor;
    return size;
}
static int video_header(const unsigned char *bytes,size_t size,const PlexPlayPlan *plan) {
    for(size_t start=annex_b(bytes,size,0);start+3<size;) {
        size_t next=annex_b(bytes,size,start+3);
        if((bytes[start+3]&31)==7 && next<size) {
            H264SpsInfo sps;
            if(!h264_parse_sps(bytes+start+3,(int)(next-start-3),&sps)) return -1;
            int max_w=(plan->width+15)&~15, max_h=(plan->height+15)&~15;
            int fps=sps.has_timing?(sps.fps>60.01?6100:(int)(sps.fps*100+0.5)):plan->fps*100;
            return h264_playable(&sps,NULL,0) &&
                sps.width<=max_w && sps.height<=max_h &&
                fps<=plan->fps*100+1 &&
                plex_h264_limits(sps.width,sps.height,fps,sps.level_idc,sps.max_num_ref_frames)?1:-1;
        }
        start=next;
    }
    return 0;
}
static PlexAudioCodec audio_kind(const unsigned char *p,size_t size,int local_remux) {
    switch(p[0]) {
    case 0x0f:return PLEX_CODEC_AAC;
    case 0x81:return PLEX_CODEC_AC3;
    case 0x84:case 0x87:return PLEX_CODEC_EAC3;
    case 0x82:case 0x85:case 0x86:case 0x8a:return PLEX_CODEC_DTS;
    case 0x83:return PLEX_CODEC_TRUEHD;
    case 0x03:case 0x04:return PLEX_CODEC_MP3;
    case 0xe1:return local_remux?PLEX_CODEC_FLAC:PLEX_CODEC_UNKNOWN;
    case 0xe2:return local_remux?PLEX_CODEC_PCM:PLEX_CODEC_UNKNOWN;
    case 0x06:
        for(size_t i=5;i+2<=size;) {
            size_t n=p[i+1];
            if(i+2+n>size) break;
            if(p[i]==0x7a || (p[i]==5 && n>=4 && !memcmp(p+i+2,"EAC3",4))) return PLEX_CODEC_EAC3;
            if(p[i]==0x6a || (p[i]==5 && n>=4 && !memcmp(p+i+2,"AC-3",4))) return PLEX_CODEC_AC3;
            if(p[i]==0x7b || (p[i]==5 && n>=4 && !memcmp(p+i+2,"DTS",3))) return PLEX_CODEC_DTS;
            i+=2+n;
        }
        break;
    }
    return PLEX_CODEC_UNKNOWN;
}
// Decode the channel mode and LFE flag from the first complete sync header.
static int copied_channels(PlexAudioCodec codec,const unsigned char *p,size_t n) {
    static const unsigned char ac_channels[]={2,1,2,3,3,4,4,5};
    if((codec==PLEX_CODEC_AC3 || codec==PLEX_CODEC_EAC3) && n>=8 && p[0]==0x0b && p[1]==0x77) {
        if(codec==PLEX_CODEC_EAC3) {
            if((p[5]>>3)<=10 || (p[5]>>3)>16 || (p[2]>>6)!=0) return 0;
            return ac_channels[(p[4]>>1)&7]+(p[4]&1);
        }
        if((p[5]>>3)>10) return 0;
        unsigned mode=p[6]>>5;
        unsigned bit=3+2*((mode&1) && mode!=1)+2*((mode&4)!=0)+2*(mode==2);
        return ac_channels[mode]+((p[6+bit/8]>>(7-bit%8))&1);
    }
    if(codec==PLEX_CODEC_DTS && n>=11 && !memcmp(p,"\x7f\xfe\x80\x01",4)) {
        static const unsigned char channels[]={1,2,2,2,2,3,3,4,4,5};
        unsigned mode=((p[7]&15)<<2)|(p[8]>>6);
        if(mode<sizeof channels) return channels[mode]+((p[10]&6)!=0);
    }
    return 0;
}
/* Startup gate for a single-program TS. Common PMS PAT/PMT tables fit in one
   packet. The inherited demuxer continues to own packet/PES decoding. */
int plex_ts_inspect(const unsigned char *body,size_t size,const PlexPlayPlan *plan,PlexTsAudio *observed) {
    if(observed) memset(observed,0,sizeof *observed);
    if(size<PLEX_TS_PACKET*3) return 0;
    if(body[0]!=0x47 || body[188]!=0x47 || body[376]!=0x47) return -1;
    int pmt=-1,video=-1,audio=-1,audio_ready=0;
    const int dts_hd=plan->audio==PLEX_CODEC_DTS && plex_dts_hd(plan->source_audio);
    const int inspect_lossless=!plan->range_transport &&
        (plan->audio==PLEX_CODEC_TRUEHD || dts_hd);
    const int lossless_trial=plex_hls_lossless_trial(plan);
    uint64_t audio_sync=0;
    int truehd_rate_pending=0;
    unsigned char dts_header[11];
    unsigned dts_header_bytes=0,dts_frame_left=0;
    int dts_candidate_channels=0,dts_core_channels=0;
    int audio_bytes=0,core=0,extension=0,xll=0;
    const int hls=plex_plan_uses_hls(plan);
    uint32_t annex=UINT32_MAX;
    int sps_seen=0,pps_seen=0,picture_seen=0;
    int independent=0,dependent=0;
    unsigned char video_prefix[4096];
    size_t used=0;
    for(size_t i=0;i+188<=size;i+=188) {
        const unsigned char *ts=body+i;
        if(ts[0]!=0x47) return -1;
        int pid=(ts[1]&31)*256+ts[2];
        size_t count;
        if(pid==0) {
            const unsigned char *p=section(ts,0,&count);
            if(!p || count<16) continue;
            for(size_t j=8;j+4<=count-4;j+=4)
                if(p[j] || p[j+1]) { pmt=(p[j+2]&31)*256+p[j+3]; break; }
        }
        if(pid==pmt && video<0) {
            const unsigned char *p=section(ts,2,&count);
            if(!p || count<16) continue;
            for(size_t j=12+(p[10]&15)*256+p[11];j+5<=count-4;) {
                int elementary=(p[j+1]&31)*256+p[j+2];
                if(p[j]==0x1b && video<0) video=elementary;
                size_t step=5+(p[j+3]&15)*256+p[j+4];
                if(j+step>count-4) return -1;
                PlexAudioCodec ac=audio_kind(p+j,step,plan->range_transport);
                if(audio<0 && ac!=PLEX_CODEC_UNKNOWN) {
                    if(observed) observed->codec=ac;
                    if(ac!=plan->audio) return -1;
                    audio=elementary;
                }
                j+=step;
            }
            if(video<0 || audio<0) return -1;
            if(observed) observed->probe_flags|=PLEX_TS_TABLES;
        }
        if(pid!=video && pid!=audio) continue;
        unsigned off=payload(ts);
        if(off>=188) continue;
        if(ts[1]&0x40) {
            if(off+9>188 || ts[off] || ts[off+1] || ts[off+2]!=1) continue;
            if(observed && pid==video && off+14<=188 && (ts[off+7]&0x80) && ts[off+8]>=5) {
                const unsigned char *p=ts+off+9;
                if((p[0]&p[2]&p[4]&1)!=0) {
                    const uint64_t ticks=((uint64_t)(p[0]&14)<<29)|((uint64_t)p[1]<<22)|
                        ((uint64_t)(p[2]&254)<<14)|((uint64_t)p[3]<<7)|(p[4]>>1);
                    const uint64_t us=ticks*100/9;
                    if(!observed->has_video_pts || us<observed->video_pts_us)
                        observed->video_pts_us=us;
                    observed->has_video_pts=1;
                }
            }
            off+=9+ts[off+8]; /* PES header */
        }
        if(off>=188) continue;
        if(pid==video && hls && !picture_seen) {
            for(unsigned j=off;j<188;++j) {
                const unsigned byte=ts[j];
                if(sps_seen && used<sizeof video_prefix) video_prefix[used++]=(unsigned char)byte;
                annex=(annex<<8)|byte;
                if((annex>>8)!=1) continue;
                const unsigned type=byte&31;
                if(type==7 && !sps_seen) {
                    sps_seen=1;
                    video_prefix[0]=0;
                    video_prefix[1]=0;
                    video_prefix[2]=1;
                    video_prefix[3]=(unsigned char)byte;
                    used=4;
                }
                if(type==8) pps_seen=1;
                // A resumed GOP can start on a predictive picture. Let VDEC
                // find the first decodable AU once SPS/PPS and VCL are present.
                if((type==5 || (type==1 && plan->offset_ms>0)) && sps_seen && pps_seen) {
                    picture_seen=1;
                    break;
                }
            }
        } else if(pid==video && !hls && used<sizeof video_prefix) {
            size_t n=188-off;
            if(n>sizeof video_prefix-used) n=sizeof video_prefix-used;
            memcpy(video_prefix+used,ts+off,n);
            used+=n;
        }
        if(pid==audio && plan->audio==PLEX_CODEC_AAC && (ts[1]&0x40) && off+4<=188 &&
           ts[off]==0xff && (ts[off+1]&0xf6)==0xf0) {
            const int config=((ts[off+2]&1)<<2)|(ts[off+3]>>6);
            const int channels=config==7?8:config;
            if(observed) observed->channels=channels;
            if(channels<=0 || (plan->channels>0 && channels!=plan->channels)) return -1;
            audio_ready=1;
        }
        if(pid==audio && plan->audio!=PLEX_CODEC_AAC) {
            if(inspect_lossless) {
                for(unsigned j=off;j<188 && !audio_ready;++j) {
                    audio_sync=(audio_sync<<8)|ts[j];
                    if(audio_bytes<8) ++audio_bytes;
                    if(plan->audio==PLEX_CODEC_TRUEHD) {
                        const unsigned words=(unsigned)(audio_sync>>48)&0xfff;
                        if(truehd_rate_pending) {
                            // The first nibble after the TrueHD major sync
                            // encodes sample rate. CellAudio here is 48 kHz.
                            if(ts[j]>>4) return -1;
                            audio_ready=1;
                        } else if(audio_bytes>=8 && words>=4 && (uint32_t)audio_sync==0xf8726fbaU) {
                            if(lossless_trial) truehd_rate_pending=words>=5;
                            else audio_ready=1;
                        }
                    } else if(audio_bytes>=4) {
                        if(lossless_trial && !dts_core_channels) {
                            if(dts_frame_left && !--dts_frame_left)
                                dts_core_channels=dts_candidate_channels;
                            if(dts_header_bytes && dts_header_bytes<sizeof dts_header) {
                                dts_header[dts_header_bytes++]=ts[j];
                                if(dts_header_bytes==sizeof dts_header) {
                                    const unsigned frame_size=(((dts_header[5]&3)<<12) |
                                        (dts_header[6]<<4) | (dts_header[7]>>4))+1;
                                    const unsigned blocks=(((dts_header[4]&1)<<6) | (dts_header[5]>>2))+1;
                                    dts_candidate_channels=copied_channels(PLEX_CODEC_DTS,dts_header,sizeof dts_header);
                                    if(frame_size>=96 && !(blocks&7) && (dts_header[10]&6)!=6 &&
                                       ((dts_header[8]>>2)&15)==13 && dts_candidate_channels)
                                        dts_frame_left=frame_size-sizeof dts_header;
                                }
                            }
                        }
                        if((uint32_t)audio_sync==0x7ffe8001U) {
                            core=1;
                            if(lossless_trial && !dts_frame_left && !dts_core_channels) {
                                memcpy(dts_header,"\x7f\xfe\x80\x01",4);
                                dts_header_bytes=4;
                            }
                        }
                        extension|=(uint32_t)audio_sync==0x64582025U;
                        xll|=(uint32_t)audio_sync==0x41a29547U;
                        if(observed) observed->probe_flags|=(core?PLEX_TS_DTS_CORE:0)|
                            (extension?PLEX_TS_DTS_EXT:0)|(xll?PLEX_TS_DTS_XLL:0);
                        audio_ready=core && extension && (xll || strcmp(plan->source_audio,"dtshd_ma")) &&
                            (!lossless_trial || dts_core_channels);
                    }
                }
                if(observed && audio_ready) {
                    observed->lossless=1;
                    observed->probe_flags|=PLEX_TS_LOSSLESS;
                }
            } else if(hls && (plan->audio==PLEX_CODEC_AC3 || plan->audio==PLEX_CODEC_EAC3)) {
                for(unsigned j=off;j<188 && !audio_ready;++j) {
                    audio_sync=(audio_sync<<8)|ts[j];
                    if(audio_bytes<8) ++audio_bytes;
                    if(audio_bytes<8 || (audio_sync>>48)!=0x0b77) continue;
                    unsigned char header[8];
                    for(unsigned k=0;k<8;++k) header[k]=(unsigned char)(audio_sync>>(56-8*k));
                    const int channels=copied_channels(plan->audio,header,sizeof header);
                    if(channels) independent=channels;
                    else if(plan->audio==PLEX_CODEC_EAC3 && independent>=6 &&
                            (header[2]>>6)==1 && (header[5]>>3)>10 && (header[5]>>3)<=16)
                        dependent=1;
                    if(independent && (plan->channels<=0 || independent==plan->channels ||
                                       (plan->channels==8 && dependent))) audio_ready=1;
                }
                // A dependent frame is proof of an extension, not an exact
                // speaker count. The decoder owns the combined channel map.
                if(observed && independent) observed->channels=dependent?0:independent;
            } else {
                if(ts[1]&0x40) {
                    const int channels=copied_channels(plan->audio,ts+off,188-off);
                    if(observed && channels) observed->channels=channels;
                }
                audio_ready=1;
            }
        }
    }
    const int picture=video_header(video_prefix,used,plan);
    if(observed) observed->probe_flags|=(picture>0?PLEX_TS_SPS:0)|(pps_seen?PLEX_TS_PPS:0)|
        (picture_seen?PLEX_TS_PICTURE:0)|(audio_ready?PLEX_TS_AUDIO:0);
    if(observed && picture>0 && picture_seen && !audio_ready && dts_core_channels) {
        observed->channels=dts_core_channels;
        observed->probe_flags|=PLEX_TS_DTS_CORE_READY;
    }
    return picture<0?-1:(picture && audio_ready && (!hls || picture_seen));
}
int plex_ts_compatible(const unsigned char *body,size_t size,const PlexPlayPlan *plan) {
    return plex_ts_inspect(body,size,plan,NULL);
}
