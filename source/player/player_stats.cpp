// Player stats — live playback instrumentation.  Public surface: player_stats.h.
//
// The whole file is compiled out when ENABLE_PLAYER_STATS is 0; the header
// turns every hook into an inline no-op, so no call site needs an #if.

#include "player_stats.h"

#if ENABLE_PLAYER_STATS

#include <stdio.h>
#include <string.h>
#include <malloc.h>
#include <math.h>

#include <ppu-types.h>
#include <rsx/rsx.h>
#include <rsx/gcm_sys.h>

#include "adec.h"        // PCM_RING_HIGHWATER, adec_get_codec/adec_output_channels
#include "adec_dts.h"    // adec_dts_saw_extension() — "dts" vs "dts-hd" tag
#include "adec_eac3.h"
#include "plex_playback_worker.h"
#include "core/plex_playback_diag.h"
#include "player_internal.h"
#include "video.h"
#include "ts_demux.h"
#include "audio.h"       // audio_output_channels — mixer buffer width
#include "audio_out.h"
#include "native_audio.h"
#include "magnolia_log.h"
#include "meminfo.h"     // meminfo_get
#include "player_rsx.h"  // rsx_draw_overlay_quad
#include "rsxutil.h"     // display_width / display_height
#include "statsovl.h"    // runtime on/off
#include "timing.h"      // timing_get_us, timing_vblank_period_us, avsync_*
#include "overscan.h"
#include "plog.h"
#include "ui.h"          // cpu_rt_begin/end, drawTTF, drawRect, ttf_text_width
#include "ui_visuals.h"  // XMB_* palette

// =========================================================================
//  Sample window sizing
// =========================================================================
//  The reference implementation this borrows its math from (VshFpsCounter)
//  keeps a session-wide histogram that never resets.  That is right for a
//  5-minute game benchmark and wrong here: our sessions are 2-hour movies.
//  With an unbounded pool a single hitch during startup buffering pins the
//  1% low for the rest of the film, and by the 90-minute mark no amount of
//  real stuttering can move the number — the metric stops reporting on the
//  present and starts reporting on ancient history.
//
//  So the histogram is a SLIDING WINDOW over the last STAT_WINDOW presented
//  frames, kept exact by decrementing the outgoing sample's bin as the new
//  one is added.  Fixed memory, O(1) per frame, no growth over a long movie.
//
//  STAT_WINDOW = 8192 presented frames.  At 24fps that is ~5.7 minutes —
//  long enough that the tails are meaningful (81 samples in the 1% tail, 8
//  in the 0.1% tail) and short enough that the reading still describes the
//  scene you are watching.  Smaller windows starve the 0.1% low: at 4096 it
//  is the 4th-worst frame, which is noise.
//
//  Bin width is 250us, NOT the reference's 1ms.  That project measures games
//  whose frame times sprawl across 16-50ms, where 1ms bins are fine.  Ours
//  sit on two tight spikes (16.68ms vblank, 41.71ms at 24fps), and 1ms bins
//  would quantise the 1% low to +/-0.6fps at 24fps — coarser than the effect
//  being hunted.  256 bins x 250us covers 0-63.75ms; bin 255 is the overflow
//  catch-all for anything slower.
#define STAT_WINDOW   8192
#define STAT_BINS     256
#define STAT_BIN_US   250
#define STAT_OVERFLOW (STAT_BINS - 1)

// Overlay recompose interval.  The numbers do not need to update at 60Hz to
// be readable, and a recompose costs a full text layout pass.
#define STAT_REFRESH_US 250000ULL

// Two columns keep the full panel inside CRT safe areas at a readable scale.
// Linear RSX texture pitch must remain a multiple of 64 bytes.
#define OVL_W 576
#define OVL_H 288

// =========================================================================
//  State
// =========================================================================
// Written by the vblank handler (RSX interrupt context) and read by the
// display thread — volatile so neither side caches them in a register.  The
// handler only ever INCREMENTS these; nothing clears them behind its back,
// so a reader can never observe a torn or rewound value.  64-bit loads and
// stores are single instructions on the Cell PPU, so no tearing there either.
static volatile u64 s_vblanks       = 0;
static volatile u64 s_vb_last_us    = 0;
static volatile u32 s_missed_vsync  = 0;
static volatile u32 s_fifo_samples  = 0;
static volatile u32 s_fifo_busy     = 0;
static u64          s_vb_nominal_us = 16683;   // refreshed on reset

