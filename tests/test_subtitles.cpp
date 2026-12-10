// SubRip parsing and cue lookup — the parts of source/player/subtitles.cpp
// that can be wrong without the console saying anything.
//
// The parser is fed real-world SubRip rather than a tidy example: BOM, CRLF,
// missing index lines, inline tags, a dot instead of a comma in a timestamp,
// blank cues, and a cue whose text runs past the row limit. Those are the
// shapes that actually arrive from a media server, and every one of them used
// to be a guess.
//
// subtitles.cpp is compiled into this test with its HTTP and logging
// dependencies stubbed, so the code under test is the SAME code the PS3
// builds — not a copy that can drift away from it.

#include <cassert>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <string>

typedef unsigned int       u32;
typedef unsigned long long u64;

// ---- stubs for the console-only dependencies -----------------------------
#define RESPONSE_SIZE (384 * 1024)
#define HTTP_GET 0
char g_server[256] = "127.0.0.1:8096";
char g_token[256]  = "testtoken";

static const char *g_fake_body = NULL;
static int http_request(int, const char *, const char *, const char *,
                        char *out, int out_size)
{
    if (!g_fake_body) return -1;
    int n = (int)strlen(g_fake_body);
    if (n >= out_size) n = out_size - 1;
    memcpy(out, g_fake_body, n);
    out[n] = '\0';
    return n;
}
// Binary counterpart, for subs_load_pgs()'s Stream.sup fetch -- a separate
// fake body since it is raw bytes (may embed NULs), not a C string.
static const unsigned char *g_fake_binary     = NULL;
static int                  g_fake_binary_len = 0;
static int http_fetch_binary(const char *, const char *,
                             unsigned char *out, int out_size)
{
    if (!g_fake_binary) return -1;
    int n = g_fake_binary_len;
    if (n > out_size) n = out_size;
    memcpy(out, g_fake_binary, (size_t)n);
    return n;
}
static void plog(const char *) {}

#define JF_SUBTITLES_TEST 1
#include "../source/player/subtitles.cpp"
#include "../source/player/core/subtitle_timing.h"

