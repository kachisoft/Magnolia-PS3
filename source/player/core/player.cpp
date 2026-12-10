// show_player — Jellyfin PS3 media player orchestrator: session setup,
// thread spawn, the main display loop, and teardown.  The heavy lifting
// lives in player_session / player_menu / player_seek / player_display.

#include "segments.h"
#include "chapters.h"
#include "autoskip.h"
#include "statsovl.h"
#include "scrub_motion.h"
#include "audio_bitstream.h"
#include "audio_out.h"
#include "native_audio.h"
#include <stdio.h>
#include <stdint.h>
#include <limits.h>
#include <string.h>

#include <ppu-types.h>
#include <io/pad.h>
#include <sysutil/sysutil.h>
#include <net/net.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/thread.h>
#include <unistd.h>

#include "plog.h"
#include "subtitles.h"
#include "hd1080.h"
#include "vquality.h"
#include "livetv_quality.h"
#include "livetv_buffer.h"
#include "surround.h"
#include "stream.h"
#include "plex_playback_worker.h"
#include "plex_library_worker.h"
#include "ui_card_gpu.h"
#include "plex_playback.h"
#include "plex_player.h"
#include "magnolia_log.h"
#include "plex_settings.h"
#include "plex_rebuffer.h"
#include "plex_playback_diag.h"
#include "audio.h"
#include "ui_sfx.h"
#include "adec.h"
#include "adec_dts.h"
#include "adec_truehd.h"
#include "video.h"
#include "mkv_ts.h"
#include "vblend.h"
#include "timing.h"
#include "player.h"
#include "player_hud.h"
#include "player_picture.h"
#include "player_internal.h"
#include "player_stats.h"
#include "ui.h"
#include "ui_visuals.h"
#include "jellyfin_api.h"
#include "rsxutil.h"
#include "ui_wave.h"          // wave_draw_rrect_gpu: the loading spinner
#include "ui_text_gpu.h"      // the NEXT / Skip prompts' text
#include "thumbnail_cache.h"
#include "display_24p.h"   // physical 1080p24 output
#include "overscan.h"      // the 24p prompt stays inside Screen Size's safe area
#include "display_diag.h"
#include "meminfo.h"   // read-ahead ring sizing
#include "trickplay.h"
#include "ui_buffering.h"
#include "experience.h"      // vpick_audio_words: the audio chip's words
#include "lclog.h"     // 24p lifecycle trace
#include "stream_request.h"
#include "api_livetv.h"   // Live TV: the clock, closing a stream
#include "livetv_list.h"  // Live TV: the channel list, for channel up/down
#include "live_buffer.h"
#include "live_watch.h"   // Live TV: when to ask for a fresh stream
#include "http.h"         // a channel PlaybackInfo may take longer than 24 s

extern void crash_log(const char *msg);

// Display startup status before entering the decoder or stream open.
static inline void player_status_screen(const char *name, const char *msg) {
    // With the spine gate on, the startup is one continuous presentation
    // (render/ui_buffering.cpp) instead of a sequence of text screens; the
    // callers name the step with player_startup_step() and this is not used.
    if (buffering_active()) { (void)name; (void)msg; buffering_frame(); return; }
    drawHeader();
    drawTextf(40, 100, "%.70s", name);
    drawText(40, 130, msg);
    flip();
}

// One startup step: the buffering presentation's label when it is running,
// the old status line otherwise.  circle_hint: the label beside the Circle
// button in the presentation's hint bar (TRN, NULL = no hint).
static void player_startup_step(const char *name, const char *label,
                                const char *old_msg, const char *circle_hint = NULL) {
    if (buffering_active()) {
        buffering_step(label, false, circle_hint);
        buffering_frame();
    } else {
        player_status_screen(name, old_msg);
    }
}

// Leaving startup before playback (an error, or the user backed out): fade
// the presentation out quickly so the error screen does not cut into it.
static void player_startup_abort(void) {
    if (buffering_active()) buffering_finish(false);
}

// -------------------------------------------------------
// 24p output callbacks.  display_24p.cpp never draws or reads the pad itself:
// it asks for exactly one prompt, drawn and flipped while the ORIGINAL mode is
// still up, and then only polls for an answer.  See display_24p.h.
// -------------------------------------------------------
static const char *s_d24_title = "";

// One centred line, shrunk to fit `maxw` if it has to be.  "{X}" and "{O}"
// in it are drawn as the buttons.
static int d24_line(const char *s, float px, int cx, int y, int maxw, u32 colour, bool bold) {
    int w = ttf_rich_width(s, px, bold);
    if (w > maxw && w > 0) { px = px * (float)maxw / (float)w; w = ttf_rich_width(s, px, bold); }
    drawTTF_rich((u32)(cx - w / 2), (u32)y, s, px, colour, bold);
    return (int)(px * 1.6f);
}

static bool d24_draw_prompt(const char *line1, const char *line2) {
    // Cleared each time: the prompt is redrawn every pass of the 24p confirm
    // wait with a changing countdown, which would otherwise smear.
    clearScreen(0x00000000);
    rsxSync();
    // A centred panel, sized from the mode that is up NOW (the switch can change
    // it) and kept inside the Screen Size inset, so a TV that crops its edges
    // still shows all of it.  It used to be fixed 40/100 px text in the top-left
    // corner: small on a 1080 output and cut off by an overscanning set.
    const float s  = (float)display_height / 720.0f;
    const int   ox = overscan_x(), oy = overscan_y();
    const int   cx = (int)display_width / 2;
    const int   pw = (int)display_width - 2 * ox - (int)(80 * s);
    const int   pad = (int)(28 * s);
    const int   tw = pw < (int)(900 * s) ? pw : (int)(900 * s);
    const float t_px = 24.0f * s, l_px = 20.0f * s;
    const int   ph = pad * 2 + (int)(t_px * 1.6f) + (int)(l_px * 1.6f) * (line2 && line2[0] ? 2 : 1)
                   + (int)(8 * s);
    const int   py = ((int)display_height - ph) / 2 + oy / 4;
    drawRect((u32)(cx - tw / 2), (u32)py, (u32)tw, (u32)ph, XMB_PANEL);
    int y = py + pad;
    y += d24_line(s_d24_title, t_px, cx, y, tw - 2 * pad, XMB_TEXT, true) + (int)(8 * s);
    y += d24_line(line1, l_px, cx, y, tw - 2 * pad, XMB_TEXT, false);
    if (line2 && line2[0]) d24_line(line2, l_px, cx, y, tw - 2 * pad, XMB_TEXT_DIM, false);
    gcmResetFlipStatus();
    flip();
    // Bounded: 500 ms is 12 frames even at 24Hz.  Never block forever on a
    // vblank that may not come (the 2026-09-18 hang).
    return waitflip_timeout(500000);
}

static int d24_poll_answer(void) {
    poll_buttons();
    if (BTN_PRESSED(cross))  return 1;
    if (BTN_PRESSED(circle)) return -1;
    return 0;
}

// Lifecycle trace (lclog.h): the whole playback session in one line, so each
// 24p phase can be read against the state of the player, the play session and
// the socket.  Only valid while no thread but the caller reads ps->sock --
// i.e. before player_spawn_decode -- because it peeks the socket.
static const PlayerState *s_lc_ps = NULL;

static void lc_session_snapshot(const char *phase, bool probe_sock) {
    const PlayerState *p = s_lc_ps;
    if (!p) { lc_logf("session[%s] no session", phase); return; }
    char sk[200] = "sock=(not probed: decode thread owns it)";
    if (probe_sock && p->sock >= 0) stream_probe(p->sock, sk, sizeof(sk));
    lc_logf("session[%s] running=%u playing=%d vdec_err=%d dec_tid=%llu "
            "jbuf=%d ring=%d/%d psid=%.12s",
            phase, running, (int)p->playing, (int)s_vdec_error,
            (unsigned long long)p->dec_tid, jbuf_count(),
            decode_ring_fill(), decode_ring_cap(), p->session_id);
    lc_logf("session[%s] %s", phase, sk);
}

static void d24_lifecycle(const char *phase) {
    // The decode thread owns the socket during the switch now: never peek it.
    lc_session_snapshot(phase, false);
}

// -------------------------------------------------------
// End-of-item auto-advance ("Next Episode")
// -------------------------------------------------------
// The UI arms this before show_player when the played item has a follower.
// In the last 75 s of playback the player shows the popup badge (just the
// label) with the instruction line drawn separately below it; SELECT ends
// playback with the next-request flag set, which the UI reads via
// player_take_next_request() to start the next item.  For episodes the
// last 30 s also run a countdown that fires the request automatically.
static bool s_next_armed     = false;
static bool s_next_requested = false;
static char s_next_label[32] = "NEXT EPISODE";
static char s_next_hint[64]  = "Press {SELECT} for next episode";

void player_arm_next(const char *label, const char *hint) {
    s_next_armed     = true;
    s_next_requested = false;
    if (label && label[0])
        snprintf(s_next_label, sizeof(s_next_label), "%s", label);
    if (hint && hint[0])
        snprintf(s_next_hint, sizeof(s_next_hint), "%s", hint);
}

bool player_take_next_request(void) {
    bool r = s_next_requested;
    s_next_requested = false;
    return r;
}

static bool s_prev_armed = false;
static bool s_went_back  = false;
void player_arm_prev(void) { s_prev_armed = true; }

// The names Options shows for Next / Previous Episode; one playback's worth.
static char s_nav_next_name[96] = "";
static char s_nav_prev_name[96] = "";
void player_set_nav_names(const char *next_name, const char *prev_name) {
    snprintf(s_nav_next_name, sizeof s_nav_next_name, "%s", next_name ? next_name : "");
    snprintf(s_nav_prev_name, sizeof s_nav_prev_name, "%s", prev_name ? prev_name : "");
}
bool player_took_prev(void) {
    const bool r = s_went_back;
    s_went_back = false;
    return r;
}

// Popup badge top-right; the instruction line is drawn separately below
// the badge, outside the box.  auto_secs >= 0 appends the auto-advance
// countdown to the instruction line.
//
// Sized through the UI scale and placed inside the Screen Size inset, like the
// HUD: these were fixed pixels 48 px from the edge, which a TV that crops its
// edges cut through (2026-10-14).  The hint line is the wider of the two, so
// the right edge is set by whichever is wider.
static void player_draw_next_popup_cpu(int auto_secs) {
    const float label_px = UIS_TF(26.0f);
    const float hint_px  = UIS_TF(16.0f);
    const int   pad_x = UIS_W(26), pad_y = UIS_H(14);
    const int   right = (int)display_width - XMB_OX - UIS_W(40);

    char hint[96];
    if (auto_secs >= 0)
        snprintf(hint, sizeof(hint), TR("%s \xC2\xB7 starting in %ds"),
                 s_next_hint, auto_secs);
    else
        snprintf(hint, sizeof(hint), "%s", s_next_hint);
    const int hw = ttf_rich_width(hint, hint_px, false);      // {SELECT} is the button

    int tw = ttf_text_width(s_next_label, label_px);
    int bw = tw + 2 * pad_x;
    int bh = (int)label_px + 2 * pad_y;
    int bx = right - bw;
    int by = XMB_OY + UIS_H(36);

    drawRect((u32)(bx - 1), (u32)(by - 1), (u32)(bw + 2), (u32)(bh + 2),
             XMB_HAIRLINE);
    drawRect((u32)bx, (u32)by, (u32)bw, (u32)bh, XMB_PANEL);
    drawRect((u32)bx, (u32)by, 3, (u32)bh, XMB_ACCENT);
    drawTTF((u32)(bx + pad_x), (u32)(by + pad_y), s_next_label, label_px,
            XMB_TEXT, true);
    drawTTF_rich((u32)(right - hw), (u32)(by + bh + UIS_H(14)), hint, hint_px,
                 XMB_TEXT_DIM, false);
}

// "Skip Intro" badge, bottom right, above where the control bar sits: the X
// glyph and the label in the same panel style as the NEXT badge.
static void player_draw_skip_badge_cpu(const char *label) {
    const float label_px = UIS_TF(26.0f);
    const int   pad_x = UIS_W(22), pad_y = UIS_H(14), gap = UIS_W(14);
    const int   icon_h = (int)label_px;
    const int   iw = ps_btn_width('X', icon_h);
    const int   tw = ttf_text_width(label, label_px);
    const int   bw = pad_x + iw + gap + tw + pad_x;
    const int   bh = (int)label_px + 2 * pad_y;
    const int   bx = (int)display_width - XMB_OX - UIS_W(40) - bw;
    const int   by = (int)display_height - XMB_OY - bh - UIS_H(110);

    drawRect((u32)(bx - 1), (u32)(by - 1), (u32)(bw + 2), (u32)(bh + 2), XMB_HAIRLINE);
    drawRect((u32)bx, (u32)by, (u32)bw, (u32)bh, XMB_PANEL);
    drawRect((u32)bx, (u32)by, 3, (u32)bh, XMB_ACCENT);
    draw_ps_button_vcentered((u32)(bx + pad_x), by + bh / 2, 'X', icon_h, 255);
    drawTTF((u32)(bx + pad_x + iw + gap), (u32)(by + pad_y), label, label_px, XMB_TEXT, true);
}

// The same two prompts on the GPU (2026-10-14): a translucent rounded panel
// over the video, text through the run cache.  The CPU versions above draw
// opaque rects and per-glyph blits into the framebuffer behind an rsxSync()
// on every frame they show -- a CPU/GPU stall per frame, and blending glyphs
// reads video memory back.  These are queued in the frame's GPU phase like the
// spinner, so there is no fence and no read-back.  The CPU versions remain for
// a console with the GPU text path turned off (jellyfin_gputext.txt = 0).
#define PROMPT_FILL_A 150     /* the panel: ~60% */
#define PROMPT_LINE_A  80     /* its accent edge */

static bool prompts_on_gpu(void) { return ui_text_gpu_ready() && wave_gpu_blend_ready(); }

static void player_draw_next_popup_gpu(int auto_secs) {
    const float label_px = UIS_TF(22.0f);
    const float hint_px  = UIS_TF(15.0f);
    const int   pad_x = UIS_W(24), pad_y = UIS_H(14), gap = UIS_H(8);
    const int   right = (int)display_width - XMB_OX - UIS_W(40);

    // This panel is drawn on the GPU, where the button sprites cannot go: the
    // hint names SELECT in words here.
    char words[96], hint[128];
    btn_tokens_to_words(s_next_hint, words, sizeof words);
    if (auto_secs >= 0)
        snprintf(hint, sizeof(hint), TR("%s \xC2\xB7 starting in %ds"),
                 words, auto_secs);
    else
        snprintf(hint, sizeof(hint), "%s", words);
    const int tw = ttf_text_width(s_next_label, label_px, true);
    const int hw = ttf_text_width(hint, hint_px);
    const int bw = (tw > hw ? tw : hw) + 2 * pad_x;
    const int bh = 2 * pad_y + (int)label_px + gap + (int)hint_px;
    const int bx = right - bw, by = XMB_OY + UIS_H(36);

    wave_draw_rrect_outline_gpu(bx, by, bw, bh, UIS_H(14), 1, XMB_ACCENT, PROMPT_LINE_A,
                                XMB_PANEL, XMB_BG, PROMPT_FILL_A);
    ui_text_gpu_begin();
    drawTTF((u32)(bx + pad_x), (u32)(by + pad_y), s_next_label, label_px, XMB_WHITE, true);
    drawTTF((u32)(bx + pad_x), (u32)(by + pad_y + (int)label_px + gap), hint, hint_px,
            XMB_TEXT_DIM);
    ui_text_gpu_flush();
}

