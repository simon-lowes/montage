#!/usr/bin/env bash
# Run real-GPU shader/OpenFX QA, 1080p/4K playback budgets, and manual_pictures regeneration
# on any NVIDIA Linux GPU VM (GCP L4/A10G, RunPod, Vast, Lambda, AWS).
set -euo pipefail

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

echo "==> Configuring Release build in $BUILD_DIR"
CMAKE_ARGS=(-S "$ROOT" -B "$BUILD_DIR" -G Ninja -DCMAKE_BUILD_TYPE=Release)
if [[ -d "$QT_PREFIX" ]]; then
    CMAKE_ARGS+=(-DCMAKE_PREFIX_PATH="$QT_PREFIX")
fi
cmake "${CMAKE_ARGS[@]}"

echo "==> Building montage, montage-cli, test_render, test_gpu_shaders, manual_pictures"
cmake --build "$BUILD_DIR" --target montage montage-cli test_render test_gpu_shaders manual_pictures

RUN_GFX=()
if [[ -z "${DISPLAY:-}" ]] && command -v xvfb-run >/dev/null 2>&1; then
    RUN_GFX=(xvfb-run -a)
fi

echo "==> Running GPU shader and OpenFX texture-sharing checks"
{
    echo "## Shader & OpenFX Checks"
    echo '```'
} >> "$REPORT"
for fn in openFxPixelTransfersIgnoreLeftState ofxSharedTextures openFxHandlesIntoTheCompositorsTextures; do
    echo "--- test_render $fn ---"
    if "${RUN_GFX[@]}" "$BUILD_DIR/tests/test_render" "$fn" 2>&1 | tee -a "$REPORT"; then
        echo "RESULT $fn: PASS" >> "$REPORT"
    else
        echo "RESULT $fn: FAIL" >> "$REPORT"
    fi
done
"${RUN_GFX[@]}" "$BUILD_DIR/tests/test_gpu_shaders" 2>&1 | tee -a "$REPORT" || true
echo '```' >> "$REPORT"

echo "==> Running playback & render budgets (1080p25 & 4K30 with --sound)"
{
    echo ""
    echo "## Budgets (--sound)"
    echo '```'
} >> "$REPORT"
"$BUILD_DIR/src/montage-cli" budget --sound 2>&1 | tee -a "$REPORT" || true
"$BUILD_DIR/src/montage-cli" budget --sound --size 3840x2160 --fps 30 2>&1 | tee -a "$REPORT" || true
echo '```' >> "$REPORT"

echo "==> Regenerating docs/manual/pictures on GPU"
"${RUN_GFX[@]}" "$BUILD_DIR/tests/manual_pictures" 2>&1 | tee "$OUT_DIR/manual_pictures.log" || true
echo "" >> "$REPORT"
echo "## Manual Pictures" >> "$REPORT"
echo "See \`$OUT_DIR/manual_pictures.log\` and \`docs/manual/pictures/\`." >> "$REPORT"

echo "==> Done. Report written to $REPORT"
