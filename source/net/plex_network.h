#pragma once

// Initialize stock LV2 networking and curl once, on demand. Shutdown belongs
// to the shell after all account, discovery, library and playback joins.
bool plex_network_ready();
void plex_network_shutdown();