static void player_draw_skip_badge_gpu(const char *label) {
    const float label_px = UIS_TF(22.0f);
    const int   pad_x = UIS_W(18), pad_y = UIS_H(12), gap = UIS_W(12);
    const int   bh = (int)label_px + 2 * pad_y;
    const int   d  = bh - 2 * UIS_H(9);                 // the X button's disc
    const int   tw = ttf_text_width(label, label_px, true);
    const int   bw = pad_x + d + gap + tw + pad_x + UIS_W(6);
    const int   bx = (int)display_width - XMB_OX - UIS_W(40) - bw;
    const int   by = (int)display_height - XMB_OY - bh - UIS_H(110);

    wave_draw_rrect_outline_gpu(bx, by, bw, bh, bh / 2, 1, XMB_ACCENT, PROMPT_LINE_A,
                                XMB_PANEL, XMB_BG, PROMPT_FILL_A);
    const int dx = bx + pad_x, dy = by + (bh - d) / 2;
    wave_draw_rrect_gpu(dx, dy, d, d, d / 2, XMB_ACCENT_ALT, XMB_ACCENT_ALT, 235);
    ui_text_gpu_begin();
    {
        const float xp = (float)d * 0.95f;              // a cross, centred in the disc
        const char *x = "\xC3\x97";
        const int xw = ttf_text_width(x, xp, true);
        drawTTF((u32)(dx + (d - xw) / 2), (u32)(dy + (d - (int)xp) / 2 - UIS_H(1)), x, xp,
                XMB_PANEL, true);
    }
    drawTTF((u32)(dx + d + gap), (u32)(by + pad_y), label, label_px, XMB_WHITE, true);
    ui_text_gpu_flush();
}

// Skip Intro shows for SKIP_BADGE_US after its segment starts, then goes.
// While it is gone X does what it does without it; leaving and re-entering a
// segment (a seek back) shows it again.
#define SKIP_BADGE_US 10000000ULL
// The NEXT badge the same way: NEXT_BADGE_US from when it first comes up, and
// again for the last 5 s of an auto-advance countdown so the jump is never a
// surprise.  While it is hidden SELECT is the picture-size key again.
#define NEXT_BADGE_US 20000000ULL
static u64  s_next_since_us = 0;
static bool s_next_was      = false;
static bool next_badge_update(bool wanted, int auto_secs) {
    if (!wanted) { s_next_was = false; return false; }
    const u64 now = timing_get_us();
    if (!s_next_was) { s_next_was = true; s_next_since_us = now; }
    return now - s_next_since_us < NEXT_BADGE_US || (auto_secs >= 0 && auto_secs <= 5);
}
static double s_skip_seg_start = -1.0;
static u64    s_skip_since_us  = 0;
static bool   s_skip_badge_on  = false;

static bool skip_badge_update(const MediaSegment *seg) {
    if (!seg) { s_skip_seg_start = -1.0; return s_skip_badge_on = false; }
    const u64 now = timing_get_us();
    if (seg->start_secs != s_skip_seg_start) {
        s_skip_seg_start = seg->start_secs;
        s_skip_since_us  = now;
    }
    return s_skip_badge_on = (now - s_skip_since_us < SKIP_BADGE_US);
}

// The loading spinner (2026-09-27): ten dots round a ring, a bright head
// chasing round with a fading tail, over whatever video is on screen.  GPU
// phase (before rsxSync).  t in seconds.
void player_spinner_gpu(float t)
{
    const int cx = (int)display_width / 2, cy = (int)display_height / 2;
    const float R = (float)UIS_H(30);
    const int d = UIS_H(9) > 4 ? UIS_H(9) : 4;
    wave_draw_rrect_gpu(cx - (int)R - d * 2, cy - (int)R - d * 2, 2 * (int)R + d * 4,
                        2 * (int)R + d * 4, (int)R + d * 2, 0x00000000, 0x00000000, 90);
    for (int i = 0; i < 10; i++) {
        const float a = (float)i / 10.0f * 6.2831853f;
        float f = (float)i / 10.0f - t * 1.1f;
        f -= (float)(int)f; if (f < 0.0f) f += 1.0f;           // 0 = the head
        const float k = 1.0f - f;
        const int x = cx + (int)(R * __builtin_sinf(a)) - d / 2;
        const int y = cy - (int)(R * __builtin_cosf(a)) - d / 2;
        wave_draw_rrect_gpu(x, y, d, d, d / 2, XMB_ACCENT_ALT, XMB_ACCENT_ALT,
                            (u8)(40.0f + 215.0f * k * k));
    }
}

// Waiting on the server during a SEEK's reopen (2026-09-27: a fast-forward
// sat 60 s on a debrid server that then answered 500, with the screen frozen
// and no way out -- force-quit).  The last picture stays up with the spinner
// and a count; Circle gives up (playback ends, back to the menu).
static bool s_seekwait_flip = false;
// What the reopen's wait screen says it is doing; NULL = waiting for the server.
static const char *s_seekwait_label = NULL;

// Settle the flip bookkeeping after drawing outside the main loop: every
// queued flip has landed once the GPU reaches a label behind it, so the flip
// status can be cleared with nothing pending.  The caller's next flip is
// then the one its next wait sees.
static void player_flip_resync(void)
{
    rsxSync();
    gcmResetFlipStatus();
    s_seekwait_flip = false;
}

bool player_seek_wait(unsigned elapsed_ms)
{
    poll_buttons();
    if (BTN_PRESSED(circle)) return false;
    if (s_seekwait_flip) waitflip_timeout(250000);
    const u32 fw = jbuf_fw(), fh = jbuf_fh();
    if (fw && fh) vid_gpu_draw(false, 0.0f, fw, fh);
    else          clearScreen(0x00000000);
    player_spinner_gpu((float)elapsed_ms * 0.001f);
    rsxSync();
    char msg[64];
    snprintf(msg, sizeof msg, "%s \xC2\xB7 %us",
             s_seekwait_label ? s_seekwait_label : TR("Waiting for the server"), elapsed_ms / 1000u);
    const float px = UIS_TF(16.0f);
    const int w = ttf_text_width(msg, px);
    const int y = (int)display_height / 2 + UIS_H(58);
    drawTTF((u32)(((int)display_width - w) / 2), (u32)y, msg, px, XMB_TEXT);
    {
        const char *c = TR("{O} Cancel");
        const int cw = ttf_rich_width(c, UIS_TF(13.0f), false);
        drawTTF_rich((u32)(((int)display_width - cw) / 2), (u32)(y + UIS_H(26)), c,
                     UIS_TF(13.0f), XMB_TEXT_DIM, false);
    }
    gcmResetFlipStatus();
    flip();
    s_seekwait_flip = true;
    return true;
}

// Drawn while stream_open() waits for the server's response headers.
//
// Switching quality makes Jellyfin start a fresh transcode, and a cold start
// can take tens of seconds.  Previously nothing was drawn and no button was
// read for that whole time, so the app looked hung and got force-quit --
// reported, reasonably, as a crash.  Now it says what it is waiting for,
// counts, and takes Circle for an answer.
static const char *s_wait_title = "";
static bool player_stream_wait(unsigned elapsed_ms)
{
    poll_buttons();                          // refresh btn_cur/btn_prev
    if (BTN_PRESSED(circle)) return false;   // user gave up: abort the open

    if (buffering_active()) {
        char lab[48];
        snprintf(lab, sizeof lab, TR("Waiting for the server \xC2\xB7 %us"),
                 elapsed_ms / 1000u);
        buffering_step(lab, false, TR("Cancel"));
        buffering_frame();
        return true;
    }
    // The old status screen draws in the bitmap font, which has no buttons:
    // it names Circle in words.
    char msg[128], words[128];
    snprintf(msg, sizeof(msg),
             TR("Waiting for the server... %us   ({O} to cancel)"),
             elapsed_ms / 1000u);
    btn_tokens_to_words(msg, words, sizeof words);
    player_status_screen(s_wait_title, words);
    return true;
}

// --- leaving playback --------------------------------------------------------
//
// Measured 2026-09-24: backing out of a film froze the screen for 6-10 s.  The
// Stopped report and the transcode stop ran on this thread, AFTER the threads
// were joined but BEFORE the stream socket was closed -- so the server was
// still pushing video into a 512 KB receive buffer nobody read, on a 128 KB
// libnet pool, and both requests timed out at 5 s (`http=-1`).  Now the socket
// is closed first, the two requests run on a thread of their own, and the
// Returning screen is up while they and the teardown run.
static struct { char item[64]; char sess[128]; char live[128]; u64 ticks; } s_exit_rep;
static volatile bool    s_exit_rep_done = true;
static bool             s_exit_rep_live = false;    // a thread still to join
static sys_ppu_thread_t s_exit_rep_tid;

static void exit_reports_run(void) {
    jellyfin_report_stopped(s_exit_rep.item, s_exit_rep.sess, s_exit_rep.ticks,
                            s_exit_rep.live);
    // Kill the server-side transcode for this session.  Without this the job
    // is left running when playback ends, and starting the SAME item and
    // version again collides with the orphan -- the new stream request comes
    // back HTTP 500.  Seeks already do this (player_seek.cpp) for the same
    // reason.
    if (s_exit_rep.sess[0]) jellyfin_stop_transcode(s_exit_rep.sess);
    // A live channel's source is the server's to stop: a tuner stays busy
    // until the stream it serves is closed.
    if (s_exit_rep.live[0]) jf_livestream_close(s_exit_rep.live);
}

static void exit_reports_fn(void *arg) {
    (void)arg;
    exit_reports_run();
    __sync_synchronize();
    s_exit_rep_done = true;
    sysThreadExit(0);
}

// A previous exit's reports, if a sick network ran them past the Returning
// screen: the next stream must not be asked for before its predecessor's
// transcode has been stopped (see exit_reports_run).
static void exit_reports_join(void) {
    if (!s_exit_rep_live) return;
    u64 r;
    sysThreadJoin(s_exit_rep_tid, &r);
    s_exit_rep_live = false;
}

static void exit_reports_start(const char *item_id, const char *sess, u64 ticks,
                               const char *live_stream_id) {
    exit_reports_join();
    snprintf(s_exit_rep.item, sizeof s_exit_rep.item, "%s", item_id ? item_id : "");
    snprintf(s_exit_rep.sess, sizeof s_exit_rep.sess, "%s", sess ? sess : "");
    snprintf(s_exit_rep.live, sizeof s_exit_rep.live, "%s", live_stream_id ? live_stream_id : "");
    s_exit_rep.ticks = ticks;
    s_exit_rep_done = false;
    __sync_synchronize();
    static char name[] = "jf_exitrep";
    if (sysThreadCreate(&s_exit_rep_tid, exit_reports_fn, NULL, 1100, 64 * 1024,
                        THREAD_JOINABLE, name) != 0) {
        exit_reports_run();              // no thread: the old way, inline
        s_exit_rep_done = true;
        return;
    }
    s_exit_rep_live = true;
}

// One frame of the Returning screen, when it is up.
static inline void returning_pump(bool on) {
    if (!on) return;
    sysUtilCheckCallback();
    buffering_frame();
}

// ---- episode chain carry-over (see player.h) -------------------------------
static bool s_chain_on = false;
static char s_chain_lang[48]  = "";      // "English", from the audio label's first part
static char s_chain_label[64] = "";      // the exact audio label last played
static char s_chain_src[128]  = "";      // the version's label last played

void player_chain_begin(void) {
    s_chain_on = true;
    s_chain_lang[0] = s_chain_label[0] = s_chain_src[0] = '\0';
}
void player_chain_end(void) {
    s_chain_on = false;
    d24_session_end(false);     // a 24 Hz output kept for an episode that did not come
}
const char *player_chain_source_label(void) { return s_chain_src; }

// The language part of a DisplayTitle ("English - EAC3 - 5.1 - Default").
static void audio_lang(const char *label, char *out, size_t cap) {
    size_t n = 0;
    const char *dash = strstr(label, " - ");
    n = dash ? (size_t)(dash - label) : strlen(label);
    if (n >= cap) n = cap - 1;
    memcpy(out, label, n); out[n] = '\0';
}

// Same language as the last episode: the exact label first (same language,
// codec and channels), else the first track in that language.
static int chain_find_audio(const JFTracks *t) {
    if (!s_chain_on || !s_chain_lang[0]) return -1;
    for (int i = 0; i < t->n_audio; i++)
        if (strcmp(t->audio[i].label, s_chain_label) == 0) return i;
    for (int i = 0; i < t->n_audio; i++) {
        char l[48]; audio_lang(t->audio[i].label, l, sizeof l);
        if (strcasecmp(l, s_chain_lang) == 0) return i;
    }
    return -1;
}

// ---- Live TV -----------------------------------------------------------------
static const u64 LIVE_CHANNEL_QUIET_US = 600000ULL;    // presses closer than this collapse
static const u64 LIVE_BANNER_US        = 3000000ULL;
// After the first failure, 1 / 2 / 4 / 8 / 15 / 30 s apart: about a minute.
// A Wi-Fi drop took the console's network away for over a minute
// (2026-10-21: every receive failing "no buffer space"), and three tries in
// seven seconds dumped a channel that would have come back.
static const int LIVE_REOPEN_TRIES     = 6;
static char s_live_last_id[40] = "";

// Channels the server could not open this run (an M3U entry whose source
// refuses us, e.g. HTTP 403 from the CDN).  Channel changes step over them;
// they are not saved, so a channel that comes back is tried again next run.
#define LIVE_DEAD_MAX 32
static char s_live_dead[LIVE_DEAD_MAX][40];
static int  s_live_dead_n = 0;
static const int LIVE_SKIP_MAX = 3;      // dead channels stepped over per press

static bool live_is_dead(const char *id) {
    for (int i = 0; i < s_live_dead_n; i++)
        if (strcmp(s_live_dead[i], id) == 0) return true;
    return false;
}

static void live_mark_dead(const char *id) {
    if (!id[0] || live_is_dead(id)) return;
    const int slot = s_live_dead_n < LIVE_DEAD_MAX ? s_live_dead_n++ : LIVE_DEAD_MAX - 1;
    snprintf(s_live_dead[slot], sizeof s_live_dead[slot], "%s", id);
}

// The next channel from `cur` in direction `dir` that is not known dead, or
// -1 when every other channel is.
static int live_step_alive(int cur, int n, int dir) {
    int to = cur;
    for (int i = 0; i < n; i++) {
        to = livetv_step_channel(to, n, dir);
        if (to < 0 || to == cur) return -1;
        JFChannel ch;
        if (xmb_livetv_get(to, &ch) && !live_is_dead(ch.id)) return to;
    }
    return -1;
}
const char *player_live_last_channel(void) { return s_live_last_id; }

static u32 s_last_pos_secs = 0;
static u32 s_last_total_secs = 0;
u32 player_last_total_secs(void) { return s_last_total_secs; }
u32 player_last_position_secs(void) { return s_last_pos_secs; }

// "5  BBC One": the number when the channel has one.
static void live_channel_label(const JFChannel *ch, char *out, size_t cap) {
    if (ch->number[0]) snprintf(out, cap, "%s  %s", ch->number, ch->name);
    else               snprintf(out, cap, "%s", ch->name);
}

// "Title \xC2\xB7 19:30 - 20:30" for the banner's second line; the programme
// fields are the list's snapshot, so a programme that has ended shows nothing.
static void live_programme(const JFChannel *ch, int utc, char *title, size_t tcap,
                           char *times, size_t mcap, int *permille) {
    title[0] = times[0] = '\0';
    *permille = -1;
    const uint64_t now = jf_now_ticks();
    if (!ch->now_title[0] || ch->now_end_ticks <= now) return;
    char a[16], b[16];
    livetv_format_hm(ch->now_start_ticks, utc, a, sizeof a);
    livetv_format_hm(ch->now_end_ticks, utc, b, sizeof b);
    snprintf(title, tcap, "%s", ch->now_title);
    snprintf(times, mcap, "%s - %s", a, b);
    *permille = livetv_progress_permille(now, ch->now_start_ticks, ch->now_end_ticks);
}

// What follows on this channel (g_prog's guide), "" when that is not known.
static char s_live_next[96];

// The name of the channel R1 goes to from `cur_id`.
static void live_hud_next(const char *cur_id) {
    const int n  = xmb_livetv_count();
    const int at = xmb_livetv_index_of(cur_id);
    const int to = at >= 0 && n > 1 ? live_step_alive(at, n, +1) : -1;
    JFChannel next;
    if (to >= 0 && to != at && xmb_livetv_get(to, &next)) hud_set_live_next(next.name);
    else                                                  hud_set_live_next("");
}

