#!/usr/bin/env bash
# Turns a CMake build of Montage into a self-contained, drag-to-install DMG.
#
#   scripts/package-macos.sh [build-dir]     -> dist/Montage-<version>-macos-<arch>.dmg
#
# Needs Qt's macdeployqt (Homebrew: brew install qtbase). The app is ad-hoc signed,
# not notarised: on first launch macOS asks the user to allow it in
# System Settings > Privacy & Security ("Open Anyway").
set -euo pipefail

BUILD=${1:-build}
APP="$BUILD/src/app/Montage.app"
VERSION=$(sed -n 's/^project(Montage VERSION \([0-9.]*\).*/\1/p' CMakeLists.txt)
ARCH=$(uname -m)
DMG="dist/Montage-$VERSION-macos-$ARCH.dmg"

[ -d "$APP" ] || { echo "No app bundle at $APP; build first." >&2; exit 1; }
MACDEPLOYQT=$(command -v macdeployqt || echo "$(brew --prefix qtbase)/bin/macdeployqt")

# The command-line tool ships inside the bundle, next to the app binary, with
# the headless "offscreen" platform plugin it runs on (macdeployqt only adds cocoa).
cp "$BUILD/src/montage-cli" "$APP/Contents/MacOS/"
# The plugin scanner's helper and the plug-in host (plug-ins run in processes of their own), started from beside the
# app binary.
cp "$BUILD/src/app/montage-plugin-probe" "$BUILD/src/app/montage-pluginhost" "$APP/Contents/MacOS/"
OFFSCREEN=$(find -L "$(brew --prefix)/share/qt" "$(brew --prefix qtbase)" -name libqoffscreen.dylib 2>/dev/null | head -1 || true)
[ -n "$OFFSCREEN" ] || { echo "libqoffscreen.dylib not found" >&2; exit 1; }
mkdir -p "$APP/Contents/PlugIns/platforms"
cp "$OFFSCREEN" "$APP/Contents/PlugIns/platforms/"

# Copies Qt, FFmpeg and every other non-system library into the bundle and
# rewrites the load paths to point there.
# -libpath: Homebrew installs each Qt module in its own prefix, so plugins
# reach frameworks (QtSvg...) through rpaths only the shared lib dir resolves.
"$MACDEPLOYQT" "$APP" -always-overwrite -executable="$APP/Contents/MacOS/montage-cli" \
  -executable="$APP/Contents/MacOS/montage-plugin-probe" -executable="$APP/Contents/MacOS/montage-pluginhost" \
  -executable="$APP/Contents/PlugIns/platforms/libqoffscreen.dylib" -libpath="$(brew --prefix)/lib"

# Qt's own translations, for its dialogs and buttons in the language chosen in Window › Language (Homebrew's
# qttranslations).
QTTR=$(find -L "$(brew --prefix)/share/qt/translations" "$(brew --prefix)/opt/qttranslations" -name 'qtbase_de.qm' 2>/dev/null | head -1 || true)
if [ -n "$QTTR" ]; then
  mkdir -p "$APP/Contents/Resources/translations"
  cp "$(dirname "$QTTR")"/qtbase_*.qm "$APP/Contents/Resources/translations/"
else
  echo "Qt's translations not found; its dialogs stay in English" >&2
fi

# Qt's SVG image and icon plugins need QtSvg, which macdeployqt cannot find in
# Homebrew's layout. Montage uses no SVG, so leave them out.
rm -f "$APP/Contents/PlugIns/imageformats/libqsvg.dylib" "$APP/Contents/PlugIns/iconengines/libqsvgicon.dylib"

