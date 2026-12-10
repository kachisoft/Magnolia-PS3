#!/usr/bin/env bash
set -euo pipefail

: "${PS3_SDK_ARCHIVE:?Run inside the pinned nix develop shell}"
: "${PS3_SDK_LOADER:?Run inside the pinned nix develop shell}"
destination="${1:-work/ps3dev-pinned}"
if [[ -e "$destination" ]]; then
  printf 'Refusing to overwrite %s\n' "$destination" >&2
  exit 1
fi
printf '%s  %s\n' dcbed747e094c6a382dae5b0aacc322a1d4390d9f2849a7d750a96ea398ee8ab "$PS3_SDK_ARCHIVE" | sha256sum -c -
parent=$(dirname "$destination")
mkdir -p "$parent"
staging=$(mktemp -d "$parent/.ps3-sdk.XXXXXXXX")
trap 'rm -rf "$staging"' EXIT
tar -xzf "$PS3_SDK_ARCHIVE" -C "$staging"
while IFS= read -r -d '' file; do
  if patchelf --print-interpreter "$file" >/dev/null 2>&1; then
    patchelf --set-interpreter "$PS3_SDK_LOADER" "$file"
  fi
done < <(find "$staging/ps3dev" -type f -print0)
mv "$staging/ps3dev" "$destination"
printf 'Prepared SDK: %s\n' "$destination"