static void live_hud_channel(const JFChannel *ch, int utc) {
    char label[128], title[96], times[24], line[96];
    int pm;
    live_channel_label(ch, label, sizeof label);
    live_programme(ch, utc, title, sizeof title, times, sizeof times, &pm);
    if (s_live_next[0] && title[0])
        snprintf(line, sizeof line, TR("%s  \xC2\xB7  Next: %s"), title, s_live_next);
    else if (s_live_next[0])
        snprintf(line, sizeof line, TR("Next: %s"), s_live_next);
    else
        snprintf(line, sizeof line, "%s", title);
    hud_set_title(label);
    hud_set_live_programme(line, times, pm);
    live_hud_next(ch->id);
}

// Display thread: take in what the reporter fetched, if it is still this channel.
static void live_take_guide(JFChannel *ch) {
    if (!g_prog.guide_ready) return;
    __sync_synchronize();
    if (strcmp(g_prog.guide_channel, ch->id) == 0) {
        snprintf(ch->now_title, sizeof ch->now_title, "%s", g_prog.guide_now);
        ch->now_start_ticks = g_prog.guide_now_start;
        ch->now_end_ticks   = g_prog.guide_now_end;
        snprintf(s_live_next, sizeof s_live_next, "%s", g_prog.guide_next);
    }
    __sync_synchronize();
    g_prog.guide_ready = false;
}

static void live_banner(const JFChannel *ch, int utc) {
    char label[128], title[96], times[24], sub[128];
    int pm;
    live_channel_label(ch, label, sizeof label);
    live_programme(ch, utc, title, sizeof title, times, sizeof times, &pm);
    if (title[0]) snprintf(sub, sizeof sub, "%s  \xC2\xB7  %s", title, times);
    else          sub[0] = '\0';
    hud_set_banner(label, sub, timing_get_us() + LIVE_BANNER_US);
}

// Startup and reconnect share the same bounded live reserve.  It is measured
// in programme time from the stream's PCR; the packet target is only the
// memory ceiling (and the measure for a stream without a PCR).
bool player_live_preroll(PlayerState *ps, bool startup) {
    if (!ps->live || !ps->playing || decode_ring_cap() <= 0) return true;
    const unsigned rate = livetv_quality_bps();
    const unsigned seconds = livetv_buffer_seconds();
    const unsigned want_ms = seconds * 1000u;
    const u64 deadline = (u64)seconds * 1000000ULL + LIVE_BUFFER_GRACE_US;
    const int target = live_buffer_target(rate, decode_ring_cap(), seconds);
    const u64 began = timing_get_us();
    char line[120];
    snprintf(line, sizeof line, "live buffer: want=%u ms, ceiling=%d packets rate=%u",
             want_ms, target, rate);
    plog(line);
    init_btns();
    if (startup && buffering_active()) buffering_step(TR("Buffering"), true, TR("Start now"));
    while (running && ps->playing && !s_vdec_error && !ps->stream_ended &&
           decode_ring_fill() < target && decode_ring_pcr_ms() < want_ms &&
           timing_get_us() - began < deadline) {
        sysUtilCheckCallback();
        // Audio is paused during the wait. Its bounded queue can fill first;
        // the decode thread then stops reading, so waiting longer cannot help.
        if (!adec_pes_queue_hungry()) { plog("live buffer: audio queue full"); break; }
        if (startup) {
            poll_buttons();
            if (BTN_PRESSED(circle)) { plog("live buffer: start now"); break; }
            if (buffering_active()) {
                const float by_time  = (float)decode_ring_pcr_ms() / (float)want_ms;
                const float by_bytes = (float)decode_ring_fill() / (float)target;
                buffering_progress(by_time > by_bytes ? by_time : by_bytes);
                buffering_frame_paced(33000ULL);
            } else player_status_screen(ps->item->name, TR("Buffering"));
        } else if (!player_seek_wait((unsigned)((timing_get_us() - began) / 1000ULL))) {
            ps->open_cancelled = true;
            return false;
        }
        usleep(20000);
    }
    snprintf(line, sizeof line, "live buffer: ready=%u ms, %d/%d packets waited=%u ms ended=%d",
             decode_ring_pcr_ms(), decode_ring_fill(), target,
             (unsigned)((timing_get_us() - began) / 1000ULL), (int)ps->stream_ended);
    plog(line);
    init_btns();
    return running && ps->playing;
}

// Reopen the live stream, labelled for the wait screen.  After a failure it
// asks again up to LIVE_REOPEN_TRIES more times, 1 s to 30 s apart, with the
// spinner up and O to give up.  False ends playback.
// A channel change passes fewer `retries`: a channel the server cannot open
// is skipped rather than waited on.
static bool live_reopen(PlayerState *ps, const char *label, int retries = LIVE_REOPEN_TRIES) {
    static const unsigned BACKOFF_MS[LIVE_REOPEN_TRIES] = { 1000, 2000, 4000, 8000, 15000, 30000 };
    if (retries > LIVE_REOPEN_TRIES) retries = LIVE_REOPEN_TRIES;
    s_seekwait_label = label;
    bool ok = false;
    for (int attempt = 0; attempt <= retries; attempt++) {
        if (attempt > 0) {
            char b[96];
            snprintf(b, sizeof b, "live: reopen failed, asking again in %u s (try %d of %d)",
                     BACKOFF_MS[attempt - 1] / 1000u, attempt + 1, retries + 1);
            plog(b);
            const u64 w0 = timing_get_us();
            bool gave_up = false;
            while (timing_get_us() - w0 < (u64)BACKOFF_MS[attempt - 1] * 1000ULL) {
                if (!player_seek_wait((unsigned)((timing_get_us() - w0) / 1000ULL))) { gave_up = true; break; }
                usleep(30000);
            }
            if (gave_up || !running) break;
        }
        ok = player_execute_seek(ps);
        if (ok || ps->open_cancelled || !running) break;
    }
    s_seekwait_label = NULL;
    if (!ok) ps->playing = false;
    return ok;
}

void show_player(const JFItem *item, u32 resume_secs,
                 const char *media_source_id) {
    show_player_run(item, resume_secs, media_source_id, NULL);
}

// The player body, online or local.  `local` NULL is the online path, and
// every statement it runs is the one show_player always ran; a local file
// (offline playback, player_local.cpp) takes the explicit `if (local)`
// branches instead -- no server call is made for it at all.
static int plex_seek_ms=-1;
static bool plex_sidecar_loaded;
static bool plex_finished_movie;
static PlexPlayerChoices *plex_choices;

static int plex_menu_targets[2];
constexpr int PLEX_SUBTITLE_FAILURE_MENU=7;
enum { PLEX_SUB_MENU_OFF=-1, PLEX_SUB_MENU_FIND=-2, PLEX_SUB_MENU_SIZE=-3, PLEX_SUB_MENU_SYNC=-4 };
static int plex_subtitle_rows[PLEX_MAX_SUBTITLES+4];
static int plex_menu_open(const PlexPlayerChoices &choices,const PlexPlayPlan &plan,int kind) {
    static const char *rows[32];
    int active=0,n=0;
    const char *title="Playback options";
    if(kind==1) {
        if(choices.audio_count) { plex_menu_targets[n]=2; rows[n++]="Audio tracks"; }
        plex_menu_targets[n]=3; rows[n++]="Subtitles";
    } else if(kind==2) {
        title="Audio tracks";
        for(int i=0;i<choices.audio_count;++i) rows[n++]=choices.audio[i].label;
        if(!n) return plex_menu_open(choices,plan,1);
        if(choices.selected_audio>=0) active=choices.selected_audio;
    } else if(kind==3 || kind==PLEX_SUBTITLE_FAILURE_MENU) {
        const auto add=[&](int action,const char *label) {
            plex_subtitle_rows[n]=action;
            rows[n++]=label;
        };
        if(kind==PLEX_SUBTITLE_FAILURE_MENU) {
            title="Subtitle unavailable";
            add(PLEX_SUB_MENU_FIND,"Find New Subtitles");
            add(PLEX_SUB_MENU_OFF,"Play without subtitles");
        } else {
            title="Subtitles";
            add(PLEX_SUB_MENU_OFF,"Off");
            for(int i=-1;(i=plex_subtitle_next(&plan,choices.subtitles,choices.subtitle_count,i))>=0;) {
                if(i==choices.selected_subtitle) active=n;
                add(i,choices.subtitles[i].label);
            }
            add(PLEX_SUB_MENU_FIND,"Find New Subtitles");
            add(PLEX_SUB_MENU_SIZE,"Subtitle size");
            add(PLEX_SUB_MENU_SYNC,"Subtitle Sync");
        }
    } else if(kind==5) {
        title="Subtitle size";
        rows[n++]="Small"; rows[n++]="Medium"; rows[n++]="Large";
        active=plex_settings.subtitle_size;
    } else {
        hud_subtitle_sync(plex_settings.subtitle_delay*SUBTITLE_STEP_MS);
        return kind;
    }
    hud_open_menu(title,rows,n,active);
    return kind;
}

