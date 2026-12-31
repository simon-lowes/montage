#!/usr/bin/env bash
# Turns an MSYS2 (UCRT64, or CLANGARM64 on Arm) CMake build of Montage into a portable folder and zip.
#
#   scripts/package-windows.sh [build-dir]   -> dist/Montage/ and dist/Montage-<version>-windows-<x64|arm64>.zip
#
# Run from an MSYS2 UCRT64 shell (x64) or CLANGARM64 shell (Arm64), whose environment names the prefix and packages
# used. packaging/windows/montage.iss turns dist/Montage into an installer.
set -euo pipefail

BUILD=${1:-build}
VERSION=$(sed -n 's/^project(Montage VERSION \([0-9.]*\).*/\1/p' CMakeLists.txt)
OUT=dist/Montage
# (the shell's prefix, its packages' name prefix and the architecture; UCRT64's without them)
PREFIX=${MINGW_PREFIX:-/ucrt64}
PKGPREFIX=${MINGW_PACKAGE_PREFIX:-mingw-w64-ucrt-x86_64}
case "${MSYSTEM_CARCH:-x86_64}" in
  aarch64) ARCH=arm64; ARCHNAME=Arm64 ;;
  *) ARCH=x64; ARCHNAME=x64 ;;
esac
ZIP="Montage-$VERSION-windows-$ARCH.zip"

rm -rf "$OUT" "dist/$ZIP"
mkdir -p "$OUT"
cp "$BUILD/src/app/montage.exe" "$BUILD/src/app/montage-plugin-probe.exe" "$BUILD/src/app/montage-pluginhost.exe" "$BUILD/src/montage-cli.exe" "$OUT/"
# ONNX Runtime goes beside the programs explicitly: Windows has an older
# onnxruntime.dll of its own in System32, which ldd (and the loader) would
# otherwise pick. Its own dependencies are collected below.
for dll in "$BUILD"/src/app/onnxruntime.dll "$BUILD"/src/app/libonnxruntime.dll; do
  if [ -e "$dll" ]; then cp "$dll" "$OUT/"; fi
done

WINDEPLOYQT=$(command -v windeployqt6 || command -v windeployqt || ls "$PREFIX"/share/qt6/bin/windeployqt*.exe | head -1)
"$WINDEPLOYQT" --release --no-translations --no-system-d3d-compiler --no-opengl-sw "$OUT/montage.exe"
# Qt's own translations, for its dialogs and buttons in the language chosen in Window › Language.
mkdir -p "$OUT/translations"
cp "$PREFIX"/share/qt6/translations/qtbase_*.qm "$OUT/translations/" 2>/dev/null || echo "Qt's translations not found; its dialogs stay in English" >&2

# montage-cli runs on the headless "offscreen" platform plugin; windeployqt only adds qwindows.
OFFSCREEN=$(find "$PREFIX" -path '*/plugins/platforms/qoffscreen.dll' 2>/dev/null | head -1 || true)
[ -n "$OFFSCREEN" ] || { echo "qoffscreen.dll not found" >&2; exit 1; }
mkdir -p "$OUT/platforms"
cp "$OFFSCREEN" "$OUT/platforms/"

# windeployqt only handles Qt. Copy every other DLL the programs and the Qt
# plugins load from MSYS2 (FFmpeg and its codecs, the GCC runtime...).
# ldd lists dependencies recursively; repeat until nothing new appears.
# (One file per ldd call: ldd fails on the odd DLL it cannot read, which must
# neither stop the script nor hide the dependencies of the other files.)
for _ in 1 2 3 4; do
  before=$(find "$OUT" -name '*.dll' | wc -l)
  deps=$(find "$OUT" \( -name '*.exe' -o -name '*.dll' \) -print0 | xargs -0 -n1 ldd 2>/dev/null |
    awk -v bin="$PREFIX/bin/" 'index($3, bin) == 1 {print $3}' | sort -u || true)
  for dll in $deps; do
    [ -e "$OUT/$(basename "$dll")" ] || cp "$dll" "$OUT/"
  done
  if [ "$(find "$OUT" -name '*.dll' | wc -l)" -eq "$before" ]; then break; fi
done

# An FFmpeg DLL that nothing provides means a Qt plugin was built against another FFmpeg than the bundled one
# (the workflow checks MSYS2's is the same release), and the plugin would not load.
missing=$(find "$OUT" \( -name '*.exe' -o -name '*.dll' \) -print0 | xargs -0 -n1 ldd 2>/dev/null |
  awk '/not found/ {print $1}' | sort -u || true)
if echo "$missing" | grep -Eqi '^(av|sw|postproc)'; then
  echo "Bundled files need FFmpeg libraries that are not there: $missing" >&2
  exit 1
fi
[ -z "$missing" ] || echo "Note: libraries not found (not FFmpeg's): $missing"

cp README.md LICENSE "$OUT/"

