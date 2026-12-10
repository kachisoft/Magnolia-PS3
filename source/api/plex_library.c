#include "plex_library.h"
#include "plex_play_plan.h"
#include <strings.h>
#include "plex_json_reader.h"
#include "json_unescape.h"
#include <limits.h>
#include <stdio.h>

static int digits(const char *s, size_t n) {
    int result=0;
    if(!n) return -1;
    for(size_t i=0;i<n;i++) {
        int d=s[i]-'0';
        if(d<0 || d>9 || result>(INT_MAX-d)/10) return -1;
        result=result*10+d;
    }
    return result;
}
static int watch_id(const char *id) {
    return strnlen(id,25)==24 && strspn(id,"0123456789abcdef")==24;
}

static int safe_thumb(const char *s) {
    const char prefix[]="/library/metadata/";
    if(strncmp(s,prefix,sizeof prefix-1)) return 0;
    s+=sizeof prefix-1;
    const char *id=s;
    while(*s>='0' && *s<='9') s++;
    if(digits(id,(size_t)(s-id))<=0 || strncmp(s,"/thumb",6)) return 0;
    s+=6;
    if(!*s) return 1;
    return *s=='/' && digits(s+1,strlen(s+1))>=0;
}

int plex_library_subtitle_request(const PlexSubtitleTrack *track,const PlexPlayPlan *plan,
                                 int rating_key,PlexLibraryRequest *request) {
    if(!track || !plan || !request || track->id<=0) return 0;
    memset(request,0,sizeof *request);
    if(track->mode==PLEX_SUB_PGS || (track->mode==PLEX_SUB_TEXT && track->embedded!=PLEX_EMBEDDED_PGS)) {
        request->kind=PLEX_LIB_SUBTITLE;
        request->id=track->id;
        request->offset=track->mode;
        return 1;
    }
    if(track->mode!=PLEX_SUB_EXTRACT || track->embedded==PLEX_EMBEDDED_PGS ||
       rating_key<=0 || plan->part_id<=0) return 0;
    request->kind=PLEX_LIB_EXTRACT_SUBTITLE;
    request->id=rating_key;
    request->offset=track->id;
    request->media_index=plan->media_index;
    request->part_index=plan->part_index;
    request->subtitle_part_id=plan->part_id;
    return 1;
}

int plex_library_path(const PlexLibraryRequest *r,char *out,size_t cap) {
    if(!r || !out || !cap || r->offset<0) return 0;
    int n=-1;
    switch(r->kind) {
    case PLEX_LIB_SECTIONS: n=snprintf(out,cap,"/library/sections"); break;
    case PLEX_LIB_ITEMS: if(r->id>0) n=snprintf(out,cap,"/library/sections/%d/all",r->id); break;
    case PLEX_LIB_GRID_PLAN:
    case PLEX_LIB_DETAIL: if(r->id>0) n=snprintf(out,cap,"/library/metadata/%d",r->id); break;
    case PLEX_LIB_CHILDREN: if(r->id>0) n=snprintf(out,cap,"/library/metadata/%d/children",r->id); break;
    case PLEX_LIB_EPISODES: if(r->id>0) n=snprintf(out,cap,"/library/metadata/%d/allLeaves",r->id); break;
    case PLEX_LIB_FIND_SUBTITLES:
        if(r->id>0 && r->query[0]>='a' && r->query[0]<='z' &&
           r->query[1]>='a' && r->query[1]<='z' && !r->query[2])
            n=snprintf(out,cap,"/library/metadata/%d/subtitles?language=%s",r->id,r->query);
        break;
    case PLEX_LIB_GET_SUBTITLE:
        if(r->id>0 && r->offset>0)
            n=snprintf(out,cap,"/library/metadata/%d/subtitles?key=%%2Flibrary%%2Fstreams%%2F%d",
                       r->id,r->offset);
        break;
    case PLEX_LIB_SUBTITLE:
        if(r->id>0)
            n=snprintf(out,cap,r->offset==PLEX_SUB_PGS?"/library/streams/%d.sup":
                r->offset==PLEX_SUB_TEXT?"/library/streams/%d.srt?format=srt&encoding=utf-8":
                "/library/streams/%d.srt",r->id);
        break;
    case PLEX_LIB_EXTRACT_SUBTITLE:
        if(r->id>0 && r->offset>0 && r->media_index>=0 && r->part_index>=0)
            n=snprintf(out,cap,"/%s/:/transcode/universal/subtitles?path=%%2Flibrary%%2Fmetadata%%2F%d"
                "&mediaIndex=%d&partIndex=%d&subtitles=sidecar&advancedSubtitles=text"
                "&protocol=http&offset=0",
                r->subtitle_video_endpoint?"video":"subtitles",r->id,r->media_index,r->part_index);
        break;
    case PLEX_LIB_SELECT_AUDIO:
        if(r->id>0 && r->offset>0)
            n=snprintf(out,cap,"/library/parts/%d?audioStreamID=%d&allParts=0",r->id,r->offset);
        break;
    case PLEX_LIB_SELECT_SUBTITLE:
        if(r->id>0 && r->offset>0)
            n=snprintf(out,cap,"/library/parts/%d?subtitleStreamID=%d&allParts=0",r->id,r->offset);
        break;
    case PLEX_LIB_CONTINUE: n=snprintf(out,cap,"/hubs/continueWatching?count=%d",PLEX_LIBRARY_PAGE); break;
    case PLEX_LIB_RECENT: n=snprintf(out,cap,r->id==1?
        "/library/recentlyAdded?X-Plex-Container-Start=0&X-Plex-Container-Size=%d":
        "/hubs/home/recentlyAdded?count=%d",PLEX_LIBRARY_PAGE); break;
    case PLEX_LIB_SEARCH: {
        if(!r->query[0] || !memchr(r->query,0,sizeof r->query)) return 0;
        char query[sizeof r->query*3];
        const char hex[]="0123456789ABCDEF";
        size_t j=0;
        for(const unsigned char *p=(const unsigned char *)r->query;*p;p++) {
            unsigned char c=*p;
            if((c>='A'&&c<='Z') || (c>='a'&&c<='z') || (c>='0'&&c<='9') ||
               c=='-' || c=='.' || c=='_' || c=='~') query[j++]=(char)c;
            else {
                query[j++]='%';
                query[j++]=hex[c>>4];
                query[j++]=hex[c&15];
            }
        }
        query[j]=0;
        n=snprintf(out,cap,"/hubs/search?limit=%d&query=%s",PLEX_LIBRARY_PAGE,query);
        break;
    }
    case PLEX_LIB_WATCH_RESOLVE:
        if((r->id==PLEX_MEDIA_MOVIE || r->id==PLEX_MEDIA_SHOW) && watch_id(r->query))
            n=snprintf(out,cap,"/library/all?type=%d&guid=plex%%3A%%2F%%2F%s%%2F%s",
                r->id==PLEX_MEDIA_MOVIE?1:2,r->id==PLEX_MEDIA_MOVIE?"movie":"show",r->query);
        break;
    case PLEX_LIB_WATCHLIST:
    case PLEX_LIB_WATCH_ADD:
    case PLEX_LIB_WATCH_REMOVE:
    case PLEX_LIB_WATCH_MEMBERSHIP:
    case PLEX_LIB_ART:
        if(memchr(r->thumb,0,sizeof r->thumb) && safe_thumb(r->thumb)) {
            char encoded[sizeof r->thumb*3];
            size_t j=0;
            for(const char *p=r->thumb; *p; p++) {
                if(*p=='/') { memcpy(encoded+j,"%2F",3); j+=3; }
                else encoded[j++]=*p;
            }
            encoded[j]=0;
            n=snprintf(out,cap,"/photo/:/transcode?width=%d&height=%d&format=jpg&minSize=0&upscale=0&url=%s",
                r->landscape?PLEX_ART_WIDE_WIDTH:PLEX_ART_WIDTH,
                r->landscape?PLEX_ART_WIDE_HEIGHT:PLEX_ART_HEIGHT,encoded);
        }
        break;
    case PLEX_LIB_CACHE_USAGE:
    case PLEX_LIB_CLEAR_METADATA:
    case PLEX_LIB_CLEAR_POSTERS:
        return 0;
    }
    return n>=0 && (size_t)n<cap;
}

