# Changelog

## 1.0.1

- Accelerated seek preview while holding Left or Right and used a black background for video loading.
- Unified Player Stats with live buffer occupancy, effective bitrate policy, underruns, and sampled LV2 memory.

- Add a 10 MiB validated forward reserve for Ranges and a 12 MiB HLS ring. Refill after seeking and after playback starvation.
- Add per-server Low, Standard and Unlimited bitrate modes. Unlimited lifts HTTP bitrate limits while keeping the HTTPS budget and playback compatibility checks.
- Show startup buffering progress and log buffer occupancy, sampled memory, and cancellation timing.

## 1.0.0 — Initial public release

- Native Plex account linking, server selection, movie and TV libraries, search, Watchlist and playback resume.
- Hardware-accelerated H.264 playback through original-container Ranges and Plex HLS.
- HDMI AC-3, E-AC-3 and DTS bitstream output, plus local lossless decoding to multichannel LPCM.
- Local subtitle rendering, supported embedded tracks, external subtitles, subtitle search and synchronization.
- Magnolia Velvet interface with HD, SD and 4:3 CRT layouts.
