#pragma once
#include <stdint.h>

// Keep the pre-start checks independent of firmware memory access. Each
// failure reports one stable predicate and the values used to evaluate it.
struct NativePortCheck { int predicate; uint32_t expected, actual; };

// The mapper can place audio outside the first 256 MiB reservation.
// Check each page of the returned span, including any partial pages.
template<class PageSize>
bool native_port_span(uint32_t address,unsigned bytes,bool writable,const PageSize &page_size) {
    const uint64_t end=(uint64_t)address+bytes;
    if(address<0x30000000 || end>0xc0000000 || !bytes) return false;
    for(uint64_t at=address;at<end;) {
        const uint32_t size=page_size((uint32_t)at,writable);
        if(size!=0x1000 && size!=0x10000 && size!=0x100000) return false;
        at=(at&~(uint64_t)(size-1))+size;
    }
    return true;
}

template<class Config,class PageSize>
NativePortCheck native_port_check(const Config &c,unsigned channels,unsigned ready,const PageSize &page_size) {
    const unsigned blocks=channels?16:32, bytes=channels?131072:32768;
    if(c.status!=ready) return {3,ready,c.status};
    if(c.channelCount!=channels) return {4,channels,(uint32_t)c.channelCount};
    if(c.numBlocks!=blocks) return {5,blocks,(uint32_t)c.numBlocks};
    if(c.portSize!=bytes) return {6,bytes,c.portSize};
    if(c.audioDataStart&127) return {7,0,c.audioDataStart&127};
    if(c.readIndex&7) return {8,0,c.readIndex&7};
    if(!native_port_span(c.audioDataStart,bytes,true,page_size))
        return {9,bytes,c.audioDataStart};
    if(!native_port_span(c.readIndex,8,false,page_size)) return {10,8,c.readIndex};
    if(c.readIndex>=c.audioDataStart && c.readIndex<(uint64_t)c.audioDataStart+bytes)
        return {11,c.audioDataStart,c.readIndex};
    return {};
}