void show_player_run(const JFItem *item, u32 resume_secs,
                     const char *media_source_id, const PlayerLocal *local) {
    crash_log("p1 enter");
    picture_load();                  // once; the saved picture size
    s_last_pos_secs = 0;             // a playback that never gets going leaves no position behind
    s_last_total_secs = 0;
    exit_reports_join();
    plog("show_player: enter");
    init_btns();

    {
        static bool s_logged_cbufs = false;
        if (!s_logged_cbufs) {
            s_logged_cbufs = true;
            char buf[128];
            snprintf(buf, sizeof(buf), "color_buffer[0]=%p", (void*)color_buffer[0]);
            plog(buf);
            snprintf(buf, sizeof(buf), "color_buffer[1]=%p", (void*)color_buffer[1]);
            plog(buf);
        }
    }

    // A Live TV channel.  The player owns a copy of its item: channel up and
    // down change it in place.
    static JFItem s_live_item;
    const bool live = !local && strcmp(item->type, "TvChannel") == 0;
    if (live) {
        s_live_item = *item;
        item = &s_live_item;
        snprintf(s_live_last_id, sizeof s_live_last_id, "%s", item->id);
    }

    // Consume the auto-advance arming one-shot so a later, unrelated
    // playback can never inherit a stale NEXT popup.
    bool have_next = s_next_armed && !live;
    s_next_armed = false;
    const bool have_prev = s_prev_armed && !live;
    s_prev_armed = false;
    s_went_back  = false;

    // Auto-advance countdown applies only to episodes; movies keep the
    // manual SELECT prompt.
    bool auto_next      = have_next && strcmp(item->type, "Episode") == 0;
    bool in_auto_window = false;   // last frame was inside the countdown
    bool hls_recovery_timeout=false;
    bool user_stopped   = false;   // START pressed (never auto-advance)
    uint64_t plex_exit_deadline=0;
    bool plex_exit_hint=false;
    int saved_subtitle_steps=plex_settings.subtitle_delay;
    const auto save_subtitle_sync=[&]() {
        const int current=plex_settings.subtitle_delay;
        if(current==saved_subtitle_steps) return true;
        const bool saved=plex_settings_save(plex_settings);
        magnolia_event(MAG_SUB_SYNC,saved_subtitle_steps*SUBTITLE_STEP_MS,
                       current*SUBTITLE_STEP_MS,saved);
        if(saved) saved_subtitle_steps=current;
        return saved;
    };
    int plex_options=0;
    bool plex_pause_after_first=plex_choices && plex_choices->start_paused;

    // Session state shared with the player_* helpers.  ~2KB of JFTracks —
    // keep off the stack.
    static PlayerState ps;
    memset(&ps, 0, sizeof(ps));
    ps.plex_preview_ms=-1;
    ps.item      = item;
    ps.playing   = true;
    ps.dec_run   = true;
    ps.cur_audio = -1;
    ps.cur_sub   = -1;               // subtitles start off
    ps.sub_is_text = false;
    if((!local || !local->plex_embedded_subtitle) && !plex_sidecar_loaded) subs_clear();
    trickplay_reset();                // ditto for a previous title's scrub sheet
    ps.menu_kind = PLAYER_MENU_NONE;
    jf_chapters_reset();                // the last film's chapters are not this one's
    ps.local     = local;
    const bool plex = local && local->plex;
    player_suppress_cues(false);
    int pending_plex_sub=-1;
    bool pgs_failure_reported=false;
    int native_plex_sub=plex && local->plex_embedded_subtitle?plex_choices->selected_subtitle:-1;
    u64 fade_out=0,fade_in=0;
    unsigned fade_strength=0;
    constexpr u64 fade_us=140000;
    ps.plex_sidecar=plex && plex_sidecar_loaded;
    ps.live      = live;
    ps.has_next  = have_next;
    ps.has_prev  = have_prev;
    snprintf(ps.next_name, sizeof ps.next_name, "%s", have_next ? s_nav_next_name : "");
    snprintf(ps.prev_name, sizeof ps.prev_name, "%s", have_prev ? s_nav_prev_name : "");
    s_nav_next_name[0] = s_nav_prev_name[0] = '\0';   // one-shot, like the arming
    // Asked for now, on a worker, so the bar can mark them; Options > Chapters
    // lists them.  The server knows them for anything it serves, direct play
    // included; a file on a drive has none here.
    if (player_has_chapters(&ps)) jf_chapters_request(item->id);

    // Baseline H.264 level 3.1 caps at 1280×720 @ 30fps.  1080p (Alpha) asks
    // the server for a full 1920×1080 High-profile transcode instead — flat,
    // not capped to the display mode, so the frame is decoded at full res and
    // downscaled at present.  Gated: OFF => the exact 720p ship path.
    // The quality row on the info screen overrides both; at its default
    // (Auto) vquality_params() resolves to exactly the two cases above, so
    // an install that never touches it requests what it always did.
    vquality_params(live ? livetv_quality_get() : vquality_get(), hd1080_enabled(),
                    display_width, display_height,
                    &ps.req_w, &ps.req_h, NULL, NULL, NULL);

    if (local) {
        ps.req_w = local->req_w;
        ps.req_h = local->req_h;
        ps.total_secs = local->runtime_secs;
        snprintf(ps.source.id, sizeof(ps.source.id), "%s", item->id);
        snprintf(ps.source.label, sizeof(ps.source.label), "%s", local->label);
        ps.source.runtime_secs = ps.total_secs;
    } else {
    // The buffering presentation starts BEFORE PlaybackInfo now (2026-09-26).
    // On this server PlaybackInfo is where Gelato syncs a title's streams --
    // 6-8 s the first time a title is opened -- and it used to run with
    // nothing on screen: the "freeze between pressing play and Connecting".
    // The call runs on a worker while the render thread animates; the
    // presentation only draws (its artwork is already in video memory) and
    // makes no request, so responseBuffer is the worker's alone meanwhile.
    if (!buffering_active()) buffering_begin(item->id, item->name);
    player_startup_step(item->name, TR("Connecting"), TR("Connecting to server..."));
    {
        static struct {
            const JFItem *item; const char *msid; PlayerState *ps;
            volatile bool done; bool ok;
        } pi;
        pi.item = item; pi.msid = media_source_id; pi.ps = &ps;
        pi.done = false; pi.ok = false;
        __sync_synchronize();
        sys_ppu_thread_t tid;
        static char tname[] = "jf_pbinfo";
        if (live) http_set_first_byte_secs(60);
        const bool threaded = buffering_active() &&
            sysThreadCreate(&tid, [](void *a) {
                auto *p = (decltype(pi) *)a;
                http_cancel_arm();
                p->ok = jellyfin_get_playback_info(p->item->id, p->msid, p->ps->session_id,
                                                   sizeof(p->ps->session_id), &p->ps->total_secs,
                                                   NULL, &p->ps->source, true);
                http_cancel_disarm();
                __sync_synchronize();
                p->done = true;
                sysThreadExit(0);
            }, &pi, 1100, 64 * 1024, THREAD_JOINABLE, tname) == 0;
        bool gave_up = false;
        if (threaded) {
            // A live channel can take up to a minute to open on the server;
            // Circle gives up on it rather than leaving no way out.
            const u64 t0 = timing_get_us();
            init_btns();
            buffering_step(TR("Connecting to server..."), false, TR("Cancel"));
            while (!pi.done) {
                sysUtilCheckCallback();
                poll_buttons();
                // Quit from the PS menu has to get through this wait too.
                if (!gave_up && (BTN_PRESSED(circle) || !running)) {
                    plog("show_player: PlaybackInfo cancelled");
                    gave_up = true;
                    http_cancel_fire();
                }
                buffering_frame_paced(16000);
                usleep(2000);
            }
            u64 rv; sysThreadJoin(tid, &rv);
            char b[128];
            snprintf(b, sizeof b, "show_player: PlaybackInfo took %llu ms (behind the buffering screen)",
                     (unsigned long long)((timing_get_us() - t0) / 1000));
            plog(b);
        } else {
            pi.ok = jellyfin_get_playback_info(item->id, media_source_id, ps.session_id,
                                               sizeof(ps.session_id), &ps.total_secs,
                                               NULL, &ps.source, true);
        }
        if (live) http_set_first_byte_secs(0);
        if (gave_up) {
            // The server may have opened the channel after all; close it.
            if (pi.ok && ps.source.live_stream_id[0]) jf_livestream_close(ps.source.live_stream_id);
            init_btns();
            player_startup_abort();
            ui_restore_rsx_state();
            return;
        }
        if (!pi.ok) {
            plog("show_player: PlaybackInfo failed, streaming without PlaySessionId");
            ps.session_id[0] = '\0';
        }
    }
    lc_logf("play-session CREATED psid=%s item=%s resume=%us",
            ps.session_id[0] ? ps.session_id : "(none)", item->id, resume_secs);
    stream_window_new_title(live);

    if (live && !ps.source.id[0]) {
        plog("live: the server opened no stream for this channel");
        player_startup_abort();
        show_error(TR("This channel could not be opened."),
                   TR("The server has no stream for it right now."));
        ui_restore_rsx_state();
        return;
    }

    // Only the version chosen on the info screen enters the player.  Its own
    // tracks come from the same source-aware PlaybackInfo response.
    if (ps.source.id[0]) {
        ps.tracks      = ps.source.tracks;
        ps.have_tracks = true;
        if (ps.source.runtime_secs > 0)
            ps.total_secs = ps.source.runtime_secs;
        if (live) ps.total_secs = ps.source.runtime_secs = 0;   // a channel has no length
    } else {
        snprintf(ps.source.id, sizeof(ps.source.id), "%s",
                 (media_source_id && media_source_id[0])
                    ? media_source_id : item->id);
        snprintf(ps.source.label, sizeof(ps.source.label), "Default");
        ps.have_tracks = jellyfin_fetch_tracks(item->id, &ps.tracks);
        ps.source.tracks = ps.tracks;
        ps.source.runtime_secs = ps.total_secs;
    }
    if (ps.have_tracks && ps.tracks.n_audio > 0) {
        stream_select_initial(&ps.tracks, ps.have_tracks, &ps.cur_audio, &ps.cur_sub);
        // A track the user picked earlier this session (see player_menu.cpp)
        // wins over the server's own default -- that is the whole point of
        // remembering it, otherwise every episode reopens on commentary or
        // a lossy default and has to be switched by hand again.
        int pref_audio = track_pref_find_audio(&ps.tracks);
        if (pref_audio >= 0) ps.cur_audio = pref_audio;
        // Next episode: stay in the language the last one was watched in.
        else {
            const int ca = chain_find_audio(&ps.tracks);
            if (ca >= 0) {
                ps.cur_audio = ca;
                char b[112];
                snprintf(b, sizeof b, "show_player: audio kept from the last episode: %.64s",
                         ps.tracks.audio[ca].label);
                plog(b);
            }
        }
    }

    // A remembered TEXT subtitle preference is applied the same way a manual
    // pick is: fetch and parse the cues now so the URL builder below sees
    // sub_is_text=true and never asks the server to burn it in. A remembered
    // preference is only ever noted from a track the user chose themselves
    // (track_pref_note_sub), so this can never surprise them with a track
    // they never picked, and it never matches a bitmap track (track_pref_
    // find_sub requires jf_sub_is_text), so it can never trigger an
    // unexpected transcode.
    // Intro / credits markers, fetched off this thread (segments.h).
    if (!live && !plex) segments_start(item->id, ps.source.id);

    if (!live && ps.have_tracks && ps.tracks.n_subs > 0) {
        int pref_sub = track_pref_find_sub(&ps.tracks);
        if (pref_sub >= 0) {
            const JFStream *st = &ps.tracks.subs[pref_sub];
            if (subs_load(item->id, ps.source.id, st->index) > 0) {
                ps.cur_sub     = pref_sub;
                ps.sub_is_text = true;
                hud_set_cc_active(true);
            }
        }
    }
    }   // online

    // Jellyfin positions use a stream-relative clock and a playback base.
    // Plex HLS keeps its raw PTS for A/V sync and maps it at position reads.
    if (ps.total_secs > 0 && resume_secs >= ps.total_secs)
        resume_secs = 0;             // stale position at/past the end: restart
    ps.play_base_us = plex?local->plex_start_us:(u64)resume_secs * 1000000ULL;
    ps.plex_part_start_us=plex?local->plex_part_start_us:0;
    if(plex) {
        const auto plan=plex_play_accepted_plan();
        const auto initial=plex_play_delivered_audio();
        const int start_ms=plan.hls_start_ms_plus_one?plan.hls_start_ms_plus_one-1:plan.offset_ms;
        ps.plex_part_duration_us=plan.part_duration_ms>0?(u64)plan.part_duration_ms*1000:0;
        ps.plex_cue_timing.seek_us=(u64)start_ms*1000;
        ps.plex_cue_timing.origin_us=plan.range_transport?MKV_TS_PTS_BASE_US:initial.video_pts_us;
        ps.plex_cue_timing.origin_valid=plan.range_transport || initial.has_video_pts;
        ps.plex_cue_route=plex_play_stats().route;
        ps.plex_cue_source=plex_choices->subtitle_method;
    }
    const PlexPlayPlan session_plan=plex?plex_play_accepted_plan():PlexPlayPlan{};
    if (resume_secs > 0) {
        char buf[48];
        snprintf(buf, sizeof(buf), "resume: start at %us", resume_secs);
        plog(buf);
    }

    char url[768];
    if (local) {
        snprintf(url, sizeof(url), "%s", local->path);   // for the error screen
        plog_url("local", url);
    } else {
        build_stream_url(url, sizeof(url), &ps, (u64)resume_secs * 10000000ULL);
        plog_url("url", url);
    }
    // An exit before playback starts still has to release a live channel's
    // stream: a tuner stays busy until the server is told.
    auto live_abort = [&]() {
        if (live && (ps.session_id[0] || ps.source.live_stream_id[0]))
            exit_reports_start(item->id, ps.session_id, 0, ps.source.live_stream_id);
    };

    // The buffering presentation starts here and runs until the first frame.
    // It reuses the detail page's artwork, which is still in video memory.
    if (!buffering_active()) buffering_begin(plex && plex_choices->transition_in?"":item->id,item->name,plex);
    player_startup_step(item->name, TR("Preparing"), TR("Initializing decoder..."));

    // Release the UI thumbnail cache (joins its fetch thread, frees ~15 MB
    // of card bitmaps) — the decoder + jitter buffer below need every MB,
    // and jbuf_alloc fails outright with the cache resident.  Re-created on
    // every exit path; the UI simply refetches its thumbs.
    if (!plex) thumb_cache_shutdown();

    // Claim the cached HUD overlay buffers before the big allocations so
    // they sit low in the heap once and forever (see player_hud.h).
    hud_overlay_alloc();
    // Same reasoning for the stats panel — and it only allocates at all when
    // the Settings toggle is on, so a normal build costs nothing.
    player_stats_reset();
    player_stats_overlay_alloc();

    crash_log("p2 vdec_open begin");
    plog("show_player: vdec_open");
    vdec_set_force_hd(live || plex); // Plex may preserve Level 4.2, including 720p60
    if (!vdec_open()) {
        plog("show_player: vdec_open FAILED");
        live_abort();
        player_startup_abort();
        vdec_close();
        if (!plex) thumb_cache_init();
        show_error(TR("VDEC init failed."), "See player_log.txt in Magnolia data/logs");
        ui_restore_rsx_state();
        return;
    }
    plog("show_player: vdec_open OK");
    crash_log("p3 vdec_open OK");

    crash_log("p4 audio_open begin");
    plog("show_player: audio_open");
    // A new title gets a fresh shot at DTS: any session veto from the
    // previous one (a coreless track, below) does not carry over.
    surround_hd_session_reset();
    // The menu sounds keep a stereo port of their own; a bitstream or an
    // 8-channel program gets the output to itself.  audio_close() resumes them.
    ui_sfx_suspend();
    // Dolby Digital output sends AC-3 frames to the receiver packed for a
    // stereo link, so it opens 2 channels.
    const bool passthrough = !plex && audio_passthrough_wanted();
    audio_passthrough_request(passthrough);
    int channels=2, eac3_pcm_channels=0;
    if(plex) {
        const auto plan=plex_play_accepted_plan();
        const auto audio=plex_play_delivered_audio();
        const auto request=native_audio_request(plex_settings);
        const bool optical=request==NativeRequest::Optical;
        const int program_channels=audio.channels>0?audio.channels:local->plex_channels;
        const auto route=native_audio_policy(request!=NativeRequest::Pcm && !plex_choices->pcm_only,optical,
            plex_settings.encode,plex_settings.dts_encoder,audio.codec,
            audio.codec==PLEX_CODEC_DTS && plan.copy_audio && !plan.dts_core_delivery &&
            plex_dts_hd(plan.source_audio),program_channels);
        const bool core=route.route==NativeRoute::Core;
        native_audio_begin_request(request,route,audio.codec,audio.channels,
            plex_choices->pcm_only || (core && plex_choices->skip_core));
        const bool opened=(!core || !plex_choices->skip_core) &&
            native_audio_open(route,optical,program_channels,audio.codec);
        if(!opened && optical && core) {
            const auto fallback=native_audio_policy(true,true,plex_settings.encode,
                plex_settings.dts_encoder,PLEX_CODEC_UNKNOWN,false,program_channels);
            native_audio_open(fallback,true,program_channels);
        }
        if(native_audio_encoded()) {
            channels=8;
            if(plan.audio==PLEX_CODEC_EAC3) eac3_pcm_channels=6;
        } else if(!optical && !plex_settings.stereo && local->plex_channels>2) {
            if(local->plex_eac3_71) {
                const auto output=audio_out_observe_primary();
                eac3_pcm_channels=audio_out_eac3_pcm_channels(&output,8);
                if(eac3_pcm_channels>2) channels=8;
            } else if(audio_out_lpcm_max_channels()>=6) channels=8;
        }
    } else if(!passthrough && surround_enabled()) channels=8;
    audio_open(channels, plex);
    if(plex && !native_audio_raw())
        magnolia_event(MAG_AUDIO_DELIVERY,s_audio_ok?native_audio_output_codec():PLEX_CODEC_UNKNOWN,
            native_audio_encoded()?3:0,s_audio_ok?native_audio_output_channels():0);
    if(plex && !native_audio_safe()) {
        player_startup_abort();
        audio_close();
        vdec_close();
        show_error("Audio output could not be restored","Restart Magnolia to recover the PCM output.");
        ui_restore_rsx_state();
        return;
    }
    if(eac3_pcm_channels && (!s_audio_ok || audio_output_channels()<6)) eac3_pcm_channels=2;
    adec_init(eac3_pcm_channels,plex && session_plan.dts_core_delivery);
    adec_start();
    plog("show_player: audio_open done");
    crash_log("p5 audio_open OK");

    player_startup_step(item->name, TR("Connecting"), TR("Connecting to stream..."));

    crash_log("p6 stream_open begin");
    plog("show_player: stream_open");
    s_wait_title = item->name;
    stream_set_wait_cb(player_stream_wait);
    if (live) stream_set_header_deadline(20);
    video_set_audio_pid(0);
    video_set_pts_origin_us(0);
    adec_set_pts_origin_us(0);
    ps.sock = plex ? PLEX_STREAM_HANDLE : stream_open(url);
    // The server can lose a channel it opened moments ago and answer the
    // stream with HTTP 500 (Jellyfin 10.11: "live stream not found").
    // Open the channel again, once, before giving up.  A refused copy has
    // also been seen to answer 500 at once (2026-10-21), so the second try
    // asks for a re-encode, and the rest of this session keeps to it.
    if (live && ps.sock < 0 && strstr(stream_last_error(), "HTTP 5")) {
        plog("live: stream refused -- reopening the channel once, re-encoded");
        ps.live_no_copy = true;
        usleep(1000 * 1000);
        http_set_first_byte_secs(60);
        const bool reopened = jellyfin_get_playback_info(item->id, media_source_id, ps.session_id,
                                                         sizeof(ps.session_id), &ps.total_secs,
                                                         NULL, &ps.source, true);
        http_set_first_byte_secs(0);
        if (reopened && ps.source.id[0]) {
            ps.total_secs = ps.source.runtime_secs = 0;
            build_stream_url(url, sizeof(url), &ps, 0);
            plog_url("url", url);
            stream_set_header_deadline(20);
            ps.sock = stream_open(url);
        }
    }
    stream_set_wait_cb(NULL);
    if (ps.sock < 0) {
        plog("show_player: stream_open FAILED");
        player_startup_abort();
        adec_stop();
        audio_close();
        vdec_close();
        if (!plex) thumb_cache_init();
        if (live) {
            // Circle during the wait is an answer, not a fault.
            if (!strstr(stream_last_error(), "Cancelled"))
                show_error(stream_last_error_ui(), TR("Live TV"));
            live_abort();
        } else {
            show_error(stream_last_error_ui(), url);
        }
        ui_restore_rsx_state();
        return;
    }
    plog("show_player: stream_open OK");
    lc_logf("stream CONNECTED sock=%d", ps.sock);
    crash_log("p7 stream_open OK");

    // From here the player loop reads the pad, and Circle stops: the hint bar
    // says so with the Circle button itself.
    player_startup_step(item->name, TR("Buffering"), TR("Streaming..."), TRN("Stop"));

    video_reset();
    display_diag_reset();   // this session's frame rate, not the last one's
    // Clear any avsync state (incl. the video-PTS base correction) left over
    // from a previous playback session so the first frame of THIS stream
    // re-latches cleanly.  Seeks/track-changes reset it via avsync_reset() in
    // the seek path; this covers session start.
    avsync_reset();

    // The upload thread stages the second slot too, but only for the blend.
    jbuf_set_front_locked(vblend_enabled() ? 2 : 1);
    // A live channel's slots hold a full 1080p picture whatever was asked
    // for: with VA-API the server sizes the output from its probe of the
    // smallest HLS variant and sends the source's 1920x1080 regardless of
    // MaxWidth/MaxHeight (2026-10-21).
    u32 alloc_w = ps.req_w, alloc_h = ps.req_h;
    if (live && alloc_w * alloc_h < 1920u * 1080u) { alloc_w = 1920; alloc_h = 1080; }
    if (!jbuf_alloc(alloc_w, alloc_h)) {
        plog("show_player: jbuf_alloc FAILED");
        live_abort();
        player_startup_abort();
        stream_close(ps.sock);
        adec_stop();
        audio_close();
        vdec_close();
        if (!plex) thumb_cache_init();
        ui_restore_rsx_state();
        show_error(TR("Not enough memory to start playback."),
                   "See player_log.txt in Magnolia data/logs");
        return;
    }
    {
        char buf[72];
        snprintf(buf, sizeof(buf), "jbuf: %d slots %ux%u ~%u KB each",
                 jbuf_cap(), alloc_w, alloc_h,
                 vid_frame_bytes(alloc_w, alloc_h) / 1024);
        plog(buf);
    }
    for (int i = 0; i < jbuf_cap(); i++) {
        char buf[64];
        snprintf(buf, sizeof(buf), "jbuf_addr: slot=%d ptr=%p", i, (void*)jbuf_slot_ptr(i));
        plog(buf);
    }
    crash_log("p8 jbuf alloc OK");

    // ---- Compressed read-ahead ring ----
    // Claimed after the jitter buffer, from whatever is left: this is the
    // buffer that decides whether a server delivering its transcode unevenly
    // stutters or not, and compressed seconds are ~75x cheaper per second
    // than decoded ones.  Half of free memory, leaving the rest for the UI,
    // the HUD and the decode path; the ring clamps itself to its own bounds
    // and halves down if the heap cannot manage the ask.
    {
        u32 total = 0, avail = 0;
        u32 want = 6u * 1024u * 1024u;          // if meminfo is unavailable
        // Three quarters, not half: the jitter buffer handed ~18 MB back
        // and this is where it does the most good.  Bounded by
        // RING_BYTES_MAX and halved down on allocation failure.
        if (meminfo_get(&total, &avail)) want = (avail / 4u) * 3u;
        // A live reserve is seconds, not minutes: 10 MB holds the longest
        // one at the highest live rate.  With full-size live slots the
        // three-quarter rule took 15 MB and left 4.6 MB, and a channel
        // change froze reopening the decoder in that (2026-10-21).
        if (live && want > LIVE_RING_BYTES_MAX) want = LIVE_RING_BYTES_MAX;
        if(plex && want>PLEX_DECODE_RESERVE) want=PLEX_DECODE_RESERVE;
        decode_ring_alloc(want);
    }

    // Video GPU blit init — allocate RSX buffers once per session.  The
    // menu background's 16 MB goes back first.
    wave_bgtex_release();
    if (!vid_gpu_init(jbuf_fw(), jbuf_fh())) {
        lc_logf("show_player: RETURN to UI -- VRAM allocation failed for the video surfaces");
        live_abort();
        player_startup_abort();
        decode_ring_free();
        jbuf_free();
        stream_close(ps.sock);
        adec_stop();
        audio_close();
        vdec_close();
        if (!plex) thumb_cache_init();
        return;
    }

    // 5 ms socket receive timeout keeps the network thread responsive
    // A local file never waits, so there is nothing to set for one.
    stream_set_timeout(ps.sock, 5000);

    // The button always reads "AUDIO" — track names are too long for the HUD
    // row; the selected track is plogged when cycled.
    // The audio chip names the track ("English \xC2\xB7 DTS-HD MA \xC2\xB7 5.1"),
    // in the version selector's words; it used to read AUDIO forever.
    {
        char w[64] = "";
        if (ps.have_tracks && ps.cur_audio >= 0 && ps.cur_audio < ps.tracks.n_audio)
            vpick_audio_words(ps.tracks.audio[ps.cur_audio].label, w, sizeof w);
        hud_init(ps.total_secs, w[0] ? w : NULL);
        if(plex) hud_set_cc_active(subs_active());
        hud_set_item_nav(have_prev, have_next);
    }
    hud_set_title(item->name);
    JFChannel live_ch;
    memset(&live_ch, 0, sizeof live_ch);
    const int live_utc = live ? jf_utc_offset_secs() : 0;
    if (live) {
        hud_set_live(true);
        const int at = xmb_livetv_index_of(item->id);
        if (at < 0 || !xmb_livetv_get(at, &live_ch))
            snprintf(live_ch.name, sizeof live_ch.name, "%s", item->name);
        live_hud_channel(&live_ch, live_utc);
    }
    plog("hud: prewarm start");
    ttf_prewarm_hud();
    plog("hud: prewarm done");

    // ---- Pre-fill: decode JBUF_PREFILL frames before display starts ----
    plog("jbuf: pre-fill start");
    player_prefill(&ps, true, 0x7FFFFFFF);

    if (!ps.playing) {
        lc_logf("show_player: RETURN to UI -- prefill ended playback (before 24p)");
        live_abort();
        player_startup_abort();
        vid_gpu_free();
        decode_ring_free();
        jbuf_free();
        stream_close(ps.sock);
        adec_stop();
        audio_close();
        vdec_close();
        if (!plex) thumb_cache_init();
        if (running) {
            ui_restore_rsx_state();
            if (!ps.open_cancelled)
                show_error(TR("Playback ended before the video started."),
                           "See player_log.txt in Magnolia data/logs");
        }
        return;
    }

    plog("jbuf: pre-fill done — starting threads");
    timing_register_vblank();

    s_lc_ps = &ps;
    lc_session_snapshot("before_decode_spawn", true);

    // ---- Spawn decode thread ----
    bool dec_ok;
    {
        dec_ok = player_spawn_decode(&ps);
        lc_logf("playback: decode thread %s playing=%d",
                dec_ok ? "STARTED" : "NOT started", (int)ps.playing);
    }

    // ---- Physical 24Hz output for 24fps film ----
    // The frame rate is known (the prefill decoded frames) and nothing is
    // presenting yet.  This runs AFTER the decode thread starts, on purpose:
    // the first hardware run did it before, nothing read the socket for the
    // ~20 s of switch + confirmation, and playback ended straight after the
    // revert.  Now the stream keeps flowing into the read-ahead ring while
    // the display changes.  The decode thread never touches the GPU or the
    // display mode, so it is safe alongside the switch.  Off unless
    // jellyfin_24p.txt says 1; every gate and the measurement that verifies
    // the switch are in display_24p.cpp.
    if (dec_ok && ps.playing && !live && (!plex || (plex_settings.auto_24hz &&
        !native_audio_raw() && !native_audio_encoded())) &&
        !(d24_mode() == D24_FILMS_ONLY && strcmp(item->type, "Episode") == 0)) {
        s_d24_title = item->name;
        lc_session_snapshot("before_24p", false);
        const char *d24_line_text =
            strcmp(item->type, "Movie") == 0   ? TR("Switching the TV to 1080p 24Hz for this film...")
          : strcmp(item->type, "Episode") == 0 ? TR("Switching the TV to 1080p 24Hz for this show...")
                                               : TR("Switching the TV to 1080p 24Hz for this video...");
        const d24_ui ui = { d24_draw_prompt, d24_poll_answer, d24_lifecycle, d24_line_text };
        const bool d24_ok = d24_session_begin(&ui);
        lc_logf("24p: session_begin returned %s", d24_ok ? "SWITCHED" : "not switched");
        lc_session_snapshot("after_24p", false);
        init_btns();
        if(eac3_pcm_channels==8) {
            const auto output=audio_out_observe_primary();
            audio_limit_eac3_pcm(audio_out_eac3_pcm_channels(&output,audio_output_channels()));
        }
    }
    if(plex) {
        player_stats_sample_audio_output();
        playback_memory_sample(PLAY_MEMORY_DECODERS);
    }

    // ---- Pre-roll: fill the read-ahead ring before the picture starts ----
    //
    // Live channels collect a bounded reserve before releasing audio/video.
    // The same reserve is rebuilt after channel changes and reconnections.
    if (ps.playing && live) player_live_preroll(&ps, true);
    // Ready (or skipped with O, or the deadline): close the ring and fade.
    // The decode thread keeps filling the ring while the outro plays.
    if (buffering_active()) buffering_finish(ps.playing);

    // ---- Spawn audio thread ----
    // The audio thread is up before the display loop is, and the steps between
    // can take a second.  Sound that starts then is that far ahead of the first
    // picture, and the catch-up drops frames: a burst of fast video.  So it waits,
    // the same way a pause does, until there is a picture to go with it.
    static volatile bool s_audio_hold;
    s_audio_hold = true;
    const u64 audio_hold_us = timing_get_us();
    AudioCtx         aud_ctx = { &ps.playing, &ps.paused, &s_audio_hold, plex };
    sys_ppu_thread_t aud_tid = 0;
    if (ps.playing) {
        int trc = sysThreadCreate(&aud_tid, audio_thread_fn,
                                  (void *)&aud_ctx,
                                  700, 32 * 1024,
                                  THREAD_JOINABLE, "jf_audio");
        if (trc != 0) {
            char buf[64];
            snprintf(buf, sizeof(buf), "show_player: aud thread_create FAILED rc=%d", trc);
            plog(buf);
            ps.playing = false;
        }
    }

    // ---- Spawn upload thread — memcpy jbuf→RSX-local off the display thread ----
    UploadCtx        upl_ctx = { &ps.playing, jbuf_fw(), jbuf_fh() };
    sys_ppu_thread_t upl_tid = 0;
    if (ps.playing) {
        int trc = sysThreadCreate(&upl_tid, upload_thread_fn,
                                  (void *)&upl_ctx,
                                  850, 32 * 1024,
                                  THREAD_JOINABLE, "jf_upload");
        if (trc != 0) {
            char buf[64];
            snprintf(buf, sizeof(buf), "show_player: upl thread_create FAILED rc=%d", trc);
            plog(buf);
            ps.playing = false;
        }
    }

    // ---- Spawn progress reporter — keeps server resume position current ----
    // It sends the /Sessions/Playing start report itself.  Sent from here it
    // blocked the display loop while the audio thread, already spawned, was
    // playing: a 6 s timeout put the first picture 4.9 s behind the sound
    // (hardware, 2026-09-27).
    // Detached, and fed only through g_prog (player_internal.h): it may still
    // be inside a slow report after this function returns.
    g_prog.playing   = false;
    g_prog.gen       = g_prog.gen + 1;
    g_prog.live        = live;
    g_prog.guide_ready = false;
    s_live_next[0]     = '\0';
    snprintf(g_prog.item, sizeof g_prog.item, "%s", item->id);
    snprintf(g_prog.sess, sizeof g_prog.sess, "%s", ps.session_id);
    snprintf(g_prog.live_id, sizeof g_prog.live_id, "%s", live ? ps.source.live_stream_id : "");
    g_prog.base_us   = ps.play_base_us;
    g_prog.paused    = ps.paused;
    g_prog.pos_valid = true;
    __sync_synchronize();
    g_prog.playing   = ps.playing;
    sys_ppu_thread_t prog_tid = 0;
    if (ps.playing && !local) {
        int trc = sysThreadCreate(&prog_tid, progress_thread_fn,
                                  (void *)(uintptr_t)g_prog.gen,
                                  1100, 32 * 1024,    // room for a guide request too
                                  0, "jf_progress");
        if (trc != 0) {
            plog("show_player: progress thread_create failed (non-fatal)");
            prog_tid = 0;
        }
    }
    if (!prog_tid && !local)
        jellyfin_report_playing(item->id, ps.session_id, ps.play_base_us * 10ULL, g_prog.live_id);

    crash_log("p9 threads started");
    lc_logf("playback: START aud=%d upl=%d prog=%d playing=%d",
            aud_tid != 0, upl_tid != 0, prog_tid != 0, (int)ps.playing);

    crash_log("p10 loop");
    // Paused-idle gate state (see below).  flip_queued: whether the previous
    // iteration queued a flip — waitflip() blocks forever if none is pending.
    // Start from a drained pipeline: the buffering screen and the 24p prompt
    // flipped outside this loop, and a wait that tracks the wrong flip keeps
    // the loop a frame ahead for the whole session (see player_flip_resync).
    player_flip_resync();
    bool flip_queued  = false;
    PlexRebuffer plex_rebuffer;
    u64 next_buffer_feedback=0;
    PlexPlaybackDiagSchedule plex_diag_schedule;
    uint64_t plex_diag_payload_bytes=0;
    unsigned plex_diag_blocked_ms=0;
    unsigned plex_diag_read_bytes=0;
    uint32_t plex_diag_sample_ms=0;
    u64 next_memory_sample=0;
    bool plex_diag_sample_initialized=false;
    auto log_plex_snapshot=[&](bool buffering,bool force=false) {
        const uint32_t now=(uint32_t)(plex_media_micros()/1000);
        if(!plex_diag_schedule.due(now,plex_play_starved(),buffering,force)) return;
        const auto metrics=plex_play_stats();
        unsigned elapsed=plex_diag_sample_initialized?(uint32_t)(now-plex_diag_sample_ms):1000u;
        if(!elapsed) elapsed=1;
        const uint64_t payload=metrics.transport.payload_bytes_total;
        const uint64_t payload_delta=payload-plex_diag_payload_bytes;
        const unsigned rate_kbps=elapsed?(unsigned)((payload_delta*8u)/elapsed):0;
        const unsigned blocked_delta=metrics.blocked_ms-plex_diag_blocked_ms;
        const unsigned callback_entry=metrics.transport.body_entry_ms;
        const unsigned callback_active_since=metrics.transport.body_active_since_ms;
        const unsigned callback_age=metrics.transport.body_callback_seen?
            (uint32_t)(now-callback_entry):0;
        const unsigned active_ms=metrics.transport.body_callback_active?
            (uint32_t)(now-callback_active_since):0;
        const int callback_state=metrics.transport.body_callback_active?
            -(int)(active_ms>(unsigned)INT32_MAX?INT32_MAX:(active_ms?active_ms:1)):
            (int)(callback_age>(unsigned)INT32_MAX?INT32_MAX:callback_age);
        int ring_packets=0;
        unsigned pcr_breaks=0,pcr_ms=0;
        decode_ring_snapshot(&ring_packets,&pcr_breaks,&pcr_ms);
        const auto accepted=plex_play_accepted_plan();
        magnolia_event(MAG_STREAM_RATE,(int)(payload_delta>INT32_MAX?INT32_MAX:payload_delta),(int)rate_kbps,
            (int)metrics.transport.body_gap_ms);
        magnolia_event(MAG_STREAM_CONSUME,(int)(metrics.read_bytes-plex_diag_read_bytes),(int)elapsed,
            (int)pcr_ms);
        magnolia_event(MAG_STREAM_SOCKET,metrics.transport.recv_requested_kib,
            metrics.transport.recv_after_kib,metrics.transport.recv_option_error);
        magnolia_event(MAG_STREAM_CALLBACK,(int)metrics.transport.body_processing_ms,
            (int)blocked_delta,callback_state);
        magnolia_event(MAG_STREAM_BUFFER,(int)(metrics.buffered/1024),
            (int)(plex_play_capacity()/1024),(int)plex_play_session_underruns());
        magnolia_event(MAG_STREAM_DECODE_BUFFER,ring_packets*TS_PACKET_SIZE/1024,
            decode_ring_cap()*TS_PACKET_SIZE/1024,(int)pcr_breaks);
        magnolia_event(MAG_STREAM_QUEUES,adec_pes_pending(),adec_pcm_available(),jbuf_count());
        u32 memory,low;
        const bool memory_valid=playback_memory_read(&memory,&low);
        magnolia_event(MAG_STREAM_STATE,accepted.kbps,memory_valid?(int)memory:-1,(int)metrics.route);
        if(accepted.range_transport) {
            const auto &range=metrics.transport;
            const int active=range.range_busy_since_ms?(int32_t)(now-range.range_busy_since_ms):0;
            const unsigned body=range.range_last_ms>range.first_body_ms?range.range_last_ms-range.first_body_ms:0;
            magnolia_event(MAG_RANGE_DELIVERY,range.first_body_ms,body,active>0?active:0);
            magnolia_event(MAG_RANGE_SCHEDULE,range.request_gap_ms,range.new_connections,range.range_sparse_requests);
            player_stats_range_position(range.range_position,player_position_us(ps)/1000,
                ps.frame_count>0 && !ps.paused && !buffering);
            const uint64_t coverage=range.range_coverage;
            magnolia_event(MAG_RANGE_CACHE,(int)((uint32_t)coverage/1024),
                (int)((coverage>>32)/1024),(int)metrics.transport.read_wait_ms);
        }
        magnolia_event(MAG_STREAM_BITRATE,accepted.source_container_kbps,
            accepted.source_kbps,accepted.kbps);
        magnolia_event(MAG_STREAM_CEILING,metrics.video_target_kbps,metrics.media_ceiling_kbps,accepted.media_scheme);
        magnolia_event(MAG_STREAM_ROUTE,(int)metrics.route,(int)metrics.fallback_stage,
            (int)metrics.fallback_result);
        const int subtitle_render=plex_choices && plex_choices->selected_subtitle<0?0:
            subs_active()?(subs_is_pgs()?2:1):
            (plex_choices && plex_choices->subtitle_method?3:0);
        magnolia_event(MAG_STREAM_SUBTITLE,plex_choices?plex_choices->subtitle_method:0,
            plex_choices?plex_choices->subtitle_result:-1,subtitle_render);
        if(native_audio_raw())
            magnolia_event(MAG_AUDIO_CLOCK,(int)(native_audio_clock()/1000),
                (int)(s_vid_picture_pts[s_vid_disp_idx]/1000),native_audio_ready_frames());
        plex_diag_payload_bytes=payload;
        plex_diag_read_bytes=metrics.read_bytes;
        plex_diag_blocked_ms=metrics.blocked_ms;
        plex_diag_sample_ms=now;
        plex_diag_sample_initialized=true;
    };
    if(plex) {
        const auto initial_metrics=plex_play_stats();
        plex_diag_payload_bytes=initial_metrics.transport.payload_bytes_total;
        plex_diag_read_bytes=initial_metrics.read_bytes;
        plex_diag_blocked_ms=initial_metrics.blocked_ms;
        plex_diag_sample_ms=(uint32_t)(plex_media_micros()/1000);
        plex_diag_sample_initialized=true;
        plex_diag_schedule.initialized=true;
        plex_diag_schedule.last_ms=plex_diag_sample_ms;
        plex_diag_schedule.was_starved=plex_play_starved();
        plex_diag_schedule.was_buffering=plex_rebuffer.holding();
    }
    const unsigned plex_reserve = plex ? (unsigned)plex_play_accepted_plan().kbps * 250u : 0;
    PlexSeekRepeat plex_seek_repeat;
    bool was_paused   = false;
    bool was_hud      = false;
    int  pause_settle = 0;   // frames still to draw after a pause-state or bar change
    bool lc_first_frame = false;

    // Live TV: a channel change waits for a quiet 600 ms (the banner follows
    // each press); live_watch.h decides when the stream must be asked for again.
    int       live_target   = -1;       // the channel a pending change is heading for
    int       live_dir      = +1;       // its direction, for stepping past dead channels
    u64       live_press_us = 0;
    // The next channel replaces this one's identity and tracks.
    auto live_adopt = [&](const JFChannel &ch) {
        snprintf(s_live_item.id,   sizeof s_live_item.id,   "%s", ch.id);
        snprintf(s_live_item.name, sizeof s_live_item.name, "%s", ch.name);
        snprintf(s_live_last_id, sizeof s_live_last_id, "%s", ch.id);
        memset(&ps.tracks, 0, sizeof ps.tracks);
        ps.have_tracks = false;
        ps.cur_audio   = -1;
        ps.cur_sub     = -1;
        ps.sub_is_text = ps.sub_is_pgs = false;
        ps.live_no_copy = false;
        hud_set_cc_active(false);
        live_ch = ch;
        s_live_next[0] = '\0';
        char b[96];
        snprintf(b, sizeof b, "live: channel -> %.40s", ch.name);
        plog(b);
    };
    u64       live_hud_us   = 0;
    LiveWatch live_w;
    live_watch_init(&live_w, timing_get_us());

    // ---- Main (display) loop ----
    bool reported_first_frame=false;
    while (running && ps.playing && !s_vdec_error) {
        const u64 frame_time=timing_get_us();
        if(plex) native_audio_poll();
        if(plex && native_audio_faulted()) {
            const int target=(int)(player_position_us(ps)/1000);
            if(session_plan.media_duration_ms==0 || target<session_plan.media_duration_ms) {
                plex_seek_ms=(int)target;
                if(native_audio_core()) plex_choices->skip_core=true;
                else plex_choices->pcm_only=true;
                plex_choices->transition_out=true;
                plex_choices->was_paused=ps.paused;
            }
            user_stopped=true;
            ps.playing=false;
            break;
        }
        if(fade_out && frame_time-fade_out>=fade_us) {
            ps.playing=false;
            break;
        }
        if(plex && frame_time>=next_memory_sample) {
            playback_memory_sample(PLAY_MEMORY_PERIODIC);
            next_memory_sample=frame_time+500000;
        }
        if(plex && !reported_first_frame && ps.frame_count>0) {
            reported_first_frame=true;
            plex_play_mark_presenting();
            magnolia_event(MAG_PLAYER_STAGE,20,1);
            if(plex_choices->subtitle_route_notice && plex_choices->audio_route_notice)
                hud_set_banner("Selected tracks unavailable","Using default audio with subtitles off",frame_time+3500000);
            else if(plex_choices->subtitle_route_notice)
                hud_set_banner("Subtitle unavailable on this route","Continuing with subtitles off",frame_time+3500000);
            else if(plex_choices->audio_route_notice)
                hud_set_banner("Selected audio unavailable","Using the default audio track",frame_time+3500000);
        }
        if(plex && plex_play_terminated()) break;
        // Bounded: a display mode change (the 24p check's revert) can leave
        // no flip pending, and an unbounded wait then froze playback on a
        // black screen for good (hardware, 2026-09-27).  A normal flip lands
        // within one vblank, so 250 ms only ever fires in that case.
        if (flip_queued && !waitflip_timeout(250000)) {
            static bool s_logged = false;
            if (!s_logged) { plog("player: flip wait timed out; continuing"); s_logged = true; }
        }
        flip_queued = false;
        sysUtilCheckCallback();

        static u64 s_loop_iter_us   = 0;
        static u64 s_loop_frame_dur = 0;
        { u64 now = timing_get_us();
          if (s_loop_iter_us) s_loop_frame_dur = now - s_loop_iter_us;
          s_loop_iter_us = now; }

        poll_buttons();
        if(plex && plex_pause_after_first && ps.frame_count>0) {
            ps.paused=true;
            plex_pause_after_first=false;
        }
        bool l2_pressed = BTN_PRESSED(l2);
        bool r2_pressed = BTN_PRESSED(r2);
        // Magnolia uses Triangle for options. The inherited player uses START.
        const bool subtitle_sync_open=plex && plex_options==6 && hud_menu_open();
        if ((plex?BTN_PRESSED(triangle):BTN_PRESSED(start)) && ps.frame_count > 0 && !subtitle_sync_open) {
            if (hud_menu_open()) {
                hud_close_menu();
                ps.menu_kind = PLAYER_MENU_NONE;
                plex_options=0;
            } else if (plex && plex_choices) {
                plex_options=plex_menu_open(*plex_choices,session_plan,1);
            } else {
                player_open_options(&ps, 0);
            }
        }

        // End-of-item auto-advance: within the last 75 s of a followed item
        // (or once its credits start), show the NEXT popup; SELECT ends this
        // session with the next-request flag set so the UI starts the
        // follower.  Episodes also count down 25 s -- from the start of the
        // credits when the server marks them (within the last 10 minutes),
        // else through the last 25 s -- and fire the request at zero.
        bool next_popup = false;
        int  auto_secs  = -1;
        in_auto_window  = false;
        if (have_next && ps.total_secs > 90) {
            const s64 pos   = (s64)(player_position_us(ps)/1000000ULL);
            const s64 total = (s64)ps.total_secs;
            const double outro = skip_credits_mode() == SKIP_OFF ? -1.0 : segments_outro_start();
            s64 cd_start = total - 25;
            if (outro > 0.0 && (s64)outro < cd_start && (s64)outro + 600 >= total)
                cd_start = (s64)outro;
            // 75, not 90 (2026-10-14): at 90 the badge came up while the story was
            // still running and gave away that the episode was ending.
            next_popup = (pos + 75 >= total) || pos >= cd_start;
            if (next_popup && auto_next && pos >= cd_start) {
                s64 rem = cd_start + 25 - pos;
                if (total - pos < rem) rem = total - pos;
                auto_secs = rem > 0 ? (int)rem : 0;
                in_auto_window = true;
            }
        }
        next_popup = next_badge_update(next_popup, auto_secs);
        if (plex && BTN_PRESSED(select)) {
            statsovl_toggle_shown();
        } else if (next_popup && BTN_PRESSED(select)) {
            plog("playing=0 reason=next_item");
            s_next_requested = true;
            ps.playing = false;
        } else if (BTN_PRESSED(select)) {
            picture_cycle_aspect();       // Fit / Fill / Stretch
        }
        if (auto_secs == 0 && ps.playing) {
            plog("playing=0 reason=next_auto");
            s_next_requested = true;
            ps.playing = false;
        }
        if (!ps.playing) break;

        // The HUD owns the D-pad (focus navigation) and X (activates the
        // focused control: play/pause, REW/FF, AUDIO, or CC), returning the
        // action to perform.
        const double seg_pos = (double)(ps.play_base_us + audio_get_clock_us()) / 1e6;
        const MediaSegment *skip_seg = (ps.paused || live || plex) ? NULL : segments_at(seg_pos);
        const SkipMode skip_mode = !skip_seg ? SKIP_OFF
            : skip_seg->type == SEG_OUTRO ? skip_credits_mode() : skip_intro_mode();
        if (skip_mode == SKIP_OFF) skip_seg = NULL;
        hud_set_skip_offered(skip_badge_update(skip_seg));
        // The picture-size panel, once open, owns the buttons.
        const bool plex_hud_visible=plex && hud_controls_visible();
        HudAction act=HUD_ACTION_NONE;
        if(subtitle_sync_open) {
            if(BTN_PRESSED(circle)) {
                plex_options=plex_menu_open(*plex_choices,session_plan,3);
                if(!save_subtitle_sync())
                    hud_set_banner("Subtitle offset is active","It could not be saved",frame_time+2000000);
            } else {
                const int delta=(int)BTN_REPEAT(right)-(int)BTN_REPEAT(left);
                const int next=subtitle_adjust_steps(plex_settings.subtitle_delay,delta,BTN_PRESSED(cross));
                if(next!=plex_settings.subtitle_delay) {
                    plex_settings.subtitle_delay=next;
                    hud_subtitle_sync(next*SUBTITLE_STEP_MS);
                }
            }
        } else if(!picture_mode_input()) act=hud_handle_input(l2_pressed,r2_pressed,ps.paused);
        if(plex && plex_choices && !hud_menu_open()) {
            if(act==HUD_ACTION_AUDIO_TRACK || act==HUD_ACTION_SUBTITLE) {
                plex_options=plex_menu_open(*plex_choices,session_plan,act==HUD_ACTION_AUDIO_TRACK?2:3);
                act=HUD_ACTION_NONE;
            }
        }
        bool confirm_plex_seek=false;
        if(plex && ps.total_secs) {
            const bool seeking=hud_scrub_focused() && !BTN_PRESSED(circle);
            const int direction=seeking?(int)btn_cur.right-(int)btn_cur.left:0;
            const int step=plex_seek_repeat.tick(direction,frame_time,NAV_DELAY_US,NAV_REPEAT_US);
            if(!seeking) {
                if(ps.plex_preview_ms>=0 && BTN_PRESSED(circle)) act=HUD_ACTION_NONE;
                ps.plex_preview_ms=-1;
                ps.seek.pending_secs=0;
            } else if(hud_is_visible()) {
                const s64 current=(s64)(player_position_us(ps)/1000);
                if(step) {
                    const s64 target=(ps.plex_preview_ms<0?current:ps.plex_preview_ms)+(s64)step*10000;
                    ps.plex_preview_ms=plex_clamp_seek_ms(target,session_plan.media_duration_ms);
                }
                if(ps.plex_preview_ms>=0 && act==HUD_ACTION_TOGGLE_PAUSE && BTN_PRESSED(cross)) {
                    confirm_plex_seek=true;
                    plex_seek_repeat={};
                    act=HUD_ACTION_NONE;
                }
            }
        }
        if(plex) {
            const bool circle=BTN_PRESSED(circle);
            const bool consumed=circle && act!=HUD_ACTION_STOP;
            const auto exit=plex_circle_exit(plex_exit_deadline,frame_time,circle,plex_hud_visible,consumed);
            if(plex_exit_hint && (!plex_exit_deadline || plex_hud_visible)) {
                hud_clear_picture_banner();
                plex_exit_hint=false;
            }
            if(exit==PlexCircleAction::Arm) {
                if(plex_hud_visible) hud_hide();
                else {
                    hud_set_picture_banner("Press Circle again to stop",nullptr);
                    plex_exit_hint=true;
                }
                act=HUD_ACTION_NONE;
            }
        }
        bool apply_plex_option=false;
        if(pending_plex_sub>=0) {
            if(const auto *sub=plex_library_poll()) {
                const bool bitmap=plex_choices->subtitles[pending_plex_sub].mode==PLEX_SUB_PGS;
                const bool loaded=sub->error==PLEX_DISC_IO_OK &&
                    (bitmap?subs_replace_pgs((const uint8_t *)sub->subtitle,(int)sub->subtitle_size):
                        subs_replace_srt(sub->subtitle))>0;
                free(plex_library_take_bitmap(sub));
                if(loaded) {
                    native_plex_sub=-1;
                    plex_choices->selected_subtitle=pending_plex_sub;
                    plex_choices->subtitle_method=sub->kind==PLEX_LIB_EXTRACT_SUBTITLE?2:1;
                    plex_choices->subtitle_result=PLEX_DISC_IO_OK;
                    ps.plex_cue_source=plex_choices->subtitle_method;
                    ps.plex_sidecar=true;
                    ps.plex_pgs_warned=false;
                    pgs_failure_reported=false;
                    player_suppress_cues(false);
                    hud_set_cc_active(true);
                    fade_in=frame_time; fade_strength=72;
                } else if(plex_subtitle_source(&session_plan,&plex_choices->subtitles[pending_plex_sub],0,1)
                          ==PLEX_SUB_SOURCE_LOCAL) {
                    plex_choices->subtitle_index=pending_plex_sub;
                    plex_choices->subtitle_use_range=true;
                    apply_plex_option=true;
                } else plex_options=plex_menu_open(*plex_choices,session_plan,PLEX_SUBTITLE_FAILURE_MENU);
                pending_plex_sub=-1;
            }
        }
        if(plex && plex_choices && plex_options && !hud_menu_open()) {
            const int kind=plex_options;
            plex_options=0;
            if(act==HUD_ACTION_MENU_SELECT) {
                const int row=hud_menu_choice();
                act=HUD_ACTION_NONE;
                if(kind==1) {
                    plex_options=plex_menu_open(*plex_choices,session_plan,plex_menu_targets[row]);
                } else if(kind==2 && row!=plex_choices->selected_audio) {
                    plex_choices->audio_id=plex_choices->audio[row].id;
                    apply_plex_option=true;
                } else if(kind==3 || kind==PLEX_SUBTITLE_FAILURE_MENU) {
                    const int index=plex_subtitle_rows[row];
                    if(index==PLEX_SUB_MENU_FIND) {
                        plex_choices->find_subtitles=true;
                        apply_plex_option=true;
                    } else if(index==PLEX_SUB_MENU_SIZE || index==PLEX_SUB_MENU_SYNC) {
                        plex_options=plex_menu_open(*plex_choices,session_plan,index==PLEX_SUB_MENU_SIZE?5:6);
                    } else if(kind==PLEX_SUBTITLE_FAILURE_MENU || index!=plex_choices->selected_subtitle) {
                        if(pending_plex_sub>=0) {
                            hud_set_banner("Loading subtitles",nullptr,frame_time+1500000);
                        } else if(index<0 || index==native_plex_sub) {
                            player_suppress_cues(index<0);
                            if(index>=0) ps.plex_sidecar=false;
                            plex_choices->selected_subtitle=index;
                            plex_choices->subtitle_method=index<0?0:3;
                            ps.plex_cue_source=plex_choices->subtitle_method;
                            hud_set_cc_active(index>=0);
                            fade_in=frame_time; fade_strength=72;
                        } else {
                            const auto &track=plex_choices->subtitles[index];
                            const auto strategy=plex_subtitle_source(&session_plan,&track,0,0);
                            magnolia_event(MAG_SUB_DELIVERY,0,track.embedded*16+track.mode,strategy);
                            PlexLibraryRequest request={};
                            if(plex_choices->server && plex_library_subtitle_request(&track,&session_plan,
                               session_plan.rating_key,&request)) {
                                if(plex_library_start(*plex_choices->server,request,0)) {
                                    pending_plex_sub=index;
                                    hud_set_banner("Loading subtitles",nullptr,frame_time+1500000);
                                } else plex_options=plex_menu_open(*plex_choices,session_plan,PLEX_SUBTITLE_FAILURE_MENU);
                            } else if(plex_subtitle_source(&session_plan,&track,0,1)==PLEX_SUB_SOURCE_LOCAL) {
                                plex_choices->subtitle_index=index;
                                apply_plex_option=true;
                            } else plex_options=plex_menu_open(*plex_choices,session_plan,PLEX_SUBTITLE_FAILURE_MENU);
                        }
                    }
                } else if(kind==5) {
                    auto settings=plex_settings;
                    settings.subtitle_size=row;
                    if(!plex_settings_save(settings))
                        hud_set_banner("Subtitle setting could not be saved",nullptr,timing_get_us()+2000000);
                }
            }
        }
        if(plex && plex_choices && ps.plex_pgs_warned && !pgs_failure_reported &&
           plex_choices->selected_subtitle>=0 && !hud_menu_open() && !apply_plex_option) {
            pgs_failure_reported=true;
            plex_options=plex_menu_open(*plex_choices,session_plan,PLEX_SUBTITLE_FAILURE_MENU);
        }
        if(plex && ps.frame_count>0 && !hud_menu_open() && ps.total_secs) {
            int delta=((int)BTN_PRESSED(r1)-(int)BTN_PRESSED(l1))*30;
            if(act==HUD_ACTION_SEEK) delta=hud_seek_delta();
            if(!fade_out && (delta || apply_plex_option || confirm_plex_seek)) {
                s64 target=confirm_plex_seek?ps.plex_preview_ms:
                    (s64)(player_position_us(ps)/1000)+(s64)delta*1000;
                plex_seek_ms=plex_clamp_seek_ms(target,session_plan.media_duration_ms);
                if(plex_choices) plex_choices->was_paused=ps.paused && !plex_rebuffer.holding();
                user_stopped=true;
                plex_choices->transition_out=true;
                fade_out=frame_time;
            }
        }
        // Settings > Skip Intros / Skip Credits, on Auto: it goes by itself.
        if (act == HUD_ACTION_NONE && skip_seg && skip_mode == SKIP_AUTO) {
            plog("segments: auto skip");
            act = HUD_ACTION_SKIP_SEGMENT;
        }
        if (act == HUD_ACTION_SKIP_SEGMENT && skip_seg) {
            segments_skipped();
            // Credits with a next item queued: go straight to it, as SELECT
            // on the NEXT badge does.  Otherwise jump to the segment's end.
            if (skip_seg->type == SEG_OUTRO && have_next) {
                plog("playing=0 reason=skip_credits_next");
                s_next_requested = true;
                ps.playing = false;
                break;
            }
            char line[80];
            snprintf(line, sizeof(line), "segments: skip %.1f -> %.1f s",
                     seg_pos, skip_seg->end_secs);
            plog(line);
            player_seek_queue_tap(&ps, (int)(skip_seg->end_secs - seg_pos + 0.999));
            act = HUD_ACTION_NONE;
        }
        if (act == HUD_ACTION_STOP) {          // O on the redesigned HUD
            plog("playing=0 reason=user_stop_circle");
            user_stopped = true;
            ps.playing = false;
            break;
        }

        // D-pad / focus-mode taps come through the HUD; queue them like any
        // tap.  R2/L2 are NOT handled here — the seek input machine owns them,
        // so their flickery digital edge can't fire spurious taps.
        if (act == HUD_ACTION_SEEK) {
            if (!plex) player_seek_queue_tap(&ps, hud_seek_delta());
            act = HUD_ACTION_NONE;
        }

        // AUDIO / CC popup menus; a track change comes back as a 0-delta
        // HUD_ACTION_SEEK — the reopen applies the new track.
        act = player_handle_menu_action(&ps, act);

        // L1 / R1, or Options' Next / Previous: the item before or after this
        // one.  Only what was armed is offered.  Going back ends the session
        // the way going on does.
        if (act == HUD_ACTION_NEXT_ITEM || act == HUD_ACTION_PREV_ITEM) {
            s_went_back = act == HUD_ACTION_PREV_ITEM;
            plog(s_went_back ? "playing=0 reason=prev_item" : "playing=0 reason=next_item_nav");
            s_next_requested = true;
            ps.playing = false;
            break;
        }

        // HD mode, undecodable copied track: either a DTS-HD MA / DTS:X track
        // with no backward-compatible core (legal, and nothing on this
        // platform decodes the extension substreams), or a TrueHD track the
        // decoder cannot make sense of at all.  Either way no audio is coming
        // out.  Veto the copy path for the rest of the session and reopen at
        // the current position — the same 0-delta reopen a track change uses
        // — which re-negotiates the stream as an AC-3 5.1 transcode.  Silence
        // is not an acceptable resting state.
        // (Not for a local file: its audio is what was downloaded, and a
        // reopen would read the same track again.)
        if (act == HUD_ACTION_NONE && !local && surround_hd_preferred() &&
            (adec_dts_no_core() || adec_truehd_no_audio())) {
            const bool dts = adec_dts_no_core();
            plog(dts ? "dts: no core substream in this track, falling back to AC-3"
                     : "truehd: no decodable audio in this track, falling back to AC-3");
            surround_hd_session_disable();
            act = HUD_ACTION_SEEK;      // 0-delta reopen applies the fallback
        }

        // The connection showed sender backoff (stream.cpp): reopen here, the
        // same 0-delta reopen, and the new connection asks for the smaller
        // receive window.  A live channel picks it up on its next open.
        if (act == HUD_ACTION_NONE && !local && !live && stream_window_reopen_take()) {
            plog("net: reopening with the smaller receive window");
            act = HUD_ACTION_SEEK;
        }

        // R2/L2 tap/hold machine + commit gate (a channel has nothing to seek in).
        if (!live && !plex) act = player_seek_input_update(&ps, act);

        // ---- Live TV ----
        const char *live_label = NULL;     // set: reopen the stream under this name
        bool        live_changed = false;
        if (live) {
            const u64 now_lv = timing_get_us();
            if (act == HUD_ACTION_CHANNEL_NEXT || act == HUD_ACTION_CHANNEL_PREV) {
                const int n = xmb_livetv_count();
                JFChannel ch;
                if (n > 1) {
                    const int cur = live_target >= 0 ? live_target : xmb_livetv_index_of(item->id);
                    live_dir      = act == HUD_ACTION_CHANNEL_NEXT ? +1 : -1;
                    const int to  = live_step_alive(cur, n, live_dir);
                    if (to >= 0 && xmb_livetv_get(to, &ch)) {
                        live_target   = to;
                        live_press_us = now_lv;
                        live_banner(&ch, live_utc);
                    }
                }
                act = HUD_ACTION_NONE;
            }
            if (live_target >= 0 &&
                livetv_debounce_ready(live_press_us, now_lv, LIVE_CHANNEL_QUIET_US)) {
                JFChannel ch;
                const int to = live_target;
                live_target = -1;
                if (to != xmb_livetv_index_of(item->id) && xmb_livetv_get(to, &ch)) {
                    live_adopt(ch);
                    live_watch_channel_changed(&live_w);
                    live_hud_next(ch.id);
                    live_label   = TR("Changing channel");
                    live_changed = true;
                }
            }
        }

        if (act == HUD_ACTION_TOGGLE_PAUSE && !live && !(plex && plex_rebuffer.holding())) {
            ps.paused = !ps.paused;
            { sys_ppu_thread_t cur_tid = 0;
              sysThreadGetId(&cur_tid);
              char buf[128];
              snprintf(buf, sizeof(buf),
                  "hud: %s clk=%lluus tid=%llu fr_dur=%lluus",
                  ps.paused ? "paused" : "resumed",
                  (unsigned long long)audio_get_clock_us(),
                  (unsigned long long)cur_tid,
                  (unsigned long long)s_loop_frame_dur);
              plog(buf); }
        }

        if(plex && ps.frame_count>0) {
            const u64 now=timing_get_us();
            int queued;
            unsigned unused;
            decode_ring_snapshot(&queued,&unused);
            const unsigned capacity=(unsigned)decode_ring_cap()*TS_PACKET_SIZE;
            unsigned reserve=plex_reserve<capacity?plex_reserve:capacity;
            if(reserve<128*1024) reserve=128*1024;
            const bool was_buffering=plex_rebuffer.holding();
            const unsigned adapter=plex_play_buffered();
            const int pictures=jbuf_count();
            const int pcm=adec_pcm_available();
            // A full adapter by itself does not mean the decode thread has
            // finished moving its burst into the reserve. Only relax the
            // target once both the adapter and downstream queues back up.
            const bool downstream_full=pictures>=jbuf_cap() && !adec_pes_queue_hungry();
            const unsigned adapter_capacity=plex_play_capacity();
            const bool adapter_full=adapter_capacity && adapter>=adapter_capacity-PLEX_TS_PACKET;
            const unsigned buffered=adapter+(unsigned)queued*TS_PACKET_SIZE;
            reserve=PlexRebuffer::recovery_reserve(reserve,buffered,adapter_full,downstream_full);
            const uint64_t range= session_plan.range_transport ? plex_play_range_coverage() : 0;
            const bool forward_ready=session_plan.range_transport?
                (uint32_t)range>=range>>32:adapter>=PLEX_HLS_TARGET;
            if(!session_plan.range_transport && was_buffering && !plex_play_input_ended() &&
               now-plex_rebuffer.holding_since>=(u64)PLEX_HLS_REFILL_MS*1000) {
                magnolia_event(MAG_PLAY_BUFFER,-2,(int)(adapter/1024),PLEX_HLS_TARGET/1024);
                hls_recovery_timeout=true;
                user_stopped=true;
                break;
            }
            const bool buffering=plex_rebuffer.update(now,!ps.paused,plex_play_input_ended(),
                buffered,reserve,pictures,
                pcm>=1024,adapter>=128*1024 && forward_ready);
            if(buffering!=was_buffering) {
                ps.paused=buffering;
                const auto transport=plex_play_stats().transport;
                magnolia_event(MAG_REBUFFER,buffering,(int)(adapter/1024),
                    (int)transport.range_last_ms);
                if(transport.range_requests) {
                    magnolia_event(MAG_RANGE_TIME,transport.read_wait_ms,transport.remux_ms,transport.dispatch_us);
                    magnolia_event(MAG_RANGE_TRANSFER,transport.range_last_bytes/1024,transport.range_last_ms,transport.request_gap_ms);
                }
                magnolia_event(MAG_QUEUE_SAMPLE,queued*TS_PACKET_SIZE/1024,jbuf_count(),adec_pcm_available());
                if(buffering) player_stats_on_plex_rebuffer();
                next_buffer_feedback=0;
                if(!buffering) hud_set_banner(nullptr,nullptr,0);
            }
            if(buffering && now>=next_buffer_feedback) {
                const unsigned goal=session_plan.range_transport?(unsigned)(range>>32):PLEX_HLS_TARGET;
                const unsigned forward=session_plan.range_transport?(uint32_t)range:adapter;
                char message[48];
                if(goal && forward<goal)
                    snprintf(message,sizeof message,"Buffering Plex video (%u%%)",forward*100/goal);
                else
                    snprintf(message,sizeof message,"Buffering Plex video");
                hud_set_banner(message,nullptr,now+1500000);
                next_buffer_feedback=now+1000000;
            }
            if(audio_clock_valid()) {
                plex_play_timeline(buffering?PLEX_TIMELINE_BUFFERING:ps.paused?PLEX_TIMELINE_PAUSED:
                    PLEX_TIMELINE_PLAYING,(unsigned)(player_position_us(ps)/1000));
            }
        }
        if(plex) log_plex_snapshot(plex_rebuffer.holding());

        if (live && !live_label) {
            const u64 now_lv = timing_get_us();
            const LiveEvent ev = live_watch_step(&live_w, now_lv, ps.paused, ps.frame_count,
                                                 ps.stream_ended,
                                                 audio_clock_valid() ? audio_get_clock_us() : 0);
            if (ev == LIVE_EV_RESUME_STALE) live_label = TR("Returning to live");
            else if (ev != LIVE_EV_NONE) {
                plog(ev == LIVE_EV_STALLED ? "live: the picture stopped" : "live: stream ended");
                live_label = TR("Reconnecting");
            }
            // The same channel asked for again and again is a stream that will
            // not stay up: stop rather than hammer the server.  A stall has its
            // own limit and waits: an ad break passes.
            if (live_label && !live_changed && ev != LIVE_EV_STALLED &&
                live_watch_looping(&live_w, now_lv)) {
                plog("playing=0 reason=live_reopen_loop");
                ps.playing = false;
                break;
            }
        }
        if (live_label) act = HUD_ACTION_SEEK;
        if (plex && act == HUD_ACTION_SEEK) act = HUD_ACTION_NONE;

        if (act == HUD_ACTION_SEEK) {
            g_prog.pos_valid = false;
            bool seek_ok;
            if (live && live_changed) {
                // A channel the server cannot open is marked dead and the
                // change carries on to the next one, a few at most.
                seek_ok = live_reopen(&ps, live_label, 1);
                for (int skip = 0; !seek_ok && skip < LIVE_SKIP_MAX &&
                                   !ps.open_cancelled && running; skip++) {
                    plog("live: channel would not open -- skipping it");
                    live_mark_dead(item->id);
                    const int n  = xmb_livetv_count();
                    const int to = live_step_alive(xmb_livetv_index_of(item->id), n, live_dir);
                    JFChannel ch;
                    if (to < 0 || !xmb_livetv_get(to, &ch)) break;
                    live_adopt(ch);
                    live_banner(&ch, live_utc);
                    ps.playing = true;
                    seek_ok = live_reopen(&ps, live_label, 1);
                }
            } else {
                seek_ok = live ? live_reopen(&ps, live_label ? live_label : TR("Waiting for the server"))
                               : player_execute_seek(&ps);
            }
            snprintf(g_prog.sess, sizeof g_prog.sess, "%s", ps.session_id);
            if (live) {
                snprintf(g_prog.item, sizeof g_prog.item, "%s", item->id);
                snprintf(g_prog.live_id, sizeof g_prog.live_id, "%s", ps.source.live_stream_id);
                live_watch_opened(&live_w, timing_get_us());
                if (seek_ok && live_changed) { live_hud_channel(&live_ch, live_utc); live_banner(&live_ch, live_utc); }
            }
            g_prog.base_us   = ps.play_base_us;
            __sync_synchronize();
            g_prog.pos_valid = seek_ok;
            if (!seek_ok) break;
            // The reopen's spinner frames flipped mid-iteration, so the one
            // this loop's wait tracks is not the last one queued.  Drain the
            // GPU (its label sits behind every queued flip's wait) and start
            // the count clean, or the loop runs a frame ahead for good.
            player_flip_resync();
        }

        // Paused-idle gate.  While paused the seek bar stays up and every
        // redrawn frame is pixel-identical, yet redrawing costs the GPU
        // clear + video quad, three rsxSync stalls, and CPU alpha-blended
        // text into RSX VRAM — at 60 Hz that churn is what makes the whole
        // player lag whenever the bar is visible.  Draw only when something
        // can have changed (input, seek/scrub activity, a landed paused
        // seek, or the pause state itself); otherwise sleep one vblank and
        // just keep polling input.  Playback (!paused) is never gated.
        if (ps.paused != was_paused) { was_paused = ps.paused; pause_settle = 2; }
        if (hud_is_visible() != was_hud) { was_hud = !was_hud; pause_settle = 2; }
        bool any_input =
            btn_cur.up || btn_cur.down || btn_cur.left || btn_cur.right ||
            btn_cur.cross || btn_cur.circle || btn_cur.square || btn_cur.triangle ||
            btn_cur.start || btn_cur.select ||
            btn_cur.l1 || btn_cur.r1 || btn_cur.l2 || btn_cur.r2 || btn_cur.l3 || btn_cur.r3;
        // Keep flipping while the system overlay is up: it is drawn on our
        // flips, so idling here would hide it while it still takes input.
        if (ps.paused && !fade_out && !fade_in && !plex_rebuffer.holding() && !any_input && act == HUD_ACTION_NONE && !g_sys_overlay &&
            !ps.show_seek_frame && ps.seek.pending_secs == 0 &&
            ps.seek.state == SEEK_IDLE && pause_settle == 0) {
            usleep(16000);
            continue;
        }
        if (pause_settle > 0) pause_settle--;

        g_prog.paused = ps.paused;
        if (live) {
            const u64 now_lv = timing_get_us();
            if (now_lv - live_hud_us >= 1000000ULL) {
                live_hud_us = now_lv;
                live_take_guide(&live_ch);
                live_hud_channel(&live_ch, live_utc);
            }
        }
        // A picture staged, or none coming soon: a stream without one still has its sound.
        if (s_audio_hold && (s_vid_frame_ready || ps.frame_count > 0 ||
                             timing_get_us() - audio_hold_us > 3000000ULL))
            s_audio_hold = false;
        player_display_frame(&ps);
        hud_scrub_bar_gpu();
        {
            // No new picture for 0.4 s while playing -- a stall, a seek, the
            // network: the spinner says so instead of a frozen frame.
            static int s_sp_fr = -1; static u64 s_sp_us = 0;
            const u64 now_sp = timing_get_us();
            // A pause restarts the timer too (the idle gate skips this block
            // while paused), or every resume flashed the spinner.
            static bool s_sp_paused = false;
            if (ps.frame_count != s_sp_fr || ps.frame_count == 0 || ps.paused || s_sp_paused) {
                s_sp_fr = ps.frame_count; s_sp_us = now_sp;
            }
            s_sp_paused = ps.paused;
            if (!ps.paused && ps.frame_count > 0 && ps.seek.state != SEEK_SCRUB &&
                now_sp - s_sp_us > 400000ULL)
                player_spinner_gpu((float)(now_sp - s_sp_us) * 1.0e-6f);
        }
        if (!lc_first_frame && ps.frame_count > 0) {
            lc_first_frame = true;
            lc_logf("playback: first frame displayed fr=%d", ps.frame_count);
        }

        if (next_popup && ps.frame_count > 0) {
            if (prompts_on_gpu()) player_draw_next_popup_gpu(auto_secs);
            else {
                // Fence the in-flight video draw before CPU framebuffer writes,
                // same as the HUD overlay does.
                rsxSync();
                player_draw_next_popup_cpu(auto_secs);
            }
        }
        if (ps.frame_count > 0 && !hud_is_visible() && !ps.paused && s_skip_badge_on) {
            const MediaSegment *seg = segments_at(
                (double)(ps.play_base_us + audio_get_clock_us()) / 1e6);
            if (seg) {
                const char *lbl = media_segment_skip_label(seg->type);
                if (prompts_on_gpu()) player_draw_skip_badge_gpu(lbl);
                else {
                    if (!next_popup) rsxSync();
                    player_draw_skip_badge_cpu(lbl);
                }
            }
        }

        if(plex && plex_choices->transition_in && !reported_first_frame && ps.frame_count>0) {
            fade_in=frame_time;
            fade_strength=255;
        }
        if(fade_out || fade_in) {
            const u64 elapsed=frame_time-(fade_out?fade_out:fade_in);
            if(!fade_out && elapsed>=fade_us) fade_in=0;
            else {
                const unsigned alpha=fade_out?(unsigned)(255*elapsed/fade_us):
                    (unsigned)(fade_strength*(fade_us-elapsed)/fade_us);
                ui_rect_gpu_draw(0,0,(int)display_width,(int)display_height,0,(u8)alpha);
                ui_card_gpu_end();
            }
        }
        flip();
        flip_queued = true;
    }

    crash_log("p11 loop exit");
    if(plex) save_subtitle_sync();
    if(pending_plex_sub>=0) plex_library_cancel();
    player_suppress_cues(false);
    {
        char buf[96];
        snprintf(buf, sizeof(buf),
            "show_player: loop exit running=%u playing=%d vdec_err=%d fr=%d",
            running, (int)ps.playing, (int)s_vdec_error, ps.frame_count);
        plog(buf);
        // Which of the loop's three conditions ended it.  "playing cleared"
        // is set by another thread or a helper; its own "playing=0 reason="
        // line just before this one says which.
        lc_logf("playback: STOP cause=%s user_stop=%d next=%d frames=%d",
                !running        ? "sysutil_exit(running=0)"
              : s_vdec_error    ? "vdec_error"
              : user_stopped    ? "user_stop"
              : s_next_requested ? "next_item"
              : "playing_cleared(see playing=0 reason=)",
                (int)user_stopped, (int)s_next_requested, ps.frame_count);
    }

    // Transcoded streams often run slightly short of RunTimeTicks, so EOF
    // can land before the countdown reaches zero.  If playback ended on its
    // own inside the countdown window, still advance to the next episode.
    if (in_auto_window && !s_next_requested && !user_stopped &&
        !ps.playing && running && !s_vdec_error) {
        plog("next_auto: eof inside countdown window");
        s_next_requested = true;
    }

    timing_shutdown();
    segments_stop();
    picture_session_end();
    ttf_extra_fonts_release();   // the subtitle-script faces go back to the menus
    player_release_cue_texture();
    hud_shutdown();

    // Final position for the server's resume bookmark — read before the
    // audio clock is torn down.
    u64 final_pos_ticks = live ? 0ULL : player_position_us(ps) * 10ULL;
    if(plex) {
        const auto &plan=session_plan;
        int position=(int)(final_pos_ticks/10000ULL);
        const bool natural=running && !user_stopped && !s_vdec_error && !plex_play_terminated();
        const bool complete=natural && ps.frame_count>0 && plex_play_input_complete() &&
            __atomic_load_n(&ps.plex_drained,__ATOMIC_ACQUIRE);
        if(complete && plan.media_duration_ms>0) {
            position=plex_movie_position(&plan,plan.part_duration_ms);
            plex_seek_ms=plex_next_part_offset(&plan);
            if(plex_seek_ms>=0) {
                plex_choices->transition_out=true;
            } else plex_finished_movie=true;
        } else if(natural && plex_seek_ms<0 && plex_play_http_failed()) {
            plex_choices->retry_https=true;
            plex_seek_ms=position;
        }
        final_pos_ticks=(u64)position*10000ULL;
        if(audio_clock_valid() || ps.frame_count>0)
            plex_play_timeline(PLEX_TIMELINE_STOPPED,(unsigned)position);
        log_plex_snapshot(plex_rebuffer.holding(),true);
        const auto final_metrics=plex_play_stats();
        magnolia_event(MAG_STREAM_EXIT,(int)final_metrics.route,
            (int)final_metrics.fallback_result,plex_play_input_ended()?1:0);
    }
    s_last_pos_secs = (u32)(final_pos_ticks / 10000000ULL);
    s_last_total_secs = ps.total_secs;

    // Signal all threads to stop, join in order: decode → audio → upload
    ps.playing = false;
    g_prog.playing = false;          // the reporter is detached: not joined
    // The Plex worker owns the transfer and cleanup. Publish cancellation
    // with the final timeline already queued, before waiting for local workers.
    if(plex) plex_play_cancel();
    usleep(16000);

    if (ps.dec_tid) {
        u64 tret;
        sysThreadJoin(ps.dec_tid, &tret);
        plog("show_player: decode thread joined");
    }
    if (aud_tid) {
        u64 tret;
        sysThreadJoin(aud_tid, &tret);
        plog("show_player: audio thread joined");
    }
    if (upl_tid) {
        u64 tret;
        sysThreadJoin(upl_tid, &tret);
        plog("show_player: upload thread joined");
    }
    crash_log("p12 threads joined");

    // The stream first: nothing reads it any more, and while it is open the
    // server keeps filling its receive buffer -- the two requests below then
    // starve on the network pool (see exit_reports_start).
    if(!plex) stream_close(ps.sock);

    // Back to the mode the session started in (24p output), before any UI --
    // the Returning screen below included -- draws again.
    // Between the episodes of a chain the TV is left where it is: the next one
    // keeps the mode if it has the same clock, and a chain that stops puts it back.
    d24_session_end(s_next_requested && s_chain_on && running);

    // What this episode was watched with, for the next one (player.h).
    if (ps.have_tracks && ps.cur_audio >= 0 && ps.cur_audio < ps.tracks.n_audio) {
        snprintf(s_chain_label, sizeof s_chain_label, "%s", ps.tracks.audio[ps.cur_audio].label);
        audio_lang(s_chain_label, s_chain_lang, sizeof s_chain_lang);
    }
    snprintf(s_chain_src, sizeof s_chain_src, "%s", ps.source.label);

    // The Returning screen (spine gate): the buffering screen's look -- the
    // item's backdrop under a veil, the Jellyfin mark and ring -- saying
    // RETURNING while the reports and the teardown run.  It takes over from
    // the player's last frame, whose flip is still pending.
    // Not between episodes: an auto-advance goes straight on to the next
    // one's buffering screen (and that playback joins these reports first).
    const bool restoring_audio=plex && native_audio_raw();
    const bool ret_screen = running && (restoring_audio ||
        (!s_next_requested && !(plex && plex_choices->transition_out)));
    if(plex && plex_choices->transition_out && flip_queued) {
        waitflip_timeout(250000);
        flip_queued=false;
        rsxSync();
    }
    if (ret_screen) {
        if (flip_queued) { waitflip_timeout(250000); flip_queued = false; }
        ui_restore_rsx_state();
        buffering_begin(item->id, item->name);
        buffering_step(restoring_audio?"Restoring audio output":TR("Returning"), false, NULL);
        buffering_frame();
    }
    const u64 ret_t0 = timing_get_us();
    lc_logf("play-session DESTROY psid=%s pos=%llus (report_stopped + stop_transcode)",
            ps.session_id[0] ? ps.session_id : "(none)",
            (unsigned long long)(final_pos_ticks / 10000000ULL));

    // Tell the server where we stopped (also finalizes Continue Watching) and
    // stop its transcode -- on a thread, so a slow server never freezes this.
    // A local file has no server session to close.
    if (!local) exit_reports_start(item->id, ps.session_id, final_pos_ticks,
                                   live ? ps.source.live_stream_id : "");

    // Free video GPU blit resources before releasing the jitter buffer
    vid_gpu_free();
    returning_pump(ret_screen);

    crash_log("p17 jbuf_free begin");
    decode_ring_free();
    jbuf_free();
    crash_log("p18 jbuf_free OK");
    returning_pump(ret_screen);
    adec_stop();
    crash_log("p15 audio_close begin");
    audio_close(ret_screen && restoring_audio?+[]{returning_pump(true);}:nullptr);
    if(plex && !native_audio_safe()) {
        plex_seek_ms=-1;
        plex_finished_movie=false;
        show_error("Audio output could not be restored","Restart Magnolia to recover the PCM output.");
    }
    crash_log("p16 audio_close OK");
    returning_pump(ret_screen);
    crash_log("p13 vdec_close begin");
    vdec_close();
    crash_log("p14 vdec_close OK");
    returning_pump(ret_screen);

    if (!plex) thumb_cache_init();
    ui_restore_rsx_state();
    // Cues belong to the title that was playing; the table itself is kept
    // for the next one (see subtitles.cpp) but its contents must not outlive
    // this playback.
    subs_clear();

    // Wait for the reports -- Continue Watching is only right once Stopped
    // has landed -- but never for long: a sick network gets 2.5 s, then the
    // UI comes back and the thread finishes on its own (the next playback
    // joins it first).
    {
        const u64 cap = s_next_requested ? 0ULL
                      : ret_screen       ? 2500000ULL : 6000000ULL;
        while (!s_exit_rep_done && timing_get_us() - ret_t0 < cap) {
            if (ret_screen) returning_pump(true);
            else            usleep(10000);
        }
        if (s_exit_rep_done) exit_reports_join();
        char b[96];
        snprintf(b, sizeof b, "show_player: exit took %llu ms (reports %s)",
                 (unsigned long long)((timing_get_us() - ret_t0) / 1000),
                 s_exit_rep_done ? "done" : "still running");
        plog(b);
    }
    if (ret_screen) {
        buffering_finish(false);     // quick fade; leaves its last flip pending
        flip_queued = true;
    }
    if(hls_recovery_timeout && running) {
        show_error("Playback stalled","Plex did not refill the playback buffer in time.");
        ui_restore_rsx_state();
    } else if (ps.frame_count == 0 && running && !user_stopped && !s_next_requested &&
        !(plex && plex_choices->retry_https)) {
        // Not one picture reached the screen: without this it just looks
        // like the player gave up and went back to the menu.
        plog(s_vdec_error ? "show_player: no picture (VDEC error)"
                          : "show_player: no picture (stream ended first)");
        show_error(TR("Playback could not start."),
                   s_vdec_error ? TR("The video decoder rejected this stream.")
                                : TR("The stream ended before the first picture."));
        ui_restore_rsx_state();
    }
    if(plex) playback_memory_sample(PLAY_MEMORY_DECODERS_CLOSED);
    crash_log("p19 done");
    plog("show_player: done");
    lc_logf("show_player: RETURN to UI (caller's screen, e.g. Home) frames=%d", ps.frame_count);
    s_lc_ps = NULL;
}