/* The shared reader validates the entire document before we inspect spans. */
static Value field(Value obj,const char *name) {
    Value missing={NULL,0,0};
    if(!obj.n || obj.p[0]!='{' || obj.type!=S_OTHER) return missing;
    Reader r={obj.p+1,obj.p+obj.n,0};
    ws(&r);
    while(r.p<r.end && *r.p!='}') {
        Value key,v;
        if(!string(&r,&key)) break;
        ws(&r); r.p++; ws(&r);
        const char *start=r.p;
        if(!value(&r,&v)) break;
        if(v.type==S_OTHER) v.n=(size_t)(r.p-start);
        if(keyeq(key,name)) return v;
        ws(&r);
        if(r.p==r.end || *r.p!=',') break;
        r.p++; ws(&r);
    }
    return missing;
}

static void text_field(Value obj,const char *name,char *out,int cap) {
    Value v=field(obj,name);
    if(v.type!=S_STRING) return;
    json_unescape(v.p,v.p+v.n,out,cap);
    for(char *p=out; *p; p++) if((unsigned char)*p<32) *p=' ';
}
static int number(Value obj,const char *key) {
    Value v=field(obj,key);
    return (v.type==S_STRING || v.type==S_NUMBER)?digits(v.p,v.n):-1;
}
static uint64_t part_size(Value part) {
    const Value size=field(part,"size");
    if(size.type!=S_STRING && size.type!=S_NUMBER) return 0;
    uint64_t bytes=0;
    for(size_t i=0;i<size.n;++i) {
        const unsigned digit=(unsigned)(size.p[i]-'0');
        if(digit>9 || bytes>(UINT64_MAX-digit)/10) return 0;
        bytes=bytes*10+digit;
    }
    return bytes;
}
static int part_average_kbps(uint64_t bytes,int duration_ms) {
    if(!bytes || duration_ms<=0) return 0;
    if(bytes>(uint64_t)INT_MAX*(unsigned)duration_ms/8) return INT_MAX;
    return (int)((bytes*8+(unsigned)duration_ms-1)/(unsigned)duration_ms);
}
static int media(Value obj,int section,PlexLibraryItem *out,int account_id) {
    Value type=field(obj,"type");
    if(type.type!=S_STRING) return -1;
    if(keyeq(type,"movie")) out->type=PLEX_MEDIA_MOVIE;
    else if(keyeq(type,"show")) out->type=PLEX_MEDIA_SHOW;
    else if(!section && keyeq(type,"season")) out->type=PLEX_MEDIA_SEASON;
    else if(!section && keyeq(type,"episode")) out->type=PLEX_MEDIA_EPISODE;
    else return 0;
    out->id=account_id?account_id:number(obj,section?"key":"ratingKey");
    text_field(obj,"title",out->title,sizeof out->title);
    if(out->id<=0 || !out->title[0]) return -1;
    if(section) return 1;
    if(out->type==PLEX_MEDIA_MOVIE || out->type==PLEX_MEDIA_SHOW) {
        char guid[72]={};
        const char *prefix=out->type==PLEX_MEDIA_MOVIE?"plex://movie/":"plex://show/";
        const size_t n=strlen(prefix);
        text_field(obj,"guid",guid,sizeof guid);
        if(!strncmp(guid,prefix,n) && watch_id(guid+n)) memcpy(out->plex_id,guid+n,25);
    }
    if(account_id && !out->plex_id[0]) return 0;
    text_field(obj,"contentRating",out->content_rating,sizeof out->content_rating);
    out->year=number(obj,"year"); out->duration=number(obj,"duration");
    out->resume=number(obj,"viewOffset"); out->views=number(obj,"viewCount");
    out->index=number(obj,"index"); out->parent_index=number(obj,"parentIndex");
    if(out->type==PLEX_MEDIA_EPISODE) out->show_id=number(obj,"grandparentRatingKey");
    else out->leaf_count=number(obj,"leafCount");
    out->viewed_leaves=number(obj,"viewedLeafCount");
    text_field(obj,"summary",out->summary,sizeof out->summary);
    text_field(obj,"thumb",out->thumb,sizeof out->thumb);
    if(account_id) snprintf(out->thumb,sizeof out->thumb,"watchlist/%s",out->plex_id);
    else if(!safe_thumb(out->thumb)) out->thumb[0]=0;
    Value media_list=field(obj,"Media");
    if(media_list.type==S_OTHER && media_list.n && media_list.p[0]=='[') {
        Reader arr={media_list.p+1,media_list.p+media_list.n,0};
        ws(&arr);
        Value first;
        const char *start=arr.p;
        if(value(&arr,&first) && first.type==S_OTHER) {
            first.n=(size_t)(arr.p-start);
            text_field(first,"videoResolution",out->resolution,sizeof out->resolution);
            text_field(first,"container",out->container,sizeof out->container);
            text_field(first,"videoCodec",out->video,sizeof out->video);
            text_field(first,"audioCodec",out->audio,sizeof out->audio);
            out->channels=number(first,"audioChannels");
            out->bitrate=number(first,"bitrate");
            if(out->duration<0) out->duration=number(first,"duration");
        }
    }
    return 1;
}

