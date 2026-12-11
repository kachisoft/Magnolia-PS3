<img src="assets/branding/magnolia-ui.png" alt="Magnolia logo" width="160">

# Magnolia for PS3

**TL;DR: I wanted to watch Plex on my CRT TV, so I made this.**

**[Download the latest release](https://github.com/kachisoft/Magnolia-PS3/releases/latest)**

Magnolia is an unofficial native Plex client for PlayStation 3, developed by KachiSoft.

What started as a personal project to watch movies and TV shows on a CRT without relying on HDMI-to-analog converters grew into a full Plex client that I use as my main media player.

Magnolia aims to preserve original media quality, prioritize audio quality, avoid unnecessary server-side transcoding and provide reliable playback on physical PS3 hardware.

## Features

- Plex account linking, server selection and movie and TV libraries
- Continue Watching, Recently Added, Search, Watchlist and playback resume
- Hardware-accelerated H.264 video decoding
- Original-container playback through HTTP byte-range requests
- Plex HLS fallback for incompatible media
- HDMI Dolby Digital, Dolby Digital Plus and DTS bitstream output
- TrueHD and DTS-HD Master Audio decoding to multichannel LPCM
- Embedded and external subtitle support, subtitle search and synchronization
- Per-server Bitrate Mode
- Magnolia Velvet interface with HD, standard-definition and 4:3 CRT layouts

## Screenshots

Captured on a physical PlayStation 3.

![Movies library](docs/screenshots/movies-library.png)

![Home screen](docs/screenshots/home.png)

![TV series library](docs/screenshots/tv-library.png)

![Movie details](docs/screenshots/movie-details.png)

![Playback settings](docs/screenshots/playback-settings.png)

## Playback and bitrate policy

Magnolia uses original-container Ranges for compatible media and requests Plex HLS when media needs conversion or the original route cannot be used. Playback decisions preserve original video and audio when the console, server and selected route support them.

| Playback mode | Low | Standard (default) | Unlimited |
|---|---|---|---|
| HTTP Ranges | 16 Mbps container, 4 Mbps video | 16 Mbps container | No client bitrate limit |
| HTTP HLS | 4 Mbps video target | 10 Mbps video target | No client bitrate target |
| HTTPS media | 5 Mbps combined budget | 5 Mbps combined budget | 5 Mbps combined budget |

Ranges uses a 12 MiB cache and continuously prefetches toward 10 MiB of contiguous media ahead of playback. HLS uses a 12 MiB buffer. Both refill before playback starts, after seeks and during recovery from starvation.

Standard is the default. Unlimited removes client-imposed HTTP bitrate limits while keeping the same media and hardware compatibility checks. All three modes use the same HTTPS budget. Higher bitrate playback still depends on the media, server and network.

Hold Left or Right to move through the seek bar progressively faster, then press Cross to seek. Startup and seek loading use a black background. Press SELECT during playback to toggle Player Stats. The overlay shows the transport, bitrate policy, buffer levels, network delivery, decoder activity and sampled free memory. Choose whether it opens automatically in Settings.

## Audio

Over HDMI, Magnolia supports native Dolby Digital (AC-3), Dolby Digital Plus (E-AC-3) and DTS Digital Surround bitstream output on tested physical hardware. It decodes Dolby TrueHD and DTS-HD Master Audio locally to multichannel LPCM. FLAC and PCM are decoded locally. Audio format availability depends on the selected playback route and PS3 audio configuration.

Optical S/PDIF support includes Dolby Digital and DTS passthrough, compressed-core extraction and optional real-time encoding through PS3 system audio encoders. Optical output and real-time encoding require further physical qualification.

## Subtitles

Magnolia renders subtitles locally and supports external text subtitles, subtitle search and manual synchronization. Embedded SRT, ASS and PGS tracks are available on compatible Ranges routes. HLS playback supports external text subtitles only. Embedded subtitles are not available through HLS.

## Hardware and installation

Magnolia is for physical PlayStation 3 consoles configured to run homebrew. Development and testing have primarily used a PS3 Super Slim running HEN, with HDMI and RGB SCART displays. Playback compatibility varies with media, Plex Media Server behavior, network conditions and audio output configuration.

1. Download Magnolia from the GitHub Releases page.
2. Verify the SHA-256 checksum provided with the package.
3. Transfer and install the PKG using the PS3 Package Manager or a compatible homebrew package installer.
4. Launch Magnolia from **TV/Video Services** in the XMB and link your Plex account.

## Building from source

See [BUILDING.md](docs/BUILDING.md) for the pinned Nix environment, PS3 SDK preparation, compilation and host tests. The project requires the documented external PS3 toolchain and does not support building with a stock system compiler alone.

## Acknowledgements and licensing

Magnolia is independently developed by KachiSoft and adapted from the Jellyfin PS3 project lineage. Thanks to the upstream developers and the PlayStation homebrew community whose work made this project possible.
Based on [JellyFin [PS] for PS3 by jw-notes](https://github.com/jw-notes/JellyFin-PS3), with work by vortigauntlet, MontyMcK, Ethan Hammer, Lucian and orbisai0security.

See [CREDITS.md](CREDITS.md), [UPSTREAM.md](docs/UPSTREAM.md), [NOTICE](NOTICE), and the license files for project provenance and third-party terms. Magnolia is distributed under the GNU GPL version 3 or later.

Magnolia is an independent, unofficial project. It is not affiliated with Plex, Sony or PlayStation.
