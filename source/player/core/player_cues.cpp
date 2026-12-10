// Playback overlay shared by local and Plex subtitles.
#ifndef MAGNOLIA_CUE_HOST_TEST

#include <stdio.h>
#include <stdlib.h>
#include <rsx/rsx.h>
#include "player_rsx.h"

#include <ppu-types.h>

#include "player_internal.h"
#include "audio.h"
#include "native_audio.h"
#include "plex_playback_worker.h"
#include "plex_settings.h"
#include "player_hud.h"
#include "timing.h"
#include "magnolia_log.h"
#include "video.h"
#include "rsxutil.h"
#include "ui.h"          // drawTTF
#include "ui_visuals.h" // ttf_text_width
#include "subtitles.h"
#include "subfont.h"
#include "subcolor.h"
#include "rtl_text.h"    // right-to-left subtitle lines
#include "line_break.h"
#include <string.h>

#endif
// Longest single rendered line. Cues are capped well below this in
// subtitles.cpp; this is only the on-stack row buffer.
#define SUB_ROW_MAX 208

static u32 *cue_texture;
static size_t cue_capacity;
static u32 cue_offset;
static bool text_cached;
static unsigned bitmap_revision;

void player_release_cue_texture() {
    if(cue_texture) {
        rsxSync();
        rsxFree(cue_texture);
    }
    cue_texture=nullptr;
    cue_capacity=0;
    text_cached=false;
    bitmap_revision=0;
}

static bool upload_cue(const u32 *pixels,size_t count) {
    if(cue_texture) rsxSync();
    if(count>cue_capacity) {
        if(cue_texture) rsxFree(cue_texture);
        cue_texture=(u32 *)rsxMemalign(128,count*sizeof(u32));
        cue_capacity=cue_texture?count:0;
        if(!cue_texture) return false;
        rsxAddressToOffset(cue_texture,&cue_offset);
    }
    memcpy(cue_texture,pixels,count*sizeof(u32));
    #ifdef __PPU__
    __asm__ __volatile__("sync" ::: "memory");
#endif
    return true;
}

struct SubtitleFontWidth {
    int pixels, face;
};

static int subtitle_width(const char *glyph,void *arg) {
    const auto &font=*static_cast<const SubtitleFontWidth *>(arg);
    return ttf_text_width_face(glyph,(float)font.pixels,font.face);
}

static bool cues_suppressed;
void player_suppress_cues(bool suppress) { cues_suppressed=suppress; }

static void log_subtitle_timing(PlayerState &ps,int64_t lookup,int delay,
                                bool visible,SubtitleCueSpan span) {
    if(!ps.plex_cue_source && !ps.plex_log_source) return;
    const auto &clock=ps.plex_cue_timing;
    const int backend=native_audio_raw()?(native_audio_core()?2:1):native_audio_encoded()?3:0;
    const bool context=ps.plex_log_source!=ps.plex_cue_source || ps.plex_log_backend!=backend ||
        ps.plex_log_origin_valid!=clock.origin_valid;
    const bool cue=ps.plex_log_active!=visible || (visible &&
        (ps.plex_log_cue_start!=span.start_ms || ps.plex_log_cue_end!=span.end_ms));
    if(!context && !cue && ps.plex_log_delay==delay) return;
    const uint64_t now=timing_get_us();
    if(!context && now<ps.plex_log_next_us) return;
    if(context) {
        magnolia_event(MAG_SUB_CONTEXT,ps.plex_cue_source,ps.plex_cue_route,backend);
        magnolia_event(MAG_SUB_ORIGIN,clock.origin_valid?(int)(clock.origin_us/1000):-1,
                      (int)(ps.plex_part_start_us/1000),(int)(clock.seek_us/1000));
    }
    magnolia_event(MAG_SUB_TIMING,clock.display_valid?(int)(clock.last_video_us/1000):-1,
                  (int)lookup,delay*SUBTITLE_STEP_MS);
    if(cue || context) {
        const auto start=visible?span.start_ms:ps.plex_log_cue_start;
        const auto end=visible?span.end_ms:ps.plex_log_cue_end;
        magnolia_event(MAG_SUB_CUE,visible,(int)start,end==UINT32_MAX?-1:(int)end);
    }
    ps.plex_log_source=ps.plex_cue_source;
    ps.plex_log_backend=backend;
    ps.plex_log_origin_valid=clock.origin_valid;
    ps.plex_log_delay=delay;
    ps.plex_log_active=visible;
    ps.plex_log_cue_start=span.start_ms;
    ps.plex_log_cue_end=span.end_ms;
    ps.plex_log_next_us=now+1500000;
}