u64 player_position_us(const PlayerState &ps) {
    const u64 clock=audio_get_clock_us();
    if(!ps.plex_cue_route) return ps.play_base_us+clock;

    const bool valid=audio_clock_valid();
    u64 part=ps.plex_cue_route==PLEX_ROUTE_HLS?plex_hls_position_us(ps.plex_cue_timing,clock,valid):
        valid?ps.play_base_us+clock:ps.plex_cue_timing.seek_us;
    if(ps.plex_part_duration_us && part>ps.plex_part_duration_us) part=ps.plex_part_duration_us;
    return ps.plex_part_start_us+part;
}

int show_plex_player(const char *title,int id,int duration_ms,bool episode,const PlexPlayPlan &plan,
                     const char *subtitle,size_t subtitle_size,bool bitmap,PlexPlayerChoices &choices) {
    if(subtitle) {
        const int loaded=bitmap?subs_replace_pgs((const uint8_t *)subtitle,(int)subtitle_size):
            subs_replace_srt(subtitle);
        magnolia_event(MAG_SUBTITLE,bitmap?2:1,loaded,(int)subtitle_size);
        if(loaded<=0) {
            choices.subtitle_unreadable=true;
            return -1;
        }
    }
    // Reuse the engine's local-mode lifecycle to avoid Jellyfin reporting,
    // chapter fetches, track switching and server-side seek calls.
    static PlayerLocal input;
    static JFItem item;
    memset(&input,0,sizeof input);
    memset(&item,0,sizeof item);
    input.plex=true;
    input.req_w=(unsigned)((plan.width+15)&~15);
    input.req_h=(unsigned)((plan.height+15)&~15);
    input.plex_channels=plan.channels;
    input.plex_eac3_71=plan.audio==PLEX_CODEC_EAC3 && plan.channels==8;
    input.plex_embedded_subtitle=plan.embedded_subtitle!=PLEX_EMBEDDED_NONE;
    input.plex_start_us=(u64)plan.offset_ms*1000;
    input.plex_part_start_us=(u64)plan.part_start_ms*1000;
    if(plan.range_transport)
        input.plex_start_us=input.plex_start_us>=MKV_TS_PTS_BASE_US?
            input.plex_start_us-MKV_TS_PTS_BASE_US:0;
    input.runtime_secs=duration_ms>0?(unsigned)duration_ms/1000:0;
    snprintf(input.label,sizeof input.label,"Plex %s",plan.media_scheme==PLEX_MEDIA_HTTP?"HTTP":"HTTPS");
    snprintf(input.path,sizeof input.path,"Plex video stream");
    snprintf(item.id,sizeof item.id,"plex-%d",id);
    snprintf(item.name,sizeof item.name,"%s",title);
    snprintf(item.type,sizeof item.type,"%s",episode?"Episode":"Movie");
    plex_seek_ms=-1;
    plex_finished_movie=false;
    plex_sidecar_loaded=subtitle!=nullptr;
    plex_choices=&choices;
    show_player_run(&item,(u32)(plan.offset_ms/1000),NULL,&input);
    plex_sidecar_loaded=false;
    plex_choices=nullptr;
    return plex_finished_movie?-2:plex_seek_ms;
}