static int hub_items(Value rows,PlexLibraryPage *out,int home) {
    if(!rows.n) return 1;
    if(rows.type!=S_OTHER || rows.p[0]!='[') return 0;
    Reader arr={rows.p+1,rows.p+rows.n,0};
    ws(&arr);
    while(arr.p<arr.end && *arr.p!=']' && out->count<PLEX_LIBRARY_PAGE) {
        Value row;
        const char *start=arr.p;
        if(!value(&arr,&row) || *start!='{') return 0;
        row.n=(size_t)(arr.p-start);
        PlexLibraryItem *item=&out->rows[out->count];
        memset(item,0,sizeof *item);
        int found=media(row,0,item,0);
        if(found<0) return 0;
        if(found && item->type!=PLEX_MEDIA_SEASON) {
            if(home && item->type==PLEX_MEDIA_EPISODE) {
                char series[96]={},episode[sizeof item->title],poster[sizeof item->thumb]={};
                text_field(row,"grandparentTitle",series,sizeof series);
                memcpy(episode,item->title,sizeof episode);
                if(*series && item->parent_index>=0 && item->index>=0) {
                    const int n=snprintf(item->title,sizeof item->title,"%s — S%02dE%02d — ",
                        series,item->parent_index,item->index);
                    if(n>0 && (size_t)n<sizeof item->title)
                        text_field(row,"title",item->title+n,sizeof item->title-(size_t)n);
                } else if(*series) {
                    const int n=snprintf(item->title,sizeof item->title,"%s — ",series);
                    if(n>0 && (size_t)n<sizeof item->title)
                        text_field(row,"title",item->title+n,sizeof item->title-(size_t)n);
                } else memcpy(item->title,episode,sizeof episode);
                text_field(row,"grandparentThumb",poster,sizeof poster);
                if(!safe_thumb(poster)) text_field(row,"parentThumb",poster,sizeof poster);
                if(safe_thumb(poster)) snprintf(item->thumb,sizeof item->thumb,"%s",poster);
                else if(item->show_id>0) snprintf(item->thumb,sizeof item->thumb,"/library/metadata/%d/thumb",item->show_id);
                else item->thumb[0]=0;
            }
            int duplicate=0;
            for(int i=0;i<out->count;++i) if(out->rows[i].id==item->id) duplicate=1;
            if(!duplicate) { item->source_index=out->count; ++out->count; }
        }
        ws(&arr);
        if(*arr.p!=',') break;
        ++arr.p;
        ws(&arr);
    }
    return 1;
}

static int library_hubs(Value container,PlexLibraryPage *out,int home) {
    Value hubs=field(container,"Hub");
    if(!hubs.n) {
        Value metadata=field(container,"Metadata");
        Value directory=field(container,"Directory");
        if(!metadata.n && !directory.n && number(container,"size")!=0) return 0;
        if(!hub_items(metadata,out,home) || !hub_items(directory,out,home)) return 0;
    } else {
        if(hubs.type!=S_OTHER || hubs.p[0]!='[') return 0;
        Reader arr={hubs.p+1,hubs.p+hubs.n,0};
        ws(&arr);
        while(arr.p<arr.end && *arr.p!=']' && out->count<PLEX_LIBRARY_PAGE) {
            Value hub;
            const char *start=arr.p;
            if(!value(&arr,&hub) || *start!='{') return 0;
            hub.n=(size_t)(arr.p-start);
            Value type=field(hub,"type");
            if((home && !type.n) || (type.type==S_STRING && (keyeq(type,"movie") || keyeq(type,"show") ||
               keyeq(type,"mixed") || keyeq(type,"episode")))) {
                if(!hub_items(field(hub,"Metadata"),out,home) || !hub_items(field(hub,"Directory"),out,home)) return 0;
            }
            ws(&arr);
            if(*arr.p!=',') break;
            ++arr.p;
            ws(&arr);
        }
    }
    out->span=out->count;
    return 1;
}

int plex_library_parse(const PlexLibraryRequest *req,const char *body,size_t len,
                       int header_offset,int header_total,PlexLibraryPage *out) {
    if(!out) return 0;
    memset(out,0,sizeof *out);
    if(!req || req->kind<PLEX_LIB_SECTIONS ||
       (req->kind>PLEX_LIB_RECENT && req->kind!=PLEX_LIB_EPISODES &&
        req->kind!=PLEX_LIB_WATCHLIST && req->kind!=PLEX_LIB_WATCH_RESOLVE &&
        req->kind!=PLEX_LIB_GRID_PLAN) || req->kind==PLEX_LIB_ART ||
       req->offset<0 || !body || !len || len>PLEX_LIBRARY_BODY) return 0;
    Reader r={body,body+len,0};
    Value root;
    ws(&r);
    const char *start=r.p;
    if(!value(&r,&root) || root.type!=S_OTHER) return 0;
    root.n=(size_t)(r.p-start);
    ws(&r);
    if(r.p!=r.end) return 0;
    Value container=field(root,"MediaContainer");
    if(!container.n || container.p[0]!='{') return 0;
    if(req->kind>=PLEX_LIB_SEARCH && req->kind<=PLEX_LIB_RECENT)
        return req->offset==0 && library_hubs(container,out,req->kind!=PLEX_LIB_SEARCH);
    int offset=number(container,"offset");
    int total=number(container,"totalSize");
    int size=number(container,"size");
    if(header_offset>=0 && offset>=0 && header_offset!=offset) return 0;
    if(offset<0) offset=header_offset;
    if(total<0) total=header_total;
    if(offset>=0 && offset!=req->offset) return 0;
    Value rows=field(container,req->kind==PLEX_LIB_SECTIONS?"Directory":"Metadata");
    out->offset=req->offset;
    if(!rows.n) return req->kind!=PLEX_LIB_DETAIL && size==0;
    if(rows.type!=S_OTHER || rows.p[0]!='[') return 0;
    Reader arr={rows.p+1,rows.p+rows.n,0};
    ws(&arr);
    int raw=0, consumed=0;
    int skip=offset<0?req->offset:0;
    while(arr.p<arr.end && *arr.p!=']') {
        Value row;
        start=arr.p;
        if(!value(&arr,&row) || *start!='{') return 0;
        row.n=(size_t)(arr.p-start);
        if(raw>=skip && consumed<PLEX_LIBRARY_PAGE) {
            consumed++;
            PlexLibraryItem *item=&out->rows[out->count];
            memset(item,0,sizeof *item);
            const int account_id=req->kind==PLEX_LIB_WATCHLIST?consumed:0;
            int rc=media(row,req->kind==PLEX_LIB_SECTIONS,item,account_id);
            if(req->kind==PLEX_LIB_WATCH_RESOLVE &&
               ((int)item->type!=req->id || strcmp(item->plex_id,req->query))) rc=0;
            if(rc<0) return 0;
            if(rc>0 && (req->kind!=PLEX_LIB_SECTIONS || req->id==0 || (int)item->type==req->id)) {
                item->source_index=consumed-1;
                out->count++;
            }
        }
        raw++;
        ws(&arr);
        if(*arr.p!=',') break;
        arr.p++; ws(&arr);
    }
    if(req->kind==PLEX_LIB_DETAIL || req->kind==PLEX_LIB_GRID_PLAN) {
        out->span=out->count;
        return raw==1 && out->count==1 && out->rows[0].id==req->id;
    }
    if(req->offset>INT_MAX-consumed) return 0;
    out->span=consumed;
    if(consumed && (raw-skip>consumed || (offset>=0 &&
       (total>=0?req->offset+consumed<total:1))))
        out->next=req->offset+consumed;
    return 1;
}

