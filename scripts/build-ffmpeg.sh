#!/usr/bin/env bash
# Builds the FFmpeg that Montage's macOS, Windows and Linux packages bundle, from FFmpeg's release tarball with a fixed
# configuration, instead of a package manager's build (which carries whatever codecs and libraries it chose).
#
#   scripts/build-ffmpeg.sh <prefix> <stage>
#
# Configures FFmpeg for <prefix> and installs it under <stage><prefix> (make install DESTDIR=<stage>), so CI can cache
# the stage and copy it into place: on macOS and Linux a prefix of its own, on Windows (MSYS2) /ucrt64 itself, in place
# of MSYS2's FFmpeg, so Qt Multimedia's FFmpeg plugin uses this build too. A stage that already holds this build is left
# as it is. Also installs, under <prefix>/share/montage-ffmpeg, FFmpeg's licence files, its configure line and the
# source tarball, which packaging copies into the licences folder and the release's sources.
#
# OpenAPV (BSD-3-Clause), APV's encoder, is built first from its release tag and linked into libavcodec statically
# (--enable-liboapv); its licence goes in that share folder too, and its command-line encoder and decoder (for the
# APV tests, not packaged) under <stage>/oapv-apps.
#
# VVenC (BSD-3-Clause-Clear), the VVC (H.266) encoder, is built the same way from its release tag and linked into
# libavcodec statically (--enable-libvvenc), on both systems from the same tag: Homebrew has VVenC but MSYS2 has no
# package of it. Its licence, and those of the code it carries (nlohmann/json and SIMDe, MIT; parts of the VVC
# reference software VTM, BSD-3-Clause), go in that share folder as VVenC-*.txt.
#
# On Windows SRT (MPL-2.0) is built the same way too, with one fix, and linked into libavformat statically in place of
# MSYS2's libsrt.dll: SRT 1.5.7 never frees, on Windows alone, the condition variable each connection's send timer
# waits on, which leaves five handles open for a viewer who joined a review until Montage is closed. Its licence and
# its source as built (the MPL asks for both) go in that share folder.
#
# Needs the external libraries below (Homebrew: x264 x265 libvpx svt-av1 dav1d opus lame openjpeg srt librist gnutls
# nasm; MSYS2 UCRT64: x264 x265 libvpx svt-av1 dav1d opus lame openjpeg2 srt librist gnutls nasm amf-headers
# ffnvcodec-headers libvpl; Ubuntu: libx264-dev libx265-dev libvpx-dev libsvtav1enc-dev libdav1d-dev libopus-dev
# libmp3lame-dev libopenjp2-7-dev libsrt-gnutls-dev librist-dev libgnutls28-dev nasm), and git, CMake and Ninja for
# OpenAPV and VVenC (and on Windows OpenSSL, for SRT's encryption).
#
# The build is GPL-2.0-or-later (--enable-gpl, for x264 and x265) and never --enable-nonfree. Encoders Montage does
# not offer for Dolby and DTS formats are left out. Its TLS (HTTPS, and the DTLS that the whip muxer, FFmpeg's own
# WHIP sender, needs) is GnuTLS (LGPL-2.1-or-later) on every system, in place of the system's own (macOS's Secure
# Transport has no DTLS, and whether MinGW's headers give Schannel's is not certain); never OpenSSL.
set -euo pipefail

VERSION=9.1
SHA256=1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433
OAPV_TAG=v0.2.1.3
OAPV_COMMIT=390b5605c55ea5723802062a00876d67134f71d9
VVENC_TAG=v1.14.0
VVENC_COMMIT=9428ea8636ae7f443ecde89999d16b2dfc421524
SRT_VERSION=1.5.7
SRT_COMMIT=899348d8318eb9a3c5a5b6ec43c4a1114288773a
PREFIX=${1:?prefix}
STAGE=${2:?stage}

