#!/usr/bin/env bash
set -euo pipefail

ROOT="$(realpath "$(dirname "$0")/..")"
BUILD_TYPE="Release"
OUT_DIR="$ROOT/web/engine-build"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --debug)
            BUILD_TYPE="Debug"
            shift
            ;;
        --out)
            OUT_DIR="$2"
            shift 2
            ;;
        *)
            echo "usage: $0 [--debug] [--out DIR]" >&2
            exit 2
            ;;
    esac
done

EMSDK_ENV="${EMSDK_ENV:-$HOME/emsdk/emsdk_env.sh}"
QT_WASM="${QT_WASM:-$HOME/Qt/6.8.3/wasm_singlethread}"
QT_HOST="${QT_HOST:-$HOME/Qt/6.8.3/gcc_64}"
BUILD_DIR="$OUT_DIR/cmake-build"

if [[ -f "$EMSDK_ENV" ]]; then
    # shellcheck disable=SC1090
    source "$EMSDK_ENV" >/dev/null
fi

mkdir -p "$OUT_DIR"
sh "$QT_WASM/bin/qt-cmake" -S "$ROOT/web/engine" -B "$BUILD_DIR" -G Ninja \
    -DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
    -DQT_HOST_PATH="$QT_HOST"

cmake --build "$BUILD_DIR" --target montage_web engine_tests ideas_dump

cp "$BUILD_DIR/montage_web.js" "$BUILD_DIR/montage_web.wasm" "$OUT_DIR/"
rm -f "$OUT_DIR"/montage_web.*.wasm
WASM_HASH="$(sha256sum "$OUT_DIR/montage_web.wasm" | cut -c1-10)"
cp "$OUT_DIR/montage_web.wasm" "$OUT_DIR/montage_web.${WASM_HASH}.wasm"
printf "self.MONTAGE_WASM_FILE = 'montage_web.%s.wasm';\n" "$WASM_HASH" > "$OUT_DIR/asset-names.js"

for t in engine_tests ideas_dump; do
    if [[ -f "$BUILD_DIR/$t.js" ]]; then
        cp "$BUILD_DIR/$t.js" "$BUILD_DIR/$t.wasm" "$OUT_DIR/"
    fi
done
rm -rf "$ROOT/web/starter"
cp -r "$ROOT/src/resources/starter" "$ROOT/web/starter"

WASM_GZ="$(gzip -c "$OUT_DIR/montage_web.wasm" | wc -c)"
JS_GZ="$(gzip -c "$OUT_DIR/montage_web.js" | wc -c)"
TOTAL_GZ="$((WASM_GZ + JS_GZ))"
BUDGET_GZ="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["gzipBytes"])' "$ROOT/web/size-budget.json")"
echo "size gzip: montage_web.wasm=${WASM_GZ} B, montage_web.js=${JS_GZ} B, total=${TOTAL_GZ} B (budget=${BUDGET_GZ} B)"
if (( TOTAL_GZ > BUDGET_GZ )); then
    echo "ERROR: web engine gzip size ${TOTAL_GZ} B exceeds budget ${BUDGET_GZ} B" >&2
    exit 1
fi
echo "built montage_web into $OUT_DIR (montage_web.${WASM_HASH}.wasm)"
