#pragma once
#include "plex_library.h"
#include <limits.h>
#include <string.h>

struct PlexGridLayout {
    int x,y,width,height,pitch_x,pitch_y,columns;
    enum { rows=2 };
};

inline PlexGridLayout plex_grid_layout(int x,int y,int w,int h,int par_num,int par_den,bool wide) {
    if(par_num<=0 || par_den<=0) par_num=par_den=1;
    const bool crt=(long long)w*par_num*2 < (long long)h*par_den*3;
    const int columns=wide?(crt?3:4):(crt?(w>=540?4:3):(w>=960?6:5));
    const int left=w/25;
    const int top=h/8;
    const int pitch_x=(w-2*left)/columns;
    const int pitch_y=(h*3/4-top)/PlexGridLayout::rows;
    const int ratio_w=wide?16:2,ratio_h=wide?9:3;
    int cw=pitch_x-w/60;
    int ch=(int)((long long)cw*ratio_h*par_num/(ratio_w*par_den));
    const int max_h=pitch_y-(wide?h/28:h/45);
    if(ch>max_h) {
        ch=max_h;
        cw=(int)((long long)ch*ratio_w*par_den/(ratio_h*par_num));
    }
    return {x+left+(pitch_x-cw)/2,y+top,cw,ch,pitch_x,pitch_y,columns};
}

// Indices refer to the PMS collection, not to the position in a local page.
// Keep a fixed window around the viewport. Re-fetch evicted ranges as needed.
struct PlexGridWindow {
    enum { slots=4*PLEX_LIBRARY_PAGE };
    struct Entry { int tag; PlexLibraryItem item; } entries[slots]{};
    int high=0,end=-1;
    bool loaded=false;

    const Entry *at(int index) const {
        if(index<0 || index>=INT_MAX || (end>=0 && index>=end)) return nullptr;
        const auto &entry=entries[index%slots];
        return entry.tag==index+1?&entry:nullptr;
    }
    const PlexLibraryItem *item(int index) const {
        const auto *entry=at(index);
        return entry && entry->item.type!=PLEX_MEDIA_UNKNOWN?&entry->item:nullptr;
    }
    void accept(const PlexLibraryPage &page) {
        const int finish=page.offset+page.span;
        for(int i=page.offset;i<finish;i++) {
            auto &entry=entries[i%slots];
            entry.tag=i+1;
            entry.item.type=PLEX_MEDIA_UNKNOWN;
        }
        for(int i=0;i<page.count;i++) entries[(page.offset+page.rows[i].source_index)%slots].item=page.rows[i];
        if(finish>high) high=finish;
        if(!page.next) end=finish;
        loaded=true;
    }
    int limit(int columns) const {
        if(end>=0) return end;
        return high<INT_MAX-columns-1?high+columns:INT_MAX-1;
    }
    int missing(int first,int stop) const {
        if(first<0) first=0;
        if(end>=0 && stop>end) stop=end;
        for(int i=first;i<stop;i++) if(!at(i)) return i;
        return -1;
    }
};

inline int plex_grid_top(int top,int focus,int columns) {
    const int row=focus/columns;
    if(row<top) return row;
    return row>=top+PlexGridLayout::rows?row-PlexGridLayout::rows+1:top;
}
inline int plex_grid_move(const PlexGridWindow &window,int focus,int columns,int x,int y) {
    const int count=window.limit(columns);
    if(count<=0 || (!x && !y)) return focus;
    int target=focus+x+y*columns;
    if(y>0 && target>=count && focus/columns<(count-1)/columns) target=count-1;
    const int step=y?y*columns:x;
    while(target>=0 && target<count) {
        if(!window.at(target) || window.item(target)) return target;
        target+=step;
    }
    return focus;
}

// Prioritize the visible rows. Near the edge, prefetch one more row. On the
// way back through an evicted range, start far enough back to refill the
// next few rows at once instead of fetching a new page on every Up press.
inline int plex_grid_fetch_offset(const PlexGridWindow &window,int first,int focus,int columns,bool prefetch) {
    if(!window.loaded) return 0;
    const int stop=first+columns*PlexGridLayout::rows;
    const int missing=window.missing(prefetch?stop:first,prefetch?stop+columns:stop);
    if(missing<0) return -1;
    if(prefetch) return missing<=window.high?missing:-1;
    const int lookback=PLEX_LIBRARY_PAGE-columns;
    int offset=missing<focus && first>lookback?first-lookback:missing;
    while(offset<missing && window.at(offset)) ++offset;
    return offset;
}

struct PlexPosterKeys {
    enum { capacity=24 };
    struct Key { char path[160]; bool wide; unsigned age; } keys[capacity]{};
    unsigned clock=0;
    int find(const char *path,bool wide) const {
        if(!*path) return -1;
        for(int i=0;i<capacity;i++)
            if(keys[i].wide==wide && !strcmp(keys[i].path,path)) return i;
        return -1;
    }
    void touch(int slot) { keys[slot].age=++clock; }
    int victim(const bool *visible) const {
        int oldest=-1;
        for(int i=0;i<capacity;i++) {
            if(!*keys[i].path) return i;
            if(!visible[i] && (oldest<0 || clock-keys[i].age>clock-keys[oldest].age)) oldest=i;
        }
        return oldest;
    }
};
