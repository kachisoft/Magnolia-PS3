// PGS segment demux + RLE bitmap decode. See subtitles_pgs.h for scope and
// provenance -- the segment layout, RLE codes and colour conversion here are
// cross-checked against ffmpeg's libavcodec/pgssubdec.c, not reconstructed
// from memory of a blog post.

#include "subtitles_pgs.h"
#include <string.h>
#include <stdlib.h>

#define PGS_TYPE_PDS 0x14
#define PGS_TYPE_ODS 0x15
#define PGS_TYPE_PCS 0x16
#define PGS_TYPE_WDS 0x17
#define PGS_TYPE_END 0x80

static pgs_log_fn s_log = NULL;
void pgs_set_log(pgs_log_fn fn) { s_log = fn; }
static void logf_(const char *msg) { if (s_log) s_log(msg); }

// ---- big-endian field reads (the wire format is BE regardless of host) ---
static uint32_t rb16(const uint8_t *p) { return ((uint32_t)p[0] << 8) | p[1]; }
static uint32_t rb24(const uint8_t *p) {
    return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
}
static uint32_t rb32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |  (uint32_t)p[3];
}

typedef struct {
    uint8_t  type;
    uint32_t pts_90k;
    uint32_t payload_off;
    uint32_t payload_len;
} PgsSeg;

// Reads the segment header at buf[off] into *seg and returns the offset of
// the segment following it, or off on end-of-buffer, truncation,
// or a bad "PG" magic (desync -- stop rather than scan byte-by-byte for a
// resync point, matching how the rest of this codebase treats a corrupt
// stream: stop cleanly, don't guess).
static uint32_t next_segment(const uint8_t *buf, int len, uint32_t off,
                             PgsSeg *seg) {
    const uint32_t L = (uint32_t)len;
    if (off > L || L-off < 13) return off;
    if (buf[off] != 'P' || buf[off + 1] != 'G') return off;
    seg->pts_90k     = rb32(buf + off + 2);
    seg->type        = buf[off + 10];
    seg->payload_len = rb16(buf + off + 11);
    seg->payload_off = off + 13;
    uint32_t next = seg->payload_off + seg->payload_len;
    if (next > L || next <= off) return off;
    return next;
}

uint32_t pgs_index_extend(const uint8_t *buf, int len, uint32_t from, PgsIndex *out) {
    if (!buf || len <= 0) return from;
    uint32_t off = from;
    while (off < (uint32_t)len && out->n < PGS_MAX_EPOCHS) {
        // a segment that is not all there yet (header or payload) is left for the next call, not half-read
        if (off + 13 > (uint32_t)len || buf[off] != 'P' || buf[off + 1] != 'G') break;
        if (off + 13 + rb16(buf + off + 11) > (uint32_t)len) break;
        PgsSeg seg;
        uint32_t next = next_segment(buf, len, off, &seg);
        if (next <= off) break;
        if (seg.type == PGS_TYPE_PCS && seg.payload_len >= 11) {
            uint8_t n_objects = buf[seg.payload_off + 10];
            PgsEpoch *e = &out->epoch[out->n++];
            e->start_ms   = seg.pts_90k / 90;
            e->pcs_offset = off;
            const uint8_t state=buf[seg.payload_off+7];
            e->resource_offset=(out->n==1 || (state&0xc0))?off:out->epoch[out->n-2].resource_offset;
            e->has_object = (n_objects > 0);
        }
        off = next;
    }
    if (out->n == PGS_MAX_EPOCHS)
        logf_("pgs: index full (PGS_MAX_EPOCHS) -- later cues dropped");
    return off;
}

int pgs_build_index(const uint8_t *buf, int len, PgsIndex *out) {
    out->n = 0;
    if (!buf || len <= 0) return 0;
    pgs_index_extend(buf, len, 0, out);
    return out->n;
}

int pgs_find_epoch(const PgsIndex *idx, uint32_t time_ms) {
    if (!idx || idx->n <= 0) return -1;
    int lo = 0, hi = idx->n - 1, best = -1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (idx->epoch[mid].start_ms <= time_ms) { best = mid; lo = mid + 1; }
        else hi = mid - 1;
    }
    return best;
}

