#include "plex_playback.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
static PlexStreamRing ring;
static unsigned char prefix[PLEX_TS_PREFIX];
static unsigned char bytes[PLEX_STREAM_CAP];
static void benchmark(unsigned batch) {
    unsigned char out[32*PLEX_TS_PACKET];
    const size_t chunk=87*PLEX_TS_PACKET; /* close to a 16 KiB curl callback */
    const unsigned turns=16384;
    unsigned reads=0;
    unsigned checksum=0;
    ring.read_pos=ring.write_pos=2*plex_ring_capacity(&ring)-256;
    const clock_t start=clock();
    for(unsigned i=0;i<turns;++i) {
        assert(plex_ring_put(&ring,bytes,chunk)==chunk);
        for(size_t pos=0;pos<chunk;) {
            const size_t n=batch==1?
                (plex_ring_size(&ring)>=PLEX_TS_PACKET && plex_ring_get(&ring,out,PLEX_TS_PACKET)):
                plex_ring_get_packets(&ring,out,batch);
            assert(n);
            for(size_t j=0;j<n;++j) checksum+=out[j*PLEX_TS_PACKET];
            pos+=n*PLEX_TS_PACKET;
            ++reads;
        }
    }
    printf("adapter batch=%u bytes=%zu reads=%u CPU=%.1f ms checksum=%u\n",
        batch,chunk*turns,reads,1000.0*(clock()-start)/CLOCKS_PER_SEC,checksum);
}
static void hls_wrap(void) {
    unsigned char input[3*PLEX_TS_PACKET], output[sizeof input];
    for(size_t i=0;i<sizeof input;i++) input[i]=(unsigned char)(i*17);
    assert(!plex_ring_allocate(&ring,0,PLEX_HLS_TARGET));
    assert(!plex_ring_capacity(&ring) && !ring.bytes);
    assert(plex_ring_allocate(&ring,PLEX_HLS_ALLOC,PLEX_HLS_TARGET));
    assert(plex_ring_capacity(&ring)==PLEX_HLS_TARGET);
    ring.read_pos=ring.write_pos=2*PLEX_HLS_TARGET-PLEX_TS_PACKET;
    assert(plex_ring_put(&ring,input,sizeof input)==sizeof input);
    assert(plex_ring_get_packets(&ring,output,3)==3 && !memcmp(input,output,sizeof input));
    assert(!plex_ring_size(&ring));
    plex_ring_release(&ring);
    assert(!plex_ring_capacity(&ring) && !ring.bytes);
}
int main(int argc,char **argv) {
    hls_wrap();
    assert(plex_ring_allocate(&ring,PLEX_STREAM_CAP,PLEX_STREAM_CAP));
    assert(argc==3 || argc==6 || argc==8 || argc==9);
    PlexPlayPlan plan={.mode=PLEX_PLAN_VIDEO,.audio=PLEX_CODEC_AAC,.width=864,.height=480,.fps=30,.channels=2};
    FILE *f=fopen(argv[1],"rb");
    assert(f);
    size_t size=fread(prefix,1,sizeof prefix,f);
    fclose(f);
    assert(plex_ts_compatible(prefix,100,&plan)==0);
    assert(plex_ts_compatible(prefix,size,&plan)==1);
    // Transport may start with video payload from before the first IDR.
    // Keep PAT/PMT and delay initialization beyond the old 4 KiB scan.
    size_t video_packet=0;
    for(size_t i=0;i+188<=size;i+=188) {
        const unsigned char *p=prefix+i;
        const unsigned off=(p[3]&0x20)?5+p[4]:4;
        if((p[1]&0x40) && (p[3]&0x10) && off+4<=188 &&
           !p[off] && !p[off+1] && p[off+2]==1 && (p[off+3]&0xf0)==0xe0) {
            video_packet=i;
            break;
        }
    }
    const size_t lead=188*32;
    assert(video_packet && size+lead<=sizeof prefix);
    memmove(prefix+video_packet+lead,prefix+video_packet,size-video_packet);
    const unsigned char *original=prefix+video_packet+lead;
    for(size_t i=video_packet;i<video_packet+lead;i+=188) {
        memset(prefix+i,0xff,188);
        prefix[i]=0x47;
        prefix[i+1]=original[1]&31;
        prefix[i+2]=original[2];
        prefix[i+3]=0x10;
    }
    assert(plex_ts_compatible(prefix,video_packet+lead,&plan)==0);
    assert(plex_ts_compatible(prefix,size+lead,&plan)==1);
    memmove(prefix+video_packet,prefix+video_packet+lead,size-video_packet);
    PlexTsAudio observation={0};
    assert(plex_ts_inspect(prefix,size,&plan,&observation)==1 && observation.has_video_pts);
    assert(observation.probe_flags==(PLEX_TS_TABLES|PLEX_TS_SPS|PLEX_TS_PPS|PLEX_TS_PICTURE|PLEX_TS_AUDIO));
    if(getenv("MAGNOLIA_NONZERO_TS_FIXTURE")) assert(observation.video_pts_us==1400000);
    // Test the ADTS startup header separately from the decoder. Configuration
    // code 7 describes eight channels even though the fixture samples are stereo.
    unsigned headers=0;
    for(size_t i=0;i+188<=size;i+=188) {
        unsigned char *p=prefix+i;
        if(!(p[1]&0x40) || !(p[3]&0x10)) continue;
        const unsigned off=(p[3]&0x20)?5+p[4]:4;
        if(off+9>=188 || p[off] || p[off+1] || p[off+2]!=1 || (p[off+3]&0xe0)!=0xc0)
            continue;
        const unsigned data=off+9+p[off+8];
        if(data+4>188 || p[data]!=0xff || (p[data+1]&0xf6)!=0xf0) continue;
        p[data+2]|=1;
        p[data+3]|=0xc0;
        ++headers;
    }
    assert(headers);
    plan.channels=8;
    assert(plex_ts_inspect(prefix,size,&plan,&observation)==1 && observation.channels==8);
    // At a non-zero offset the first segment can contain predictive VCL
    // with an otherwise intact SPS/PPS. Keep an IDR requirement at zero.
    unsigned idrs=0;
    for(size_t i=video_packet;i+4<size;++i)
        if(!prefix[i] && !prefix[i+1] && prefix[i+2]==1 && (prefix[i+3]&31)==5) {
            prefix[i+3]=(prefix[i+3]&0xe0)|1;
            ++idrs;
        }
    assert(idrs && plex_ts_compatible(prefix,size,&plan)==0);
    plan.offset_ms=40000;
    assert(plex_ts_compatible(prefix,size,&plan)==1);
    plan.offset_ms=0;
    plan.channels=2;
    f=fopen(argv[2],"rb");
    assert(f);
    size=fread(prefix,1,sizeof prefix,f);
    fclose(f);
    assert(plex_ts_compatible(prefix,size,&plan)<0);
    if(argc>3) {
        PlexAudioCodec audio[]={PLEX_CODEC_AC3,PLEX_CODEC_EAC3,PLEX_CODEC_DTS,PLEX_CODEC_TRUEHD,PLEX_CODEC_MP3};
        for(int i=0;i<argc-3 && i<5;i++) {
            f=fopen(argv[3+i],"rb");
            assert(f);
            size=fread(prefix,1,sizeof prefix,f);
            fclose(f);
            plan.audio=audio[i];
            PlexTsAudio observation={0};
            plan.range_transport=(i==0);
            assert(plex_ts_inspect(prefix,size,&plan,&observation)==1 && observation.codec==audio[i]);
            if(i<=1) assert(observation.channels==2);
            plan.range_transport=0;
            if(plan.audio==PLEX_CODEC_TRUEHD) {
                assert(observation.lossless);
                plan.media_scheme=PLEX_MEDIA_HTTP;
                plan.copy_audio=1;
                assert(plex_hls_lossless_trial(&plan) && plex_ts_compatible(prefix,size,&plan)==1);
                unsigned changed=0;
                for(size_t j=0;j+5<=size;++j)
                    if(j%188<=183 && !memcmp(prefix+j,"\xf8\x72\x6f\xba",4)) {
                        prefix[j+4]|=0x10; // Make the major sync advertise 96 kHz.
                        ++changed;
                    }
                assert(changed && plex_ts_compatible(prefix,size,&plan)<0);
                f=fopen(argv[3+i],"rb");
                assert(f && fread(prefix,1,sizeof prefix,f)==size);
                fclose(f);
                // Leave the TrueHD PMT intact, but replace its PES
                // packets with null packets. No lossless data was delivered.
                unsigned removed=0;
                for(size_t j=0;j+188<=size;j+=188) {
                    const unsigned pid=((prefix[j+1]&31)<<8)|prefix[j+2];
                    if(pid!=257) continue;
                    prefix[j+1]=0x1f;
                    prefix[j+2]=0xff;
                    ++removed;
                }
                assert(removed && plex_ts_compatible(prefix,size,&plan)==0);
                plan.media_scheme=PLEX_MEDIA_HTTPS;
                plan.copy_audio=0;
            }
            if(plan.audio==PLEX_CODEC_DTS) {
                strcpy(plan.source_audio,"dtshd_ma");
                plan.media_scheme=PLEX_MEDIA_HTTP;
                plan.copy_audio=1;
                plan.source_audio_rate=48000;
                assert(plex_hls_lossless_trial(&plan) &&
                       plex_ts_inspect(prefix,size,&plan,&observation)==0 &&
                       !observation.lossless && observation.channels==2 &&
                       (observation.probe_flags&PLEX_TS_DTS_CORE_READY));
                // Remove the audio PID while keeping its PMT entry. Video alone
                // must never mark this as a playable core.
                for(size_t j=0;j+188<=size;j+=188) {
                    const unsigned pid=((prefix[j+1]&31)<<8)|prefix[j+2];
                    if(pid!=257) continue;
                    prefix[j+1]=0x1f;
                    prefix[j+2]=0xff;
                }
                assert(plex_ts_inspect(prefix,size,&plan,&observation)==0 &&
                       !(observation.probe_flags&PLEX_TS_DTS_CORE_READY));
                plan.media_scheme=PLEX_MEDIA_HTTPS;
                plan.copy_audio=0;
                plan.source_audio_rate=0;
                plan.source_audio[0]=0;
            }
            plan.audio=PLEX_CODEC_AAC;
            assert(plex_ts_compatible(prefix,size,&plan)<0);
        }
        if(argc==9) {
            f=fopen(argv[8],"rb");
            assert(f);
            size=fread(prefix,1,sizeof prefix,f);
            fclose(f);
            plan.audio=PLEX_CODEC_DTS;
            plan.channels=8;
            strcpy(plan.source_audio,"dtshd_ma");
            assert(plex_ts_compatible(prefix,size,&plan)==1);
            plan.audio=PLEX_CODEC_AAC;
            plan.channels=2;
            plan.source_audio[0]=0;
        }
    }
    memset(prefix,0,sizeof prefix);
    assert(plex_ts_compatible(prefix,sizeof prefix,&plan)<0);
    const char playlist[]="#EXTM3U\n";
    memcpy(prefix,playlist,sizeof playlist);
    assert(plex_ts_compatible(prefix,sizeof prefix,&plan)<0);

    for(size_t i=0;i<sizeof bytes;i++) bytes[i]=(unsigned char)i;
    /* Cross both the uint32 cursor wrap and the ring boundary, including a
       callback ending in a partial packet. */
    unsigned char bulk[3*PLEX_TS_PACKET];
    ring.read_pos=ring.write_pos=2*plex_ring_capacity(&ring)-128;
    assert(plex_ring_put(&ring,bytes,sizeof bulk-13)==sizeof bulk-13);
    assert(plex_ring_get_packets(&ring,bulk,3)==2 && !memcmp(bytes,bulk,2*PLEX_TS_PACKET));
    assert(!plex_ring_get_packets(&ring,bulk,3));
    assert(plex_ring_put(&ring,bytes+sizeof bulk-13,13)==13);
    assert(plex_ring_get_packets(&ring,bulk,3)==1 && !memcmp(bytes+2*PLEX_TS_PACKET,bulk,PLEX_TS_PACKET));
    assert(!plex_ring_size(&ring));
    if(getenv("MAGNOLIA_ADAPTER_BENCH")) {
        benchmark(1);
        benchmark(32);
        benchmark(32);
        benchmark(1);
    }
    ring.write_pos=ring.read_pos=2*plex_ring_capacity(&ring)-256;
    assert(plex_ring_put(&ring,bytes,sizeof bytes)==sizeof bytes);
    assert(plex_ring_size(&ring)==sizeof bytes && !plex_ring_put(&ring,bytes,1));
    unsigned char packet[188];
    for(size_t i=0;i+sizeof packet<=sizeof bytes;i+=sizeof packet) {
        assert(plex_ring_get(&ring,packet,sizeof packet));
        assert(!memcmp(packet,bytes+i,sizeof packet));
    }
    assert(!plex_ring_get(&ring,packet,sizeof packet));
    char path[512];
    const char id[]="11111111111111112222222222222222";
    assert(plex_plan_request(&plan,560,id,PLEX_STAGE_START,path,sizeof path));
    assert(strstr(path,"start.m3u8") && strstr(path,"%2F560") && strstr(path,"directPlay=0"));
    assert(!strstr(path,"Token") && !plex_plan_request(&plan,560,"bad/session",PLEX_STAGE_START,path,sizeof path));
    assert(plex_plan_request(&plan,560,id,PLEX_STAGE_DECISION,path,sizeof path) && strstr(path,"/decision?"));
    puts("Plex playback: H.264/AAC TS startup, unsupported media, packet boundaries and bounded ring passed");
    plex_ring_release(&ring);
}
