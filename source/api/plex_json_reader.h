#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
typedef struct { const char *p, *end; int depth; } Reader;
typedef struct { const char *p; size_t n; int type; } Value;
enum { S_STRING=1, S_NUMBER, S_NULL, S_OTHER };
static inline void ws(Reader *r) { while (r->p<r->end && (*r->p==' '||*r->p=='\t'||*r->p=='\r'||*r->p=='\n')) r->p++; }
static inline int hex(char c) { return (c>='0'&&c<='9')||(c>='a'&&c<='f')||(c>='A'&&c<='F'); }
static inline int string(Reader *r, Value *v) {
    if (r->p==r->end || *r->p++!='"') return 0;
    const char *begin=r->p;
    while (r->p<r->end) {
        unsigned char c=(unsigned char)*r->p++;
        if (c=='"') { v->p=begin; v->n=(size_t)(r->p-begin-1); v->type=S_STRING; return 1; }
        if (c<0x20) return 0;
        if (c>=0x80) {
            unsigned need; uint32_t cp;
            if (c>=0xc2 && c<=0xdf) { need=1; cp=c&0x1f; }
            else if (c>=0xe0 && c<=0xef) { need=2; cp=c&0x0f; }
            else if (c>=0xf0 && c<=0xf4) { need=3; cp=c&0x07; }
            else return 0;
            for (unsigned i=0; i<need; ++i) {
                if (r->p==r->end || ((unsigned char)*r->p&0xc0)!=0x80) return 0;
                cp=(cp<<6)|((unsigned char)*r->p++&0x3f);
            }
            if ((need==2&&cp<0x800)||(need==3&&cp<0x10000)||
                (cp>=0xd800&&cp<=0xdfff)||cp>0x10ffff) return 0;
        }
        if (c=='\\') {
            if (r->p==r->end) return 0;
            c=(unsigned char)*r->p++;
            if (c=='u') { for (int i=0;i<4;i++) if (r->p==r->end || !hex(*r->p++)) return 0; }
            else if (!c || !strchr("\"\\/bfnrt", c)) return 0;
        }
    }
    return 0;
}
static inline int value(Reader *, Value *);
static inline int composite(Reader *r, char open, char close) {
    if (++r->depth>16) return 0;
    r->p++; ws(r);
    if (r->p<r->end && *r->p==close) { r->p++; r->depth--; return 1; }
    for (;;) {
        Value v;
        if (open=='{') {
            if (!string(r,&v)) return 0;
            ws(r); if (r->p==r->end || *r->p++!=':') return 0;
        }
        ws(r); if (!value(r,&v)) return 0;
        ws(r); if (r->p==r->end) return 0;
        if (*r->p==close) { r->p++; r->depth--; return 1; }
        if (*r->p++!=',') return 0;
        ws(r);
    }
}
static inline int literal(Reader *r, const char *s) {
    size_t n=strlen(s); if ((size_t)(r->end-r->p)<n || memcmp(r->p,s,n)) return 0;
    r->p+=n; return 1;
}
static inline int value(Reader *r, Value *v) {
    if (r->p==r->end) return 0;
    v->p=r->p; v->n=0; v->type=S_OTHER;
    if (*r->p=='"') return string(r,v);
    if (*r->p=='{' || *r->p=='[') { char c=*r->p; return composite(r,c,c=='{'?'}':']'); }
    if (*r->p=='n') { if (!literal(r,"null")) return 0; v->type=S_NULL; return 1; }
    if (*r->p=='t') return literal(r,"true");
    if (*r->p=='f') return literal(r,"false");
    const char *start=r->p;
    if (*r->p=='-') r->p++;
    if (r->p==r->end) return 0;
    if (*r->p=='0') r->p++;
    else if (*r->p>='1'&&*r->p<='9') { do r->p++; while (r->p<r->end&&*r->p>='0'&&*r->p<='9'); }
    else return 0;
    if (r->p<r->end && *r->p=='.') { r->p++; if (r->p==r->end||*r->p<'0'||*r->p>'9') return 0; do r->p++; while(r->p<r->end&&*r->p>='0'&&*r->p<='9'); }
    if (r->p<r->end && (*r->p=='e'||*r->p=='E')) { r->p++; if(r->p<r->end&&(*r->p=='+'||*r->p=='-')) r->p++; if(r->p==r->end||*r->p<'0'||*r->p>'9') return 0; do r->p++; while(r->p<r->end&&*r->p>='0'&&*r->p<='9'); }
    v->p=start; v->n=(size_t)(r->p-start); v->type=S_NUMBER; return 1;
}
static inline int keyeq(Value k, const char *s) { size_t n=strlen(s); return k.n==n && !memcmp(k.p,s,n); }
