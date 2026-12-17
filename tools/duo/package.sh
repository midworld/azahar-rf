#!/usr/bin/env bash
# Package the cross-built Linux Qt application with the ROCKNIX runtime.
set -euo pipefail
if (( $# != 4 )); then
    echo "Usage: $0 <CMake build> <runtime AppDir> <pack tools> <release root>" >&2
    exit 2
fi
root=$(git -C "$(dirname "$0")" rev-parse --show-toplevel)
bin=$1/bin
base=$2
vm=$3
sha=$(git -C "$root" rev-parse HEAD)
git -C "$root" diff --exit-code HEAD --
grep -Fq "\"$sha\"" "$1/src/common/scm_rev.cpp"
LC_ALL=C grep -aFq "$sha" "$bin/Release/azahar" || {
    echo "Qt executable does not contain the current revision. Rebuild before packaging." >&2
    exit 1
}
mkdir -p -- "$4"
release=$(realpath "$4")
target="$release/${sha:0:9}"
[[ ! -e $target && ! -L $target ]] || { echo "Release exists: $target" >&2; exit 1; }
dest=$(mktemp -d "$release/.package.XXXXXXXX")
trap 'rm -rf -- "$dest"' EXIT
app="$dest/azahar.AppDir"
n="Azahar-RF-NCE-${sha:0:9}-rocknix-qt.AppImage"
mods=usr/share/azahar/bundled_mods
runner=libexec/azahar/azahar-nce-runner
runtime="$vm/appimagetool/runtime-aarch64"

cp -a --reflink=auto "$base" "$app"
for dir in usr usr/bin usr/libexec usr/libexec/azahar usr/share usr/share/azahar; do
    test ! -L "$app/$dir"
done
install -m755 "$bin/Release/azahar" "$app/usr/bin/azahar"
install -m755 "$bin/$runner" "$app/usr/$runner"
mkdir -p "$app/usr/share/azahar"
if [[ -e $app/$mods || -L $app/$mods ]]; then
    mv "$app/$mods" "$dest/previous-mods"
fi
rm -f -- "$app/$mods.list"
"$root/tools/duo/stage-bundled-mods.sh" "$bin/share/azahar/bundled_mods" \
    "$app/$mods" "$dest/mods.sha256"
"$vm/pack-host-tools/usr/bin/patchelf" --set-rpath '$ORIGIN/../lib' "$app/usr/bin/azahar"

libs() { readelf -d "$1" | awk '/NEEDED/{print $NF}' | tr -d '[]' | sort; }
libs "$base/usr/bin/azahar" > "$dest/base.libs"
libs "$app/usr/bin/azahar" > "$dest/app.libs"
comm -13 "$dest/base.libs" "$dest/app.libs" > "$dest/new.libs"
while read -r lib; do
    test -f "$app/usr/lib/$lib" || { echo "Missing $lib" >&2; exit 1; }
done < "$dest/new.libs"
cmp "$bin/$runner" "$app/usr/$runner"
ARCH=aarch64 "$vm/appimagetool/squashfs-root/AppRun" --no-appstream \
    --runtime-file "$runtime" --mksquashfs-opt=-no-xattrs --mksquashfs-opt=-processors \
    --mksquashfs-opt=5 "$app" "$dest/$n"
unsquashfs -processors 3 -no-progress -offset "$(stat -c %s "$runtime")" \
    -d "$dest/extracted" "$dest/$n"
diff -qr "$app" "$dest/extracted"
(
    cd "$dest/extracted/$mods"
    sha256sum -c "$dest/mods.sha256" > "$dest/mods.check"
    find . -maxdepth 1 -mindepth 1 -type d | wc -l
    find . -name mod.ini | wc -l
    find . -name '*.ips' | wc -l
)
(cd "$dest" && sha256sum "$n" > images.sha256 && sha256sum -c images.sha256 && cat images.sha256)
mv -T -- "$dest" "$target"
trap - EXIT