void plex_library_next_episode(const PlexLibraryItem *current,const PlexLibraryPage *page,
                               PlexLibraryItem *next) {
    if(current->type!=PLEX_MEDIA_EPISODE || current->show_id<=0 ||
       current->parent_index<0 || current->index<0) return;
    for(int i=0;i<page->count;++i) {
        const PlexLibraryItem *item=&page->rows[i];
        if(item->type!=PLEX_MEDIA_EPISODE || item->show_id!=current->show_id ||
           item->id==current->id || item->index<0 || item->parent_index<current->parent_index ||
           (item->parent_index==current->parent_index && item->index<=current->index)) continue;
        if(!next->id || item->parent_index<next->parent_index ||
           (item->parent_index==next->parent_index && item->index<next->index))
            *next=*item;
    }
}

/* Playback version and decision parsing use the same bounded JSON reader as
   the library, with the indexing of every server Media and Part preserved. */

static Value array_element(Reader *r) {
    Value v={NULL,0,0};
    ws(r);
    const char *start=r->p;
    if(!value(r,&v)) return (Value){NULL,0,0};
    if(v.type==S_OTHER) v.n=(size_t)(r->p-start);
    ws(r);
    if(r->p<r->end && *r->p==',') r->p++;
    return v;
}
static Reader array_reader(Value v) {
    if(v.type!=S_OTHER || v.n<2 || *v.p!='[') return (Reader){NULL,NULL,0};
    return (Reader){v.p+1,v.p+v.n-1,0};
}
static Value json_document(const char *body,size_t len) {
    if(!body || !len || len>PLEX_LIBRARY_BODY) return (Value){NULL,0,0};
    Reader r={body,body+len,0};
    Value root;
    ws(&r);
    const char *start=r.p;
    if(!value(&r,&root) || root.type!=S_OTHER) return (Value){NULL,0,0};
    root.n=(size_t)(r.p-start);
    ws(&r);
    return r.p==r.end?root:(Value){NULL,0,0};
}
static Value media_container(const char *body,size_t len) {
    return field(json_document(body,len),"MediaContainer");
}
int plex_library_delegation_token(const char *body,size_t len,char *out,size_t capacity) {
    // PMS documents a transient token with a UUID. Reject other token forms,
    // including an echoed JWT or a value that needs header escaping.
    Value token=field(media_container(body,len),"token");
    if(capacity<47 || token.type!=S_STRING || token.n!=46 ||
       memcmp(token.p,"transient-",10)) return 0;
    for(size_t i=10;i<46;i++) {
        char c=token.p[i];
        if(i==18 || i==23 || i==28 || i==33) { if(c!='-') return 0; }
        else if(!((c>='0'&&c<='9') || (c>='a'&&c<='f') || (c>='A'&&c<='F'))) return 0;
    }
    memcpy(out,token.p,46);
    out[46]=0;
    return 1;
}
int plex_timeline_termination(const char *body,size_t size,PlexTimelineTermination *out) {
    if(!out) return 0;
    *out=(PlexTimelineTermination){0,{0}};
    Value container=media_container(body,size);
    if(!container.n || container.p[0]!='{') return 0;
    int code=number(container,"terminationCode");
    if(code<=0) return 0;
    out->code=code;
    text_field(container,"terminationText",out->text,sizeof out->text);
    return 1;
}
static int subtitle_stream_id(Value stream) {
    char key[64]={}, expected[64];
    const int id=number(stream,"id");
    if(id<=0) return 0;
    text_field(stream,"key",key,sizeof key);
    snprintf(expected,sizeof expected,"/library/streams/%d",id);
    const size_t len=strlen(expected);
    if(strncmp(key,expected,len)) return 0;
    const char *extension=key+len;
    return !*extension || !strcmp(extension,".srt") ||
        !strcmp(extension,".ass") || !strcmp(extension,".ssa") ||
        !strcmp(extension,".vtt") || !strcmp(extension,".sup")?id:0;
}
int plex_subtitle_search_parse(const char *body,size_t length,PlexSubtitleMatch *out,int capacity) {
    if(!out || capacity<1) return -1;
    const Value document=json_document(body,length);
    Value root=field(document,"MediaContainer");
    if(!root.n) root=document;
    if(!root.n || root.p[0]!='{') return -1;
    const Value rows=field(root,"Stream");
    Reader streams=array_reader(rows);
    if(!streams.p) return !rows.n && number(root,"size")==0?0:-1;
    int count=0;
    while(streams.p<streams.end && count<capacity) {
        ws(&streams);
        if(streams.p==streams.end) break;
        Value stream=array_element(&streams);
        if(!stream.p || stream.type!=S_OTHER || *stream.p!='{') return -1;
        char codec[16]={}, key[64]={};
        text_field(stream,"codec",codec,sizeof codec);
        if(!codec[0]) text_field(stream,"format",codec,sizeof codec);
        text_field(stream,"key",key,sizeof key);
        static const char prefix[]="/library/streams/";
        if(strncmp(key,prefix,sizeof prefix-1)) continue;
        const int id=digits(key+sizeof prefix-1,strlen(key+sizeof prefix-1));
        const int reported=number(stream,"id"),type=number(stream,"streamType");
        if(id<=0 || (field(stream,"id").n && reported!=id) ||
           (field(stream,"streamType").n && type!=3) ||
           (strcmp(codec,"srt") && strcmp(codec,"subrip"))) continue;
        int duplicate=0;
        for(int i=0;i<count;++i) duplicate|=out[i].id==id;
        if(duplicate) continue;
        PlexSubtitleMatch match={0,{0},{0},{0}};
        match.id=id;
        text_field(stream,"title",match.title,sizeof match.title);
        if(!match.title[0]) text_field(stream,"displayTitle",match.title,sizeof match.title);
        text_field(stream,"language",match.language,sizeof match.language);
        if(!match.language[0]) text_field(stream,"languageCode",match.language,sizeof match.language);
        text_field(stream,"providerTitle",match.provider,sizeof match.provider);
        if(!match.title[0]) snprintf(match.title,sizeof match.title,"Subtitle %d",id);
        out[count++]=match;
    }
    return count;
}
int plex_subtitle_response_valid(const void *data,size_t length,int bitmap) {
    const unsigned char *body=(const unsigned char *)data;
    if(!body || !length || length>(bitmap?PLEX_PGS_BODY:PLEX_SUBTITLE_BODY)) return 0;
    if(bitmap) {
        int composition=0;
        unsigned type=0;
        for(size_t off=0;off<length;) {
            if(length-off<13 || body[off]!='P' || body[off+1]!='G') return 0;
            type=body[off+10];
            const size_t bytes=((size_t)body[off+11]<<8)|body[off+12];
            off+=13;
            if(bytes>length-off) return 0;
            if(type==0x16 && bytes>=11) composition=1;
            off+=bytes;
        }
        return composition && type==0x80;
    }
    if(memchr(body,0,length)) return 0;
    for(size_t i=0;i+3<=length;++i) if(!memcmp(body+i,"-->",3)) return 1;
    return 0;
}
static int rate100(Value v) {
    if(v.type!=S_NUMBER && v.type!=S_STRING) return -1;
    int full=0,fraction=0,places=0;
    size_t i=0;
    for(;i<v.n && v.p[i]>='0' && v.p[i]<='9';i++) {
        full=full*10+v.p[i]-'0';
        if(full>1000) return -1;
    }
    if(i<v.n && v.p[i]=='.') {
        for(++i;i<v.n && v.p[i]>='0' && v.p[i]<='9';i++) {
            if(places<2) { fraction=fraction*10+v.p[i]-'0'; places++; }
        }
    }
    if(i<v.n && !(i+1==v.n && (v.p[i]=='p' || v.p[i]=='i'))) return -1;
    return full*100+(places==1?fraction*10:fraction);
}
static int enabled(Value node,const char *key) {
    Value flag=field(node,key);
    return number(node,key)==1 || (flag.type==S_OTHER && flag.n==4 && !memcmp(flag.p,"true",4));
}
static int pgs_format(const char *format) {
    return !strcasecmp(format,"pgs") || !strcasecmp(format,"pgssub") ||
           !strcasecmp(format,"hdmv_pgs_subtitle") || !strcasecmp(format,"s_hdmv/pgs") ||
           !strcasecmp(format,"sup");
}

