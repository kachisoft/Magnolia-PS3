#pragma once
#include <stdint.h>

// Row focus is independent of track selection and retained for each column.
struct PlexTrackPicker {
    static constexpr int page_size=4;
    bool open=false;
    int column=0;
    int focus[2]={}, top[2]={};

    static bool columns(int height,int safe_width,int safe_height,unsigned par_num,unsigned par_den) {
        return height>=720 && par_num && par_den &&
            (uint64_t)safe_width*par_num*2 >= (uint64_t)safe_height*par_den*3;
    }

    static int row_y(int safe_height,int row) { return safe_height*(26+13*row)/100; }

    void move(int side,int row,int count) {
        if(count<1) {
            focus[side]=top[side]=0;
            return;
        }
        int next=focus[side]+row;
        if(next<0) next=0;
        if(next>=count) next=count-1;
        focus[side]=next;
        const int last_top=count>page_size?count-page_size:0;
        if(top[side]>last_top) top[side]=last_top;
        if(next<top[side]) top[side]=next;
        if(next>=top[side]+page_size) top[side]=next-page_size+1;
    }
};
