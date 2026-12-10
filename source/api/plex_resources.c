#include "plex_resources.h"
#include "plex_ipv4.h"
#include <string.h>
#include <stdint.h>

typedef struct { const char *p,*end; unsigned depth; PlexResourcesResult error; } Reader;
static void ws(Reader *r) { while(r->p<r->end && (*r->p==' '||*r->p=='\t'||*r->p=='\r'||*r->p=='\n')) ++r->p; }
static int hex(char c) { if(c>='0'&&c<='9') return c-'0'; if(c>='a'&&c<='f') return c-'a'+10; if(c>='A'&&c<='F') return c-'A'+10; return -1; }
static int put(char *out,size_t cap,size_t *n,unsigned c) {
    unsigned char b[4]; size_t k=0;
    if(c<0x80) b[k++]=(unsigned char)c;
    else if(c<0x800) { b[k++]=(unsigned char)(0xc0|(c>>6)); b[k++]=(unsigned char)(0x80|(c&63)); }
    else if(c<0x10000) { b[k++]=(unsigned char)(0xe0|(c>>12)); b[k++]=(unsigned char)(0x80|((c>>6)&63)); b[k++]=(unsigned char)(0x80|(c&63)); }
    else { b[k++]=(unsigned char)(0xf0|(c>>18)); b[k++]=(unsigned char)(0x80|((c>>12)&63)); b[k++]=(unsigned char)(0x80|((c>>6)&63)); b[k++]=(unsigned char)(0x80|(c&63)); }
    if(out && (*n>=cap || k>=cap-*n)) return 0;
    if(out) memcpy(out+*n,b,k);
    *n+=k; return 1;
}
static int u16(Reader *r,unsigned *v) { *v=0; for(int i=0;i<4;i++) { if(r->p==r->end) return 0; int h=hex(*r->p++); if(h<0) return 0; *v=(*v<<4)|(unsigned)h; } return 1; }
static int str(Reader *r,char *out,size_t cap) {
    size_t n=0; if(r->p==r->end || *r->p++!='"') return 0;
    while(r->p<r->end) {
        unsigned c=(unsigned char)*r->p++;
        if(c=='"') { if(out) out[n]=0; return 1; }
        if(c<32) return 0;
        if(c=='\\') {
            if(r->p==r->end) return 0;
            c=(unsigned char)*r->p++;
            if(c=='u') { unsigned v; if(!u16(r,&v)) return 0;
                if(v>=0xd800&&v<=0xdbff) { unsigned w; if(r->end-r->p<2||r->p[0]!='\\'||r->p[1]!='u') return 0; r->p+=2; if(!u16(r,&w)||w<0xdc00||w>0xdfff) return 0; v=0x10000+((v-0xd800)<<10)+(w-0xdc00); }
                else if(v>=0xdc00&&v<=0xdfff) return 0;
                c=v;
            } else if(c=='b') c=8; else if(c=='f') c=12; else if(c=='n') c=10; else if(c=='r') c=13; else if(c=='t') c=9;
            else if(c!='"'&&c!='\\'&&c!='/') return 0;
        } else if(c>=0x80) {
            unsigned need, cp;
            if(c>=0xc2&&c<=0xdf) {need=1; cp=c&31;} else if(c>=0xe0&&c<=0xef) {need=2; cp=c&15;} else if(c>=0xf0&&c<=0xf4) {need=3; cp=c&7;} else return 0;
            for(unsigned i=0;i<need;i++) { if(r->p==r->end||((unsigned char)*r->p&0xc0)!=0x80) return 0; cp=(cp<<6)|((unsigned char)*r->p++&63); }
            if((need==2&&cp<0x800)||(need==3&&cp<0x10000)||(cp>=0xd800&&cp<=0xdfff)||cp>0x10ffff) return 0;
            c=cp;
        }
        if(c==0 && out) return 0;
        if(!put(out,cap,&n,c)) { r->error=PLEX_RESOURCES_LIMIT; return 0; }
    }
    return 0;
}
static int val(Reader *r);
static int skip(Reader *r,char open,char close) {
    if(++r->depth>32) { r->error=PLEX_RESOURCES_LIMIT; return 0; } r->p++; ws(r);
    if(r->p<r->end&&*r->p==close) { r->p++; r->depth--; return 1; }
    for(;;) { if(open=='{') { if(!str(r,NULL,0)) return 0; ws(r); if(r->p==r->end||*r->p++!=':') return 0; ws(r); }
        if(!val(r)) return 0;
        ws(r); if(r->p==r->end) return 0; if(*r->p==close) { r->p++; r->depth--; return 1; } if(*r->p++!=',') return 0; ws(r); }
}
static int lit(Reader *r,const char *s) { size_t n=strlen(s); if((size_t)(r->end-r->p)<n||memcmp(r->p,s,n)) return 0; r->p+=n; return 1; }
static int val(Reader *r) {
    if(r->p==r->end) return 0;
    if(*r->p=='"') return str(r,NULL,0);
    if(*r->p=='{'||*r->p=='[') { char c=*r->p; return skip(r,c,c=='{'?'}':']'); }
    if(*r->p=='t') return lit(r,"true");
    if(*r->p=='f') return lit(r,"false");
    if(*r->p=='n') return lit(r,"null");
    if(*r->p=='-') r->p++;
    if(r->p==r->end) return 0;
    if(*r->p=='0') r->p++; else if(*r->p>='1'&&*r->p<='9') { do r->p++; while(r->p<r->end&&*r->p>='0'&&*r->p<='9'); } else return 0;
    if(r->p<r->end&&*r->p=='.') { r->p++; if(r->p==r->end||*r->p<'0'||*r->p>'9') return 0; do r->p++; while(r->p<r->end&&*r->p>='0'&&*r->p<='9'); }
    if(r->p<r->end&&(*r->p=='e'||*r->p=='E')) { r->p++; if(r->p<r->end&&(*r->p=='+'||*r->p=='-')) r->p++; if(r->p==r->end||*r->p<'0'||*r->p>'9') return 0; do r->p++; while(r->p<r->end&&*r->p>='0'&&*r->p<='9'); } return 1;
}
static int boolean(Reader *r,int *out) { if(lit(r,"true")) { *out=1; return 1; } if(lit(r,"false")) { *out=0; return 1; } return 0; }
static int safe_id(const char *s,int token) { if(!*s) return 0; for(;*s;s++) { unsigned char c=(unsigned char)*s; if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'||c=='_'||(token&&c=='.'))) return 0; } return 1; }
/* Only origin URIs are accepted. The future transport must still verify TLS and identity. */
static int uri_ok(const char *s,int *https) {
    if(!strncmp(s,"https://",8)) { *https=1; s+=8; } else if(!strncmp(s,"http://",7)) { *https=0; s+=7; } else return 0;
    if(!*s) return 0;
    const char *host=s;
    if(*s=='[') { s++; const char *p=s; int colon=0; while((*s>='0'&&*s<='9')||(*s>='a'&&*s<='f')||(*s>='A'&&*s<='F')||*s==':'||*s=='.') { if(*s==':') colon=1; s++; } if(s==p||!colon||*s++!=']') return 0; }
    else {
        const char *label=s;
        while((*s>='a'&&*s<='z')||(*s>='A'&&*s<='Z')||(*s>='0'&&*s<='9')||*s=='-'||*s=='.') {
            if(*s=='.') { if(s==label||*label=='-'||s[-1]=='-'||s-label>63) return 0; label=s+1; }
            s++;
        }
        if(s==host||s==label||*label=='-'||s[-1]=='-'||s-label>63) return 0;
    }
    if(*s==':') { unsigned port=0; s++; if(*s<'0'||*s>'9') return 0; while(*s>='0'&&*s<='9') { port=port*10+(unsigned)(*s++-'0'); if(port>65535) return 0; } if(!port) return 0; }
    if(*s=='/') s++;
    return !*s;
}
static int server_provides(const char *s) { while(*s) { const char *p=s; while(*s&&*s!=',') s++; if(s-p==6&&!memcmp(p,"server",6)) return 1; if(*s) s++; } return 0; }
static int field(Reader *r,char *key,size_t cap) { ws(r); if(!str(r,key,cap)) return 0; ws(r); if(r->p==r->end||*r->p++!=':') return 0; ws(r); return 1; }
static int sep(Reader *r,char close) { ws(r); if(r->p==r->end) return -1; if(*r->p==close) {r->p++; return 0;} if(*r->p++!=',') return -1; ws(r); return 1; }
static int conn(Reader *r,PlexResourceConnection *c) {
    unsigned seen=0; char key[64]; if(r->p==r->end||*r->p++!='{') return 0; ws(r); if(r->p<r->end&&*r->p=='}') return 0;
    for(;;) { if(!field(r,key,sizeof key)) return 0;
        if(!strcmp(key,"uri")) { if(seen&1||!str(r,c->uri,sizeof c->uri)) return 0; seen|=1; }
        else if(!strcmp(key,"local")) { if(seen&2||!boolean(r,&c->local)) return 0; seen|=2; }
        else if(!strcmp(key,"relay")) { if(seen&4||!boolean(r,&c->relay)) return 0; seen|=4; }
        else if(!strcmp(key,"address")) {
            char address[256]; if(seen&8) return 0; seen|=8;
            if(r->p<r->end && *r->p=='n') { if(!lit(r,"null")) return 0; }
            else { if(!str(r,address,sizeof address)) return 0;
                if(plex_ipv4_literal(address)) memcpy(c->ipv4,address,strlen(address)+1); }
        }
        else if(!val(r)) return 0;
        int s=sep(r,'}'); if(s<0) return 0; if(!s) break;
    }
    return (seen&1)&&uri_ok(c->uri,&c->https);
}
static int connections(Reader *r,PlexDiscoveredServer *s) {
    if(r->p==r->end||*r->p++!='[') return 0;
    ws(r); if(r->p<r->end&&*r->p==']') {r->p++; return 1;}
    for(;;) { if(s->connection_count==PLEX_RESOURCES_MAX_CONNECTIONS) {r->error=PLEX_RESOURCES_LIMIT; return 0;} if(!conn(r,&s->connections[s->connection_count++])) return 0; int n=sep(r,']'); if(n<0) return 0; if(!n) return 1; }
}
static int resource(Reader *r,PlexDiscoveredServer *s,int *server) {
    char key[64],provides[256]={0}; unsigned seen=0; if(r->p==r->end||*r->p++!='{') return 0; ws(r); if(r->p<r->end&&*r->p=='}') {r->p++; *server=0; return 1;}
    for(;;) { if(!field(r,key,sizeof key)) return 0;
        if(!strcmp(key,"name")) {if(seen&1||!str(r,s->name,sizeof s->name)) return 0; seen|=1;}
        else if(!strcmp(key,"clientIdentifier")) {if(seen&2||!str(r,s->identifier,sizeof s->identifier)) return 0; seen|=2;}
        else if(!strcmp(key,"accessToken")) {if(seen&4) return 0; seen|=4; if(r->p<r->end&&*r->p=='n') {if(!lit(r,"null")) return 0;} else if(!str(r,s->access_token,sizeof s->access_token)) return 0;}
        else if(!strcmp(key,"provides")) {if(seen&8||!str(r,provides,sizeof provides)) return 0; seen|=8;}
        else if(!strcmp(key,"owned")) {if(seen&16||!boolean(r,&s->owned)) return 0; seen|=16;}
        else if(!strcmp(key,"connections")) {if(seen&32||!connections(r,s)) return 0; seen|=32;}
        else if(!strcmp(key,"httpsRequired")) {
            int required=1;
            if(seen&64) return 0;
            seen|=64;
            if(r->p<r->end && (*r->p=='t' || *r->p=='f')) {
                if(!boolean(r,&required)) return 0;
            } else if(!val(r)) return 0;
            s->allows_insecure_media=!required;
        }
        else if(!val(r)) return 0;
        int n=sep(r,'}'); if(n<0) return 0; if(!n) break;
    }
    *server=server_provides(provides); if(!*server) return 1;
    if(!(seen&1)||!s->name[0]||!(seen&2)||!safe_id(s->identifier,0)) return 0;
    if(s->access_token[0]&&!safe_id(s->access_token,1)) return 0;
    for(const unsigned char *p=(const unsigned char *)s->name;*p;p++) if(*p<32||*p==127) return 0;
    return 1;
}
void plex_resources_clear(PlexResourceList *out) { if(out) { volatile unsigned char *p=(volatile unsigned char *)out; for(size_t i=0;i<sizeof *out;i++) p[i]=0; } }
PlexResourcesResult plex_resources_parse(const char *json,size_t len,PlexResourceList *out) {
    if(!out) return PLEX_RESOURCES_INVALID;
    plex_resources_clear(out);
    if(!json||!len) return PLEX_RESOURCES_INVALID;
    if(len>PLEX_RESOURCES_MAX_BYTES) return PLEX_RESOURCES_LIMIT;
    Reader r={json,json+len,0,PLEX_RESOURCES_INVALID}; ws(&r); if(r.p==r.end||*r.p++!='[') goto fail; ws(&r);
    if(r.p<r.end&&*r.p==']') r.p++; else for(;;) {
        if(out->count==PLEX_RESOURCES_MAX_SERVERS) {r.error=PLEX_RESOURCES_LIMIT; goto fail;}
        PlexDiscoveredServer *s=&out->servers[out->count]; int is_server=0;
        if(!resource(&r,s,&is_server)) goto fail;
        if(is_server) { for(size_t i=0;i<out->count;i++) if(!strcmp(out->servers[i].identifier,s->identifier)) {r.error=PLEX_RESOURCES_DUPLICATE; goto fail;} out->count++; }
        else { volatile unsigned char *p=(volatile unsigned char *)s; for(size_t i=0;i<sizeof *s;i++) p[i]=0; }
        int n=sep(&r,']'); if(n<0) goto fail; if(!n) break;
    }
    ws(&r); if(r.p!=r.end) goto fail; return PLEX_RESOURCES_OK;
fail: plex_resources_clear(out); return r.error;
}
