#pragma once

struct PlexSynopsisLayout {
    int first_y, pitch, visible_lines;

    int scroll_limit(int lines) const {
        return visible_lines && lines>visible_lines?lines-visible_lines:0;
    }
};

// All positions are in framebuffer pixels. The two text blocks use centered
// rows, so reserve the full descender area and a gap above the next row.
inline PlexSynopsisLayout plex_synopsis_layout(int first_y,int next_y,int preferred_pitch,
    int line_height,int next_line_height,int gap) {
    const int pitch=preferred_pitch>line_height?preferred_pitch:line_height+1;
    const int last_y=next_y-(next_line_height+1)/2-gap-(line_height+1)/2;
    return {first_y,pitch,last_y>=first_y?1+(last_y-first_y)/pitch:0};
}
