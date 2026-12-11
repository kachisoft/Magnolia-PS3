#pragma once
#include <stdbool.h>

// Packaged resources live directly in USRDIR. Runtime files belong in data.
#define MAGNOLIA_USRDIR "/dev_hdd0/game/MGNL00001/USRDIR"
#define MAGNOLIA_CA_FILE MAGNOLIA_USRDIR "/certs/cacert.pem"
#define MAGNOLIA_ROOT MAGNOLIA_USRDIR "/data"
#define MAGNOLIA_AUTH MAGNOLIA_ROOT "/auth"
#define MAGNOLIA_RESOURCE_CACHE MAGNOLIA_AUTH "/resources"
#define MAGNOLIA_SETTINGS MAGNOLIA_ROOT "/settings"
#define MAGNOLIA_CACHE MAGNOLIA_ROOT "/cache"
#define MAGNOLIA_LIBRARY MAGNOLIA_CACHE "/library"
#define MAGNOLIA_POSTERS MAGNOLIA_CACHE "/posters"
#define MAGNOLIA_SUBTITLES MAGNOLIA_CACHE "/subtitles"
#define MAGNOLIA_LOGS MAGNOLIA_ROOT "/logs"
#define MAGNOLIA_PLAYER_LOG MAGNOLIA_LOGS "/player_log.txt"
#define MAGNOLIA_VERSION "1.0.1"

#ifdef __cplusplus
// The root argument lets host tests use disposable directories. On failure,
// failed_directory identifies the canonical directory that could not be prepared.
bool magnolia_storage_prepare(const char *root, const char **failed_directory);
#endif