static PlexVersion parse_part(Value m,Value part,int id,int media_index,int part_index) {
    PlexVersion v; memset(&v,0,sizeof v);
    v.media_index=media_index;
    v.media_id=number(m,"id");
    v.rating_key=id;
    v.part_index=part_index;
    text_field(m,"container",v.container,sizeof v.container);
    text_field(m,"videoCodec",v.video,sizeof v.video);
    text_field(m,"audioCodec",v.audio,sizeof v.audio);
    text_field(m,"videoProfile",v.profile,sizeof v.profile);
    v.width=number(m,"width"); v.height=number(m,"height");
    v.channels=number(m,"audioChannels");
    v.fps100=rate100(field(m,"videoFrameRate"));
    v.part_id=number(part,"id");
    v.part_duration_ms=number(part,"duration");
    v.bitrate=number(part,"bitrate");
    text_field(part,"container",v.container,sizeof v.container);
    text_field(part,"key",v.part,sizeof v.part);
    Reader streams=array_reader(field(part,"Stream"));
    int audio_priority=0, video_priority=0;
    while(streams.p && streams.p<streams.end) {
        Value s=array_element(&streams);
        int type=number(s,"streamType");
        int order=enabled(s,"selected")?3:enabled(s,"default")?2:1;
        if(type==3) {
            const int id=number(s,"id");
            char codec[32]={},format[32]={},key[64]={};
            text_field(s,"codec",codec,sizeof codec);
            text_field(s,"format",format,sizeof format);
            if(!codec[0]) memcpy(codec,format,sizeof codec);
            text_field(s,"key",key,sizeof key);
            const int valid_key=subtitle_stream_id(s)!=0;
            const int index=number(s,"index");
            const int indexed=index>=0 && index<INT_MAX;
            const int text=!strcmp(codec,"srt") || !strcmp(codec,"subrip") || !strcmp(codec,"ass") ||
                !strcmp(codec,"ssa") || !strcmp(codec,"mov_text") || !strcmp(codec,"webvtt") ||
                !strcmp(codec,"vtt") || !strcmp(codec,"text") || !strcmp(codec,"tx3g");
            const char *suffix=strrchr(key,'.');
            // A bitmap declaration or explicit SUP resource takes precedence
            // over a text codec hint. Never send that track to the SRT API.
            const int pgs=pgs_format(codec) || pgs_format(format) ||
                (valid_key && suffix && !strcmp(suffix,".sup"));
            const int has_sidecar=valid_key && (!suffix || (pgs? !strcmp(suffix,".sup"):strcmp(suffix,".sup")!=0));
            const int embedded=!has_sidecar || indexed;
            if(id>0 && (codec[0] || pgs) && (!key[0] || valid_key || indexed)) {
                int slot=v.subtitle_count;
                if(slot==PLEX_MAX_SUBTITLES) {
                    // A newly installed sidecar can be the last metadata
                    // row, well after the bounded picker has filled.
                    if(!has_sidecar || !(text || pgs) || !enabled(s,"selected")) continue;
                    do { --slot; } while(slot>=0 && v.subtitles[slot].selected);
                    if(slot<0) continue;
                } else ++v.subtitle_count;
                PlexSubtitleTrack *track=&v.subtitles[slot];
                memset(track,0,sizeof *track);
                track->id=id;
                track->selected=enabled(s,"selected");
                track->forced=enabled(s,"forced");
                track->hearing_impaired=enabled(s,"hearingImpaired");
                track->mode=pgs?(has_sidecar?PLEX_SUB_PGS:PLEX_SUB_UNSUPPORTED):
                    text?(has_sidecar?PLEX_SUB_TEXT:PLEX_SUB_EXTRACT):PLEX_SUB_UNSUPPORTED;
                if(embedded) {
                    if(index>=0 && index<INT_MAX) track->index_plus_one=index+1;
                    if(pgs) track->embedded=PLEX_EMBEDDED_PGS;
                    else if(!strcmp(codec,"srt") || !strcmp(codec,"subrip") || !strcmp(codec,"text"))
                        track->embedded=PLEX_EMBEDDED_SRT;
                    else if(!strcmp(codec,"ass") || !strcmp(codec,"ssa")) track->embedded=PLEX_EMBEDDED_ASS;
                }
                text_field(s,"title",track->title,sizeof track->title);
                track->metadata_embedded=embedded;
                snprintf(track->format,sizeof track->format,"%s",pgs?"PGS":codec);
                text_field(s,"language",track->language,sizeof track->language);
                text_field(s,"languageCode",track->language_code,sizeof track->language_code);
                const char *language=track->language[0]?track->language:track->language_code;
                snprintf(track->label,sizeof track->label,"%.16s %.9s %s%s%s",
                    language[0]?language:"Unknown",pgs?"PGS":codec,embedded?"Embedded":"External",
                    enabled(s,"forced")?" Forced":"",enabled(s,"hearingImpaired")?" SDH":"");
            }
        }
        if(type==1 && order>video_priority) {
            char codec[20]={}, profile[sizeof v.profile]={};
            text_field(s,"codec",codec,sizeof codec);
            text_field(s,"profile",profile,sizeof profile);
            if(*codec) snprintf(v.video,sizeof v.video,"%s",codec);
            if(*profile) snprintf(v.profile,sizeof v.profile,"%s",profile);
            int width=number(s,"width"),height=number(s,"height");
            if(width>0 && height>0) { v.width=width; v.height=height; }
            if(video_priority) {
                if(!*codec) v.video[0]=0;
                if(!*profile) v.profile[0]=0;
                if(width<=0 || height<=0) v.width=v.height=0;
            }
            v.depth=number(s,"bitDepth"); v.level=number(s,"level");
            v.refs=number(s,"refFrames");
            v.video_bitrate=number(s,"bitrate");
            int fps=rate100(field(s,"frameRate"));
            if(fps>0 || video_priority) v.fps100=fps;
            v.chroma[0]=0;
            text_field(s,"chromaSubsampling",v.chroma,sizeof v.chroma);
            char range[24]={};
            text_field(s,"colorTrc",range,sizeof range);
            v.hdr=!strcmp(range,"smpte2084") || !strcmp(range,"arib-std-b67") || number(s,"DOVIPresent")==1;
            video_priority=order;
        }
        if(type==2) {
            v.audio_tracks++;
            PlexAudioTrack audio={};
            audio.id=number(s,"id");
            audio.selected=enabled(s,"selected");
            audio.channels=number(s,"channels");
            audio.bitrate=number(s,"bitrate");
            audio.sample_rate=number(s,"samplingRate");
            int index=number(s,"index");
            audio.index_plus_one=index>=0 && index<INT_MAX?index+1:0;
            text_field(s,"languageCode",audio.language_code,sizeof audio.language_code);
            text_field(s,"displayTitle",audio.label,sizeof audio.label);
            text_field(s,"title",audio.title,sizeof audio.title);
            text_field(s,"language",audio.language,sizeof audio.language);
            if(!audio.label[0]) text_field(s,"language",audio.label,sizeof audio.label);
            if(!audio.label[0]) snprintf(audio.label,sizeof audio.label,"Audio %d",v.audio_tracks);
            text_field(s,"codec",audio.codec,sizeof audio.codec);
            if(!strcmp(audio.codec,"dca") || !strcmp(audio.codec,"dts") || plex_dts_hd(audio.codec)) {
                char profile[20]={0};
                text_field(s,"profile",profile,sizeof profile);
                for(char *p=profile;*p;++p)
                    if(*p>='A' && *p<='Z') *p=(char)(*p-'A'+'a');
                if(strstr(profile,"ma")) strcpy(audio.codec,"dtshd_ma");
                else if(strstr(profile,"hra")) strcpy(audio.codec,"dtshd_hra");
                else if(strstr(profile,"hd")) strcpy(audio.codec,"dts-hd");
            }
            if(audio.id>0) {
                if(v.audio_count<PLEX_MAX_AUDIO_TRACKS) v.audio_choices[v.audio_count++]=audio;
                else if(audio.selected && order>audio_priority)
                    v.audio_choices[PLEX_MAX_AUDIO_TRACKS-1]=audio;
            }
            if(order>audio_priority) {
                if(*audio.codec || audio_priority) memcpy(v.audio,audio.codec,sizeof v.audio);
                v.audio_bitrate=audio.bitrate;
                v.audio_sample_rate=audio.sample_rate;
                if(audio.channels>0) v.channels=audio.channels;
                else if(audio_priority) v.channels=0;
                v.audio_index_plus_one=audio.index_plus_one;
                audio_priority=order;
            }
        }
    }
    return v;
}

