#pragma once

// Shared row-major grid placement. A negative relative index is used by
// scroll transitions to draw the outgoing row above the logical viewport.
static inline void grid_cell_at(int relative,int columns,int x,int y,
                                int pitch_x,int pitch_y,int &cx,int &cy) {
    const int row=relative>=0?relative/columns:-((-relative+columns-1)/columns);
    cx=x+(relative-row*columns)*pitch_x;
    cy=y+row*pitch_y;
}