// The RSX control register block.  gcmGetControlRegister() is resolved ONCE
// on the display thread and cached; the vblank handler only dereferences the
// pointer, never calls into libgcm.
static gcmControlRegister *s_ctrl = NULL;

// Display-thread only (presented-frame cadence).
static u64 s_ft_last_us   = 0;
static u64 s_ft_ema_us    = 0;
static u64 s_vb_base      = 0;    // hardware vblank count at session start
static u64 s_vb_at_frame  = 0;    // hardware vblank count at the previous frame
static u32 s_frames_shown = 0;
static u32 s_hold2 = 0, s_hold3 = 0, s_hold_other = 0, s_long_holds = 0;

// Sliding sample window + its histogram.
static u32 s_win_ft_us[STAT_WINDOW];
static u32 s_hist[STAT_BINS];
static int s_win_head  = 0;
static int s_win_count = 0;

static constexpr unsigned RAM_LOW_KIB=20*1024;
static PlexRangeRate range_rate;

// Audio thread.
static volatile u32 s_audio_blocks  = 0;
static volatile u32 s_audio_starves = 0;
static unsigned video_submitted, video_decoded, video_dropped, video_rejected;
static unsigned last_input_bytes;
static unsigned plex_rebuffers;
static u64 last_input_sample, last_decode_busy;
static unsigned last_blocked, last_empty, last_starves, last_late;
static unsigned delta_blocked, delta_empty, delta_starves, delta_late;
static double input_mbps, audio_cpu;
static volatile u32 s_pcm_avail     = 0;
static volatile u32 s_dma_ahead     = 0;
static volatile u32 s_dma_total     = 0;
// Per-channel output peak, 1/32768 units, peak-hold with decay so a 5.3 ms
// DMA block does not flicker in a 250 ms recompose.  Slot order is the PS3
// CellAudio one: 0=FL 1=FR 2=FC 3=LFE 4=SL 5=SR 6=BL 7=BR.
static volatile u32 s_ch_peak[8]    = {0,0,0,0,0,0,0,0};
static volatile int s_ch_count      = 0;

// Overlay buffers.
static u32 *s_ovl_stage   = NULL;
static u32 *s_ovl_tex     = NULL;
static u32  s_ovl_tex_off = 0;
static u64  s_ovl_next_us = 0;

static inline int bin_of(u32 ft_us) {
    u32 b = ft_us / STAT_BIN_US;
    return (b >= STAT_OVERFLOW) ? STAT_OVERFLOW : (int)b;
}

// =========================================================================
//  Hooks
// =========================================================================

void player_stats_reset(void) {
    s_vblanks = 0; s_vb_last_us = 0; s_missed_vsync = 0;
    s_fifo_samples = 0; s_fifo_busy = 0;
    s_ft_last_us = 0; s_ft_ema_us = 0;
    s_vb_base = gcmGetVBlankCount();
    s_vb_at_frame = s_vb_base;
    s_frames_shown = 0;
    s_hold2 = s_hold3 = s_hold_other = s_long_holds = 0;
    s_win_head = 0; s_win_count = 0;
    memset(s_hist, 0, sizeof(s_hist));
    s_audio_blocks = s_audio_starves = 0;
    video_submitted=video_decoded=video_dropped=video_rejected=0;
    last_input_bytes=0;
    plex_rebuffers=0;
    last_input_sample=last_decode_busy=0;
    last_blocked=last_empty=last_starves=last_late=0;
    delta_blocked=delta_empty=delta_starves=delta_late=0;
    input_mbps=audio_cpu=0;
    s_pcm_avail = s_dma_ahead = s_dma_total = 0;
    for (int i = 0; i < 8; i++) s_ch_peak[i] = 0;
    s_ch_count = 0;
    range_rate={};
    s_ovl_next_us = 0;

    s_vb_nominal_us = (u64)timing_vblank_period_us();
    s_ctrl = gcmGetControlRegister();
}

void player_stats_on_video_submit(bool accepted) {
    __atomic_add_fetch(accepted?&video_submitted:&video_rejected,1,__ATOMIC_RELAXED);
}
void player_stats_on_video_decoded() { __atomic_add_fetch(&video_decoded,1,__ATOMIC_RELAXED); }
void player_stats_on_video_drop() { __atomic_add_fetch(&video_dropped,1,__ATOMIC_RELAXED); }
void player_stats_on_plex_rebuffer() { ++plex_rebuffers; }
void player_stats_range_position(u64 cursor,u64 media_ms,bool playing) {
    range_rate.sample(cursor,media_ms,playing);
}

