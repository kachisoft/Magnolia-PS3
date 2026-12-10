#pragma once
bool ui_plex_library_open();
void ui_plex_library_close();
bool ui_plex_library_visible();
bool ui_plex_library_busy();
bool ui_plex_library_take_player_return();
enum class PlexLibraryExit { None, ChangeServer, SignOut };
PlexLibraryExit ui_plex_library_take_exit();
void ui_plex_library_tick(bool input);
void ui_plex_library_present_artwork(bool frame_ready);
void ui_plex_library_gpu();
void ui_plex_library_draw();

bool ui_plex_library_video_loading();
