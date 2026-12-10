#pragma once
// PGS (Presentation Graphic Stream) bitmap subtitle decode -- the "separate
// piece of work" subtitles.h flags. PGS/VOBSUB tracks are bitmaps, not text:
// Jellyfin cannot convert them to SubRip. Magnolia decodes supported PGS
// on-device; unsupported bitmap subtitle formats remain unavailable and are
// never replaced with server-side video burn-in. This decodes PGS on-device,
// the same way subtitles.cpp already does for text.
//
// Pure C, no I/O and no PS3 dependencies: the caller supplies the raw .sup
// elementary-stream bytes and gets back display-set boundaries and decoded
// RGBA pixels. That split is what makes this file host-testable
// (tests/test_subtitles_pgs.c) the same way the audio decoders under
// source/audio/ already are -- the code under test here is the exact code
// the PS3 build compiles, not a copy that can drift from it.
//
// Format reference (segment header, PCS/WDS/PDS/ODS layout, RLE codes,
// YCbCr->RGB) cross-checked against ffmpeg's libavcodec/pgssubdec.c rather
// than any single blog writeup -- this project has been bitten before by
// trusting a format description that turned out subtly wrong on real data.
//
// Each display set can place up to eight cropped or uncropped objects in a
// bounded subtitle rectangle. Palettes and objects can be reused within the
// current epoch. The reader keeps complete display sets for random lookup.

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PGS_MAX_EPOCHS 4096

typedef struct {
    uint32_t start_ms;     // when this display set becomes active
    uint32_t pcs_offset;   // byte offset of its PCS segment header
    uint32_t resource_offset;  // start of reusable palettes and objects
    bool     has_object;   // false = explicit "hide subtitle" composition
} PgsEpoch;

typedef struct {
    PgsEpoch epoch[PGS_MAX_EPOCHS];
    int      n;
} PgsIndex;

// Scans every segment in buf[0..len) and records one PgsEpoch per
// Presentation Composition Segment. Cheap: no bitmap decoding happens here,
// only header fields. Returns the number of epochs indexed (0 for a buffer
// with no valid segments -- e.g. Jellyfin returned an HTML error page
// instead of a .sup body, which callers should treat as "no PGS available"
// exactly like subs_load() treats an empty SubRip fetch).
int pgs_build_index(const uint8_t *buf, int len, PgsIndex *out);

// The same, from where a previous scan stopped, for a stream that grows: indexes the epochs whose PCS segment lies in
// buf[from..len) after those already in *idx, and returns the offset the scan reached (the start of a segment that is not
// all there yet, or len) -- pass it as `from` next time.  pgs_build_index is this from 0 into an empty index.
uint32_t pgs_index_extend(const uint8_t *buf, int len, uint32_t from, PgsIndex *idx);

// Binary-search idx->epoch for the one active at time_ms, mirroring
// subtitles.cpp's subs_text_at() lookup. Returns -1 if time_ms is before the
// first epoch or the index is empty; otherwise an index into idx->epoch.
// A returned epoch with has_object == false means "subtitles are explicitly
// off right now" -- the caller should stop drawing, not reuse the last frame.
int pgs_find_epoch(const PgsIndex *idx, uint32_t time_ms);

// One decoded bitmap, ready to alpha-blit over the video frame.
typedef struct {
    int      x, y;           // position, in the PCS's OWN coordinate space
                              // (frame_w x frame_h below) -- NOT necessarily
                              // the display's pixel space. A BD disc's PG
                              // stream is authored against a fixed video
                              // size (typically 1920x1080) that can differ
                              // from both the decoded stream's actual pixel
                              // dimensions and the PS3's display output, so
                              // a caller must scale x/y/width/height by
                              // (display_w/frame_w, display_h/frame_h)
                              // before drawing, the same way it already
                              // scales the decoded video frame itself.
    int      width, height;  // bitmap dimensions, in that same space
    int      frame_w, frame_h;  // the PCS's declared video_width/video_height
    unsigned revision;
    uint32_t *rgba;          // points into the caller's rgba_out, top-down,
                              // 0xAARRGGBB, straight (non-premultiplied) alpha
} PgsBitmap;

// Upper bound a caller should grow rgba_out to before giving up on an
// object as unreasonably large (a malformed stream, or a disc doing
// something this decoder's SCOPE does not cover) rather than an unbounded
// realloc. Generous above any ordinary cropped-dialogue subtitle region
// (a full 1920x1080 object would be 8 MB of RGBA, which a subtitle track
// legitimately sending one would be pathological, not typical).
#define PGS_MAX_W 1280
#define PGS_MAX_H 480

// Decode a self-contained display set. pgs_decode_display also draws objects
// using definitions retained back to the supplied resource offset.
//
// On success, returns true and fills *out (out->rgba points into rgba_out).
// If rgba_cap is too small for the object, returns false and still fills
// out->width/out->height with the size actually needed so the caller can
// grow its buffer and call again -- the same realloc-on-miss shape
// thumbnail_cache.cpp uses for card bitmaps, so a season with an unusually
// large typeset subtitle costs one extra allocation, not a fixed worst-case
// buffer paid by everyone.
//
// Empty compositions and malformed data return false. The caller must only
// publish the pixels on success.
bool pgs_decode_epoch(const uint8_t *buf, int len, uint32_t pcs_offset,
                      uint32_t *rgba_out, int rgba_cap, PgsBitmap *out);
bool pgs_decode_display(const uint8_t *buf,int len,uint32_t resource_offset,uint32_t pcs_offset,
                        uint32_t *rgba,int capacity,PgsBitmap *out);

// Log hook: the PS3 build wires this to plog(); the host test leaves it
// NULL. Never called from a hot per-frame path -- only on index build and
// on an actual epoch decode (at most a few times a second).
typedef void (*pgs_log_fn)(const char *msg);
void pgs_set_log(pgs_log_fn fn);

#ifdef __cplusplus
}
#endif