void player_stats_sample_audio_output(void) {
    const auto o=audio_out_observe_primary();
    magnolia_event(MAG_AUDIO_OUTPUT,o.port_type,o.device_count,s_audio_ok?audio_output_channels():0);
    magnolia_event(MAG_AUDIO_CONFIG,o.configuration_valid?o.configuration.encoder:-1,
        o.state_valid?o.state.soundMode.type:-1,o.state_valid?o.state.soundMode.channel:-1);
    magnolia_event(MAG_AUDIO_CAPS,o.ac3,o.dts,o.eac3);
}

// RSX interrupt context.  Integer only — no floats, no allocation, no
// logging, no libgcm calls.  Everything expensive is deferred to the 250ms
// recompose on the display thread.
void player_stats_on_vblank(void) {
    u64 now  = timing_get_us();
    u64 prev = s_vb_last_us;
    s_vb_last_us = now;
    s_vblanks++;

    if (prev != 0 && s_vb_nominal_us != 0) {
        u64 d = now - prev;
        // A vblank interval at or past 1.5x nominal means the handler did not
        // run on one or more edges — the display pipeline stalled through
        // them.  Round to the nearest whole period and count the ones lost.
        if (d >= s_vb_nominal_us + s_vb_nominal_us / 2) {
            u32 periods = (u32)((d + s_vb_nominal_us / 2) / s_vb_nominal_us);
            if (periods > 1) s_missed_vsync += periods - 1;
        }
    }

    // RSX command-buffer occupancy.  get == put means the GPU has drained
    // everything the CPU queued; get != put means work is still outstanding.
    // Sampling that once per vblank gives the fraction of vblanks that ended
    // with the FIFO non-empty.
    //
    // This is FIFO BACKLOG, not true GPU utilisation.  The RSX exposes no
    // busy counter to a PSL1GHT process — there is no equivalent of a
    // performance-monitor read — so a real "GPU busy %" is not obtainable
    // here.  Reported and labelled as what it actually measures; the overlay
    // prints "fifo", not "gpu".
    {
        gcmControlRegister *c = s_ctrl;
        if (c != NULL) {
            s_fifo_samples++;
            if (c->get != c->put) s_fifo_busy++;
        }
    }
}

// Display thread — called when a decoded frame is actually presented.
void player_stats_on_frame_shown(void) {
    u64 now = timing_get_us();

    // Vblanks this frame was held.  Taken from the HARDWARE counter
    // (gcmGetVBlankCount, safe to call off the display thread) rather than
    // the handler's own tally: if handler dispatch is ever delayed or an edge
    // is skipped, the hardware count is still exact, and the cadence figures
    // below are the whole point of this metric.  Diffed rather than cleared —
    // a vblank landing between a read and a clear would lose a count.
    u64 vc   = gcmGetVBlankCount();
    u32 held = (u32)(vc - s_vb_at_frame);
    s_vb_at_frame = vc;

    if (s_ft_last_us != 0) {
        u32 ft_us = (u32)(now - s_ft_last_us);

        // Sliding window: when full, the head slot holds the oldest sample,
        // so drop it from the histogram before overwriting.
        if (s_win_count == STAT_WINDOW)
            s_hist[bin_of(s_win_ft_us[s_win_head])]--;
        s_win_ft_us[s_win_head] = ft_us;
        s_hist[bin_of(ft_us)]++;
        s_win_head = (s_win_head + 1) & (STAT_WINDOW - 1);
        if (s_win_count < STAT_WINDOW) s_win_count++;

        // Integer EMA, same 9:1 weighting timing.cpp uses for the A/V diff.
        s_ft_ema_us = (s_ft_ema_us == 0) ? ft_us : (s_ft_ema_us * 9 + ft_us) / 10;

        // 2:3 pulldown cadence.  24fps on a 59.94Hz panel must alternate
        // 3,2,3,2,... — anything else is the pulldown failing to hold.
        if      (held == 2) s_hold2++;
        else if (held == 3) s_hold3++;
        else if (held != 0) {
            s_hold_other++;
            if (held > 3) s_long_holds++;
        }
    }

    s_ft_last_us = now;
    s_frames_shown++;

    // Keep the handler's nominal period current.  timing_init() only learns
    // the real display refresh once fps detection runs, which is AFTER
    // player_stats_reset() — on a 50Hz PAL set the cached 59.94Hz default
    // would otherwise skew the missed-vsync threshold for the whole session.
    // A 64-bit store is a single instruction here, so the handler can never
    // read a half-updated value.
    s_vb_nominal_us = (u64)timing_vblank_period_us();
}

