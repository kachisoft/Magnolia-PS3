// Shared palette roles for the inherited Jellywave renderer and interface.

#ifndef JF_THEME_H
#define JF_THEME_H

#include <ppu-types.h>
#include <stdbool.h>


typedef struct {
    /* colours — 0xRRGGBB, the renderer owns alpha */
    u32 bg;            /* RSX clear, sits under the ramp               */
    u32 bg_top, bg_bot;
    u32 accent;        /* focus glow, selection, tab underline         */
    u32 accent_alt;    /* chips, eyebrows, progress fills              */
    u32 accent_deep;   /* ramp start for the single primary action     */
    u32 wordmark;      /* "Jellyfin" in the lockup (flat fallback)     */
    u32 text, text_dim, text_faint;
    u32 panel, panel_hi, hairline, thumb_dim, track;
    u32 icon_idle, white, trim;

    /* OSK keys — optional in a .ini, defaulted from panel/white/track */
    u32 key_normal, key_sel, key_label_sel;

    /* lockup ramp — Jellyfin's official AA5CC3 -> 00A4DC pair, run twice.
     * The mark keeps the source logo's gradient axis (12,30 -> 72,63);
     * the wordmark mirrors it, cyan on the left to violet on the right. */
    u32 lk_mark_a, lk_mark_b;
    u32 lk_word_a, lk_word_b, lk_word_c, lk_word_d;

    /* Focus and scrim, added by the 2026-09-20 design revision.
     *
     * focus_ring is a cool off-white that replaces pure white on focused
     * cards.  It exists as its own token because the focus ring had been
     * borrowing XMB_KEY_SEL -- the OSK *keyboard key* colour -- which tied two
     * unrelated things to one value.
     *
     * The two scrims are the options-cross backdrop, left and right ends of a
     * horizontal gradient.  They are the first tokens with an alpha: the .ini
     * spells them "RRGGBB,0.90", and the alpha is stored here as 0-255. */
    u32 focus_ring;

    /* The item-detail header band.  Not a token the handoff defines -- it was a
     * hardcoded 412C73 in ui_info.cpp, which left a violet band sitting on a
     * gold screen under Golden Age.  The XMB wave value below is that exact
     * colour, so nothing changes under the shipping theme; this only gives
     * other themes a way to say what it should be.  If the design later names
     * this, take its value. */
    u32 detail_band;

    u32 scrim, scrim_2;
    u8  scrim_a, scrim_2_a;

    /* style scalars */
    u8  card_radius;   /* 0 | 4 | 8                                    */
    u16 chip_radius;   /* 999 = pill                                   */
    u8  glow_alpha;    /* 0-255, 0 = ring only                         */
    u8  wave_alpha;    /* 0-255, 0 = flat background                   */
    u8  trim_alpha;    /* 0 = trim off                                 */
    u8  ramp_steps;    /* primary-action sweep segments, 0 = flat      */

} Theme;

// Keep colour reads as renderer data loads. Some RSX write paths depend on
// avoiding the compiler's wider grouped stores for constant colours.
extern Theme g_theme;

/* Quality modes — see section 7 of the handoff README.  Phase 8 owns the
 * per-effect behaviour; what lives here is the mode itself, the forced-MINIMAL
 * playback clamp, and the frame-time watchdog. */
typedef enum { QUALITY_FULL = 0, QUALITY_REDUCED, QUALITY_MINIMAL } QualityMode;
extern QualityMode g_quality;
void quality_set(QualityMode m);
QualityMode quality_effective(void);         /* MINIMAL while playback is up  */
void quality_set_playback(bool active);      /* playback forces MINIMAL       */
void quality_frame_tick(float frame_ms);     /* auto-downgrade watchdog       */

/* ---- transitional shims: one per colour previously in ui_visuals.h ----
 *
 * Every draw site that used to read a compile-time colour now reads g_theme,
 * so drawing code uses the same palette throughout.
 *
 * NOTE for anyone adding a colour: a macro here turns a compile-time constant
 * into a runtime load, which changes how GCC schedules and merges the stores
 * that consume it.  Where that value ends up written into RSX local memory,
 * see the WaveVert comment in render/ui_wave.cpp -- an unpadded struct there
 * turned this into misaligned 64-bit stores and hung the console.
 */

#define XMB_BG            (g_theme.bg)
#define XMB_BG_TOP        (g_theme.bg_top)
#define XMB_BG_BOT        (g_theme.bg_bot)
#define XMB_ACCENT        (g_theme.accent)
#define XMB_ACCENT_ALT    (g_theme.accent_alt)
#define XMB_ACCENT_DEEP   (g_theme.accent_deep)
#define XMB_TEXT          (g_theme.text)
#define XMB_TEXT_DIM      (g_theme.text_dim)
#define XMB_TEXT_FAINT    (g_theme.text_faint)
#define XMB_PANEL         (g_theme.panel)
#define XMB_PANEL_HI      (g_theme.panel_hi)
#define XMB_HAIRLINE      (g_theme.hairline)
#define XMB_THUMB_DIM     (g_theme.thumb_dim)
#define XMB_TRACK         (g_theme.track)
#define XMB_ICON_IDLE     (g_theme.icon_idle)
#define XMB_WHITE         (g_theme.white)
#define XMB_TRIM          (g_theme.trim)   /* with g_theme.trim_alpha */
#define XMB_KEY_NORMAL    (g_theme.key_normal)
#define XMB_KEY_SEL       (g_theme.key_sel)
#define XMB_KEY_LABEL_SEL (g_theme.key_label_sel)

/* The focused-card ring.  Use this, NOT XMB_KEY_SEL, for anything that means
 * "the user is pointing at this" -- the OSK's selected key is a different
 * thing that merely happened to share a colour. */
#define XMB_FOCUS_RING    (g_theme.focus_ring)
#define XMB_DETAIL_BAND   (g_theme.detail_band)

/* The inherited mark and wordmark ramps. The wave uses the mark colours. */
#define XMB_LK_MARK_A     (g_theme.lk_mark_a)
#define XMB_LK_MARK_B     (g_theme.lk_mark_b)
#define XMB_LK_WORD_A     (g_theme.lk_word_a)
#define XMB_LK_WORD_B     (g_theme.lk_word_b)
#define XMB_LK_WORD_C     (g_theme.lk_word_c)
#define XMB_LK_WORD_D     (g_theme.lk_word_d)
#define XMB_WORDMARK      (g_theme.wordmark)   /* flat, for REDUCED/MINIMAL */


#endif /* JF_THEME_H */
