#!/usr/bin/env bash
# Puts a release's sources in one archive beside its packages: Montage's own source at this commit, and what
# scripts/package-macos.sh, package-windows.sh or package-linux.sh collected in MONTAGE_SOURCES_DIR (the FFmpeg tarball and the source
# of every library the package bundles), so the release carries the Corresponding Source its GPL and LGPL parts ask for.
#
#   MONTAGE_SOURCES_DIR=release-sources scripts/package-sources.sh <platform>   -> dist/Montage-<version>-<platform>-sources.tar
set -euo pipefail

PLATFORM=${1:?platform, e.g. macos-arm64}
SOURCES=${MONTAGE_SOURCES_DIR:?MONTAGE_SOURCES_DIR is not set}
VERSION=$(sed -n 's/^project(Montage VERSION \([0-9.]*\).*/\1/p' CMakeLists.txt)
[ -d "$SOURCES" ] || { echo "$SOURCES does not exist: package first" >&2; exit 1; }

# x265, compiled into Montage for spatial video, as the build downloaded it (CMakeLists.txt checks its hash; the same
# release is linked into FFmpeg).
for f in "${MONTAGE_BUILD_DIR:-build}"/montage_x265_build-prefix/src/x265_*.tar.gz; do
  [ -f "$f" ] && cp "$f" "$SOURCES/"
done
git archive --format=tar.gz --prefix="montage-$VERSION/" -o "$SOURCES/montage-$VERSION.tar.gz" HEAD
cat > "$SOURCES/README.txt" << EOF
The source code of Montage $VERSION ($PLATFORM package) and of the libraries the package bundles.

montage-$VERSION.tar.gz   Montage itself (GPL-3.0-or-later), with the scripts that build the packages
                          (scripts/build-ffmpeg.sh builds FFmpeg; scripts/package-*.sh bundle the libraries).
ffmpeg-*.tar.xz           FFmpeg, as released; licenses/ffmpeg/configure.txt in the package has its configuration.
srt-*-montage.tar.gz      SRT as built into the Windows package's FFmpeg (one change, in scripts/build-ffmpeg.sh).
x265_*.tar.gz             x265, as released, which FFmpeg is built with and Montage compiles in (with its multiview
                          encoder) for spatial video; cmake/PatchX265.cmake in Montage's source changes both.
everything else           each bundled library's source as its package manager builds it: an MSYS2 source
                          archive (Windows), or a Homebrew formula and its source (macOS, plus
                          onnxruntime-*.tar.gz from ONNX Runtime's release).

The package's licenses/BUNDLED.txt lists which library each file comes from.
EOF
case "$PLATFORM" in
  linux-*)
    cat >> "$SOURCES/README.txt" << EOF

For Linux (the folder, AppImage and Flatpak), "everything else" is: each Debian source package of the libraries
taken from Ubuntu (its .dsc, original tarball and Debian changes, as scripts/fetch-ubuntu-source.sh fetches them), Qt's source
archive for each Qt module bundled (*-everywhere-src-*.tar.xz), the ICU that Qt's release is built with
(icu4c-*-src.tgz) and ONNX Runtime's (onnxruntime-*.tar.gz).
EOF
    ;;
esac
mkdir -p dist
out="dist/Montage-$VERSION-$PLATFORM-sources.tar"
tar -cf "$out" -C "$SOURCES" .
# (GitHub takes no file of 2 GiB or more into a release)
[ "$(wc -c < "$out")" -lt 2147483648 ] || { echo "$out is too large for a release ($(du -h "$out" | cut -f1))" >&2; exit 1; }
echo "Wrote $out ($(du -h "$out" | cut -f1))"
