#!/usr/bin/env bash
# Run real-GPU shader/OpenFX QA, 1080p/4K playback budgets, manual_pictures regeneration,
# and an optional 4K showcase render on any NVIDIA Linux GPU machine (Google Colab L4,
# GCP L4/A10G, RunPod, Vast, Lambda, AWS).
set -euo pipefail

SKIP_BUILD="${SKIP_BUILD:-0}"
RENDER_SHOWCASE="${RENDER_SHOWCASE:-1}"

for arg in "$@"; do
    case "$arg" in
        --skip-build) SKIP_BUILD=1 ;;
        --no-showcase) RENDER_SHOWCASE=0 ;;
        -h|--help)
            echo "Usage: $0 [--skip-build] [--no-showcase]"
            echo "Env: BUILD_DIR, QT_PREFIX, OUT_DIR, SKIP_BUILD=1, RENDER_SHOWCASE=0"
            exit 0
            ;;
        *)
            echo "Unknown option: $arg" >&2
            exit 2
            ;;
    esac
done

ROOT="$(realpath "$(dirname "$0")/..")"
BUILD_DIR="${BUILD_DIR:-$ROOT/build-gpu}"
QT_PREFIX="${QT_PREFIX:-$HOME/Qt/6.8.3/gcc_64}"
OUT_DIR="${OUT_DIR:-$ROOT/gpu-qa-report}"
mkdir -p "$OUT_DIR"

REPORT="$OUT_DIR/report.md"
{
    echo "# Montage Real-GPU QA & Showcase Report"
    echo ""
    echo "- Date (UTC): $(date -u '+%Y-%m-%d %H:%M:%S')"
    echo "- Host: $(uname -srm)"
    echo ""
    echo "## GPU & Driver"
    echo '```'
    if command -v nvidia-smi >/dev/null 2>&1; then
        nvidia-smi --query-gpu=name,driver_version,memory.total --format=csv
    else
        echo "nvidia-smi not found (running on current GL/Vulkan driver)"
    fi
    if command -v vulkaninfo >/dev/null 2>&1; then
        vulkaninfo --summary 2>/dev/null | head -n 20 || true
    fi
    echo '```'
    echo ""
} > "$REPORT"

if [[ "$SKIP_BUILD" != "1" ]]; then
    echo "==> Configuring Release build in $BUILD_DIR"
    CMAKE_ARGS=(-S "$ROOT" -B "$BUILD_DIR" -G Ninja -DCMAKE_BUILD_TYPE=Release)
    if [[ -d "$QT_PREFIX" ]]; then
        CMAKE_ARGS+=(-DCMAKE_PREFIX_PATH="$QT_PREFIX")
    fi
    cmake "${CMAKE_ARGS[@]}"

    echo "==> Building montage, montage-cli, test_render, test_gpu_shaders, manual_pictures"
    cmake --build "$BUILD_DIR" --target montage montage-cli test_render test_gpu_shaders manual_pictures
else
    echo "==> Skipping configure/build (--skip-build)"
fi

RUN_GFX=()
if [[ -z "${DISPLAY:-}" ]] && command -v xvfb-run >/dev/null 2>&1; then
    RUN_GFX=(xvfb-run -a)
fi

GPU_TESTS=(
    openFxPixelTransfersIgnoreLeftState
    ofxSharedTextures
    openFxHandlesIntoTheCompositorsTextures
    gpuCompositorMatchesCpu
    gpuEffectsMatchCpu
    gpuSplatsMatchCpu
    gpuEffectsMatchCpuUhd
    gpuApertureGlareUhd
)

echo "==> Running GPU shader and OpenFX checks (vulkan & opengl)"
{
    echo "## Shader & OpenFX Checks"
    echo ""
} >> "$REPORT"
for backend in vulkan opengl; do
    echo "--- backend: $backend ---"
    {
        echo "### Backend: $backend"
        echo '```'
    } >> "$REPORT"
    for fn in "${GPU_TESTS[@]}"; do
        echo "--- $backend: test_render $fn ---"
        if QT_QPA_PLATFORM=xcb QTEST_FUNCTION_TIMEOUT=900000 MONTAGE_GPU_LOG=1 MONTAGE_GPU="$backend" \
            "${RUN_GFX[@]}" "$BUILD_DIR/tests/test_render" "$fn" 2>&1 | tee -a "$REPORT"; then
            echo "RESULT [$backend] $fn: PASS" >> "$REPORT"
        else
            echo "RESULT [$backend] $fn: FAIL" >> "$REPORT"
        fi
    done
    echo "--- $backend: test_gpu_shaders ---"
    if QT_QPA_PLATFORM=xcb QTEST_FUNCTION_TIMEOUT=900000 MONTAGE_GPU_LOG=1 MONTAGE_GPU="$backend" \
        "${RUN_GFX[@]}" "$BUILD_DIR/tests/test_gpu_shaders" 2>&1 | tee -a "$REPORT"; then
        echo "RESULT [$backend] test_gpu_shaders: PASS" >> "$REPORT"
    else
        echo "RESULT [$backend] test_gpu_shaders: FAIL" >> "$REPORT"
    fi
    echo '```' >> "$REPORT"
    echo "" >> "$REPORT"
done

echo "==> Recording GPU playback & render budgets (1080p & 4K30 with --sound)"
{
    echo "## Budgets (--gpu --sound)"
    echo '```'
} >> "$REPORT"
QT_QPA_PLATFORM=xcb "${RUN_GFX[@]}" "$BUILD_DIR/src/montage-cli" budget record --gpu --sound \
    --file "$OUT_DIR/budget-1080p.json" 2>&1 | tee -a "$REPORT" || true
QT_QPA_PLATFORM=xcb "${RUN_GFX[@]}" "$BUILD_DIR/src/montage-cli" budget record --gpu --sound \
    --size 3840x2160 --fps 30 --file "$OUT_DIR/budget-4k30.json" 2>&1 | tee -a "$REPORT" || true
echo '```' >> "$REPORT"
echo "" >> "$REPORT"

echo "==> Regenerating manual pictures into $OUT_DIR/pictures"
env -u QT_QPA_PLATFORM "$BUILD_DIR/tests/manual_pictures" --write "$OUT_DIR/pictures" --keep "$OUT_DIR/film" \
    2>&1 | tee "$OUT_DIR/manual_pictures.log" || true
{
    echo "## Manual Pictures"
    echo ""
    echo "See \`$OUT_DIR/manual_pictures.log\` and \`$OUT_DIR/pictures/\`."
    echo ""
} >> "$REPORT"

SHOWCASE_PROJECT="$OUT_DIR/film/The Coast Road.montage"
if [[ "$RENDER_SHOWCASE" == "1" && -f "$SHOWCASE_PROJECT" ]]; then
    echo "==> Rendering 4K GPU showcase cut to $OUT_DIR/montage-showcase-4k.mp4"
    {
        echo "## 4K Showcase Render"
        echo '```'
    } >> "$REPORT"
    if QT_QPA_PLATFORM=xcb "${RUN_GFX[@]}" "$BUILD_DIR/src/montage-cli" render "$SHOWCASE_PROJECT" \
        -o "$OUT_DIR/montage-showcase-4k.mp4" --width 3840 --height 2160 --gpu 2>&1 | tee -a "$REPORT"; then
        echo "RESULT showcase-4k: PASS" >> "$REPORT"
    else
        echo "RESULT showcase-4k: FAIL" >> "$REPORT"
    fi
    echo '```' >> "$REPORT"
fi

echo "==> Done. Report written to $REPORT"
