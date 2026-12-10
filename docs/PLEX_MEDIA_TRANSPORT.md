# Plex media transport

Magnolia uses verified HTTPS for account linking, server discovery, metadata, artwork, subtitles, playback decisions, HLS playlists and playback control. Relay connections and servers that require secure media also deliver media over HTTPS.

A direct server connection that permits HTTP can deliver media bodies over HTTP. Magnolia first tries to obtain a temporary server delegation token over HTTPS. If delegation is unavailable, you can authorize the server-scoped token for HTTP or use HTTPS. HTTP exposes the media, request paths and media credential to network observers. The Plex account token stays on verified HTTPS.

## Playback policy

| Media delivery | Ranges eligibility | HLS planning target |
| --- | --- | --- |
| HTTP Standard | Compatible original at or below 16 Mbps total | 10 Mbps video |
| HTTP Low | Compatible original at or below 16 Mbps total, with known video bitrate at or below 4 Mbps | 4 Mbps video |
| HTTP Unlimited | Compatible original, including unknown bitrate | No client video bitrate target |
| HTTPS (all modes) | Compatible original within 5 Mbps total | 5 Mbps combined budget for video, audio and container overhead |

Ranges reads the original container and preserves compatible video and audio through local remuxing. The total includes all tracks in the transferred Part. Magnolia prefers a file-size and duration estimate when available, then Part bitrate metadata or the Media bitrate for a single-Part version. Low and Standard require a known total within the applicable limit for Ranges. Bitrate Mode is saved per server in **Settings → Playback** and defaults to Standard.

HLS can retain compatible source video and audio or ask Plex to convert them independently. HTTP HLS sends a video bitrate target in Low and Standard. Unlimited omits the bitrate parameters and keeps the codec and resolution constraints. Actual bitrate and audio copy depend on the server decision and delivered stream. When eligible, the client can retain TrueHD, DTS-HD MA or validated DTS core, with E-AC-3 and AAC conversion available as fallbacks. If HTTP media fails, Magnolia can replan for verified HTTPS at the same playback position. Download speed remains unrestricted.

Subtitles are rendered locally. HLS supports external text. Compatible Ranges supports select embedded tracks. [Compatibility and known limitations](COMPATIBILITY.md)

## Buffering

Ranges uses twelve 1 MiB slots and fills up to 10 MiB of contiguous, validated file data ahead of the remux reader. HLS uses a 12 MiB ring, rounded down to whole MPEG-TS packets. The client fills the applicable reserve before starting or resuming after a seek or starvation. A completed short stream may play with less buffered data.

Plex controls segment availability and can throttle transcoding. HLS has a separate, bounded reserve wait after format validation and after starvation. If Plex cannot fill the reserve before the deadline, Magnolia reports a playback error.