// Audio thread — one call per DMA block written.
void player_stats_on_audio_write(int pcm_avail_pairs, int dma_ahead,
                                 int dma_total, bool starved) {
    s_audio_blocks++;
    if (starved) s_audio_starves++;
    s_pcm_avail = (u32)(pcm_avail_pairs < 0 ? 0 : pcm_avail_pairs);
    s_dma_ahead = (u32)(dma_ahead < 0 ? 0 : dma_ahead);
    s_dma_total = (u32)(dma_total < 0 ? 0 : dma_total);
}

// Audio thread — per-channel peak of the block just DMA'd.
void player_stats_on_audio_levels(const int *peaks, int count) {
    if (!peaks) return;
    if (count < 0) count = 0;
    if (count > 8) count = 8;
    s_ch_count = count;
    for (int c = 0; c < count; c++) {
        u32 pk  = (u32)(peaks[c] < 0 ? 0 : peaks[c]);
        u32 cur = s_ch_peak[c];
        // Rise instantly, fall ~3%/block (~0.2 s to decay a full-scale peak
        // to the noise floor) so a dialogue line stays visible long enough
        // to read off the overlay.
        s_ch_peak[c] = (pk > cur) ? pk : (cur - (cur >> 5));
    }
}

// =========================================================================
//  Aggregation (display thread, once per recompose)
// =========================================================================

void player_stats_get(PlayerStats *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));

    // Hardware truth for the count; s_vblanks (handler-observed) is only used
    // for the interval timing above.  A gap between the two would itself mean
    // the handler is missing edges.
    { u64 hw = gcmGetVBlankCount(); out->vblanks = (hw > s_vb_base) ? hw - s_vb_base : 0; }
    out->frames_shown = s_frames_shown;
    out->missed_vsync = s_missed_vsync;
    out->hold2        = s_hold2;
    out->hold3        = s_hold3;
    out->hold_other   = s_hold_other;
    out->long_holds   = s_long_holds;

    out->fps_ema  = (s_ft_ema_us > 0) ? 1000000.0f / (float)s_ft_ema_us : 0.0f;
    int count     = s_win_count;
    out->window_samples = (u32)count;

    if (count > 0) {
        // Single pass for mean / min / max / sum-of-squares.  Milliseconds
        // as double keeps the variance well-conditioned.
        double sum = 0.0, sum_sq = 0.0;
        u32 mn = 0xFFFFFFFFu, mx = 0;
        for (int i = 0; i < count; i++) {
            u32 v = s_win_ft_us[i];
            double ms = (double)v / 1000.0;
            sum    += ms;
            sum_sq += ms * ms;
            if (v < mn) mn = v;
            if (v > mx) mx = v;
        }
        double mean = sum / (double)count;
        out->ft_mean_ms = (float)mean;
        out->ft_min_ms  = (float)mn / 1000.0f;
        out->ft_max_ms  = (float)mx / 1000.0f;
        out->ft_cur_ms  = (float)s_win_ft_us[(s_win_head - 1 + STAT_WINDOW)
                                             & (STAT_WINDOW - 1)] / 1000.0f;

        double var = (sum_sq / (double)count) - (mean * mean);
        out->ft_stdev_ms = (var > 0.0) ? sqrtf((float)var) : 0.0f;

        // 1% / 0.1% lows: walk the histogram low-to-high until the cumulative
        // count crosses the percentile, giving the frame time that 99% (99.9%)
        // of the window beat.  The bin's UPPER edge is reported, so the fps is
        // the conservative reading.
        //
        // NOTE for 2:3 pulldown content: the presented-interval distribution
        // is bimodal BY DESIGN (33.4ms and 50.1ms alternating at 24fps), and
        // the 50ms frames are 40% of the window.  A healthy 24fps movie
        // therefore reads ~20fps here, and that is correct, not a fault.  The
        // signal is a reading BELOW that baseline; for a straight yes/no on
        // cadence, read hold2/hold3/hold_other instead.
        if (count >= 10) {
            u32 t99  = (u32)(((u64)99  * count + 99)  / 100);
            u32 t999 = (u32)(((u64)999 * count + 999) / 1000);
            u32 cum = 0;
            u32 p99_us = 0, p999_us = 0;
            for (int b = 0; b < STAT_BINS; b++) {
                cum += s_hist[b];
                if (!p99_us  && cum >= t99)  p99_us  = (u32)(b + 1) * STAT_BIN_US;
                if (!p999_us && cum >= t999) p999_us = (u32)(b + 1) * STAT_BIN_US;
                if (p99_us && p999_us) break;
            }
            out->fps_1_low  = p99_us  ? 1000000.0f / (float)p99_us  : 0.0f;
            out->fps_01_low = p999_us ? 1000000.0f / (float)p999_us : 0.0f;
        }
    }

    {
        u32 n = s_fifo_samples;
        out->rsx_fifo_busy_pct =
            n ? (100.0f * (float)s_fifo_busy / (float)n) : -1.0f;
    }

    playback_memory_read(&out->ram_avail_kb,&out->ram_min_avail_kb);

    out->audio_blocks  = s_audio_blocks;
    out->audio_starves = s_audio_starves;
    out->ch_count = s_ch_count;
    for (int i = 0; i < 8; i++) out->ch_peak[i] = s_ch_peak[i];
    out->pcm_ring_pct  = 100.0f * (float)s_pcm_avail / (float)PCM_RING_HIGHWATER;
    if (out->pcm_ring_pct > 999.0f) out->pcm_ring_pct = 999.0f;
    out->dma_ring_pct  = s_dma_total
        ? (100.0f * (float)s_dma_ahead / (float)s_dma_total) : 0.0f;

    // A/V delta is already tracked by timing.cpp's EMA — read it, do not
    // recompute it.  Duplicating that logic would give a second number that
    // drifts from the one actually steering avsync_biased_period().
    out->avsync_us     = avsync_get_smoothed_diff();
    out->avsync_locked = avsync_is_locked();
}