int plex_media_versions(const char *body,size_t len,int id,PlexVersion *out,int cap) {
    Reader metadata=array_reader(field(media_container(body,len),"Metadata"));
    if(!metadata.p || !out || cap<=0) return 0;
    Value item=array_element(&metadata);
    if(number(item,"ratingKey")!=id) return 0;
    Reader media=array_reader(field(item,"Media"));
    int count=0,index=0;
    if(media.p) ws(&media);
    while(media.p && media.p<media.end && index<PLEX_MAX_VERSIONS) {
        Value m=array_element(&media);
        Reader parts=array_reader(field(m,"Part"));
        const int first=count;
        int duration=0,valid=1,valid_duration=1;
        uint64_t first_bytes=0;
        if(parts.p) ws(&parts);
        while(parts.p && parts.p<parts.end && count-first<PLEX_MAX_PARTS_PER_MEDIA && count<cap) {
            Value part=array_element(&parts);
            if(part.type!=S_OTHER || !part.p || *part.p!='{') { valid=0; break; }
            PlexVersion v=parse_part(m,part,id,index,count-first);
            if(!*v.video) { valid=0; break; }
            const uint64_t bytes=part_size(part);
            if(count==first) first_bytes=bytes;
            const int average=part_average_kbps(bytes,v.part_duration_ms);
            if(average>0) v.bitrate=average;
            v.part_start_ms=duration;
            if(v.part_duration_ms<=0 || v.part_duration_ms>INT_MAX-duration) valid_duration=0;
            else duration+=v.part_duration_ms;
            out[count++]=v;
            ws(&parts);
        }
        const int n=count-first;
        if(n>1)
            for(int i=first;i<count;++i) {
                if(out[i].part_id<=0) valid=0;
                for(int j=first;j<i;++j)
                    if(out[j].part_id==out[i].part_id) valid=0;
            }
        if(!n || !valid || (parts.p && parts.p<parts.end) || (n>1 && !valid_duration))
            count=first;
        else {
            const int rate_duration=valid_duration?duration:number(m,"duration");
            if(!valid_duration) {
                duration=rate_duration;
                if(duration<=0) duration=number(item,"duration");
                out[first].part_duration_ms=duration>0?duration:0;
            }
            if(n==1) {
                const int average=part_average_kbps(first_bytes,rate_duration);
                if(average>0) out[first].bitrate=average;
                else if(out[first].bitrate<=0) out[first].bitrate=number(m,"bitrate");
            }
            for(int i=first;i<count;i++) {
                if(n>1 && out[i].bitrate<=0) {
                    out[i].bitrate=number(m,"bitrate");
                    out[i].rate_is_media_average=1;
                }
                out[i].part_count=n;
                out[i].media_duration_ms=duration>0?duration:0;
            }
        }
        ++index;
        ws(&media);
    }
    for(int i=0;i<count;i++) out[i].version_count=index;
    return count;
}

