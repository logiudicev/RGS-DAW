#!/usr/bin/env bash
# Packages a macOS Release build as RGS-DAW.app, zipped and in a .dmg.
#
#   packaging/package-macos.sh <build dir> <version> <output dir>
#
# Unsigned (ad-hoc signed only, which Apple Silicon needs to run it at all):
# macOS warns on first open; right-click > Open, or
# `xattr -dr com.apple.quarantine RGS-DAW.app`.
set -euo pipefail
build="$(cd "$1" && pwd)"
version="$2"
mkdir -p "$3"
out="$(cd "$3" && pwd)"
here="$(cd "$(dirname "$0")" && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
app="$work/RGS-DAW.app"
mkdir -p "$app/Contents/MacOS" "$app/Contents/Resources"

cp "$build/bin/rgs-daw" "$app/Contents/MacOS/"
# The plugin host is part of every macOS build: without it no plugin loads.
cp "$build/bin/plughost" "$app/Contents/MacOS/"
# SDL_GetBasePath() is Contents/Resources inside a bundle: the assets live there.
cp -R "$build/bin/assets" "$app/Contents/Resources/assets"
sed "s/@VERSION@/$version/g" "$here/macos/Info.plist.in" > "$app/Contents/Info.plist"

# The icon: an .icns from the PNGs.
iconset="$work/rgs-daw.iconset"
mkdir -p "$iconset"
for size in 16 32 128 256 512; do
    sips -z $size $size "$here/icons/rgs-daw-1024.png" --out "$iconset/icon_${size}x${size}.png" > /dev/null
    double=$((size * 2))
    sips -z $double $double "$here/icons/rgs-daw-1024.png" --out "$iconset/icon_${size}x${size}@2x.png" > /dev/null
done
iconutil -c icns "$iconset" -o "$app/Contents/Resources/rgs-daw.icns"

codesign --force --deep --sign - "$app"

zip_name="RGS-DAW-$version-macos.zip"
(cd "$work" && ditto -c -k --keepParent RGS-DAW.app "$out/$zip_name")
dmg_name="RGS-DAW-$version-macos.dmg"
mkdir -p "$work/dmg"
cp -R "$app" "$work/dmg/"
ln -s /Applications "$work/dmg/Applications"
hdiutil create -volname "RGS-DAW $version" -srcfolder "$work/dmg" -ov -format UDZO "$out/$dmg_name" > /dev/null
echo "$out/$zip_name"
echo "$out/$dmg_name"