FLAGS=(
  --enable-shared --disable-static --disable-doc --disable-debug --disable-ffplay
  --enable-gpl
  --enable-libx264 --enable-libx265 --enable-libvpx --enable-libsvtav1 --enable-libdav1d --enable-libopus
  --enable-libmp3lame --enable-libopenjpeg --enable-libsrt --enable-librist --enable-liboapv --enable-libvvenc
  --enable-gnutls
  --disable-encoder=ac3,ac3_fixed,ac3_mf,eac3,dca,truehd,mlp
)
own_srt=  # (set where SRT is built here, below)
case "$(uname -s)" in
  MINGW* | MSYS*)
    own_srt=1
    # (AMD's, NVIDIA's and Intel's encoders on x64 only: Windows on Arm has none of their hardware)
    if [ "${MSYSTEM_CARCH:-x86_64}" = x86_64 ]; then FLAGS+=(--enable-amf --enable-nvenc --enable-libvpl); fi
    ;;
  Darwin)
    FLAGS+=(--enable-videotoolbox --enable-audiotoolbox)
    # LAME has no pkg-config file, and Homebrew's prefix is not on the compiler's own paths.
    lame=$(brew --prefix lame)
    FLAGS+=(--extra-cflags=-I$lame/include --extra-ldflags=-L$lame/lib)
    ;;
esac

SHARE="$PREFIX/share/montage-ffmpeg"
CONFIGURE="./configure --prefix=$PREFIX ${FLAGS[*]}"
BUILT="FFmpeg $VERSION: $CONFIGURE
Patches: FFmpeg 8538c65 (Vulkan-Headers 1.4.370 portability subset extension name)
OpenAPV $OAPV_TAG ($OAPV_COMMIT), linked statically
VVenC $VVENC_TAG ($VVENC_COMMIT), linked statically"
[ -z "$own_srt" ] || BUILT="$BUILT
SRT $SRT_VERSION ($SRT_COMMIT), its timer's condition variable freed on Windows too, linked statically"
if [ "$(cat "$STAGE$SHARE/configure.txt" 2>/dev/null || true)" = "$BUILT" ]; then
  echo "FFmpeg $VERSION is already staged in $STAGE"
  exit 0
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
tarball="ffmpeg-$VERSION.tar.xz"
curl -fsSL --retry 3 --max-time 600 -o "$tmp/$tarball" "https://ffmpeg.org/releases/$tarball"
if command -v sha256sum > /dev/null; then got=$(sha256sum "$tmp/$tarball" | cut -d' ' -f1); else got=$(shasum -a 256 "$tmp/$tarball" | cut -d' ' -f1); fi
[ "$got" = "$SHA256" ] || { echo "$tarball: checksum $got, expected $SHA256" >&2; exit 1; }
tar -xJf "$tmp/$tarball" -C "$tmp"

# Upstream FFmpeg commit 8538c65: Vulkan-Headers 1.4.370 dropped VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME,
# which libavutil/hwcontext_vulkan.c still references in FFmpeg 9.1.
hwvk="$tmp/ffmpeg-$VERSION/libavutil/hwcontext_vulkan.c"
if [ -f "$hwvk" ] && grep -q 'VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME' "$hwvk"; then
  sed 's/VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME/"VK_KHR_portability_subset"/g' "$hwvk" > "$hwvk.tmp"
  mv "$hwvk.tmp" "$hwvk"
fi

jobs=$(getconf _NPROCESSORS_ONLN 2> /dev/null || echo 4)
# OpenAPV: a static, position-independent library (inside the shared libavcodec), and its apps.
git -c advice.detachedHead=false clone -q --depth 1 --branch "$OAPV_TAG" https://github.com/AcademySoftwareFoundation/openapv.git "$tmp/openapv"
got=$(git -C "$tmp/openapv" rev-parse HEAD)
[ "$got" = "$OAPV_COMMIT" ] || { echo "OpenAPV $OAPV_TAG is commit $got, expected $OAPV_COMMIT" >&2; exit 1; }
cmake -S "$tmp/openapv" -B "$tmp/openapv/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$tmp/oapv" \
  -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DOAPV_BUILD_SHARED_LIB=OFF -DOAPV_BUILD_STATIC_LIB=ON \
  -DOAPV_BUILD_APPS=ON -DOAPV_APP_STATIC_BUILD=ON -DENABLE_TESTS=OFF > "$tmp/openapv.log" 2>&1 &&
  cmake --build "$tmp/openapv/build" -j"$jobs" >> "$tmp/openapv.log" 2>&1 &&
  cmake --install "$tmp/openapv/build" >> "$tmp/openapv.log" 2>&1 || { tail -n 40 "$tmp/openapv.log" >&2; exit 1; }
