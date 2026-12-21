#!/usr/bin/env bash
# Puts a Linux build and the libraries it needs into one folder (an "AppDir") that runs on
# other distributions, the Steam Deck included. appimagetool turns the folder into a single
# .AppImage file; the folder also runs as it is through its AppRun script.
#
#   platform/linux/make-appdir.sh build/Farplay Farplay.AppDir
set -euo pipefail

BIN=${1:?usage: make-appdir.sh <built Farplay> <output folder>}
OUT=${2:?usage: make-appdir.sh <built Farplay> <output folder>}
ROOT=$(cd "$(dirname "$0")/../.." && pwd)

rm -rf "$OUT"
mkdir -p "$OUT/usr/bin" "$OUT/usr/lib" "$OUT/usr/lib-fallback" "$OUT/usr/share/doc"
cp "$BIN" "$OUT/usr/bin/Farplay"
strip "$OUT/usr/bin/Farplay" 2>/dev/null || true

# Left to the system: the C library, and everything that has to match its graphics, sound
# and font setup. The same choices the AppImage project's exclude list makes.
SYSTEM='^(linux-vdso|ld-linux|libc|libm|libdl|libpthread|librt|libresolv|libutil|libnsl|libgcc_s|libstdc\+\+'
SYSTEM+='|libGL|libEGL|libGLX|libGLdispatch|libOpenGL|libglapi|libgbm|libdrm|libvulkan'
SYSTEM+='|libX11|libX11-xcb|libxcb|libxcb-.*|libXau|libXdmcp|libXext|libXrender|libXfixes|libwayland-.*|libxkbcommon'
SYSTEM+='|libasound|libpulse.*|libjack|libudev|libsystemd|libdbus-1'
SYSTEM+='|libz|libexpat|libfontconfig|libfreetype|libharfbuzz|libfribidi|libuuid|libcom_err|libp11-kit)\.so'
# Hardware video decoding goes through these to the system's drivers. The system's own
# copies are the ones that fit those drivers, so ours are only used where it has none.
FALLBACK='^(libva|libva-drm|libva-x11|libvdpau)\.so'

ldd "$BIN" | awk '$3 ~ /^\// { print $1, $3 }' | while read -r name path; do
	if [[ $name =~ $SYSTEM ]]; then
		continue
	fi
	dest="$OUT/usr/lib"
	if [[ $name =~ $FALLBACK ]]; then
		dest="$OUT/usr/lib-fallback"
	fi
	cp -L "$path" "$dest/$name"
	# The licence of what is passed on goes with it
	if command -v dpkg-query >/dev/null 2>&1; then
		pkg=$(dpkg-query -S "$path" 2>/dev/null | head -n1 | cut -d: -f1 || true)
		if [ -z "$pkg" ]; then
			pkg=$(dpkg-query -S "$(readlink -f "$path")" 2>/dev/null | head -n1 | cut -d: -f1 || true)
		fi
		if [ -n "$pkg" ] && [ -f "/usr/share/doc/$pkg/copyright" ] && [ ! -d "$OUT/usr/share/doc/$pkg" ]; then
			mkdir -p "$OUT/usr/share/doc/$pkg"
			cp -L "/usr/share/doc/$pkg/copyright" "$OUT/usr/share/doc/$pkg/copyright"
		fi
	fi
done

mkdir -p "$OUT/usr/share/doc/farplay"
cp "$ROOT/LICENSE" "$ROOT/README.md" "$OUT/usr/share/doc/farplay/"
cp -R "$ROOT/THIRD_PARTY_NOTICES.md" "$ROOT/licenses" "$OUT/usr/share/doc/farplay/"

# What a desktop and appimagetool look for
mkdir -p "$OUT/usr/share/applications" "$OUT/usr/share/icons/hicolor/256x256/apps"
cp "$ROOT/platform/linux/farplay.desktop" "$OUT/usr/share/applications/farplay.desktop"
cp "$ROOT/platform/linux/farplay.desktop" "$OUT/farplay.desktop"
cp "$ROOT/assets/icon/farplay-256.png" "$OUT/usr/share/icons/hicolor/256x256/apps/farplay.png"
cp "$ROOT/assets/icon/farplay-256.png" "$OUT/farplay.png"
ln -sf farplay.png "$OUT/.DirIcon"
cp "$ROOT/platform/linux/AppRun" "$OUT/AppRun"
chmod 755 "$OUT/AppRun" "$OUT/usr/bin/Farplay"

echo "Made $OUT: $(ls "$OUT/usr/lib" | wc -l) libraries, $(du -sh "$OUT" | cut -f1)"