void player_draw_cues(PlayerState *ps) {
    // Subtitles.  Drawn BEFORE the HUD and outside its visibility gate: the
    // seek bar comes and goes, subtitles must not.  They also use the clock
    // WITHOUT the seek preview offset that the HUD applies below -- while a
    // seek is armed the bar should show where you are going, but the words on
    // screen still belong to the frame actually being displayed.
    const bool plex_subs=plex_play_active();
    const int delay=plex_subs?plex_settings.subtitle_delay:0;
    s64 subtitle_ms=-1;
    if(plex_subs) {
        if(ps->frame_count>0 && ps->plex_cue_timing.observe(s_vid_picture_pts[s_vid_disp_idx]))
            subtitle_ms=ps->plex_cue_timing.lookup_ms(delay);
    } else subtitle_ms=(ps->play_base_us+audio_get_clock_us())/1000;
    const bool render=!cues_suppressed && subs_active() && ps->frame_count>0 && subtitle_ms>=0;
    SubtitleCueSpan span={};
    bool visible=false;
    auto note_cue=[&](int kind) {
        visible=true;
        if(plex_subs && !ps->plex_cue_drawn) {
            ps->plex_cue_drawn=true;
            magnolia_event(MAG_SUBTITLE,kind,(int)subtitle_ms);
        }
    };
    if(render && subs_is_pgs()) {
        const u64 now_ms = (u64)subtitle_ms;
        const PgsBitmap *bmp = subs_pgs_at(now_ms,&span);
        if (bmp && bmp->rgba && bmp->frame_w > 0 && bmp->frame_h > 0) {
            note_cue(4);
            if(plex_subs) {
                int vx,vy,vw,vh;
                vid_gpu_picture_bounds(vx,vy,vw,vh);
                const int x=vx+(int)((s64)bmp->x*vw/bmp->frame_w);
                const int y=vy+(int)((s64)bmp->y*vh/bmp->frame_h);
                const int w=(int)((s64)bmp->width*vw/bmp->frame_w);
                const int h=(int)((s64)bmp->height*vh/bmp->frame_h);
                const int size=100+(plex_settings.subtitle_size-1)*15;
                const int sw=w*size/100, sh=h*size/100;
                if(bitmap_revision!=bmp->revision || text_cached) {
                    text_cached=false;
                    bitmap_revision=upload_cue(bmp->rgba,(size_t)bmp->width*bmp->height)?bmp->revision:0;
                }
                if(bitmap_revision) rsx_draw_overlay_quad(cue_offset,bmp->width,bmp->height,
                    x+(w-sw)/2,y+h-sh,sw>0?sw:1,sh>0?sh:1);
                else {
                    rsxSync();
                    drawBitmapScaledAlpha(bmp->rgba,bmp->width,bmp->height,
                        x+(w-sw)/2,y+h-sh,sw>0?sw:1,sh>0?sh:1);
                }
            } else {
                const u32 x=(u32)((s64)bmp->x*display_width/bmp->frame_w);
                const u32 y=(u32)((s64)bmp->y*display_height/bmp->frame_h);
                rsxSync();
                drawBitmapRectAlpha(bmp->rgba,(u32)bmp->width,0,0,(u32)bmp->width,(u32)bmp->height,x,y);
            }
        } else if(plex_subs && !ps->plex_pgs_warned && subs_pgs_failed(now_ms)) {
            ps->plex_pgs_warned=true;
            hud_set_banner("PGS display set could not be decoded",nullptr,timing_get_us()+2500000);
        }
    } else if(render) {
        const u64 now_ms = (u64)subtitle_ms;
        const char *line = subs_text_at(now_ms,&span);
        if (line && *line) {
            note_cue(3);
            // A line in a script no loaded face covers (Korean, Chinese, Hebrew,
            // Arabic) reads that face in, once; checked once per new line.
            {
                static u32 s_seen = 0;
                u32 h = 2166136261u;
                for (const char *q = line; *q; q++) h = (h ^ (u8)*q) * 16777619u;
                if (h != s_seen) { s_seen = h; ttf_need_text(line); }
            }
            // Bottom-centred, one line above the other, inside the title-safe
            // area so an overscanning CRT or plasma does not clip the text.
            // TYPEFACE AND WEIGHT.
            //
            // The fonts people associate with subtitles -- Arial, Helvetica,
            // Netflix Sans, Tiresias -- are all proprietary and cannot ship in
            // a GPLv3 package. Open Sans, already bundled here for the UI, is
            // the open face closest to them: a humanist sans with a large
            // x-height and open apertures, which is what actually drives
            // legibility at a distance.
            //
            // Weight matters more than which humanist sans it is, and every
            // broadcaster and streaming service sets subtitles semibold or
            // bolder. The bold face is already loaded, so this costs nothing
            // and is the single biggest readability win available.
            const int W  = (int)display_width;
            const int base=(display_height*32+360)/720;
            const int px=plex_subs?base*(100+35*plex_settings.subtitle_size)/100:base;
            const int lh = px + 8;
            // Fill, outline and outline weight all come from the chosen
            // look -- they are not independent. A pale fill needs a heavier
            // outline than a saturated one to hold its edge, and a
            // translucent fill needs a thin one or the outline ends up more
            // solid than the letters it surrounds. See subcolor.h.
            const u32 fill    = plex_subs?0x00ffffff:subcolor_fill();
            const u32 outline = plex_subs?0:subcolor_outline();
            const int ow      = subcolor_outline_px(display_height);
            static char previous[SUB_ROW_MAX*2], rows[8][SUB_ROW_MAX];
            static int nlines, previous_width, previous_face, previous_px;
            const int face=subfont_face();
            const int width=(int)uis_safe_w()-UIS_W(40);
            if(!text_cached || !plex_subs || strcmp(previous,line) || previous_width!=width || previous_face!=face || previous_px!=px) {
                text_cached=false;
                snprintf(previous,sizeof previous,"%s",line);
                previous_width=width; previous_face=face; previous_px=px;
                SubtitleFontWidth font={px,face};
                nlines=0;
                const char *p=line;
                while(*p && nlines<8) {
                    while(*p==' ') ++p;
                    if(!*p) break;
                    const char *newline=strchr(p,'\n');
                    int fit=lb_fit(p,width,SUB_ROW_MAX-1,subtitle_width,&font);
                    if(newline && newline-p<fit) fit=(int)(newline-p);
                    memcpy(rows[nlines],p,fit);
                    rows[nlines++][fit]=0;
                    p+=fit;
                    if(*p=='\n') ++p;
                }
            }
            const int margin=overscan_y()>(int)display_height/12?overscan_y():(int)display_height/12;
            int y=(int)display_height-margin-nlines*lh;
            if(plex_subs && hud_is_visible()) y-=UIS_H(105);
            if(y<overscan_y()) y=overscan_y();

            const int height=nlines*lh+2*ow;
            const int top=y-ow;
            u32 *stage=nullptr;
            if(plex_subs && !text_cached && height>0)
                stage=(u32 *)calloc((size_t)W*height,sizeof(u32));
            if(stage) { cpu_rt_begin(stage,W,height); y=ow; }
            else if(!text_cached) rsxSync();
            if(!text_cached) for(int i=0;i<nlines;++i) {
                const char *row=rows[i];

                // Hebrew, Arabic, Persian: shaped and put in the order it is drawn.
                char vis[SUB_ROW_MAX * 2];
                const char *draw = rtl_visual_line(row, vis, (int)sizeof vis) ? vis : row;

                const int tw   = ttf_text_width_face(draw, (float)px, face);
                const int x  = (W - tw) / 2;
                // Outline in every direction.  Film subtitles sit over
                // whatever happens to be on screen, and white on a bright
                // scene is unreadable without one; offset draws cost far less
                // than a shadow texture and need no extra GPU state. The
                // glyph cache means the repeats are cheap -- each glyph is
                // rasterized once and blitted nine times.
                for (int dy = -ow; dy <= ow; dy++)
                    for (int dx = -ow; dx <= ow; dx++)
                        if (dx || dy)
                            drawTTF_face((u32)(x + dx), (u32)(y + dy), draw,
                                         (float)px, outline, face);
                drawTTF_face((u32)x, (u32)y, draw, (float)px, fill, face);

                y += lh;
            }
            if(stage) {
                cpu_rt_end();
                bitmap_revision=0;
                text_cached=upload_cue(stage,(size_t)W*height);
                if(!text_cached) {
                    rsxSync();
                    drawBitmapScaledAlpha(stage,W,height,0,top,W,height);
                }
                free(stage);
            }
            if(text_cached) rsx_draw_overlay_quad(cue_offset,W,height,0,top,W,height);
        }
    }
    if(plex_subs) log_subtitle_timing(*ps,subtitle_ms,delay,visible,span);
}