static int includes(const char *text,const char *word) {
    size_t n=strlen(word);
    for(;*text;text++) if(!strncasecmp(text,word,n)) return 1;
    return 0;
}
typedef struct {
    int category;
    const char *text;
} DecisionHint;

/* PMS text can contain paths, URLs and secrets. Recognize familiar reasons
   and use fixed short wording. Never display arbitrary response strings. */
static DecisionHint reason_field(Value node,const char *key) {
    char text[320]={};
    text_field(node,key,text,sizeof text);
    if(includes(text,"bandwidth") || includes(text,"bitrate"))
        return (DecisionHint){PLEX_REASON_BANDWIDTH,"Bandwidth or bitrate limit"};
    if(includes(text,"no conversion profile"))
        return (DecisionHint){PLEX_REASON_PROFILE,"PMS reports no conversion profile"};
    if(includes(text,"no compatible") || includes(text,"profile") || includes(text,"unsupported container"))
        return (DecisionHint){PLEX_REASON_PROFILE,"No compatible PMS output profile"};
    if(includes(text,"transcod") && (includes(text,"disabled") || includes(text,"not allowed")))
        return (DecisionHint){PLEX_REASON_PERMISSION,"Transcoding disabled or not allowed"};
    if(includes(text,"permission") || includes(text,"not authorized") || includes(text,"access denied"))
        return (DecisionHint){PLEX_REASON_PERMISSION,"Playback permission denied"};
    if(includes(text,"not enough") || includes(text,"resource") || includes(text,"too many"))
        return (DecisionHint){PLEX_REASON_BUSY,"Transcoder resources unavailable"};
    if(includes(text,"not found") || includes(text,"unavailable media"))
        return (DecisionHint){PLEX_REASON_NO_MEDIA,"Media is unavailable on PMS"};
    if(includes(text,"audio") && (includes(text,"unsupported") || includes(text,"incompatible")))
        return (DecisionHint){PLEX_REASON_AUDIO,"PMS rejected the audio format"};
    return (DecisionHint){0,NULL};
}
static void take_hint(PlexPlayDiagnostic *diag,DecisionHint hint) {
    if(hint.category && !diag->hint[0]) {
        diag->reason=hint.category;
        snprintf(diag->hint,sizeof diag->hint,"%s",hint.text);
    }
}
static Value decision_root(const char *body,size_t len) {
    if(!body || !len || len>PLEX_LIBRARY_BODY) return (Value){NULL,0,0};
    Value c=media_container(body,len);
    if(!c.n) {
        Reader root={body,body+len,0};
        c=array_element(&root);
    }
    return c;
}
static int positive_code(Value node,const char *key) {
    int code=number(node,key);
    return code>0?code:0;
}
void plex_error_decision(const char *body,size_t len,PlexPlayDiagnostic *diag) {
    Value c=decision_root(body,len);
    diag->general_code=positive_code(c,"generalDecisionCode");
    diag->direct_code=positive_code(c,"directPlayDecisionCode");
    diag->transcode_code=positive_code(c,"transcodeDecisionCode");
    diag->code=diag->general_code?diag->general_code:positive_code(c,"mdeDecisionCode");
    if(!diag->code) diag->code=diag->transcode_code?diag->transcode_code:positive_code(c,"code");
    const char *keys[]={"transcodeDecisionText","generalDecisionText","mdeDecisionText","message","status"};
    for(unsigned i=0;i<sizeof keys/sizeof keys[0];i++) take_hint(diag,reason_field(c,keys[i]));
    // Direct Play can be disabled intentionally in a valid remux request.
    // Parse its text independently and expose its code rather than overriding
    // a transcode/part failure with that explanation.
    diag->direct_reason=reason_field(c,"directPlayDecisionText").category;
    if(!diag->reason) {
        if(diag->http==401 || diag->http==403) diag->reason=PLEX_REASON_PERMISSION;
        else if(diag->http==503) diag->reason=PLEX_REASON_BUSY;
        else if(diag->http==404) diag->reason=PLEX_REASON_NO_MEDIA;
        else if(diag->http==400) diag->reason=PLEX_REASON_PROFILE;
    }
}
static int action(Value node) {
    Value v=field(node,"decision");
    if(v.type!=S_STRING) return PLEX_DECISION_UNKNOWN;
    if(keyeq(v,"copy") || keyeq(v,"directstream")) return PLEX_DECISION_COPY;
    if(keyeq(v,"transcode")) return PLEX_DECISION_CONVERT;
    if(keyeq(v,"directplay")) return PLEX_DECISION_DIRECT;
    if(keyeq(v,"ignore")) return PLEX_DECISION_SKIP;
    return PLEX_DECISION_UNKNOWN;
}
static void part_stream_hint(PlexPlayDiagnostic *diag,Value node) {
    take_hint(diag,reason_field(node,"decisionText"));
    take_hint(diag,reason_field(node,"decisionReason"));
    take_hint(diag,reason_field(node,"transcodeReason"));
    take_hint(diag,reason_field(node,"reason"));
}
static int stale(Value node,const char *key,int expected) {
    int actual=number(node,key);
    return expected>=0 && actual>=0 && actual!=expected;
}
/* A singleton decision may omit indexes. A list must identify exactly one
   matching row through its ID or index, since response order can differ. */