# The licences folder (Help › Licences…): Montage's and its compiled-in parts' (package-licences.sh), then each
# bundled library's, by the Homebrew formula it came from, in BUNDLED.txt with its version, licence and source.
# With MONTAGE_SOURCES_DIR set (a release), each formula's source and the FFmpeg tarball are put there too.
LIC="$APP/Contents/Resources/licenses"
cache_value() { sed -n "s/^$1:[A-Z]*=//p" "$BUILD/CMakeCache.txt" | head -1; }
avcodec=$(cache_value pkgcfg_lib_FFMPEG_avcodec)
FFSHARE="$(dirname "$(dirname "$avcodec")")/share/montage-ffmpeg"
[ -d "$FFSHARE" ] || FFSHARE=""
scripts/package-licences.sh "$LIC" "$BUILD" "$(cache_value C2PA_ROOT)" "$FFSHARE" "$(cache_value SVTJPEGXS_ROOT)"
BREW=$(brew --prefix)
SOURCES=${MONTAGE_SOURCES_DIR:-}
[ -z "$SOURCES" ] || mkdir -p "$SOURCES"
index="$LIC/BUNDLED.txt"
{
  echo "Libraries bundled in Montage $VERSION for macOS ($ARCH), with their licences (the folder of the same name"
  echo "here) and where their source comes from. Montage itself: GPL-3.0-or-later, see montage/LICENSE."
  echo
} > "$index"
if [ -n "$FFSHARE" ]; then
  ffversion=$(sed -n 's/^FFmpeg \([^:]*\):.*/\1/p' "$FFSHARE/configure.txt")
  {
    echo "ffmpeg $ffversion: GPL-2.0-or-later (this build; its configure line is ffmpeg/configure.txt)"
    echo "  source: https://ffmpeg.org/releases/ffmpeg-$ffversion.tar.xz, built by scripts/build-ffmpeg.sh"
    echo "  with x265 linked in (GPL-2.0-or-later, ffmpeg/x265-COPYING.txt): x265_*.tar.gz among the release's sources, as"
    echo "  released, and what is changed in it is cmake/PatchX265.cmake in Montage's source"
    echo "  files: $(cd "$APP/Contents/Frameworks" && ls -d libav* libsw* 2> /dev/null | tr '\n' ' ')"
  } >> "$index"
  [ -z "$SOURCES" ] || cp "$FFSHARE"/ffmpeg-*.tar.xz "$FFSHARE"/x265_*.tar.gz "$SOURCES/"
fi
ORT_LIB=$(cache_value ORT_LIBRARY)
ORT_ROOT=""
[ -z "$ORT_LIB" ] || ORT_ROOT=$(dirname "$(dirname "$ORT_LIB")")
if [ -n "$ORT_ROOT" ] && [ -f "$ORT_ROOT/VERSION_NUMBER" ]; then
  ortversion=$(tr -d '\r\n' < "$ORT_ROOT/VERSION_NUMBER")
  mkdir -p "$LIC/onnxruntime"
  for f in LICENSE ThirdPartyNotices.txt; do
    [ ! -f "$ORT_ROOT/$f" ] || cp "$ORT_ROOT/$f" "$LIC/onnxruntime/"
  done
  {
    echo "onnxruntime $ortversion: MIT (its third-party notices: onnxruntime/ThirdPartyNotices.txt)"
    echo "  source: https://github.com/microsoft/onnxruntime/releases/tag/v$ortversion (Microsoft's NuGet package, as scripts/setup-deps.sh installs it)"
    echo "  files: $(cd "$APP/Contents/Frameworks" && ls -d libonnxruntime* 2> /dev/null | tr '\n' ' ')"
  } >> "$index"
  if [ -n "$SOURCES" ]; then
    curl -fsSL --retry 8 --retry-all-errors --max-time 900 -o "$SOURCES/onnxruntime-$ortversion.tar.gz" \
      "https://github.com/microsoft/onnxruntime/archive/refs/tags/v$ortversion.tar.gz"
  fi
