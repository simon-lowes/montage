#!/usr/bin/env bash
# Builds the Media eXchange Layer (MXL, Apache-2.0): the library programs on one computer share media flows through,
# grain by grain in shared memory, from a pinned commit checked against its hash, with the libraries it is built from
# at pinned tags (fmt and spdlog, MIT; stduuid, MIT; picojson, BSD-2-Clause), compiled into it. Installs a shared
# library (libmxl), its headers, its CMake package and <prefix>/licenses (MXL's licence and those of the libraries in
# it), which the packages' licences folder takes. Montage finds it with -DMXL_ROOT=<prefix>.
#
#   scripts/build-mxl.sh [prefix]     (default /opt/mxl; set TMPDIR to put the sources and build elsewhere)
#
# Linux and macOS only (MXL's own platforms). Needs CMake, Ninja, a C++20 compiler and, on Linux, libuuid's headers
# (uuid-dev). A prefix that already has this version is left as it is.
set -euo pipefail

MXL_COMMIT=0d0ece17a3f9cc016804272fad67605376aa869b
FMT_TAG=12.2.0 FMT_COMMIT=1be298e1bd68957e4cd352e1f676f00e07dcfb57
SPDLOG_TAG=v1.17.0 SPDLOG_COMMIT=79524ddd08a4ec981b7fea76afd08ee05f83755d
STDUUID_TAG=v1.2.3 STDUUID_COMMIT=3afe7193facd5d674de709fccc44d5055e144d7a
PICOJSON_TAG=v1.3.0 PICOJSON_COMMIT=25fc213cca61ea22b3c2e4db8def9927562ba5f7
PREFIX=${1:-/opt/mxl}
STAMP="MXL ${MXL_COMMIT:0:12}"

if [ "$(cat "$PREFIX/VERSION" 2>/dev/null || true)" = "$STAMP" ] && [ -f "$PREFIX/include/mxl/flow.h" ] && [ -f "$PREFIX/licenses/LICENSE.txt" ]; then
  echo "$STAMP is already in $PREFIX"
  exit 0
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$PREFIX"
PREFIX=$(cd "$PREFIX" && pwd)
jobs=$(nproc 2>/dev/null || sysctl -n hw.ncpu)

# fetch <repo> <tag> <commit> <dir>: a tag, checked against its commit.
fetch() {
  git -c advice.detachedHead=false clone -q --depth 1 --branch "$2" "https://github.com/$1.git" "$tmp/$4"
  local got
  got=$(git -C "$tmp/$4" rev-parse HEAD)
  [ "$got" = "$3" ] || { echo "$1 $2 is commit $got, expected $3" >&2; exit 1; }
}
fetch fmtlib/fmt "$FMT_TAG" "$FMT_COMMIT" fmt
fetch gabime/spdlog "$SPDLOG_TAG" "$SPDLOG_COMMIT" spdlog
fetch mariusbancila/stduuid "$STDUUID_TAG" "$STDUUID_COMMIT" stduuid
fetch kazuho/picojson "$PICOJSON_TAG" "$PICOJSON_COMMIT" picojson
# (MXL has no release tags: its commit, fetched by hash)
git init -q "$tmp/mxl"
git -C "$tmp/mxl" fetch -q --depth 1 https://github.com/dmf-mxl/mxl.git "$MXL_COMMIT"
git -C "$tmp/mxl" -c advice.detachedHead=false checkout -q FETCH_HEAD
[ "$(git -C "$tmp/mxl" rev-parse HEAD)" = "$MXL_COMMIT" ] || { echo "MXL is not commit $MXL_COMMIT" >&2; exit 1; }

# The libraries MXL is built from, static and position-independent, in a prefix of their own (compiled into libmxl,
# not installed with it).
deps=$tmp/deps
build() {  # build <dir> <cmake options...>
  local dir=$1
  shift
  cmake -S "$tmp/$dir" -B "$tmp/build-$dir" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$deps" -DCMAKE_PREFIX_PATH="$deps" \
    -DCMAKE_INSTALL_LIBDIR=lib -DBUILD_SHARED_LIBS=OFF -DCMAKE_POSITION_INDEPENDENT_CODE=ON "$@" > "$tmp/build-$dir.log" 2>&1 \
    && cmake --build "$tmp/build-$dir" -j "$jobs" --target install >> "$tmp/build-$dir.log" 2>&1 \
    || { tail -200 "$tmp/build-$dir.log" >&2; exit 1; }
}
build fmt -DFMT_TEST=OFF -DFMT_DOC=OFF
build spdlog -DSPDLOG_FMT_EXTERNAL=ON -DSPDLOG_BUILD_EXAMPLE=OFF -DSPDLOG_BUILD_TESTS=OFF
build stduuid -DUUID_SYSTEM_GENERATOR=ON -DUUID_BUILD_TESTS=OFF -DUUID_ENABLE_INSTALL=ON
mkdir -p "$deps/include/picojson"
cp "$tmp/picojson/picojson.h" "$deps/include/picojson/"

# MXL itself: the library only (no tests, tools, documentation or RDMA fabrics), for any processor of its kind (not
# its default of the newest instruction sets).
cmake -S "$tmp/mxl" -B "$tmp/build-mxl" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$PREFIX" -DCMAKE_PREFIX_PATH="$deps" \
  -DCMAKE_INSTALL_LIBDIR=lib -DBUILD_SHARED_LIBS=ON -DBUILD_TESTS=OFF -DBUILD_TOOLS=OFF -DBUILD_UTILS=OFF -DBUILD_DOCS=OFF \
  -DMXL_ENABLE_FABRICS_OFI=OFF -DMXL_TARGET_ARCH= > "$tmp/build-mxl.log" 2>&1 \
  && cmake --build "$tmp/build-mxl" -j "$jobs" --target install >> "$tmp/build-mxl.log" 2>&1 \
  || { tail -200 "$tmp/build-mxl.log" >&2; exit 1; }
[ -f "$PREFIX/include/mxl/flow.h" ] || { echo "MXL installed no headers" >&2; exit 1; }
ls "$PREFIX"/lib/libmxl.* > /dev/null 2>&1 || { echo "MXL installed no library" >&2; exit 1; }

mkdir -p "$PREFIX/licenses"
cp "$tmp/mxl/LICENSE.txt" "$PREFIX/licenses/"
for dep in fmt spdlog stduuid picojson; do
  mkdir -p "$PREFIX/licenses/$dep"
  cp "$tmp/$dep/LICENSE" "$PREFIX/licenses/$dep/"
done
echo "$STAMP" > "$PREFIX/VERSION"
echo "Built $STAMP in $PREFIX"
