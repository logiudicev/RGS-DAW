#!/usr/bin/env bash
# Copies the pinned Wine (the build machine's distribution Wine, 64-bit
# parts only) into an AppDir, for the Windows-plugin bridge:
#
#   packaging/bundle-wine.sh <AppDir> [<wine root>]
#
# <wine root> is where Wine is installed (default /usr). It lands in
# <AppDir>/usr/share/rgs-daw/wine/ with the same relative layout, which Wine
# needs: lib/wine/wine64 loads ../x86_64-linux-gnu/wine/x86_64-unix/ntdll.so,
# and ntdll finds share/wine and wineserver from there. Not under usr/lib, so
# linuxdeploy leaves Wine's own files alone.
#
# Debian's wineserver wrapper names /usr/lib/wine; the bundle gets one that
# runs the wineserver64 next to it. The build tools (winegcc...) and the
# 32-bit parts are left out: the bridge is 64-bit.
set -euo pipefail
app="$(realpath "$1")"
root="${2:-/usr}"
dest="$app/usr/share/rgs-daw/wine"

loader="$root/lib/wine/wine64"
server="$root/lib/wine/wineserver64"
libs="$root/lib/x86_64-linux-gnu/wine"
data="$root/share/wine"
for f in "$loader" "$server"; do
    [ -x "$f" ] || { echo "bundle-wine: no $f (install wine64)" >&2; exit 1; }
done
for d in "$libs/x86_64-unix" "$libs/x86_64-windows" "$data"; do
    [ -d "$d" ] || { echo "bundle-wine: no $d (install wine64 and libwine)" >&2; exit 1; }
done

rm -rf "$dest"
mkdir -p "$dest/lib/wine" "$dest/lib/x86_64-linux-gnu/wine" "$dest/share"
install -m755 "$loader" "$server" "$dest/lib/wine/"
cat > "$dest/lib/wine/wineserver" <<'EOF'
#!/bin/sh -e
# RGS-DAW's bundled Wine: the server next to this script.
here=$(dirname "$(readlink -f "$0")")
exec "$here/wineserver64" -p0 "$@"
EOF
chmod 755 "$dest/lib/wine/wineserver"
cp -a "$libs/x86_64-unix" "$libs/x86_64-windows" "$dest/lib/x86_64-linux-gnu/wine/"
cp -a "$data" "$dest/share/wine"
"$loader" --version > "$dest/VERSION"

# Wine is LGPL 2.1 or later: its licence, copyright notices and the
# distribution's changelog (which lists its patches) go with it, with where
# to get the exact source. The release publishes that source next to the
# packages (release.yml).
pkgver=$(dpkg-query -W -f='${Version}' wine64 2>/dev/null || echo unknown)
mkdir -p "$dest/legal"
for f in "$root/share/doc/libwine/copyright" "$root/share/doc/wine64/copyright"; do
    if [ -f "$f" ]; then cp "$f" "$dest/legal/$(basename "$(dirname "$f")")-copyright"; fi
done
if [ -f "$root/share/doc/libwine/changelog.Debian.gz" ]; then cp "$root/share/doc/libwine/changelog.Debian.gz" "$dest/legal/"; fi
if [ -f "$root/share/common-licenses/LGPL-2.1" ]; then cp "$root/share/common-licenses/LGPL-2.1" "$dest/legal/LGPL-2.1.txt"; fi
winever=$(sed 's/^wine-//; s/ .*//' "$dest/VERSION")
cat > "$dest/legal/SOURCE.txt" <<NOTE
This folder holds Wine $winever, as built by Ubuntu (package version
$pkgver), shipped with RGS-DAW to run Windows plugins.

Wine is free software under the GNU Lesser General Public License, version
2.1 or later (LGPL-2.1.txt here). Its copyright notices are in the
*-copyright files; changelog.Debian.gz lists the distribution's changes.

The complete corresponding source, with every patch applied in this build,
is published with each RGS-DAW release as
  RGS-DAW-<version>-wine-$pkgver-source.tar
and is also available from Ubuntu:
  apt-get source wine=$pkgver
Wine's own project and source: https://www.winehq.org
NOTE
echo "$pkgver" > "$dest/legal/PACKAGE-VERSION"
echo "bundled $(cat "$dest/VERSION") into $dest ($(du -sh "$dest" | cut -f1))"