# Its pkg-config file names the shared library's folder and the headers' own; FFmpeg includes <oapv/oapv.h> and links
# the static library, which needs the maths library and POSIX threads (winpthreads under MinGW).
OAPV=(--extra-cflags="-I$tmp/oapv/include -DOAPV_STATIC_DEFINE" --extra-ldflags="-L$tmp/oapv/lib/oapv" --extra-libs="-lm -lpthread")
# VVenC: a static, position-independent library too (no link-time optimisation, whose objects only its own compiler
# could link; and its warnings not errors, so a newer compiler than its own CI's does not stop the build).
git -c advice.detachedHead=false clone -q --depth 1 --branch "$VVENC_TAG" https://github.com/fraunhoferhhi/vvenc.git "$tmp/vvenc"
got=$(git -C "$tmp/vvenc" rev-parse HEAD)
[ "$got" = "$VVENC_COMMIT" ] || { echo "VVenC $VVENC_TAG is commit $got, expected $VVENC_COMMIT" >&2; exit 1; }
cmake -S "$tmp/vvenc" -B "$tmp/vvenc/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$tmp/vvenc-install" \
  -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DBUILD_SHARED_LIBS=OFF -DVVENC_LIBRARY_ONLY=ON \
  -DVVENC_ENABLE_LINK_TIME_OPT=OFF -DVVENC_ENABLE_WERROR=OFF > "$tmp/vvenc.log" 2>&1 &&
  cmake --build "$tmp/vvenc/build" -j"$jobs" >> "$tmp/vvenc.log" 2>&1 &&
  cmake --install "$tmp/vvenc/build" >> "$tmp/vvenc.log" 2>&1 || { tail -n 40 "$tmp/vvenc.log" >&2; exit 1; }
# FFmpeg links its pkg-config file's library alone; the static library also needs the C++ runtime (and the maths and
# threads libraries OpenAPV's flags already add).
case "$(uname -s)" in Darwin) VVENC=(--extra-libs=-lc++) ;; *) VVENC=(--extra-libs=-lstdc++) ;; esac
export PKG_CONFIG_PATH="$tmp/oapv/lib/pkgconfig:$tmp/vvenc-install/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
if [ -n "$own_srt" ]; then
  git -c advice.detachedHead=false -c core.autocrlf=false clone -q --depth 1 --branch "v$SRT_VERSION" https://github.com/Haivision/srt.git "$tmp/srt"
  got=$(git -C "$tmp/srt" rev-parse HEAD)
  [ "$got" = "$SRT_COMMIT" ] || { echo "SRT $SRT_VERSION is commit $got, expected $SRT_COMMIT" >&2; exit 1; }
  # (its constructor needs no init on Windows, where the variable starts as PTHREAD_COND_INITIALIZER; winpthreads
  # makes the handles behind it at the first wait, and only pthread_cond_destroy closes them)
  git -C "$tmp/srt" apply - << 'PATCH'
--- a/srtcore/sync.cpp
+++ b/srtcore/sync.cpp
@@ -126,7 +126,5 @@ srt::sync::CEvent::CEvent()

 srt::sync::CEvent::~CEvent()
 {
-#ifndef _WIN32
     m_cond.destroy();
-#endif
 }