// ---- YCbCr (BT.601 or BT.709, by height, matching pgssubdec) -> RGB ------
static void ycbcr_to_rgb(uint8_t y, uint8_t cb, uint8_t cr, bool hd,
                         uint8_t *r, uint8_t *g, uint8_t *b) {
    double Y = y, Cb = (double)cb - 128.0, Cr = (double)cr - 128.0;
    double R, G, B;
    if (hd) {   // BT.709 -- used above 576 lines, matching pgssubdec
        R = Y + 1.5748 * Cr;
        G = Y - 0.1873 * Cb - 0.4681 * Cr;
        B = Y + 1.8556 * Cb;
    } else {    // BT.601
        R = Y + 1.402 * Cr;
        G = Y - 0.344136 * Cb - 0.714136 * Cr;
        B = Y + 1.772 * Cb;
    }
    *r = (uint8_t)(R < 0 ? 0 : R > 255 ? 255 : R);
    *g = (uint8_t)(G < 0 ? 0 : G > 255 ? 255 : G);
    *b = (uint8_t)(B < 0 ? 0 : B > 255 ? 255 : B);
}

// Raw RLE payload for one object, reassembled across continuation ODS
// segments. Capped well above any real cropped-dialogue subtitle's
// compressed size; a bigger one is logged and the epoch is skipped rather
// than growing an unbounded heap allocation for a malformed/hostile stream.
#define PGS_MAX_RLE 262144

#define PGS_MAX_OBJECTS 8

typedef struct {
    uint32_t first;
    uint16_t id;
    int x,y,w,h,cx,cy,cw,ch;
    bool cropped;
} PgsObject;

// Composite straight alpha inside the subtitle's bounding rectangle.
static uint32_t over(uint32_t src,uint32_t dst) {
    unsigned sa=src>>24, da=dst>>24;
    if(!sa) return dst;
    if(sa==255 || !da) return src;
    unsigned back=da*(255-sa), front=sa*255, sum=front+back;
    uint32_t out=((sum+127)/255)<<24;
    for(unsigned shift=0;shift<24;shift+=8) {
        const unsigned a=(src>>shift)&255,b=(dst>>shift)&255;
        out|=((a*front+b*back+sum/2)/sum)<<shift;
    }
    return out;
}

static bool draw_object(const uint8_t *buf,int len,uint32_t end,const PgsObject *obj,
                        const uint32_t clut[256],uint32_t *dst,int stride) {
    static uint8_t rle[PGS_MAX_RLE];
    unsigned used=0,total=0;
    for(uint32_t pos=obj->first;pos<end;) {
        PgsSeg seg;
        uint32_t next=next_segment(buf,len,pos,&seg);
        if(next<=pos) return false;
        if(seg.type==PGS_TYPE_END) break;
        const uint8_t *p=buf+seg.payload_off;
        if(seg.type==PGS_TYPE_ODS && seg.payload_len>=4 && rb16(p)==obj->id) {
            unsigned header=4;
            if(pos==obj->first) {
                header=11;
                const unsigned declared=rb24(p+4);
                if(declared<=4 || declared-4>sizeof rle) return false;
                total=declared-4;
            } else if(p[3]&0x80) return false;
            const unsigned bytes=seg.payload_len-header;
            if(bytes>total-used) return false;
            memcpy(rle+used,p+header,bytes);
            used+=bytes;
            if(p[3]&0x40) break;
        }
        pos=next;
    }
    if(!total || used!=total) return false;
    int x=0,y=0;
    for(unsigned i=0;i<used && y<obj->h;) {
        unsigned color=rle[i++], run=1;
        if(!color) {
            if(i==used) return false;
            unsigned flags=rle[i++];
            run=flags&63;
            if(flags&64) {
                if(i==used) return false;
                run=(run<<8)|rle[i++];
            }
            if(flags&128) {
                if(i==used) return false;
                color=rle[i++];
            }
            if(!run) { ++y; x=0; continue; }
        }
        if(run>(unsigned)(obj->w-x)) return false;
        if(y>=obj->cy && y<obj->cy+obj->ch) {
            const int from=x>obj->cx?x:obj->cx;
            const int to=x+(int)run<obj->cx+obj->cw?x+(int)run:obj->cx+obj->cw;
            uint32_t *row=dst+(size_t)(y-obj->cy)*stride;
            for(int col=from;col<to;++col)
                row[col-obj->cx]=over(clut[color],row[col-obj->cx]);
        }
        x+=(int)run;
    }
    return y==obj->h || (y==obj->h-1 && x==obj->w);
}

