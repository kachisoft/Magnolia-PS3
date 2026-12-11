# Changelog

## 1.0.1

- Improved HTTP Ranges buffering with continuous asynchronous prefetching, a 12 MiB cache and a 10 MiB contiguous forward target. HLS now uses a 12 MiB buffer. Both routes refill at startup, after seeking and during starvation recovery.
- Added per-server Low, Standard and Unlimited bitrate modes. Standard is the default. Unlimited removes HTTP bitrate limits while retaining compatibility checks and the existing HTTPS budget.
- Added progressive seek bar acceleration and black backgrounds for startup and seek loading.
- Unified Player Stats into one overlay with transport, buffer, network, decoder and memory diagnostics. SELECT toggles it during playback independently of the saved preference.

## 1.0.0 — Initial public release

- Native Plex account linking, server selection, movie and TV libraries, search, Watchlist and playback resume.
- Hardware-accelerated H.264 playback through original-container Ranges and Plex HLS.
- HDMI AC-3, E-AC-3 and DTS bitstream output, plus local lossless decoding to multichannel LPCM.
- Local subtitle rendering, supported embedded tracks, external subtitles, subtitle search and synchronization.
- Magnolia Velvet interface with HD, SD and 4:3 CRT layouts.
