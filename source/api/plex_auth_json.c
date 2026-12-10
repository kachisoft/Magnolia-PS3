#include "plex_auth_json.h"
#include "monocypher.h"
#include <string.h>

int plex_auth_token_is_jwt(const char *token) {
    unsigned segments = 1;
    size_t segment_len = 0;
    if (!token || !*token) return 0;
    for (const unsigned char *p = (const unsigned char *)token; *p; ++p) {
        if (*p == '.') {
            if (!segment_len || segments == 3) return 0;
            ++segments;
            segment_len = 0;
        } else if ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') ||
                   (*p >= '0' && *p <= '9') || *p == '-' || *p == '_') {
            ++segment_len;
        } else return 0;
    }
    return segments == 3 && segment_len != 0;
}

#include "plex_json_reader.h"
static int positive(Value v, uint64_t *out) {
    uint64_t x=0; if(v.type!=S_NUMBER||!v.n) return 0;
    for(size_t i=0;i<v.n;i++) { unsigned char c=(unsigned char)v.p[i]; if(c<'0'||c>'9'||x>(UINT64_MAX-(c-'0'))/10) return 0; x=x*10+(c-'0'); }
    if(!x) return 0;
    *out=x;
    return 1;
}
static int copy_safe(Value v, char *out, size_t cap, int token) {
    if(v.type!=S_STRING || !v.n || v.n>=cap) return 0;
    for(size_t i=0;i<v.n;i++) { unsigned char c=(unsigned char)v.p[i]; if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'||c=='_'||(token&&c=='.'))) return 0; }
    memcpy(out,v.p,v.n); out[v.n]=0; return 1;
}
static int parse(const char *json,size_t len,int mode,uint64_t expected,PlexPinResponse *pin,PlexPollResponse *auth,char *nonce,size_t nonce_cap) {
    if(!json||!len||len>16384) return 0;
    Reader r={json,json+len,0}; unsigned seen=0; uint64_t id=0;
    ws(&r); if(r.p==r.end||*r.p++!='{') return 0; ws(&r);
    if(r.p==r.end||*r.p=='}') return 0;
    for(;;) {
        Value k,v; if(!string(&r,&k)) return 0;
        ws(&r); if(r.p==r.end||*r.p++!=':') return 0;
        ws(&r); if(!value(&r,&v)) return 0;
        if(keyeq(k,"id")) { if((seen&1)||!positive(v,&id)) return 0; seen|=1; }
        else if(mode==0&&keyeq(k,"code")) { if((seen&2)||!copy_safe(v,pin->code,sizeof pin->code,0)||strlen(pin->code)<4) return 0; seen|=2; }
        else if(mode==1&&keyeq(k,"authToken")) { if(seen&2) return 0; seen|=2; if(v.type==S_NULL) auth->pending=1; else if(!copy_safe(v,auth->token,sizeof auth->token,1)) return 0; }
        else if(mode==2&&keyeq(k,"nonce")) { if((seen&2)||!copy_safe(v,nonce,nonce_cap,0)) return 0; seen|=2; }
        else if(mode==3&&keyeq(k,"auth_token")) { if((seen&2)||!copy_safe(v,auth->token,sizeof auth->token,1)) return 0; seen|=2; }
        ws(&r); if(r.p==r.end) return 0;
        if(*r.p=='}') { r.p++; break; }
        if(*r.p++!=',') return 0;
        ws(&r);
    }
    ws(&r); if(r.p!=r.end || !(seen&2)) return 0;
    if(mode==1) { if((seen&1)&&id!=expected) return 0; }
    else if(mode==0) { if(!(seen&1)) return 0; pin->id=id; }
    return 1;
}
int plex_auth_parse_pin(const char *json,size_t len,PlexPinResponse *out) {
    if(!out) return 0;
    memset(out,0,sizeof *out);
    if(!parse(json,len,0,0,out,NULL,NULL,0)) { memset(out,0,sizeof *out); return 0; } return 1;
}
int plex_auth_parse_poll(const char *json,size_t len,uint64_t id,PlexPollResponse *out) {
    if(!out) return 0;
    memset(out,0,sizeof *out);
    if(!id||!parse(json,len,1,id,NULL,out,NULL,0)) { crypto_wipe(out,sizeof *out); return 0; } return 1;
}

int plex_auth_parse_nonce(const char *json,size_t len,char *nonce,size_t cap) {
    if(!nonce || !cap) return 0;
    nonce[0]=0;
    if(!parse(json,len,2,0,NULL,NULL,nonce,cap)) { nonce[0]=0; return 0; }
    return 1;
}
int plex_auth_parse_refresh(const char *json,size_t len,PlexPollResponse *out) {
    if(!out) return 0;
    memset(out,0,sizeof *out);
    if(!parse(json,len,3,0,NULL,out,NULL,0)) { crypto_wipe(out,sizeof *out); return 0; }
    return 1;
}

static int identity_container(Reader *r, const char *expected) {
    int found=0;
    if(r->p==r->end || *r->p++!='{') return 0;
    ws(r);
    if(r->p<r->end && *r->p=='}') return 0;
    for(;;) {
        Value k,v;
        if(!string(r,&k)) return 0;
        ws(r); if(r->p==r->end || *r->p++!=':') return 0;
        ws(r); if(!value(r,&v)) return 0;
        if(keyeq(k,"machineIdentifier")) {
            size_t n=strlen(expected);
            if(found || v.type!=S_STRING || v.n!=n || memcmp(v.p,expected,n)) return 0;
            found=1;
        }
        ws(r); if(r->p==r->end) return 0;
        if(*r->p=='}') { r->p++; break; }
        if(*r->p++!=',') return 0;
        ws(r);
    }
    return found;
}
int plex_pms_identity_matches(const char *json,size_t len,const char *expected) {
    if(!json || !len || len>16384 || !expected || !*expected) return 0;
    Reader r={json,json+len,0}; int found=0;
    ws(&r); if(r.p==r.end || *r.p++!='{') return 0;
    ws(&r);
    for(;;) {
        Value k,v;
        if(!string(&r,&k)) return 0;
        ws(&r); if(r.p==r.end || *r.p++!=':') return 0;
        ws(&r);
        if(keyeq(k,"MediaContainer")) {
            if(found || !identity_container(&r,expected)) return 0;
            found=1;
        } else if(!value(&r,&v)) return 0;
        ws(&r); if(r.p==r.end) return 0;
        if(*r.p=='}') { r.p++; break; }
        if(*r.p++!=',') return 0;
        ws(&r);
    }
    ws(&r); return found && r.p==r.end;
}
