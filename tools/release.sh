#!/usr/bin/env bash
set -euo pipefail

usage() {
    echo 'Usage: tools/release.sh --build-approved [--upload-approved]'
    echo 'Run inside the pinned Nix shell. Upload approval includes permission to distribute the binary.'
}

fail() {
    printf '%s\n' "$*" >&2
    exit 1
}

if [[ ${1:-} == --help ]]; then usage; exit 0; fi
if [[ ${1:-} != --build-approved || $# -gt 2 || ($# -eq 2 && $2 != --upload-approved) ]]; then
    usage >&2
    exit 2
fi
cd "$(dirname "$0")/.."
[[ $(git branch --show-current) == main && -z $(git status --porcelain) ]] ||
    fail 'Release builds require a clean main branch.'
commit=$(git rev-parse HEAD)
version=$(python3 tools/package_metadata.py --version)
tag=v$version
package=$(python3 tools/package_metadata.py)
checksum=$package.sha256
[[ ! -e outputs/$package && ! -L outputs/$package &&
   ! -e outputs/$checksum && ! -L outputs/$checksum ]] ||
    fail 'The package or checksum already exists in outputs/.'

repo=kachisoft/Magnolia-PS3
preflight_upload() {
    local assets refs tagged_commit
    [[ $(gh repo view "$repo" --json visibility --jq .visibility) == PRIVATE ]] ||
        fail 'The release destination must be private.'
    refs=$(git ls-remote --tags "https://github.com/$repo.git" "refs/tags/$tag" "refs/tags/$tag^{}")
    tagged_commit=$(awk '$2 ~ /\^\{\}$/ { peeled=$1 } $2 !~ /\^\{\}$/ { direct=$1 }
        END { print (peeled ? peeled : direct) }' <<<"$refs")
    [[ "$tagged_commit" == "$commit" ]] || fail "Remote tag $tag must point to the local commit."
    assets=$(gh release view "$tag" --repo "$repo" --json assets --jq '.assets[].name')
    if grep -Fxq -e "$package" -e "$checksum" <<<"$assets"; then
        fail "Release $tag already contains the package or checksum."
    fi
}

if [[ ${2:-} == --upload-approved ]]; then preflight_upload; fi
[[ -n ${PS3_SDK_ARCHIVE:-} && -n ${PS3_SDK_LOADER:-} ]] ||
    fail 'Enter the pinned Nix shell before building.'
if [[ ! -d work/ps3dev-pinned ]]; then bash tools/prepare-ps3-sdk.sh; fi
export PS3DEV="$PWD/work/ps3dev-pinned" PSL1GHT="$PWD/work/ps3dev-pinned"
export PATH="$PS3DEV/bin:$PS3DEV/ppu/bin:$PS3DEV/spu/bin:$PATH"

make -j8 pkg
python3 tools/verify_pkg.py
[[ $(git rev-parse HEAD) == "$commit" && -z $(git status --porcelain) ]] ||
    fail 'The source changed during packaging.'
(cd outputs && set -o noclobber && sha256sum -- "$package" > "$checksum")
(cd outputs && sha256sum --check -- "$checksum")

if [[ ${2:-} == --upload-approved ]]; then
    preflight_upload
    gh release upload "$tag" "outputs/$package" "outputs/$checksum" --repo "$repo"
fi
