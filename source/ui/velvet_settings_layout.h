#pragma once

struct VelvetSettingsLayout {
    int left, top, width, height;
    bool compact;

    int x(int percent) const { return left + width * percent / 100; }
    int y(int percent) const { return top + height * percent / 100; }
    int tab_left(int tab) const { return x(7 + tab * 17); }
    int tab_width() const { return width * 16 / 100; }
    int row_top(int visible_index) const { return y(32) + height * (compact?7:8) * visible_index / 100; }
    int row_height() const { return height * (compact?6:7) / 100; }
};