// --------------------------------------------------------------------------
static int failures = 0;
static void check(bool ok, const char *what)
{
    printf("  %-58s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) failures++;
}

static void test_playback_timing()
{
    check(subtitle_adjust_steps(119,1,false)==120 && subtitle_adjust_steps(120,1,false)==120 &&
          subtitle_adjust_steps(-119,-1,false)==-120 && subtitle_adjust_steps(-120,-1,false)==-120 &&
          subtitle_adjust_steps(120,0,true)==0, "sync: signed 30-second settings limits and reset");
    const char *timed="00:00:32,000 --> 00:00:32,120\nTest cue\n";
    check(subs_replace_srt(timed)==1,"timing: loaded one Part-relative SRT cue");
    // Ranges local TS origin, Continuous nonzero origin, and HLS new session.
    for(uint64_t origin:{1400000ULL,7710000ULL,0ULL}) {
        SubtitleTiming timing={origin,30000000,0,0,true,false};
        auto visible=[&](uint64_t relative,int delay) {
            if(!timing.observe(origin+relative)) return false;
            const auto time=timing.lookup_ms(delay);
            return time>=0 && subs_text_at((u64)time)!=nullptr;
        };
        check(visible(2005000,0) && !visible(2005000,1) && !visible(2005000,-1),
              "timing: adjusting a held picture reevaluates active visibility");
        check(visible(1755000,-1) && !visible(1875000,-1) &&
              visible(2255000,1) && !visible(2375000,1),
              "timing: negative advances and positive delays full cue window");
        check(visible(2005000,subtitle_adjust_steps(1,0,true)),
              "timing: reset and backward seek restore the correct cue");
        check(visible(2005000,0) && timing.observe(0) && timing.lookup_ms(0)==32005,
              "timing: a missing timestamp holds the picture time");
    }
    SubtitleTiming reopened={520000,31900000,0,0,true,false};
    SubtitleCueSpan span={};
    check(reopened.observe(625000) && subs_text_at(reopened.lookup_ms(0),&span) &&
          span.start_ms==32000 && span.end_ms==32120,
          "timing: new seek epoch and logged original cue bounds");
    check(subs_replace_srt("00:00:32,500 --> 00:00:33,000\nDifferent track\n")==1 &&
          !subs_text_at(reopened.lookup_ms(0)), "timing: switching tracks clears the old active cue");
    SubtitleTiming wrap={SUBTITLE_PTS_PERIOD_US-40000,30000000,0,0,true,false};
    check(wrap.observe(SUBTITLE_PTS_PERIOD_US-10000) && wrap.observe(0) &&
          wrap.observe(50000) && wrap.lookup_ms(0)==30090, "timing: MPEG timestamp wrap");
    SubtitleTiming late={0,18000000,0,0,false,false};
    check(!late.observe(0) && late.observe(620000) && late.lookup_ms(0)==18000,
          "timing: missing probe origin anchors on a displayed timestamp");
    subs_local_begin(false);
    subs_local_add_text(32000,32120,"Embedded");
    check(reopened.observe(625000) && subs_text_at(reopened.lookup_ms(0)) &&
          !subs_text_at(reopened.lookup_ms(1)), "timing: embedded SRT uses the same lookup");

    check(subs_replace_srt("00:00:04,000 --> 00:00:05,000\nShort\n\n"
                           "00:00:01,000 --> 00:00:10,000\nLong\n\n"
                           "00:00:02,000 --> 00:00:03,000\nNested\n")==3 &&
          subs_text_at(7500,&span) && span.start_ms==1000 &&
          subs_text_at(2500,&span) && span.end_ms==10000 && !subs_text_at(10500),
          "timing: overlapping out-of-order SRT seeks use the full cue window");

    uint64_t deadline=0;
    check(plex_circle_exit(deadline,1000000,true,true,false)==PlexCircleAction::Arm &&
          plex_circle_exit(deadline,1010000,false,false,false)==PlexCircleAction::Ignore &&
          plex_circle_exit(deadline,1100000,true,false,false)==PlexCircleAction::Stop,
          "Circle: visible HUD hides first, hold does not stop, second edge stops");
    check(plex_circle_exit(deadline,2000000,true,false,false)==PlexCircleAction::Arm &&
          plex_circle_exit(deadline,2010000,true,true,true)==PlexCircleAction::Ignore &&
          plex_circle_exit(deadline,2020000,true,false,false)==PlexCircleAction::Arm &&
          plex_circle_exit(deadline,5600000,true,false,false)==PlexCircleAction::Arm,
          "Circle: hidden HUD still arms first, submenu Back and timeout disarm");
    subs_clear();
}

static const char *SRT =
    "\xEF\xBB\xBF"                       // UTF-8 BOM, which servers do send
    "1\r\n"
    "00:00:01,000 --> 00:00:03,500\r\n"
    "<i>First line</i>\r\n"
    "second line\r\n"
    "\r\n"
    "2\n"
    "00:01:00.250 --> 00:01:02,000\n"    // dot instead of comma
    "{\\an8}Top positioned\n"
    "\n"
    // no index line at all
    "00:02:00,000 --> 00:02:01,000\n"
    "Third\n"
    "\n"
    "4\n"
    "00:03:00,000 --> 00:03:00,000\n"    // zero length: must be dropped
    "Never shown\n"
    "\n"
    "5\n"
    "00:04:00,000 --> 00:04:05,000\n"
    "Last\n";

static void test_hls_position() {
    // Compressed audio and video PTS may retain the requested seek offset.
    SubtitleTiming first={1375031000,1365081000,0,0,true,false};
    assert(plex_hls_position_us(first,0,false)==1365081000);
    assert(plex_hls_position_us(first,1405031000,true)==1395081000);
    const uint64_t forward=plex_hls_position_us(first,1405031000,true)+30000000;
    SubtitleTiming reopened={forward+10000000,forward,0,0,true,false};
    assert(plex_hls_position_us(reopened,forward+11000000,true)==forward+1000000);
    const uint64_t back=plex_hls_position_us(reopened,forward+11000000,true)-30000000;
    SubtitleTiming rebased={0,back,0,0,true,false};
    assert(plex_hls_position_us(rebased,1000000,true)==back+1000000);
    assert(rebased.observe(1000000) && rebased.lookup_ms(0)==int64_t((back+1000000)/1000));
    SubtitleTiming initial={0,30000000,0,0,false,false};
    assert(plex_hls_position_us(initial,40000000,true)==30000000);
    assert(initial.observe(40000000));
    assert(plex_hls_position_us(initial,41000000,true)==31000000);
    SubtitleTiming wrapped={SUBTITLE_PTS_PERIOD_US-40000,80000000,0,0,true,false};
    assert(plex_hls_position_us(wrapped,20000,true)==80060000);
}

int main(int argc,char **argv)
{
    test_hls_position();
    test_playback_timing();
    if(argc==2 || argc==3) {
        char downloaded[4096];
        FILE *file=fopen(argv[1],"rb");
        if(!file) return 1;
        const size_t n=fread(downloaded,1,sizeof downloaded-1,file);
        const bool read_ok=feof(file) && !ferror(file);
        fclose(file);
        if(!read_ok) return 1;
        downloaded[n]=0;
        const bool loaded=subs_load_srt(downloaded)==1;
        const bool after_cue=subs_text_at(4200)==nullptr;
        const char *after_seek=subs_text_at(1600);
        const bool displayed=after_seek && !strcmp(after_seek,argc==3?argv[2]:"Čuvaj č ć ž š đ.");
        subs_clear();
        return loaded && after_cue && displayed && !subs_text_at(1600)?0:1;
    }
    printf("test_subtitles: SubRip parsing and cue lookup\n");
    check(subs_load_srt("00:00:10,000 --> 00:00:11,000\nPrevious\n")==1 &&
          subs_replace_srt("invalid --> invalid\nNo\n")<0 && subs_text_at(10500) &&
          !strcmp(subs_text_at(10500),"Previous"),"failed live switch preserves the active timed cue");
    check(subs_replace_srt("00:00:10,100 --> 00:00:11,000\nReplacement\n")==1 &&
          !subs_text_at(10000) && subs_text_at(10500) &&
          !strcmp(subs_text_at(10500),"Replacement"),"live replacement uses the same absolute clock");

    check(subs_load_srt("WEBVTT\n\n00:01.500 --> 00:03.900\nČuvaj č ć ž š đ.\n\n")==1,
          "WebVTT short timestamps and Croatian UTF-8 cue");
    const char *utf=subs_text_at(1600);
    check(utf && !strcmp(utf,"Čuvaj č ć ž š đ."),"Croatian cue bytes preserved");
    check(subs_load_srt("\xef\xbb\xbf" "00:00:02,000 --> 00:00:03,000\r\nŽivio!\r\n")==1,
          "BOM and CRLF on a first timing line with no cue index");
    check(subs_load_srt("1\n1200000:00:00,000 --> 1200000:00:00,900\nOverflow\n")==-1,
          "reject timestamp overflow");
    check(subs_load_srt("00:00:01,000 --> 00:00:02,000\nFirst\n\nbad --> timing\nPartial\n")==-1 && !subs_active(),
          "reject malformed trailing cues instead of returning a partial track");

    const std::string cue_prefix="00:00:01,000 --> 00:00:02,000\n";
    check(subs_load_srt((cue_prefix+std::string(199,'A')+"\n\n").c_str())==1,
          "accept a cue exactly at the 199-byte payload limit");
    check(subs_load_srt((cue_prefix+std::string(200,'A')+"\n\n").c_str())==-1 && !subs_active(),
          "reject an overlong cue instead of truncating it");
    std::string dense;
    const std::string one_cue="00:00:01,000 --> 00:00:02,000\nA\n\n";
    for(int i=0;i<4096;++i) dense+=one_cue;
    check(subs_load_srt(dense.c_str())==4096,
          "accept exactly 4096 cues when the input ends at the table boundary");
    dense+=one_cue;
    check(subs_load_srt(dense.c_str())==-1 && !subs_active(),
          "reject cue 4097 instead of silently dropping the remainder");

    g_fake_body = SRT;
    int n = subs_load("item", "src", 2);
    check(n == 4, "four usable cues parsed (the zero-length one dropped)");

    check(subs_active(), "subs_active() true after a successful load");

    // Tags stripped, lines joined with a newline.
    const char *t = subs_text_at(2000);
    check(t && strcmp(t, "First line\nsecond line") == 0,
          "tags stripped and both lines kept");

    check(subs_text_at(999)  == NULL, "nothing before the first cue starts");
    check(subs_text_at(3499) != NULL, "still showing just before the cue ends");
    check(subs_text_at(4000) == NULL, "nothing in the gap between cues");

    t = subs_text_at(60500);
    check(t && strcmp(t, "Top positioned") == 0,
          "a '.' timestamp parses, and {\\an8} is stripped");

    t = subs_text_at(120500);
    check(t && strcmp(t, "Third") == 0, "a cue with no index line parses");

    check(subs_text_at(180000) == NULL, "the zero-length cue never shows");

    t = subs_text_at(242000);
    check(t && strcmp(t, "Last") == 0, "a final cue with no trailing blank line parses");

    // Seeking backwards must not be fooled by the forward cursor.
    subs_text_at(242000);
    t = subs_text_at(2000);
    check(t && strcmp(t, "First line\nsecond line") == 0,
          "a backward seek finds the right cue again");

    // Repeated forward walk, the normal playback pattern.
    subs_reset_cursor();
    int seen = 0;
    for (u64 ms = 0; ms < 250000; ms += 100)
        if (subs_text_at(ms)) seen++;
    check(seen > 0, "a forward sweep finds cues without the cursor sticking");

    subs_clear();
    check(!subs_active() && subs_text_at(2000) == NULL,
          "subs_clear() empties the track");

    // A failed fetch must leave subtitles off rather than half-loaded.
    g_fake_body = NULL;
    check(subs_load("item", "src", 2) == -1 && !subs_active(),
          "a failed fetch leaves subtitles off");

    // Garbage in must not crash or produce cues.
    g_fake_body = "not a subtitle file at all\n\nreally not\n";
    check(subs_load("item", "src", 2) == -1 && !subs_active(),
          "unparseable input yields no cues");

    // ---- PGS path: subtitles.cpp's own glue (mode switching, buffer
    // growth, subs_clear() teardown) around subtitles_pgs.c, which is
    // separately exhaustively tested by test_subtitles_pgs.c against the
    // real segment format -- this just proves the wiring, with one minimal
    // hand-built epoch (2x2 bitmap, palette index 9, at t=500ms). -------
    {
        static unsigned char sup[128];
        int n2 = 0;
        auto put_seg = [&](unsigned pts90k, unsigned char type,
                           const unsigned char *payload, int plen) {
            sup[n2++] = 'P'; sup[n2++] = 'G';
            sup[n2++] = (unsigned char)(pts90k >> 24); sup[n2++] = (unsigned char)(pts90k >> 16);
            sup[n2++] = (unsigned char)(pts90k >> 8);  sup[n2++] = (unsigned char)pts90k;
            sup[n2++] = 0; sup[n2++] = 0; sup[n2++] = 0; sup[n2++] = 0;
            sup[n2++] = (unsigned char)type;
            sup[n2++] = (unsigned char)(plen >> 8); sup[n2++] = (unsigned char)plen;
            if (plen) memcpy(sup + n2, payload, (size_t)plen);
            n2 += plen;
        };
        const unsigned char pcs[] = {
            0x07,0x80,0x04,0x38, 0x10, 0x00,0x00, 0x80, 0x00, 0x01, 0x01,
            0x00,0x01, 0x00, 0x00, 0x00,0x05, 0x00,0x05,
        };
        const unsigned char pds[] = { 0x01,0x00, 0x09,150,128,128,255 };
        const unsigned char ods[] = {
            0x00,0x01, 0x00, 0xC0, 0x00,0x00,0x0E, 0x00,0x02, 0x00,0x02,
            0x00,0x82,0x09, 0x00,0x00,
            0x00,0x82,0x09, 0x00,0x00,
        };
        put_seg(45000, 0x16, pcs, sizeof(pcs));   // 45000/90 = 500ms
        put_seg(45000, 0x14, pds, sizeof(pds));
        put_seg(45000, 0x15, ods, sizeof(ods));
        put_seg(45000, 0x80, NULL, 0);

        g_fake_binary = sup; g_fake_binary_len = n2;
        int epochs = subs_load_pgs("item", "src", 3);
        check(epochs == 1, "pgs: one epoch indexed through subs_load_pgs");
        check(subs_active() && subs_is_pgs(),
             "pgs: subs_active()+subs_is_pgs() true after load");
        check(subs_text_at(500) == NULL,
             "pgs: subs_text_at() stays NULL while a PGS track is active");

        const PgsBitmap *bmp = subs_pgs_at(500);
        check(bmp && bmp->width == 2 && bmp->height == 2,
             "pgs: subs_pgs_at() decodes the bitmap at its epoch");
        check(bmp && bmp->x == 5 && bmp->y == 5, "pgs: composition position (5,5)");
        check(subs_pgs_at(0) == NULL, "pgs: nothing before the epoch starts");
        SubtitleTiming pgs_clock={1400000,0,0,0,true,false};
        SubtitleCueSpan pgs_span={};
        check(pgs_clock.observe(1900000) && subs_pgs_at(pgs_clock.lookup_ms(0),&pgs_span) &&
              pgs_span.start_ms==500 && !subs_pgs_at(pgs_clock.lookup_ms(1)),
              "pgs: positive delay hides an active bitmap immediately");
        check(pgs_clock.observe(1650000) && !subs_pgs_at(pgs_clock.lookup_ms(0)) &&
              subs_pgs_at(pgs_clock.lookup_ms(-1)), "pgs: negative delay advances the same bitmap");

        subs_clear();
        check(!subs_active() && !subs_is_pgs() && subs_pgs_at(500) == NULL,
             "pgs: subs_clear() empties the track and drops out of PGS mode");

        g_fake_binary = NULL;
        check(subs_load_pgs("item", "src", 3) == -1 && !subs_active(),
             "pgs: a failed fetch leaves subtitles off");
    }

    // ---- local files: cues arrive while the file is read (subs_local_*) ------------------------------------------
    {
        printf("test_subtitles: local text cues\n");
        subs_clear();
        subs_local_add_text(1000, 2000, "before a track is begun");
        check(!subs_active() && subs_text_at(1500) == NULL, "local: cues before subs_local_begin() are dropped");
        subs_local_begin(false);
        check(subs_active() && !subs_is_pgs(), "local: a text track is active after subs_local_begin(false)");
        check(subs_text_at(1500) == NULL, "local: nothing yet");
        subs_local_add_text(1000, 2500, "First");
        check(subs_text_at(1500) && strcmp(subs_text_at(1500), "First") == 0, "local: a cue is shown as soon as it is added");
        subs_local_add_text(3000, 3000, "No end");                       // no end: 2.5 s
        subs_local_add_text(6000, 5000, "Backwards end");               // end before start: also 2.5 s
        subs_local_add_text(8000, 9000, "");                            // empty: nothing added
        subs_local_add_text(8000, 9000, NULL);
        check(subs_text_at(5400) && strcmp(subs_text_at(5400), "No end") == 0 && subs_text_at(5600) == NULL, "local: a cue with no end shows for 2.5 s");
        check(subs_text_at(8500) && strcmp(subs_text_at(8500), "Backwards end") == 0 && subs_text_at(8501) == NULL, "local: so does one whose end is before its start");
        check(subs_text_at(9500) == NULL, "local: an empty cue adds nothing");
        // a long cue is dropped rather than clipped into incomplete text
        std::string big(500, 'x');
        subs_local_add_text(20000, 21000, big.c_str());
        check(subs_text_at(20500) == NULL, "local: an overlong cue is dropped whole");
        // a cursor that walked forward still finds an earlier cue (a seek back), and a restart empties the track but keeps its kind
        check(subs_text_at(1500) && strcmp(subs_text_at(1500), "First") == 0, "local: a lookup back in time still finds the early cue");
        subs_local_restart();
        check(subs_active() && !subs_is_pgs() && subs_text_at(1500) == NULL, "local: a restart drops the cues, keeps the kind");
        subs_local_add_text(500, 900, "After the seek");
        check(subs_replace_srt("00:00:10,100 --> 00:00:11,000\nSidecar\n")==1,
              "switch from local extraction to a text sidecar");
        subs_local_add_text(500, 900, "Late from the old embedded track");
        check(subs_text_at(750)==NULL && subs_text_at(10500)!=NULL,
              "old embedded cues cannot contaminate the sidecar");
        subs_local_begin(false);
        subs_local_add_text(500, 900, "After the seek");
        check(subs_text_at(600) && strcmp(subs_text_at(600), "After the seek") == 0, "local: cues added after a restart show");
        // the table is bounded: when it is full the older half goes, so the newest cues are always there
        subs_local_begin(false);
        for (u32 i = 0; i < 5000; i++) subs_local_add_text(i * 1000, i * 1000 + 500, "x");
        check(subs_text_at(4999 * 1000 + 100) != NULL && subs_text_at(2048 * 1000 + 100) != NULL && subs_text_at(100) == NULL,
              "local: a full table drops its older half, keeps the newest cues");
        for (u32 i = 5000; i < 20000; i++) subs_local_add_text(i * 1000, i * 1000 + 500, "y");
        check(subs_text_at(19999 * 1000 + 100) != NULL && strcmp(subs_text_at(19999 * 1000 + 100), "y") == 0 && subs_text_at(4999 * 1000 + 100) == NULL,
              "local: and goes on doing so");
        // add after clear / of the wrong kind: ignored
        subs_clear();
        subs_local_add_text(0, 1000, "late");
        check(!subs_active() && subs_text_at(500) == NULL, "local: cues after subs_clear() are dropped");
        subs_local_begin(true);
        subs_local_add_text(0, 1000, "wrong kind");
        check(subs_is_pgs() && subs_text_at(500) == NULL, "local: a text cue is not taken by a PGS track");
        subs_clear();

        printf("test_subtitles: local PGS display sets\n");
        // two display sets built like the one above, added one at a time
        auto display_set = [&](unsigned pts90k, unsigned char *dst, int *dn) {
            int w = 0;
            auto seg = [&](unsigned char type, const unsigned char *payload, int plen) {
                dst[w++] = 'P'; dst[w++] = 'G';
                dst[w++] = (unsigned char)(pts90k >> 24); dst[w++] = (unsigned char)(pts90k >> 16); dst[w++] = (unsigned char)(pts90k >> 8); dst[w++] = (unsigned char)pts90k;
                dst[w++] = 0; dst[w++] = 0; dst[w++] = 0; dst[w++] = 0;
                dst[w++] = type; dst[w++] = (unsigned char)(plen >> 8); dst[w++] = (unsigned char)plen;
                if (plen) memcpy(dst + w, payload, (size_t)plen);
                w += plen;
            };
            const unsigned char pcs[] = { 0x07,0x80,0x04,0x38, 0x10, 0x00,0x00, 0x80, 0x00, 0x01, 0x01, 0x00,0x01, 0x00, 0x00, 0x00,0x05, 0x00,0x05 };
            const unsigned char pds[] = { 0x01,0x00, 0x09,150,128,128,255 };
            const unsigned char ods[] = { 0x00,0x01, 0x00, 0xC0, 0x00,0x00,0x0E, 0x00,0x02, 0x00,0x02, 0x00,0x82,0x09, 0x00,0x00, 0x00,0x82,0x09, 0x00,0x00 };
            seg(0x16, pcs, sizeof pcs); seg(0x14, pds, sizeof pds); seg(0x15, ods, sizeof ods); seg(0x80, NULL, 0);
            *dn = w;
        };
        unsigned char one[200], two[200];
        int n1 = 0, n2 = 0;
        display_set(45000, one, &n1);                                   // 500 ms
        display_set(180000, two, &n2);                                  // 2000 ms
        subs_local_begin(true);
        check(subs_active() && subs_is_pgs(), "local pgs: a PGS track is active after subs_local_begin(true)");
        check(subs_pgs_at(500) == NULL, "local pgs: nothing yet");
        subs_local_add_pgs(one, n1);
        const PgsBitmap *b1 = subs_pgs_at(500);
        check(b1 && b1->width == 2 && b1->height == 2 && b1->x == 5, "local pgs: a display set shows once added");
        check(subs_pgs_at(2100) && subs_pgs_at(2100)->width == 2, "local pgs: (it stays until the next one)");   // the epoch holds until another starts
        subs_local_add_pgs(two, n2);
        check(subs_pgs_at(2100) != NULL && subs_pgs_at(600) != NULL, "local pgs: the second display set is found as well as the first");
        subs_local_add_pgs(NULL, 10);
        subs_local_add_pgs(one, 0);
        subs_local_restart();
        check(subs_is_pgs() && subs_pgs_at(500) == NULL, "local pgs: a restart empties the track, keeps the kind");
        subs_local_add_pgs(two, n2);
        check(subs_pgs_at(2100) != NULL && subs_pgs_at(1000) == NULL, "local pgs: display sets added after a restart are indexed from the start");
        check(subs_replace_pgs(two,n2)==1, "switch from local extraction to a SUP sidecar");
        subs_local_add_pgs(one,n1);
        check(subs_pgs_at(600)==NULL && subs_pgs_at(2100)!=NULL,
              "old embedded bitmaps cannot contaminate the sidecar");
        // the buffer and the index are bounded: when they fill, the older display sets go and the newest still show
        subs_local_begin(true);
        for (int i = 0; i < 100000; i++) { unsigned char d[200]; int dn; display_set((unsigned)(i * 9000 + 9000), d, &dn); subs_local_add_pgs(d, dn); }
        check(subs_pgs_at(100000 * 100 + 50) != NULL, "local pgs: after a flood the newest display set shows");
        check(subs_pgs_at(99990 * 100 + 50) != NULL, "local pgs: so do the ones just before it");
        check(subs_pgs_at(9500) == NULL, "local pgs: the early ones have gone");
        subs_clear();
        subs_local_add_pgs(one, n1);
        check(!subs_active() && subs_pgs_at(500) == NULL, "local pgs: display sets after subs_clear() are dropped");
    }

    if (failures) { printf("test_subtitles: %d FAILED\n", failures); return 1; }
    printf("test_subtitles: all checks passed\n");
    return 0;
}
