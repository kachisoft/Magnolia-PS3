#pragma once

// Where to break a line of server text (a synopsis, a description).
//
// The text is UTF-8 and may be Japanese: kana and kanji are written without spaces, so a line
// may break after any of them, and a break must never fall inside a multi-byte sequence.
// Pure C so tests/test_line_break.c compiles this exact file.

#include <stddef.h>
#include <string.h>

typedef int (*lb_width_fn)(const char *utf8_char, void *ctx);   // pixel width of one character

// 1 for a character a line may break after without a space: CJK ideographs and kana, CJK
// punctuation and the full-width forms.  `p` points at its first byte.
static inline int lb_is_cjk(const unsigned char *p)
{
    if (p[0] < 0xE3 || p[0] > 0xEF) return 0;
    if (!p[1] || !p[2]) return 0;
    const unsigned cp = ((unsigned)(p[0] & 0x0F) << 12) | ((unsigned)(p[1] & 0x3F) << 6) | (unsigned)(p[2] & 0x3F);
    return (cp >= 0x2E80 && cp <= 0xA4CF) || (cp >= 0xFF00 && cp <= 0xFFEF);
}

// The number of bytes of `p` that make up its next line: the longest prefix that fits `max_w`,
// broken at a space or after a CJK character; the whole of `p` when it all fits.  At most `cap`
// bytes (the caller's buffer), and at least one character, so a caller always advances.
static inline int lb_fit(const char *p, int max_w, int cap, lb_width_fn width, void *ctx)
{
    int fit = 0, brk = -1, wpx = 0;
    while (p[fit]) {
        const unsigned char c = (unsigned char)p[fit];
        const int n = c < 0x80 ? 1 : c < 0xC0 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        if (fit + n > cap) break;                       // out of room in the caller's buffer
        char one[5] = { 0, 0, 0, 0, 0 };
        int j = 0;
        for (; j < n && p[fit + j]; j++) one[j] = p[fit + j];
        if (j < n) { fit += j; break; }                 // a truncated sequence at the very end: take it whole
        wpx += width(one, ctx);
        if (wpx > max_w) {
            if (c == ' ') brk = fit;                  // a space past the edge is where the line ends
            break;
        }
        if (c == ' ') brk = fit;
        fit += n;
        if (lb_is_cjk((const unsigned char *)p + fit - n)) brk = fit;
    }
    if (!p[fit]) return fit;                            // the rest fits
    if (brk > 0) return brk;
    return fit > 0 ? fit : (p[0] ? ((unsigned char)p[0] < 0xC0 ? 1 : (unsigned char)p[0] < 0xE0 ? 2 : (unsigned char)p[0] < 0xF0 ? 3 : 4) : 0);
}

static inline int lb_space(char c)
{
    return c==' ' || c=='\t' || c=='\r' || c=='\n';
}

static inline const char *lb_skip_space(const char *p)
{
    while(lb_space(*p)) ++p;
    return p;
}

// Fit a complete font run, including any suffix, before looking for a
// word boundary. Isolated glyph widths lose fractional advances and kerning.
static inline size_t lb_run_prefix(const char *p,char *out,size_t limit,const char *suffix,
                                   int max_w,lb_width_fn measure,void *ctx)
{
    size_t lo=0,hi=limit;
    while(lo<hi) {
        const size_t mid=lo+(hi-lo+1)/2;
        size_t end=mid;
        while(end && ((unsigned char)p[end]&0xc0)==0x80) --end;
        memcpy(out,p,end);
        strcpy(out+end,suffix);
        if(measure(out,ctx)<=max_w) lo=mid;
        else hi=mid-1;
    }
    while(lo && ((unsigned char)p[lo]&0xc0)==0x80) --lo;
    if(p[lo] && !lb_space(p[lo])) {
        size_t word=0;
        for(size_t i=0;i<lo;++i) {
            if(lb_space(p[i])) word=i;
            else if(i+3<=lo && lb_is_cjk((const unsigned char *)p+i)) word=i+3;
        }
        if(word) lo=word;
    }
    while(lo && lb_space(p[lo-1])) --lo;
    memcpy(out,p,lo);
    strcpy(out+lo,suffix);
    return lo;
}

// Produce one display line and return the input for the next one.
// Only the final visible line receives a measured ellipsis.
static inline const char *lb_wrap_line(const char *p,char *out,size_t cap,int max_w,int final,
                                       lb_width_fn measure,void *ctx)
{
    p=lb_skip_space(p);
    if(!cap) return p;
    const size_t span=strcspn(p,"\r\n");
    const size_t cap_without_nul=cap-1;
    size_t take=lb_run_prefix(p,out,span<cap_without_nul?span:cap_without_nul,"",max_w,measure,ctx);
    const char *next=p+take;
    if(!take && *next) {
        // An undersized panel may fit no glyph. Still advance a whole codepoint.
        do { ++next; } while(((unsigned char)*next&0xc0)==0x80);
    }
    next=lb_skip_space(next);
    if(final && *next && cap>=4 && measure("...",ctx)<=max_w) {
        if(take>cap-4) take=cap-4;
        lb_run_prefix(p,out,take,"...",max_w,measure,ctx);
    }
    return next;
}

// Fit a label in logarithmically many measurements. The mutable buffer holds
// complete codepoints and has space for the ellipsis and its terminator.
static inline void lb_ellipsize(char *label,size_t capacity,int max_width,lb_width_fn measure,void *ctx)
{
    const size_t len=strlen(label);
    if(capacity<4 || measure(label,ctx)<=max_width) return;
    size_t low=0, high=len<capacity-4?len:capacity-4;
    while(low<high) {
        const size_t mid=low+(high-low+1)/2;
        size_t at=mid;
        while(at && ((unsigned char)label[at]&0xc0)==0x80) --at;
        char tail[4];
        memcpy(tail,label+at,sizeof tail);
        memcpy(label+at,"...",4);
        const int fits=measure(label,ctx)<=max_width;
        memcpy(label+at,tail,sizeof tail);
        if(fits) low=mid;
        else high=mid-1;
    }
    while(low && ((unsigned char)label[low]&0xc0)==0x80) --low;
    memcpy(label+low,"...",4);
    if(!low && measure(label,ctx)>max_width) label[0]=0;
}
