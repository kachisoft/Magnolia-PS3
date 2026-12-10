#pragma once
#include "plex_playback_transport.h"

PlexDiscoveryIO plex_range_play(const PlexLibraryServer *server,const char *ca,
    volatile int *cancelled,const char *session,PlexPlayPlan *plan,
    PlexMediaWrite sink,void *context,bool *subtitle_missing,PlexTransportStats *stats);
