#pragma once
/* Keep focus on a valid row when a refreshed list shrinks. */
static inline int ui_server_focus(int index,int count,int direction) {
    if(count<=0) return 0;
    if(index<0) index=0;
    if(index>=count) index=count-1;
    if(direction<0 && index>0) --index;
    if(direction>0 && index<count-1) ++index;
    return index;
}