fi
formulae=$(
  {
    find "$APP/Contents/Frameworks" -maxdepth 1 \( -name '*.dylib' -o -name '*.framework' \) -exec basename {} \; |
      while read -r n; do find "$BREW/Cellar" -maxdepth 4 -name "$n" -print -quit; done
    find "$APP/Contents/PlugIns" -name '*.dylib' -exec basename {} \; |
      while read -r n; do find "$BREW"/Cellar/qt* -path '*/plugins/*' -name "$n" -print -quit; done
  } | sed "s|^$BREW/Cellar/||" | cut -d/ -f1,2 | sort -u
)
# A formula's source, resources and patches into Homebrew's downloads, each checked by its formula's SHA-256. (With
# --retry: five times, half a minute in all.)
fetch_source() {
  brew fetch --build-from-source --retry "$@" > /dev/null && return
  from_tag "${!#}"
}
# from_tag <formula>: fallback when a GitLab archive endpoint fails while git clone still works (stale Homebrew
# formula checksums after an upstream re-tag are handled by `brew update`). The archive is rebuilt from its tag and
# kept only if it matches, byte for byte, the SHA-256 the formula names.
from_tag() {
  read -r url sum <<< "$(brew info --json=v2 "$1" | jq -r '.formulae[0].urls.stable | "\(.url) \(.checksum)"')"
  echo "$1: its server gave another file than its source. Now it gives: $(curl -sSL --max-time 60 -o /dev/null -w '%{http_code}, %{content_type}, %{size_download} bytes' "$url" 2>&1)"
  if [[ ! $url =~ ^(https://.+)/-/archive/([^/]+)/([^/]+)\.tar\.gz$ ]]; then return 1; fi
  repo=${BASH_REMATCH[1]} tag=${BASH_REMATCH[2]} name=${BASH_REMATCH[3]}
  # Resources and patches would be other files, of which nothing is known here.
  formula=$(brew info --json=v2 "$1" | jq -r '.formulae[0] | "\(.tap_git_head)/\(.ruby_source_path)"') || return 1
  formula=$(curl -fsSL --retry 8 --retry-all-errors --max-time 120 "https://raw.githubusercontent.com/Homebrew/homebrew-core/$formula") || return 1
  if grep -qE '^ *(resource|patch)([^[:alnum:]_]|$)' <<< "$formula"; then echo "$1 has resources or patches too"; return 1; fi
  made=$(mktemp -d)
  # GNU's gzip, as the server's: macOS's own packs the same files into other bytes.
  if git clone -q --bare --depth 1 --branch "$tag" "$repo.git" "$made/git" &&
     git -C "$made/git" archive --format=tar --prefix="$name/" "$tag" | "$BREW/opt/gzip/bin/gzip" -n > "$made/$name.tar.gz" &&
     echo "$sum  $made/$name.tar.gz" | shasum -a 256 -c -; then
    cp "$made/$name.tar.gz" "$SOURCES/" && rm -rf "$made" && echo "The source of $1 made from its tag $tag"
  else
    rm -rf "$made"
    return 1
  fi
}
# keep_source <formula> <version>: what is not copied from Homebrew's downloads below.
keep_source() {
  # The source archives, resources and patches it fetches are copied from the downloads; a formula whose source is a
  # git or svn checkout (x264's) is cached as a directory instead.
  c=$(brew --cache --build-from-source "$1")
  [ ! -d "$c" ] || tar -C "$(dirname "$c")" -czf "$SOURCES/$1-$2.tar.gz" "$(basename "$c")"
  # Its formula, as the fetch read it, or else from GitHub (`brew cat` reads only a tap on disk, and Homebrew on
  # Apple Silicon has none).
  rb=$(find -L "$(brew --cache)/api-source" -path '*/Formula/*' -name "$1.rb" 2> /dev/null | head -1 || true)
  if [ -n "$rb" ]; then
    cp "$rb" "$SOURCES/$1.rb"
  else
    at=$(brew info --json=v2 "$1" | jq -r '.formulae[0] | "\(.tap_git_head)/\(.ruby_source_path)"')
    curl -fsSL --retry 8 --retry-all-errors --max-time 120 -o "$SOURCES/$1.rb" "https://raw.githubusercontent.com/Homebrew/homebrew-core/$at"
  fi
}
later=""
for fv in $formulae; do
  f=${fv%%/*}
  mkdir -p "$LIC/$f"
  find "$BREW/Cellar/$fv" -maxdepth 1 -type f \( -iname 'LICENSE*' -o -iname 'LICENCE*' -o -iname 'COPYING*' -o -iname 'COPYRIGHT*' -o -iname 'NOTICE*' \) \
    -exec cp {} "$LIC/$f/" \;
  info=$(brew info --json=v2 "$f")
  {
    echo "$f ${fv#*/}: $(echo "$info" | jq -r '.formulae[0].license // "see its files"')$([ -n "$(ls "$LIC/$f")" ] || echo ' (no licence file in its keg)')"
    echo "  source: $(echo "$info" | jq -r '.formulae[0].urls.stable.url') (Homebrew formula $f)"
  } >> "$index"
  if [ -n "$SOURCES" ]; then
    if fetch_source "$f"; then keep_source "$f" "${fv#*/}"; else later="$later $fv"; fi
  fi
done
# What a server did not give is asked for again after the others, for a quarter of an hour: a release should not have to
# be built anew for it.
for pause in 60 120 240 480; do
  [ -n "$later" ] || break
  echo "Asked for again in $pause s:$later"
  sleep "$pause"
  left=""
  for fv in $later; do
    if fetch_source --force "${fv%%/*}"; then keep_source "${fv%%/*}" "${fv#*/}"; else left="$left $fv"; fi
  done
  later=$left
done
[ -z "$later" ] || { echo "No source to be had for:$later" >&2; exit 1; }
if [ -n "$SOURCES" ]; then
  find "$(brew --cache)/downloads" -maxdepth 1 -type f ! -name '*bottle*' ! -name '*.incomplete' -exec cp {} "$SOURCES/" \;
fi

# Every library the bundle loads must be inside it: nothing from Homebrew or
# the FFmpeg build (or the app only works on this machine) and no bundle-relative path that is
# missing. (A library's own install name is listed too but is not loaded.)
# (A function: macOS's bash 3.2 cannot parse a case statement inside $(...).)
unresolved_libraries() {
  find "$APP" -type f \( -perm -u+x -o -name '*.dylib' \) | while read -r f; do
    id=$(otool -D "$f" 2>/dev/null | sed -n 2p)
    otool -L "$f" 2>/dev/null | sed 1d | awk '{print $1}' | while read -r dep; do
      [ "$dep" = "$id" ] && continue
      case "$dep" in
        /usr/lib/* | /System/*) continue ;;
        /*) echo "$f -> $dep (outside the bundle)"; continue ;;
        @executable_path/*) p="$APP/Contents/MacOS/${dep#@executable_path/}" ;;
        @loader_path/*) p="$(dirname "$f")/${dep#@loader_path/}" ;;
        @rpath/*) p="$APP/Contents/Frameworks/${dep#@rpath/}" ;;
        *) continue ;;
      esac
      [ -e "$p" ] || echo "$f -> $dep (missing)"
    done
  done
}
problems=$(unresolved_libraries || true)
if [ -n "$problems" ]; then
  echo "Bundle libraries do not resolve:" >&2
  echo "$problems" | sort -u >&2
  exit 1
fi

# macdeployqt's edits break the linker's signatures, and Apple Silicon refuses
# to run unsigned code, so re-sign everything ad hoc.
codesign --force --deep --sign - "$APP"
codesign --verify --deep --strict "$APP"

# Smoke test: the bundled tool loads the bundled FFmpeg.
"$APP/Contents/MacOS/montage-cli" presets > /dev/null

# DMG with the app and an Applications shortcut to drag it onto.
mkdir -p dist
STAGE=$(mktemp -d)
cp -R "$APP" "$STAGE/"
ln -s /Applications "$STAGE/Applications"
rm -f "$DMG"
# hdiutil can fail with "Resource busy" while macOS's disk image helper is still busy (often on CI runners): retry.
for attempt in 1 2 3 4 5; do
  if hdiutil create -volname "Montage $VERSION" -srcfolder "$STAGE" -fs HFS+ -format UDZO -ov "$DMG"; then break; fi
  if [ "$attempt" = 5 ]; then echo "hdiutil failed 5 times" >&2; exit 1; fi
  echo "hdiutil failed (attempt $attempt); retrying in $((attempt * 5)) s" >&2
  sleep $((attempt * 5))
done
rm -rf "$STAGE"
echo "Wrote $DMG ($(du -h "$DMG" | cut -f1))"
