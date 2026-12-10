#pragma once
#include <ppu-types.h>
#include "mkv_ts.h"        // MkvSubSink

// Cooperative abort for stream_open()'s header wait (which can legitimately
// block for a long time while a transcode spins up).  The music player sets
// this before joining its stream thread so Back never hangs the UI; the
// video player leaves it alone.  Always cleared by stream_open on entry's
// caller — set it, join, then clear.
extern volatile bool g_stream_cancel;

// Called roughly twice a second while stream_open() is waiting for response
// headers.  Return false to abort the open.
//
// Without this the app simply stops: switching quality makes the server start
// a fresh transcode, which can take tens of seconds, and stream_open() would
// sit there for up to STREAM_HDR_DEADLINE_US with nothing drawn and no way
// out.  That is indistinguishable from a crash, and was reported as one.
typedef bool (*stream_wait_fn)(unsigned elapsed_ms);
void stream_set_wait_cb(stream_wait_fn cb);

// How long the NEXT stream_open() waits for response headers, in seconds; 0
// (the default) is STREAM_HDR_DEADLINE_US.  Applies to one open only.  A live
// channel that has not answered in 20 s is not going to.
void stream_set_header_deadline(unsigned secs);

// Open an HTTP connection to url and read the response headers.
// Returns a connected socket fd on success, -1 on failure.
int stream_open(const char *url);

// Why the last stream_open() failed, in words fit for the error screen
// ("Server returned HTTP 400", "Could not connect to an example server",
// "Server did not respond in 120s").  "Stream connection failed" on its own
// cannot tell a refused connection from a 400 caused by a bad MediaSourceId,
// and those need completely different fixes.  Valid until the next
// stream_open().
const char *stream_last_error(void);
// The same message in the interface language, for the error screen.
const char *stream_last_error_ui(void);

// Read exactly 'size' bytes, transparently decoding chunked transfer encoding.
// Fully resumable across calls — all state is in static storage.
// Returns:  1 = success
//           0 = timed out (call again after checking buttons)
//          -1 = disconnect or terminal chunk
int stream_read(int sock, u8 *buf, int size);
// True when stream_read() has something to return without blocking (see stream.cpp).
bool stream_readable(int sock, int timeout_ms);
// The open connection showed sender backoff and later connections in this run
// use a smaller receive window (stream.cpp): the player should reopen at the
// current position.  _take clears it; stream_open() clears it too.
bool stream_window_reopen_pending(void);
bool stream_window_reopen_take(void);
// A new title is starting: forget a fallback the previous one triggered.
// A live channel starts on the small window: it needs a few Mbps, and on a
// laggy Wi-Fi link the large one let in more than the console's network
// memory could hold (every receive failing "no buffer space", the whole
// console's networking with it, 2026-10-21).
void stream_window_new_title(bool live = false);

// Cumulative receive stats since process start: bytes delivered by netRecv,
// microseconds spent blocked inside it, and how many times it was called.
// The heartbeat diffs these to report throughput and blocked-time share.
void stream_rx_stats(u64 *bytes, u64 *wait_us, u32 *calls);

// One-line, non-consuming description of the socket for the lifecycle trace
// (see lclog.h): whether the peer has closed it, whether data is waiting, and
// what stream_read still holds in its own buffers.  Must not be called while
// another thread is reading the socket.
void stream_probe(int sock, char *out, int outsz);

void stream_close(int h);
// Set the socket receive timeout.
void stream_set_timeout(int h, u32 usec);
