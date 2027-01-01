# Montage GPU Notebooks

[![Open In Colab](https://colab.research.google.com/assets/colab-badge.svg)](https://colab.research.google.com/github/simon-lowes/montage/blob/main/notebooks/montage-gpu-qa-and-showcase.ipynb)

This folder holds [`montage-gpu-qa-and-showcase.ipynb`](montage-gpu-qa-and-showcase.ipynb), a one-click **Google Colab L4** runner for [`scripts/gpu-qa-and-showcase.sh`](../scripts/gpu-qa-and-showcase.sh).

## Why Google Colab L4?
- Uses the **Colab Compute Units** already included in **Google AI Ultra** (1,000–2,000 CUs/month) with **zero extra cash spend** and no GCP billing deposit.
- An **NVIDIA L4 (24 GB VRAM)** burns roughly **1.5–1.94 CUs/hour**. A 20–30 minute first run uses ~1–2 CUs; cached repeat runs take only a few minutes.
- Cell 6 calls `runtime.unassign()` when finished so the runtime never idles and wastes CUs.

## Quick Start
1. Click the **Open In Colab** badge above (after merging to `main`, or point `BRANCH` in Cell 3 to your feature branch).
2. Choose **Runtime → Change runtime type → L4 GPU**.
3. Run all cells. Keep `USE_DRIVE_CACHE = True` so Qt 6.8.3 and `build-gpu/` persist in `/content/drive/MyDrive/montage-gpu-cache` across runs.
4. Download the generated `montage-gpu-qa-<timestamp>.zip` archive (a backup is also saved to Drive when mounted).

## Bringing results back into a PR
Unpack the archive and:
- Review `report.md`, `budget-1080p.json`, and `budget-4k30.json` for Vulkan/OpenGL shader or OpenFX texture-sharing failures and real-GPU frame times.
- If the regenerated HiDPI screenshots look cleaner than the current synthetic frames, copy `pictures/*.jpg` and `pictures/pictures.json` into `docs/manual/pictures/` and verify with `build/tests/manual_pictures --check`.
- Preview `montage-showcase-4k.mp4` before sharing or attaching it to release notes.