PATCH
  tar -czf "$tmp/srt-$SRT_VERSION-montage.tar.gz" --exclude=.git -C "$tmp" srt
  cmake -S "$tmp/srt" -B "$tmp/srt-build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$tmp/srt-install" \
    -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DCMAKE_POLICY_VERSION_MINIMUM=3.10 \
    -DENABLE_SHARED=OFF -DENABLE_STATIC=ON -DENABLE_APPS=OFF -DUSE_ENCLIB=openssl > "$tmp/srt.log" 2>&1 &&
    cmake --build "$tmp/srt-build" -j"$jobs" >> "$tmp/srt.log" 2>&1 &&
    cmake --install "$tmp/srt-build" >> "$tmp/srt.log" 2>&1 || { tail -n 40 "$tmp/srt.log" >&2; exit 1; }
  # Under a name and a pkg-config file of its own, so MSYS2's library of the same name cannot be the one linked. (SRT's
  # own file also puts its folder of Windows stand-ins, unistd.h among them, in reach of FFmpeg's own includes.)
  mv "$tmp/srt-install/lib/libsrt.a" "$tmp/srt-install/lib/libsrt_montage.a"
  mkdir -p "$tmp/srt-pkgconfig"
  {
    echo "Name: srt"
    echo "Description: SRT, built by scripts/build-ffmpeg.sh"
    echo "Version: $SRT_VERSION"
    echo "Cflags: -I$tmp/srt-install/include"
    echo "Libs: -L$tmp/srt-install/lib -lsrt_montage -lcrypto -lcrypt32 -lwsock32 -lws2_32 -lpthread -lstdc++"
  } > "$tmp/srt-pkgconfig/srt.pc"
  export PKG_CONFIG_PATH="$tmp/srt-pkgconfig:$PKG_CONFIG_PATH"
fi
(cd "$tmp/ffmpeg-$VERSION" && ./configure --prefix="$PREFIX" "${FLAGS[@]}" "${OAPV[@]}" "${VVENC[@]}" > "$tmp/configure.log" 2>&1) ||
  { tail -n 40 "$tmp/configure.log" >&2; tail -n 60 "$tmp/ffmpeg-$VERSION/ffbuild/config.log" >&2 || true; exit 1; }
make -C "$tmp/ffmpeg-$VERSION" -j"$jobs" > "$tmp/make.log" 2>&1 || { tail -n 60 "$tmp/make.log" >&2; exit 1; }
rm -rf "$STAGE"
make -C "$tmp/ffmpeg-$VERSION" install DESTDIR="$STAGE" > /dev/null

mkdir -p "$STAGE$SHARE"
for f in LICENSE.md COPYING.GPLv2 COPYING.GPLv3 COPYING.LGPLv2.1 COPYING.LGPLv3; do cp "$tmp/ffmpeg-$VERSION/$f" "$STAGE$SHARE/"; done
cp "$tmp/openapv/LICENSE" "$STAGE$SHARE/OpenAPV-LICENSE.txt"
cp "$tmp/vvenc/LICENSE.txt" "$STAGE$SHARE/VVenC-LICENSE.txt"
cp "$tmp/vvenc/thirdparty/nlohmann_json/LICENSE.MIT" "$STAGE$SHARE/VVenC-nlohmann-json-LICENSE.txt"
cp "$tmp/vvenc/thirdparty/simde/COPYING" "$STAGE$SHARE/VVenC-SIMDe-COPYING.txt"
cp "$tmp/vvenc/thirdparty/VTM_license.txt" "$STAGE$SHARE/VVenC-VTM-LICENSE.txt"
if [ -n "$own_srt" ]; then
  cp "$tmp/srt/LICENSE" "$STAGE$SHARE/SRT-LICENSE.txt"
  cp "$tmp/srt-$SRT_VERSION-montage.tar.gz" "$STAGE$SHARE/"
fi
mkdir -p "$STAGE/oapv-apps"
for f in "$tmp"/oapv/bin/oapv_app_enc* "$tmp"/oapv/bin/oapv_app_dec*; do cp "$f" "$STAGE/oapv-apps/"; done
cp "$tmp/$tarball" "$STAGE$SHARE/"
# The staged program finds the staged libraries only by these paths (its install names point at <prefix>).
DYLD_LIBRARY_PATH="$STAGE$PREFIX/lib" LD_LIBRARY_PATH="$STAGE$PREFIX/lib" PATH="$STAGE$PREFIX/bin:$PATH" \
  "$STAGE$PREFIX/bin/ffmpeg" -hide_banner -buildconf > "$STAGE$SHARE/buildconf.txt" 2> /dev/null || true
echo "$BUILT" > "$STAGE$SHARE/configure.txt"
echo "FFmpeg $VERSION built and staged in $STAGE$PREFIX"
