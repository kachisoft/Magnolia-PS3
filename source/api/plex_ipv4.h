#pragma once
/* Accept only canonical dotted IPv4, never octal, shorthand or a hostname. */
static inline int plex_ipv4_literal(const char *s) {
    if(!s || !*s) return 0;
    for(int part=0;part<4;part++) {
        unsigned n=0, digits=0;
        const char *begin=s;
        while(*s>='0' && *s<='9') { if(++digits>3) return 0; n=n*10+(unsigned)(*s++-'0'); }
        if(!digits || n>255 || (digits>1 && *begin=='0')) return 0;
        if(part<3) { if(*s++!='.') return 0; } else if(*s) return 0;
    }
    return 1;
}
