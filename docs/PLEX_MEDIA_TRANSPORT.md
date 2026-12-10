# Plex media transport

Magnolia uses verified HTTPS for account linking, server discovery, metadata, artwork, subtitles, playback decisions, HLS playlists and playback control. Relay connections and servers that require secure media also deliver media over HTTPS.

A direct server connection that permits HTTP can deliver media bodies over HTTP. Magnolia first tries to obtain a temporary server delegation token over HTTPS. If delegation is unavailable, you can authorize the server-scoped token for HTTP or use HTTPS. HTTP exposes the media, request paths and media credential to network observers. The Plex account token stays on verified HTTPS.

## Playback policy

| Media delivery | Ranges eligibility | HLS planning target |
| --- | --- | --- |
| HTTP | Compatible original at or below 16 Mbps total | 10 Mbps video |
| HTTP with Low Bitrate Mode | Compatible original at or below 16 Mbps total, with known video bitrate at or below 4 Mbps | 4 Mbps video |
| HTTPS | Compatible original within 5 Mbps total | 5 Mbps combined budget for video, audio and container overhead |

Ranges reads the original container and preserves compatible video and audio through local remuxing. The total includes all tracks in the transferred Part. Magnolia prefers a file-size and duration estimate when available, then Part bitrate metadata or the Media bitrate for a single-Part version. Originals with unknown totals or those above the applicable limit use HLS. Low Bitrate Mode is off by default and saved per server in **Settings → Playback**.

HLS can retain compatible source video and audio or ask Plex to convert them independently. HTTP HLS sends a video bitrate target. Actual bitrate and audio copy depend on the server decision and delivered stream. When eligible, the client can retain TrueHD, DTS-HD MA or validated DTS core, with E-AC-3 and AAC conversion available as fallbacks. If HTTP media fails, Magnolia can replan for verified HTTPS at the same playback position. Download speed remains unrestricted.

Subtitles are rendered locally. HLS supports external text. Compatible Ranges supports select embedded tracks. [Compatibility and known limitations](COMPATIBILITY.md)