static Value decision_entry(Reader rows,int id,int index,const char *index_key) {
    const Value missing={NULL,0,0};
    if(!rows.p) return missing;
    ws(&rows);
    if(rows.p==rows.end) return missing;
    Value first=array_element(&rows);
    ws(&rows);
    if(rows.p==rows.end)
        return stale(first,"id",id>0?id:-1) || stale(first,index_key,index)?missing:first;
    Value match=missing;
    Value row=first;
    for(;;) {
        const int row_id=number(row,"id"), row_index=number(row,index_key);
        if(row.n && !(id>0 && row_id>=0 && row_id!=id) &&
           !(index>=0 && row_index>=0 && row_index!=index) &&
           ((id>0 && row_id==id) || (index>=0 && row_index==index))) {
            if(match.n) return missing;
            match=row;
        }
        if(rows.p==rows.end) return match;
        row=array_element(&rows);
        if(!row.n) return missing;
        ws(&rows);
    }
}
int plex_decision(const char *body,size_t len,const PlexPlayPlan *plan,PlexPlayDiagnostic *diag) {
    plex_error_decision(body,len,diag);
    Value c=media_container(body,len);
    Reader items=array_reader(field(c,"Metadata"));
    Value item=items.p?array_element(&items):(Value){NULL,0,0};
    Reader versions=array_reader(field(item,"Media"));
    Value media=decision_entry(versions,plan->media_id,plan->media_index,"mediaIndex");
    Reader parts=array_reader(field(media,"Part"));
    Value part=decision_entry(parts,plan->part_id,plan->part_index,"partIndex");
    Reader streams=array_reader(field(part,"Stream"));
    diag->part_action=action(part);
    diag->part_code=positive_code(part,"decisionCode");
    part_stream_hint(diag,part);

    char container[20]={}, protocol[20]={};
    text_field(media,"container",container,sizeof container);
    if(!*container) text_field(part,"container",container,sizeof container);
    text_field(media,"protocol",protocol,sizeof protocol);
    if(!*protocol) text_field(part,"protocol",protocol,sizeof protocol);
    int video_ok=0,audio_ok=0,invalid_video=0,audio_rank=0,video_rank=0,subtitle_burned=0;
    int video_kbps=0,audio_kbps=0;
    while(streams.p && streams.p<streams.end) {
        Value stream=array_element(&streams);
        char codec[20]={};
        text_field(stream,"codec",codec,sizeof codec);
        int type=number(stream,"streamType"), verb=action(stream);
        int rank=enabled(stream,"selected")?3:enabled(stream,"default")?2:1;
        if(type==3 && keyeq(field(stream,"decision"),"burn")) subtitle_burned=1;
        if(type==1 && verb!=PLEX_DECISION_SKIP && rank>video_rank) {
            video_rank=rank;
            diag->video_action=verb;
            diag->video_code=positive_code(stream,"decisionCode");
            part_stream_hint(diag,stream);
            char trc[24]={};
            text_field(stream,"colorTrc",trc,sizeof trc);
            video_kbps=number(stream,"bitrate");
            invalid_video=number(stream,"bitDepth")>8 ||
                !strcmp(trc,"smpte2084") || !strcmp(trc,"arib-std-b67");
            video_ok=!strcmp(codec,"h264");
        } else if(type==2 && verb!=PLEX_DECISION_SKIP && rank>audio_rank) {
            audio_rank=rank;
            diag->audio_action=verb;
            diag->audio_code=positive_code(stream,"decisionCode");
            part_stream_hint(diag,stream);
            int channels=number(stream,"channels");
            int audio_id=number(stream,"id");
            audio_kbps=number(stream,"bitrate");
            diag->accepted_channels=channels>0?channels:0;
            const int dts_core_channels=plan->audio==PLEX_CODEC_DTS && plex_hls_lossless_trial(plan) &&
                channels>=1 && channels<=6 && (!strcmp(codec,"dts") || !strcmp(codec,"dca"));
            audio_ok=(!strcmp(codec,plex_audio_name(plan->audio)) ||
                (plan->audio==PLEX_CODEC_DTS && (!strcmp(codec,"dts") || plex_dts_hd(codec)))) &&
                (channels<=0 || channels==plan->channels || dts_core_channels) &&
                (!plan->selected_audio_id || audio_id==plan->selected_audio_id ||
                 audio_id<0);
        }
    }
    if(subtitle_burned) {
        diag->reason=PLEX_REASON_SUBTITLE;
        snprintf(diag->hint,sizeof diag->hint,"Unexpected subtitle burn rejected");
        return 0;
    }
    if(diag->code>=2000 || diag->transcode_code>=2000) {
        if(!diag->reason) diag->reason=PLEX_REASON_POLICY;
        return 0;
    }
    if((versions.p && (!media.n || (parts.p && !part.n))) ||
       stale(item,"ratingKey",plan->rating_key>0?plan->rating_key:-1)) {
        diag->reason=PLEX_REASON_STALE_VERSION;
        return 0;
    }
    if(!media.n || !part.n) return 0;
    if(invalid_video || (*container && strcmp(container,"mpegts") && strcmp(container,"ts")) ||
       (*protocol && strcmp(protocol,"hls"))) {
        diag->reason=PLEX_REASON_PROFILE;
        return 0;
    }
    if(plan->media_ceiling_kbps &&
       (number(media,"bitrate")>plan->media_ceiling_kbps ||
        number(part,"bitrate")>plan->media_ceiling_kbps ||
        (long long)(video_kbps>0?video_kbps:0)+(audio_kbps>0?audio_kbps:0)>plan->media_ceiling_kbps)) {
        diag->reason=PLEX_REASON_BANDWIDTH;
        return 0;
    }
    const int copy_video=diag->video_action==PLEX_DECISION_COPY || diag->video_action==PLEX_DECISION_DIRECT;
    const int copy_audio=diag->audio_action==PLEX_DECISION_COPY || diag->audio_action==PLEX_DECISION_DIRECT;
    const int preserve_audio=plan->copy_audio || plan->mode==PLEX_PLAN_REMUX;
    const int video_matches=video_ok && (plan->mode==PLEX_PLAN_VIDEO?diag->video_action==PLEX_DECISION_CONVERT:
        copy_video && (!plan->source_video[0] || !strcmp(plan->source_video,"h264")));
    const int audio_matches=audio_ok && (preserve_audio?copy_audio:diag->audio_action==PLEX_DECISION_CONVERT);
    if(video_matches && audio_matches) {
        diag->confirmed=1;
        diag->accepted_audio=plan->audio;
        diag->reason=0;
        diag->hint[0]=0;
        return 1;
    }
    if((plan->mode==PLEX_PLAN_REMUX || plan->mode==PLEX_PLAN_AUDIO) &&
       (!copy_video || (plan->source_video[0] && strcmp(plan->source_video,"h264"))))
        diag->reason=PLEX_REASON_NO_COPY;
    else if(video_matches && !audio_matches) diag->reason=PLEX_REASON_AUDIO;
    else diag->reason=PLEX_REASON_PROFILE;
    return 0;
}

int plex_library_subtitle_activation(const PlexVersion *version,const PlexSubtitleMatch *wanted,
                                    const PlexSubtitleTrack *previous,int previous_count,int previous_selected) {
    int best=-1,best_rank=0,tied=0;
    for(int i=0;i<version->subtitle_count && i<PLEX_MAX_SUBTITLES;++i) {
        const PlexSubtitleTrack *track=&version->subtitles[i];
        if(track->id<=0) continue;
        if(track->id==wanted->id) return i;
        int known=0;
        for(int j=0;j<previous_count;++j) known|=track->id==previous[j].id;
        const int external=track->mode==PLEX_SUB_TEXT || track->mode==PLEX_SUB_PGS;
        const int same_title=wanted->title[0] && !strcmp(track->title,wanted->title);
        const int selected=track->selected && track->id!=previous_selected;
        const int rank=external && !known?(same_title && selected?3:selected?2:same_title?1:0):0;
        if(rank>best_rank) { best_rank=rank; best=i; tied=0; }
        else if(rank && rank==best_rank) tied=1;
    }
    return tied?-1:best;
}