// =========================================================================
//  Overlay
// =========================================================================

void player_stats_overlay_alloc(void) {
    if (s_ovl_stage && s_ovl_tex) return;
    if (!statsovl_shown()) return;     // never shown: pay nothing

    u32 bytes = OVL_W * OVL_H * 4;
    if (!s_ovl_stage) s_ovl_stage = (u32*)memalign(128, bytes);
    if (!s_ovl_tex) {
        s_ovl_tex = (u32*)rsxMemalign(64, bytes);
        if (s_ovl_tex) rsxAddressToOffset(s_ovl_tex, &s_ovl_tex_off);
    }
    if (s_ovl_stage) memset(s_ovl_stage, 0, bytes);
    if (s_ovl_tex)   memset((void*)s_ovl_tex, 0, bytes);
    if (!s_ovl_stage || !s_ovl_tex) plog("stats_ovl: alloc FAILED");
    else                            plog("stats_ovl: buffers ready");
}

// Translucent backdrop written straight into the staging buffer.
static void ovl_dim(int rx, int ry, int rw, int rh, u8 alpha) {
    if (rx < 0 || ry < 0 || rx >= OVL_W || ry >= OVL_H) return;
    int x2 = (rx + rw > OVL_W) ? OVL_W : rx + rw;
    int y2 = (ry + rh > OVL_H) ? OVL_H : ry + rh;
    u32 px = ((u32)alpha << 24) | XMB_PANEL;
    for (int y = ry; y < y2; y++) {
        u32 *row = s_ovl_stage + y * OVL_W;
        for (int x = rx; x < x2; x++) row[x] = px;
    }
}

static constexpr int ST_PAD=10, ST_LINE=15;
static constexpr float ST_PX=13.0f;

static int peak_db(u32 peak) {
    return peak ? (int)fmaxf(-99.0f,20.0f*log10f(peak/32768.0f)) : -99;
}

static void stat_line(int x,int y,int room,const char *label,const char *value,u32 color) {
    constexpr int value_offset=70;
    const int label_width=ttf_text_width(label,ST_PX), width=ttf_text_width(value,ST_PX);
    const int value_room=room-value_offset;
    drawTTF(x,y,label,label_width>value_offset-6?ST_PX*(value_offset-6)/label_width:ST_PX,XMB_TEXT_FAINT);
    drawTTF(x+value_offset,y,value,width>value_room?ST_PX*value_room/width:ST_PX,color);
}