bool pgs_decode_display(const uint8_t *buf,int len,uint32_t epoch,uint32_t pcs_offset,
                        uint32_t *rgba,int capacity,PgsBitmap *out) {
    memset(out,0,sizeof *out);
    PgsSeg pcs;
    if(!buf || len<=0 || epoch>pcs_offset || pcs_offset>=(uint32_t)len ||
       next_segment(buf,len,pcs_offset,&pcs)<=pcs_offset || pcs.type!=PGS_TYPE_PCS || pcs.payload_len<11)
        return false;
    const uint8_t *p=buf+pcs.payload_off;
    const int fw=rb16(p),fh=rb16(p+2),palette=p[9],count=p[10];
    if(!count) return false;
    if(count>PGS_MAX_OBJECTS || !fw || !fh) {
        logf_("pgs: unsupported display set geometry");
        return false;
    }
    PgsObject objects[PGS_MAX_OBJECTS]={0};
    uint32_t at=11;
    for(int i=0;i<count;++i) {
        PgsObject *obj=&objects[i];
        if(at+8>pcs.payload_len) return false;
        obj->first=UINT32_MAX;
        obj->id=rb16(p+at);
        obj->cropped=(p[at+3]&0x80)!=0;
        obj->x=rb16(p+at+4);
        obj->y=rb16(p+at+6);
        at+=8;
        if(obj->cropped) {
            if(at+8>pcs.payload_len) return false;
            obj->cx=rb16(p+at); obj->cy=rb16(p+at+2);
            obj->cw=rb16(p+at+4); obj->ch=rb16(p+at+6);
            at+=8;
        }
    }

    uint32_t clut[256]={0}, end=0;
    bool have_palette=false;
    for(uint32_t pos=epoch;pos<(uint32_t)len;) {
        PgsSeg seg;
        const uint32_t next=next_segment(buf,len,pos,&seg);
        if(next<=pos) break;
        if(pos>pcs_offset && seg.type==PGS_TYPE_PCS) break;
        if(pos>pcs_offset && seg.type==PGS_TYPE_END) { end=pos; break; }
        const uint8_t *data=buf+seg.payload_off;
        if(seg.type==PGS_TYPE_PDS && seg.payload_len>=2 && data[0]==palette) {
            for(unsigned j=2;j+5<=seg.payload_len;j+=5) {
                const uint8_t *entry=data+j;
                uint8_t r,g,b;
                ycbcr_to_rgb(entry[1],entry[3],entry[2],fh>576,&r,&g,&b);
                clut[entry[0]]=((uint32_t)entry[4]<<24)|((uint32_t)r<<16)|((uint32_t)g<<8)|b;
            }
            have_palette=true;
        }
        if(seg.type==PGS_TYPE_ODS && seg.payload_len>=11 && (data[3]&0x80)) {
            for(int i=0;i<count;++i) {
                PgsObject *obj=&objects[i];
                if(obj->id!=rb16(data)) continue;
                obj->first=pos;
                obj->w=rb16(data+7); obj->h=rb16(data+9);
            }
        }
        pos=next;
    }
    if(!end || !have_palette) { logf_("pgs: incomplete display set or missing palette"); return false; }
    int x0=fw,y0=fh,x1=0,y1=0;
    for(int i=0;i<count;++i) {
        PgsObject *obj=&objects[i];
        if(!obj->cropped) { obj->cw=obj->w; obj->ch=obj->h; }
        if(obj->first==UINT32_MAX || !obj->cw || !obj->ch || obj->cx+obj->cw>obj->w ||
           obj->cy+obj->ch>obj->h || obj->x+obj->cw>fw || obj->y+obj->ch>fh) {
            logf_("pgs: unavailable object or invalid bounds");
            return false;
        }
        if(obj->x<x0) x0=obj->x;
        if(obj->y<y0) y0=obj->y;
        if(obj->x+obj->cw>x1) x1=obj->x+obj->cw;
        if(obj->y+obj->ch>y1) y1=obj->y+obj->ch;
    }
    const int w=x1-x0,h=y1-y0;
    if(w>1920 || h>1080 || (int64_t)w*h>PGS_MAX_W*PGS_MAX_H) {
        logf_("pgs: displayed area exceeds bitmap limit");
        return false;
    }
    if(!rgba || w*h>capacity) { out->width=w; out->height=h; return false; }
    memset(rgba,0,(size_t)w*h*sizeof *rgba);
    for(int i=0;i<count;++i) {
        const PgsObject *obj=&objects[i];
        if(!draw_object(buf,len,end,obj,clut,rgba+(size_t)(obj->y-y0)*w+obj->x-x0,w)) {
            logf_("pgs: incomplete or malformed object RLE");
            return false;
        }
    }
    out->x=x0; out->y=y0;
    out->width=w; out->height=h;
    out->frame_w=fw; out->frame_h=fh;
    out->rgba=rgba;
    return true;
}

bool pgs_decode_epoch(const uint8_t *buf,int len,uint32_t pcs_offset,
                      uint32_t *rgba,int capacity,PgsBitmap *out) {
    return pgs_decode_display(buf,len,pcs_offset,pcs_offset,rgba,capacity,out);
}
