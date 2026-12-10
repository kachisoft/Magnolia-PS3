// Magnolia Velvet palette. The Jellywave animation keeps its existing renderer.

#include "theme.h"
#include "velvet.h"
#include "plog.h"

Theme g_theme = {
    Velvet::background,  // clear
    Velvet::panel, Velvet::background,
    Velvet::focus, Velvet::lavender, Velvet::wave_deep,
    Velvet::lavender,     // flat wordmark
    Velvet::text, Velvet::secondary, Velvet::secondary,
    Velvet::panel, Velvet::selected, Velvet::border,
    Velvet::panel, Velvet::selected, Velvet::secondary,
    Velvet::text, Velvet::border,
    Velvet::panel, Velvet::focus, Velvet::background,  // keyboard
    Velvet::lavender, Velvet::wave_mid,
    Velvet::lavender, Velvet::text, Velvet::focus, Velvet::lavender,
    Velvet::focus, Velvet::selected,
    Velvet::background, Velvet::background,
    230, 168,
    4, 999, 115, 28, 0, 12,
};

QualityMode g_quality = QUALITY_FULL;

static bool s_playback = false;
static int  s_slow_frames = 0;

void quality_set(QualityMode m) {
    if (m < QUALITY_FULL)    m = QUALITY_FULL;
    if (m > QUALITY_MINIMAL) m = QUALITY_MINIMAL;
    g_quality = m;
    s_slow_frames = 0;
}

void quality_set_playback(bool active) {
    s_playback = active;
    s_slow_frames = 0;
}

// Playback wins every argument — section 7 says forced to MINIMAL, always.
QualityMode quality_effective(void) {
    return s_playback ? QUALITY_MINIMAL : g_quality;
}

// Auto-downgrade watchdog: 30 consecutive frames over 20ms outside playback
// drops one level.  Never climbs back automatically within a session, so a
// single rough patch cannot start the UI oscillating between tiers.
void quality_frame_tick(float frame_ms) {
    if (s_playback || g_quality >= QUALITY_MINIMAL) { s_slow_frames = 0; return; }

    if (frame_ms <= 20.0f) { s_slow_frames = 0; return; }

    if (++s_slow_frames < 30) return;

    s_slow_frames = 0;
    g_quality = (QualityMode)(g_quality + 1);
    plog(g_quality == QUALITY_REDUCED
        ? "quality: 30 frames over 20ms - dropped to REDUCED"
        : "quality: 30 frames over 20ms - dropped to MINIMAL");
}
