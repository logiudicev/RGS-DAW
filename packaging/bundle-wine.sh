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
echo "bundled $(cat "$dest/VERSION") into $dest ($(du -sh "$dest" | cut -f1))"