static void stats_compose(const PlayerStats *s) {
    cpu_rt_begin(s_ovl_stage, OVL_W, OVL_H);
    ovl_dim(0,0,OVL_W,OVL_H,190);
    drawRect(0,0,OVL_W,1,XMB_HAIRLINE);
    drawRect(0,OVL_H-1,OVL_W,1,XMB_HAIRLINE);
    drawRect(0,0,1,OVL_H,XMB_HAIRLINE);
    drawRect(OVL_W-1,0,1,OVL_H,XMB_HAIRLINE);
    drawRect(0,0,3,OVL_H,XMB_ACCENT);

    const auto metrics=plex_play_stats();
    const auto &net=metrics.transport;
    const u64 now=timing_get_us(), span=last_input_sample?now-last_input_sample:0;
    u64 busy=0;
    adec_decode_stats(&busy,nullptr);
    const unsigned late=__atomic_load_n(&video_dropped,__ATOMIC_RELAXED);
    if(!last_input_sample || span>=1000000) {
        if(span) {
            input_mbps=(double)(metrics.read_bytes-last_input_bytes)*8/span;
            audio_cpu=(double)(busy-last_decode_busy)*100/span;
            delta_blocked=(unsigned)((metrics.blocked_ms-last_blocked)*1000000ULL/span);
            delta_empty=(unsigned)((metrics.underruns-last_empty)*1000000ULL/span);
            delta_starves=(unsigned)((s->audio_starves-last_starves)*1000000ULL/span);
            delta_late=(unsigned)((late-last_late)*1000000ULL/span);
        }
        last_input_bytes=metrics.read_bytes;
        last_decode_busy=busy;
        last_input_sample=now;
        last_blocked=metrics.blocked_ms;
        last_empty=metrics.underruns;
        last_starves=s->audio_starves;
        last_late=late;
    }

    char v[112];
    snprintf(v,sizeof v,"PLAYER STATS   /   %s   /   %s",plex_plan_label(metrics.mode),
        metrics.range?"Ranges":"HLS");
    drawTTF(ST_PAD,ST_PAD,v,15.0f,XMB_WHITE,true);
    plex_plan_policy_label(metrics.media_scheme,metrics.media_ceiling_kbps,
        metrics.video_target_kbps,metrics.range,v,sizeof v);
    stat_line(ST_PAD,30,OVL_W-2*ST_PAD,"Media",v,XMB_TEXT);

    constexpr int first_y=50, column=OVL_W/2-2*ST_PAD;
    static_assert(first_y+15*ST_LINE<OVL_H,"Complete stats panel must fit");
    int left_y=first_y,right_y=first_y;
    auto left=[&](const char *name,u32 color=XMB_TEXT_DIM) {
        stat_line(ST_PAD,left_y,column,name,v,color);
        left_y+=ST_LINE;
    };
    auto right=[&](const char *name,u32 color=XMB_TEXT_DIM) {
        stat_line(OVL_W/2+ST_PAD,right_y,column,name,v,color);
        right_y+=ST_LINE;
    };

    const unsigned usable=plex_play_capacity();
    const auto reserve=metrics.range?PlexBufferStatus::range(net.range_capacity,net.range_target,net.range_coverage):
        PlexBufferStatus::hls(usable?PLEX_HLS_ALLOC:0,usable,metrics.buffered);
    const double consumed_mbps=metrics.range?range_rate.mbps:
        net.media_ms?(double)net.bytes*0.008/net.media_ms:0;
    snprintf(v,sizeof v,"%.0f MiB allocated",reserve.capacity/1048576.0);
    left(metrics.range?"Ranges cache":"HLS ring",XMB_TEXT);
    snprintf(v,sizeof v,"%.1f / %.1f MiB (%u%%)",reserve.available/1048576.0,
        reserve.target/1048576.0,reserve.percent());
    left(metrics.range?"Forward":"Readable",XMB_TEXT);
    if(consumed_mbps>0) {
        snprintf(v,sizeof v,"~%.1f s at %.1f Mb/s",reserve.seconds(consumed_mbps),consumed_mbps);
        left("Buffered est.");
    }
    if(metrics.range) {
        snprintf(v,sizeof v,"%u KiB / %u ms / %.1f Mb/s",net.range_last_bytes/1024,net.range_last_ms,
            net.range_last_ms?net.range_last_bytes*0.008/net.range_last_ms:0);
        left("Last Range");
        snprintf(v,sizeof v,"%.1f Mb/s avg / gap %u ms",net.payload_kbps/1000.0,net.request_gap_ms);
        left("Delivery");
        snprintf(v,sizeof v,"TTFB %u ms / new %u / sparse %u",net.first_body_ms,net.new_connections,net.range_sparse_requests);
        left("Requests");
        snprintf(v,sizeof v,"read %ums / mux %ums / dispatch %ums",net.read_wait_ms,net.remux_ms,net.dispatch_us/1000);
        left("Range wait");
        snprintf(v,sizeof v,"%u/%u KiB",metrics.buffered/1024,usable/1024);
        left("Remux");
    } else {
        snprintf(v,sizeof v,"%u/%u / %u KiB / %.1f s",net.active_segment,net.segment,net.bytes/1024,net.media_ms/1000.0);
        left("Last HLS");
        const unsigned unblocked=net.duration_ms>net.segment_sink_ms?net.duration_ms-net.segment_sink_ms:0;
        const unsigned useful=unblocked+net.request_gap_ms;
        snprintf(v,sizeof v,"%.2fx / total %u / sink %u ms",useful?(double)net.media_ms/useful:0,
            net.duration_ms,net.segment_sink_ms);
        left("Delivery");
        snprintf(v,sizeof v,"gap %u + body %u ms / new %u / err %u",
            net.request_gap_ms,net.first_body_ms,net.new_connections,net.failures);
        left("Requests");
    }
    PesStats video{},audio{};
    ts_pes_stats(&video,&audio);
    int packets;
    unsigned pcr_breaks;
    decode_ring_snapshot(&packets,&pcr_breaks);
    snprintf(v,sizeof v,"%d/%d KiB / PES %u/%u / PCR %u",packets*188/1024,
        decode_ring_cap()*188/1024,video.trunc_count,audio.trunc_count,pcr_breaks);
    left("Decode TS");
    snprintf(v,sizeof v,"%u total / +%u/s / %u holds",plex_play_session_underruns(),delta_empty,plex_rebuffers);
    left("Underruns");
    snprintf(v,sizeof v,"%.1f Mb/s / sink wait %u ms/s",input_mbps,delta_blocked);
    left("TS read");
    snprintf(v,sizeof v,"%uK req / %u>%uK / err %u",net.recv_requested_kib,
        net.recv_before_kib,net.recv_after_kib,net.recv_option_error);
    left("Socket RX");
    char current[24]="n/a",minimum[24]="n/a";
    if(s->ram_avail_kb!=UINT32_MAX)
        snprintf(current,sizeof current,"%.1f MiB",s->ram_avail_kb/1024.0);
    if(s->ram_min_avail_kb!=UINT32_MAX)
        snprintf(minimum,sizeof minimum,"%.1f MiB",s->ram_min_avail_kb/1024.0);
    snprintf(v,sizeof v,"%s / sampled min %s",current,minimum);
    left("LV2 free",s->ram_avail_kb<RAM_LOW_KIB?XMB_ACCENT:XMB_TEXT_DIM);
    if(const unsigned total=playback_memory_total_kib()) {
        snprintf(v,sizeof v,"%.1f MiB",total/1024.0);
        left("LV2 budget");
    }

    snprintf(v,sizeof v,"%s %dch > %s %dch (%s)",metrics.source_audio,metrics.source_channels,
        metrics.target_audio,metrics.target_channels,metrics.copy_audio?"copy":"PMS convert");
    right("Audio in",XMB_TEXT);
    const auto codec=adec_get_codec();
    const char *tag=codec!=ADEC_CODEC_DTS?adec_codec_name(codec):
        adec_dts_is_lossless()?"dts-ma":adec_dts_saw_extension()?"dts-hd":"dts";
    if(native_audio_raw()) snprintf(v,sizeof v,"%s / no local PCM decode",video_ts_audio_name());
    else snprintf(v,sizeof v,"%s / %dch / CPU %.0f%%",tag,adec_output_channels(),audio_cpu);
    right("Decode");
    if(s_audio_ok) {
        const auto output=native_audio_output_codec();
        const char *label=output==PLEX_CODEC_PCM?"PCM":plex_codec_label(plex_audio_name(output));
        const int channels=native_audio_output_channels();
        if(native_audio_raw() && !native_audio_clock()) snprintf(v,sizeof v,"%s / starting",label);
        else if(channels) snprintf(v,sizeof v,"%s / %s %dch",native_audio_route_name(),label,channels);
        else snprintf(v,sizeof v,"%s / %s",native_audio_route_name(),label);
    } else snprintf(v,sizeof v,"Unavailable");
    right("Audio out",XMB_TEXT);
    const char *fallback=native_audio_fallback_name();
    const unsigned native_code=native_audio_error_code();
    if(*fallback && native_code)
        snprintf(v,sizeof v,"%s / %s %08X",native_audio_request_name(),fallback,native_code);
    else if(*fallback)
        snprintf(v,sizeof v,"%s / %s",native_audio_request_name(),fallback);
    else snprintf(v,sizeof v,"%s",native_audio_request_name());
    right("Requested");
    if(native_audio_raw()) {
        snprintf(v,sizeof v,"%u audio frames queued",native_audio_ready_frames());
        right("Bitstream");
    } else {
        snprintf(v,sizeof v,"PCM %.0f%% / DMA %.0f%% / E-AC-3 err %u",s->pcm_ring_pct,s->dma_ring_pct,adec_eac3_bad_frames());
        right("Audio buffer");
        snprintf(v,sizeof v,"%u of %u blocks / +%u/s",s->audio_starves,s->audio_blocks,delta_starves);
        right("Audio gaps");
    }
    if(!native_audio_raw() && s->ch_count>=3) {
        static const char *const slots[]={"L","R","C","E","SL","SR","BL","BR"};
        size_t used=0;
        for(int i=0;i<s->ch_count && i<8;++i)
            used+=snprintf(v+used,sizeof v-used,"%s%s%d",i?" ":"",slots[i],peak_db(s->ch_peak[i]));
        right("Peak dBFS");
    }

    snprintf(v,sizeof v,"%u in / %u out / %u shown",__atomic_load_n(&video_submitted,__ATOMIC_RELAXED),
        __atomic_load_n(&video_decoded,__ATOMIC_RELAXED),s->frames_shown);
    right("VDEC");
    snprintf(v,sizeof v,"Q %d/%d / late +%u/s / err %u%s",jbuf_count(),jbuf_cap(),delta_late,
        __atomic_load_n(&video_rejected,__ATOMIC_RELAXED),s_vdec_error?" VDEC":"");
    right("Pictures");
    snprintf(v,sizeof v,"%.2f fps / %.1f ms / %+.1f ms A/V %s",s->fps_ema,s->ft_cur_ms,s->avsync_us/1000.0,
        s->avsync_locked?"lock":"");
    right("Timing");
    snprintf(v,sizeof v,"%.1f/%.1f/%.1f ms / SD %.2f / n %u",
        s->ft_min_ms,s->ft_mean_ms,s->ft_max_ms,s->ft_stdev_ms,s->window_samples);
    right("Frame times");
    snprintf(v,sizeof v,"1%% %.1f / 0.1%% %.1f fps",s->fps_1_low,s->fps_01_low);
    right("FPS lows");
    snprintf(v,sizeof v,"2x %u / 3x %u / other %u",s->hold2,s->hold3,s->hold_other);
    right("Pulldown",s->hold_other?XMB_ACCENT:XMB_TEXT_DIM);
    snprintf(v,sizeof v,"%u long / %u missed",s->long_holds,s->missed_vsync);
    right("Vsync",s->long_holds || s->missed_vsync?XMB_ACCENT:XMB_TEXT_DIM);
    if(s->rsx_fifo_busy_pct>=0) snprintf(v,sizeof v,"%.0f%% backlog",s->rsx_fifo_busy_pct);
    else snprintf(v,sizeof v,"Counter unavailable");
    right("RSX FIFO");

    cpu_rt_end();
    memcpy((void*)s_ovl_tex,s_ovl_stage,OVL_W*OVL_H*4);
}