# The licences folder (Help › Licences…): Montage's and its compiled-in parts' (package-licences.sh), then each
# bundled DLL's, by the MSYS2 package it came from, in BUNDLED.txt with its version, licence and source. With
# MONTAGE_SOURCES_DIR set (a release), each package's MSYS2 source archive and the FFmpeg tarball are put there too.
LIC="$OUT/licenses"
FFSHARE=$PREFIX/share/montage-ffmpeg
[ -d "$FFSHARE" ] || FFSHARE=""
C2PA=$(sed -n 's/^C2PA_ROOT:[A-Z]*=//p' "$BUILD/CMakeCache.txt" | head -1)
[ -z "$C2PA" ] || C2PA=$(cygpath -u "$C2PA")
SVTJPEGXS=$(sed -n 's/^SVTJPEGXS_ROOT:[A-Z]*=//p' "$BUILD/CMakeCache.txt" | head -1)
[ -z "$SVTJPEGXS" ] || SVTJPEGXS=$(cygpath -u "$SVTJPEGXS")
scripts/package-licences.sh "$LIC" "$BUILD" "$C2PA" "$FFSHARE" "$SVTJPEGXS"
SOURCES=${MONTAGE_SOURCES_DIR:-}
[ -z "$SOURCES" ] || mkdir -p "$SOURCES"
# The version of the older abseil whose DLLs the workflow took for MSYS2's ONNX Runtime, if it did.
ABSEIL=$PREFIX/share/montage-abseil.txt
owners="$(mktemp)"
(cd "$OUT" && find . -name '*.dll' | sed 's|^\./||') | while read -r rel; do
  name=$(basename "$rel")
  case "$rel" in
    */*) src="$PREFIX/share/qt6/plugins/$rel" ;;
    *) src="$PREFIX/bin/$name" ;;
  esac
  pkg=$(pacman -Qqo "$src" 2> /dev/null || true)
  if [ -z "$pkg" ] && [ -n "$FFSHARE" ] && [[ "$name" =~ ^(av|sw|postproc) ]]; then pkg=ffmpeg; fi
  if [ -z "$pkg" ] && [ -s "$ABSEIL" ] && [[ "$name" == libabsl_* ]]; then pkg=abseil-before; fi
  echo "${pkg:-unknown} $name"
done | sort > "$owners"
index="$LIC/BUNDLED.txt"
{
  echo "Libraries bundled in Montage $VERSION for Windows ($ARCHNAME), with their licences (the folder of the same name"
  echo "here) and where their source comes from. Montage itself: GPL-3.0-or-later, see montage/LICENSE."
  echo
} > "$index"
for pkg in $(cut -d' ' -f1 "$owners" | sort -u); do
  files=$(awk -v p="$pkg" '$1 == p { printf "%s ", $2 }' "$owners")
  if [ "$pkg" = ffmpeg ]; then
    ffversion=$(sed -n 's/^FFmpeg \([^:]*\):.*/\1/p' "$FFSHARE/configure.txt")
    {
      echo "ffmpeg $ffversion: GPL-2.0-or-later (this build; its configure line is ffmpeg/configure.txt)"
      echo "  source: https://ffmpeg.org/releases/ffmpeg-$ffversion.tar.xz, built by scripts/build-ffmpeg.sh"
      echo "  with x265 linked in (GPL-2.0-or-later, ffmpeg/x265-COPYING.txt): x265_*.tar.gz among the release's sources, as"
      echo "  released, and what is changed in it is cmake/PatchX265.cmake in Montage's source"
      echo "  with SRT linked in (MPL-2.0, ffmpeg/SRT-LICENSE.txt), changed in one place: its source as built is"
      echo "  srt-*-montage.tar.gz among the release's sources, and the change is in scripts/build-ffmpeg.sh"
      echo "  files: $files"
    } >> "$index"
    [ -z "$SOURCES" ] || cp "$FFSHARE"/ffmpeg-*.tar.xz "$FFSHARE"/x265_*.tar.gz "$FFSHARE"/srt-*-montage.tar.gz "$SOURCES/"
    continue
  fi
  if [ "$pkg" = abseil-before ]; then
    version=$(cat "$ABSEIL")
    mkdir -p "$LIC/abseil-cpp"
    cp LICENSES/Apache-2.0.txt "$LIC/abseil-cpp/"
    url="https://repo.msys2.org/mingw/sources/mingw-w64-abseil-cpp-$version.src.tar.zst"
    {
      echo "abseil-cpp $version: Apache-2.0 (the release MSYS2's ONNX Runtime is built with, beside its newer one)"
      echo "  source: $url (MSYS2 package $PKGPREFIX-abseil-cpp)"
      echo "  files: $files"
    } >> "$index"
    [ -z "$SOURCES" ] || curl -fsSL --retry 8 --retry-all-errors --max-time 900 -o "$SOURCES/$(basename "$url")" "$url"
    continue
  fi
  if [ "$pkg" = unknown ]; then
    echo "not from an MSYS2 package (built with Montage): $files" >> "$index"
    continue
  fi
  version=$(pacman -Q "$pkg" | cut -d' ' -f2)
  base=$(awk '/^%BASE%$/ { getline; print; exit }' "/var/lib/pacman/local/$pkg-$version/desc")
  real=${pkg#"$PKGPREFIX"-}
  mkdir -p "$LIC/$real"
  [ -d "$PREFIX/share/licenses/$real" ] && cp -R "$PREFIX/share/licenses/$real/." "$LIC/$real/"
  url="https://repo.msys2.org/mingw/sources/$base-$version.src.tar.zst"
  {
    echo "$real $version: $(pacman -Qi "$pkg" | sed -n 's/^Licenses *: //p')$([ -n "$(ls "$LIC/$real")" ] || echo ' (no licence file in the package)')"
    echo "  source: $url (MSYS2 package $pkg)"
    echo "  files: $files"
  } >> "$index"
  if [ -n "$SOURCES" ] && [ ! -e "$SOURCES/$(basename "$url")" ]; then
    curl -fsSL --retry 8 --retry-all-errors --max-time 900 -o "$SOURCES/$(basename "$url")" "$url"
  fi
done
rm -f "$owners"

# Smoke test: the bundled tool runs with only the bundled DLLs on PATH.
PATH="$(pwd)/$OUT:/c/Windows/System32:/c/Windows" "$OUT/montage-cli.exe" presets > /dev/null

(cd dist && zip -qr9 "$ZIP" Montage)
echo "Wrote dist/$ZIP ($(du -h "dist/$ZIP" | cut -f1))"
