#!/usr/bin/env bash
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
fixtures=$(mktemp -d)
trap 'rm -r -- "$fixtures"' EXIT
for channels in 2 1; do
    ffmpeg -nostdin -hide_banner -loglevel error \
        -f lavfi -i testsrc2=size=320x240:rate=24 \
        -f lavfi -i sine=frequency=440:sample_rate=48000 \
        -t 1 -c:v libx264 -pix_fmt yuv420p -level:v 3.1 \
        -c:a aac -ac "$channels" -f mpegts "$fixtures/$channels.ts"
done
for codec in ac3 eac3 dca truehd libmp3lame; do
    ffmpeg -nostdin -hide_banner -loglevel error \
        -f lavfi -i testsrc2=size=320x240:rate=24 \
        -f lavfi -i sine=frequency=440:sample_rate=48000 \
        -t 1 -c:v libx264 -pix_fmt yuv420p -level:v 3.1 \
        -c:a "$codec" -strict -2 -ac 2 -streamid 0:256 -streamid 1:257 -f mpegts "$fixtures/$codec.ts"
done
lossless=()
if [[ -n ${MAGNOLIA_DTSHD_FIXTURE:-} ]]; then
    ffmpeg -nostdin -hide_banner -loglevel error -f lavfi -i testsrc2=size=320x240:rate=24 \
        -i "$MAGNOLIA_DTSHD_FIXTURE" -t 1 -c:v libx264 -pix_fmt yuv420p -level:v 3.1 \
        -c:a copy -f mpegts "$fixtures/dtsma.ts"
    lossless+=("$fixtures/dtsma.ts")
fi
"$repo/tests/test_plex_playback" "$fixtures/2.ts" "$fixtures/1.ts" \
    "$fixtures/ac3.ts" "$fixtures/eac3.ts" "$fixtures/dca.ts" "$fixtures/truehd.ts" "$fixtures/libmp3lame.ts" "${lossless[@]}"
ffmpeg -nostdin -hide_banner -loglevel error -f lavfi -i testsrc2=size=320x240:rate=24 \
    -f lavfi -i sine=frequency=440:sample_rate=48000 -t 1 -c:v libx264 -pix_fmt yuv420p -level:v 3.1 \
    -c:a eac3 -ac 6 -f mpegts "$fixtures/eac3-6.ts"
"$repo/tests/test_plex_playback_worker" "$fixtures/2.ts" "$fixtures/eac3-6.ts" "$fixtures/truehd.ts" "$fixtures/dca.ts"