void player_stats_render_overlay(void) {
    // Runtime switch: off means zero rendering cost.  No compose, no text
    // layout, no draw call — the counters above keep running so the panel is
    // already populated the moment it is switched on.
    if (!statsovl_shown() || !plex_play_ready()) return;

    if (!s_ovl_stage || !s_ovl_tex) {
        player_stats_overlay_alloc();          // enabled mid-session
        if (!s_ovl_stage || !s_ovl_tex) return;
    }

    // Recompose at ~4Hz.  The GPU quad below still goes out every frame —
    // it is a few FIFO words, unlike the text layout it presents.
    u64 now = timing_get_us();
    if (now >= s_ovl_next_us) {
        s_ovl_next_us = now + STAT_REFRESH_US;
        PlayerStats s;
        player_stats_get(&s);
        stats_compose(&s);
    }

    // Top-RIGHT, inside the overscan-safe area so a CRT does not eat it.
    // Right rather than left because the HUD puts the paused item title at
    // top-left and the two would overlap.
    const int mx=overscan_x()+12,my=overscan_y()+12;
    const int safe_w=(int)display_width-2*mx,safe_h=(int)display_height-2*my;
    if(safe_w<=0 || safe_h<=0) return;
    float scale=1;
    if(safe_w<OVL_W) scale=(float)safe_w/OVL_W;
    if(safe_h<OVL_H*scale) scale=(float)safe_h/OVL_H;
    const int w=(int)(OVL_W*scale),h=(int)(OVL_H*scale);
    if(w>0 && h>0)
        rsx_draw_overlay_quad(s_ovl_tex_off,OVL_W,OVL_H,(int)display_width-mx-w,my,w,h);
}

#endif  // ENABLE_PLAYER_STATS
