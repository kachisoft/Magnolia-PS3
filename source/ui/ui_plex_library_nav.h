#pragma once

struct PlexLibraryNavigation {
    enum { max_depth=8 };
    int depth=0;
    unsigned generation=0;

    bool push() {
        if(depth==max_depth) return false;
        ++depth;
        return true;
    }
    void back() { if(depth>0) --depth; }
    void invalidate() { ++generation; }
    bool accepts(unsigned completed) const { return depth>0 && completed==generation; }
};
