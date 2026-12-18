#!/usr/bin/env bash
# Packages a Linux Release build as RGS-DAW-<version>-linux-x86_64.AppImage.
#
#   packaging/package-linux.sh <build dir> <version> <output dir> [--appdir-only]
#
# Lays out an AppDir (the program, its plugin hosts, the pinned Wine for the
# Windows-plugin bridge (bundle-wine.sh), assets, desktop file and icon),
# then turns it into an AppImage with linuxdeploy, which also bundles
# the shared libraries the program needs. Set LINUXDEPLOY to a linuxdeploy
# executable (the release workflow downloads a pinned one). --appdir-only
# stops after the AppDir, for checking the layout without linuxdeploy.
set -euo pipefail
build="$(realpath "$1")"
version="$2"
out="$(realpath -m "$3")"
here="$(cd "$(dirname "$0")" && pwd)"
app="$out/AppDir"
rm -rf "$app"
mkdir -p "$app/usr/bin" "$app/usr/share/applications" "$app/usr/share/icons/hicolor/256x256/apps"

# The program finds its assets and plugin hosts next to its executable.
install -m755 "$build/bin/rgs-daw" "$app/usr/bin/"
if [ -f "$build/bin/plughost" ]; then install -m755 "$build/bin/plughost" "$app/usr/bin/"; fi
# The Windows-plugin bridge, and the pinned Wine it runs under (bundled, so
# it never depends on whatever Wine the user's system has).
if [ -f "$build/bin/plughost-win.exe.so" ]; then
    install -m755 "$build/bin/plughost-win.exe.so" "$app/usr/bin/"
    "$here/bundle-wine.sh" "$app" "${RGSDAW_WINE_ROOT:-/usr}"
fi
cp -r "$build/bin/assets" "$app/usr/bin/assets"
install -m644 "$here/linux/rgs-daw.desktop" "$app/usr/share/applications/rgs-daw.desktop"
install -m644 "$here/icons/rgs-daw-256.png" "$app/usr/share/icons/hicolor/256x256/apps/rgs-daw.png"

if [ "${4:-}" = "--appdir-only" ]; then
    echo "$app"
    exit 0
fi

: "${LINUXDEPLOY:?set LINUXDEPLOY to a linuxdeploy executable}"
export APPIMAGE_EXTRACT_AND_RUN=1 # no FUSE needed (CI runners)
export LDAI_OUTPUT="$out/RGS-DAW-$version-linux-x86_64.AppImage"
extra=()
# plughost is started by the program, so its libraries are collected too.
if [ -f "$app/usr/bin/plughost" ]; then extra+=(--executable "$app/usr/bin/plughost"); fi
(cd "$out" && "$LINUXDEPLOY" --appdir "$app" --executable "$app/usr/bin/rgs-daw" "${extra[@]}" \
    --desktop-file "$app/usr/share/applications/rgs-daw.desktop" \
    --icon-file "$app/usr/share/icons/hicolor/256x256/apps/rgs-daw.png" \
    --output appimage)
rm -rf "$app"
echo "$LDAI_OUTPUT"
