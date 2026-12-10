#pragma once
#include "plex_play_plan.h"
#include <stdint.h>

struct PlexSettings {
    bool auto_24hz;
    bool stereo;
    bool stats;
    bool advanced;
    bool library_cache;
    int subtitle_size, subtitle_delay, subtitle_language;
    int safe_area_steps;
    bool bitstream=false, optical=false, encode=false, dts_encoder=false;

    constexpr PlexSettings(bool hz=false,bool s=false,bool show=false,bool details=false,
                           bool cache=true,int size=1,int delay=0,int language=0,int safe=-1)
        : auto_24hz(hz),stereo(s),stats(show),advanced(details),library_cache(cache),
          subtitle_size(size),subtitle_delay(delay),subtitle_language(language),safe_area_steps(safe) {}
};
enum { PLEX_SUBTITLE_LANGUAGES=16, PLEX_SAFE_AREA_STEPS=16 };
constexpr int SUBTITLE_STEP_MS=250;
constexpr int SUBTITLE_MAX_STEPS=120;
extern const char *const plex_subtitle_codes[PLEX_SUBTITLE_LANGUAGES];
extern const char *const plex_subtitle_languages[PLEX_SUBTITLE_LANGUAGES];
struct PlexSettingsError {
    const char *stage;
    unsigned code;
};
extern PlexSettings plex_settings;
void plex_settings_load();
bool plex_settings_save(const PlexSettings &settings);
PlexSettings plex_settings_read(const char *directory);
bool plex_settings_write(const char *directory,const PlexSettings &settings,PlexSettingsError *error=nullptr);
PlexSettingsError plex_settings_error();
// A credential fingerprint names a single durable, non-secret choice byte.
char plex_http_choice_read(const char *directory,const uint8_t key[32]);
bool plex_http_choice_write(const char *directory,const uint8_t key[32],char choice);
// Key is a digest of the server's stable identifier, independent of credentials.
PlexBitrateMode plex_bitrate_read(const char *directory,const uint8_t key[32]);
bool plex_bitrate_write(const char *directory,const uint8_t key[32],PlexBitrateMode mode);
