#!/usr/bin/env bash
# Stage the Android catalog for the Duo AppImage. Require an exact match
# with the Qt build, ignoring empty directories left by incremental builds.
set -euo pipefail
if (( $# != 3 )); then
    echo "Usage: $0 <Qt bundled_mods directory> <new directory> <SHA256 file>" >&2
    exit 2
fi
root=$(git -C "$(dirname "$0")" rev-parse --show-toplevel)
assets=src/android/app/src/main/assets/bundled_mods
build=$1
output=$2
manifest=$3
export LC_ALL=C

inventory() (
    [[ -d $1 && ! -L $1 ]] || { echo "Invalid mod directory: $1" >&2; exit 1; }
    cd -- "$1" || exit 1
    unexpected=$(find . ! -type d ! -type f -print -quit) || exit 1
    if [[ -n $unexpected ]]; then
        echo "Unexpected link or special file in $PWD" >&2
        exit 1
    fi
    find . -type f -print0 | sort -z | xargs -0 -r sha256sum
)

git -C "$root" diff --exit-code HEAD -- "$assets"
mkdir -- "$output"
git -C "$root" archive "HEAD:$assets" | tar -xf - -C "$output"
inventory "$output" > "$manifest"
test -s "$manifest"
inventory "$root/$assets" | diff -u "$manifest" -
inventory "$build" | diff -u "$manifest" -
