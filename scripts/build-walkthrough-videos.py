#!/usr/bin/env python3
"""Build 1080p walkthrough videos for the Montage beta (Toys pattern).

Generates MP4s (1920x1080, 25 fps, H.264 + AAC):
  - install-macos.mp4      unsigned macOS Gatekeeper / Privacy & Security flow
  - install-windows.mp4    unsigned Windows SmartScreen flow
  - install-linux.mp4      Linux AppImage chmod +x and run
  - demo-simple-mode.mp4   Simple mode + Ideas + Full mode overview

Styling uses Montage's dark theme palette from src/app/Theme.cpp and reuses
docs/manual/pictures/{simple,window,colour}.jpg when present. Narration uses
edge-tts (en-GB-RyanNeural), falling back to espeak-ng -v en-gb or silent
captioned tracks when offline or with --no-tts.

Usage:
  python3 scripts/build-walkthrough-videos.py --list
  python3 scripts/build-walkthrough-videos.py --only install-linux --no-tts --out /tmp/walkthroughs
"""

from __future__ import annotations

import argparse
import asyncio
import math
import shutil
import subprocess
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent.parent
PICTURES = ROOT / "docs" / "manual" / "pictures"

WIDTH, HEIGHT = 1920, 1080
FPS = 25
SAMPLE_RATE = 48000
DEFAULT_VOICE = "en-GB-RyanNeural"
DEFAULT_RATE = "+8%"

# Montage dark theme (src/app/Theme.cpp kDark)
BG_WINDOW = (0x1C, 0x1D, 0x21)
BG_PANEL = (0x24, 0x26, 0x2B)
BG_PANEL_ALT = (0x2C, 0x2F, 0x35)
BORDER = (0x3A, 0x3D, 0x44)
TEXT = (0xDC, 0xDE, 0xE3)
TEXT_DIM = (0x9A, 0xA0, 0xAA)
ACCENT = (0x3D, 0x8B, 0xFF)
AUDIO = (0x3C, 0x9A, 0x6E)
TITLE = (0x8A, 0x5C, 0xC9)
PLAYHEAD = (0xFF, 0x4D, 0x4D)


@dataclass(frozen=True)
class Slide:
    tag: str
    heading: str
    bullets: tuple[str, ...]
    narration: str
    screenshot: str | None = None
    accent: tuple[int, int, int] = ACCENT
    min_seconds: float = 4.5


VIDEOS: dict[str, tuple[str, tuple[Slide, ...]]] = {
    "install-macos": (
        "Install Montage on macOS (unsigned beta)",
        (
            Slide(
                "STEP 1 OF 4",
                "Open the DMG and drag Montage to Applications",
                (
                    "Download Montage-0.1.0-macos-arm64.dmg from the beta release.",
                    "Requires Apple Silicon and macOS 15 (Sequoia) or later.",
                    "Drag Montage.app into Applications.",
                ),
                "Open the macOS disk image from the Montage beta release and drag Montage into your Applications folder.",
            ),
            Slide(
                "STEP 2 OF 4",
                "Try launching once — the warning is expected",
                (
                    "Early beta builds are not notarised yet, so macOS stops the first launch.",
                    "Click Done on the dialog that says macOS could not verify Montage.",
                    "You only need to do this once per update.",
                ),
                "Double-click Montage once. Because early betas are unsigned, macOS will refuse to open it. Click Done.",
                accent=PLAYHEAD,
            ),
            Slide(
                "STEP 3 OF 4",
                "Approve in System Settings",
                (
                    "Open System Settings  >  Privacy & Security.",
                    "Scroll down to the Security message about Montage.",
                    "Click Open Anyway, then confirm with your password or Touch ID.",
                ),
                "Open System Settings, go to Privacy and Security, scroll down, click Open Anyway next to Montage, and enter your password.",
                accent=AUDIO,
            ),
            Slide(
                "STEP 4 OF 4",
                "You are ready to edit",
                (
                    "Montage launches normally from now on.",
                    "montage-cli lives inside Montage.app/Contents/MacOS/.",
                    "Test on copies of your projects and share feedback on GitHub.",
                ),
                "Montage will now open normally every time. Keep backups of your projects while testing the beta.",
                screenshot="simple.jpg",
            ),
        ),
    ),
    "install-windows": (
        "Install Montage on Windows (unsigned beta)",
        (
            Slide(
                "STEP 1 OF 3",
                "Choose installer or portable zip",
                (
                    "Download Montage-0.1.0-windows-x64-setup.exe (Windows 10 or 11, x64).",
                    "Or extract Montage-0.1.0-windows-x64.zip to run without installing.",
                    "Both include montage-cli.exe right next to montage.exe.",
                ),
                "Download the Windows installer or portable zip from the Montage beta release. Both include the command-line renderer.",
            ),
            Slide(
                "STEP 2 OF 3",
                "Allow past SmartScreen once",
                (
                    "Early beta builds are unsigned, so SmartScreen shows a blue prompt.",
                    "Click More info, then click Run anyway.",
                    "If Smart App Control blocks it outright, please report it.",
                ),
                "When Windows SmartScreen warns you, click More info and then Run anyway. That is expected for unsigned betas.",
                accent=PLAYHEAD,
            ),
            Slide(
                "STEP 3 OF 3",
                "Start with Simple mode or Full mode",
                (
                    "Double-click .montage project files to open them directly.",
                    "Pick Simple mode for quick cuts and Ideas, or Full mode for everything.",
                    "Test on copies of your projects during the beta.",
                ),
                "Finish setup and launch Montage. You can switch between Simple mode and Full mode at any time without converting your project.",
                screenshot="simple.jpg",
                accent=AUDIO,
            ),
        ),
    ),
    "install-linux": (
        "Install Montage on Linux (AppImage or tarball)",
        (
            Slide(
                "STEP 1 OF 3",
                "Download the AppImage for your CPU",
                (
                    "x86_64: Montage-0.1.0-linux-x86_64.AppImage",
                    "Arm64:  Montage-0.1.0-linux-aarch64.AppImage",
                    "Needs glibc 2.39+ (Ubuntu 24.04, Debian 13, Fedora 40, Leap 16+, Arch).",
                ),
                "Download the AppImage matching your processor from the Montage beta release.",
            ),
            Slide(
                "STEP 2 OF 3",
                "Make executable and run",
                (
                    "chmod +x Montage-0.1.0-linux-x86_64.AppImage",
                    "./Montage-0.1.0-linux-x86_64.AppImage",
                    "No fuse3? Add --appimage-extract-and-run.",
                ),
                "Mark the AppImage executable with chmod plus x and run it. Without fuse3, pass appimage extract and run.",
                accent=AUDIO,
            ),
            Slide(
                "STEP 3 OF 3",
                "Or unpack the folder archive",
                (
                    "Montage-0.1.0-linux-x86_64.tar.xz holds the self-contained folder.",
                    "Library source archives (*-sources.tar) are only for licence compliance.",
                    "Launch Montage and test on copies of your projects.",
                ),
                "If you prefer a plain folder, unpack the tar dot xz archive. You are ready to start editing in Montage.",
                screenshot="window.jpg",
            ),
        ),
    ),
    "demo-simple-mode": (
        "Montage Simple Mode — First Look",
        (
            Slide(
                "SIMPLE MODE",
                "Make a video quickly, on the same engine",
                (
                    "Add photos, videos and music — nothing leaves your computer.",
                    "Background analysis finds shot changes, lively moments and beats.",
                    "Optional AI models are opt-in and checked by SHA-256.",
                ),
                "Welcome to Montage Simple mode. Drop in your clips and music, and Montage analyses them on your own computer.",
                screenshot="simple.jpg",
            ),
            Slide(
                "IDEAS",
                "Up to three real edits, ready to preview",
                (
                    "Best moments, Cut to the music, and one-click tidy-ups.",
                    "Play an idea without touching your cut; Use this applies as one undo step.",
                    "Turn down an idea with a reason and Montage learns your taste locally.",
                ),
                "Montage suggests up to three whole edits. Preview any card, apply it with one click, or dismiss it so future ideas improve.",
                screenshot="simple.jpg",
                accent=TITLE,
            ),
            Slide(
                "STORY ROW & EXPORT",
                "Simple edits and one-step delivery",
                (
                    "Reorder, trim, split at the playhead, adjust volume, speed, fit/fill and fades.",
                    "Export Phone (9:16), Widescreen (16:9) or Square levelled to -14 LUFS.",
                    "A starter pack of CC0 music and sound effects is built in.",
                ),
                "Fine-tune the story row, then export in one step for phone, widescreen or square at minus fourteen LUFS.",
                accent=AUDIO,
            ),
            Slide(
                "FULL MODE",
                "Switch up anytime — nothing is converted",
                (
                    "Flip between Simple and Full at the top right (or View  >  Simple Mode).",
                    "Same project file, same undo history, same compositor and exporter.",
                    "Full multi-track timeline, node grading, scopes, audio mixer and CLI.",
                ),
                "When you want full control, switch to Full mode. Both views edit the exact same project with full grading, mixing and effects.",
                screenshot="colour.jpg",
                accent=ACCENT,
            ),
        ),
    ),
}


def load_font(size: int, bold: bool = False) -> ImageFont.FreeTypeFont | ImageFont.ImageFont:
    candidates = (
        [
            "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
            "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
        ]
        if bold
        else [
            "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
            "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        ]
    )
    for path in candidates:
        if Path(path).exists():
            return ImageFont.truetype(path, size=size)
    return ImageFont.load_default()


def wrap_lines(draw: ImageDraw.ImageDraw, text: str, font: ImageFont.ImageFont, max_w: int) -> list[str]:
    words = text.split()
    lines: list[str] = []
    current = ""
    for word in words:
        candidate = f"{current} {word}".strip()
        if draw.textlength(candidate, font=font) <= max_w or not current:
            current = candidate
        else:
            lines.append(current)
            current = word
    if current:
        lines.append(current)
    return lines


def render_slide(title: str, slide: Slide, idx: int, total: int, out_path: Path) -> None:
    img = Image.new("RGB", (WIDTH, HEIGHT), BG_WINDOW)
    draw = ImageDraw.Draw(img)

    # Top chrome bar
    draw.rectangle((0, 0, WIDTH, 78), fill=BG_PANEL)
    draw.line((0, 78, WIDTH, 78), fill=BORDER, width=2)
    f_brand = load_font(26, bold=True)
    f_meta = load_font(22)
    draw.rounded_rectangle((54, 24, 62, 54), radius=3, fill=ACCENT)
    draw.rounded_rectangle((66, 24, 74, 54), radius=3, fill=TITLE)
    draw.rounded_rectangle((78, 24, 86, 54), radius=3, fill=AUDIO)
    draw.text((104, 24), "MONTAGE", font=f_brand, fill=TEXT)
    draw.text((260, 26), title, font=f_meta, fill=TEXT_DIM)
    counter = f"{idx + 1} / {total}"
    cw = draw.textlength(counter, font=f_meta)
    draw.text((WIDTH - 64 - cw, 26), counter, font=f_meta, fill=TEXT_DIM)

    # Main content card
    has_shot = slide.screenshot is not None and (PICTURES / slide.screenshot).exists()
    text_right = 920 if has_shot else WIDTH - 140
    max_text_w = text_right - 96

    f_tag = load_font(22, bold=True)
    f_head = load_font(54, bold=True)
    f_bullet = load_font(30)
    f_cap = load_font(24)

    # Accent pill
    tag_w = int(draw.textlength(slide.tag, font=f_tag)) + 34
    draw.rounded_rectangle((96, 170, 96 + tag_w, 214), radius=8, fill=slide.accent)
    draw.text((113, 179), slide.tag, font=f_tag, fill=(0xFF, 0xFF, 0xFF))

    y = 248
    for line in wrap_lines(draw, slide.heading, f_head, max_text_w):
        draw.text((96, y), line, font=f_head, fill=TEXT)
        y += 66

    y += 28
    for bullet in slide.bullets:
        draw.ellipse((100, y + 14, 114, y + 28), fill=slide.accent)
        for line in wrap_lines(draw, bullet, f_bullet, max_text_w - 40):
            draw.text((134, y), line, font=f_bullet, fill=TEXT_DIM)
            y += 42
        y += 18

    if has_shot and slide.screenshot:
        frame_box = (960, 170, WIDTH - 72, 850)
        draw.rounded_rectangle(frame_box, radius=14, fill=BG_PANEL_ALT, outline=BORDER, width=2)
        shot = Image.open(PICTURES / slide.screenshot).convert("RGB")
        inner_w = frame_box[2] - frame_box[0] - 20
        inner_h = frame_box[3] - frame_box[1] - 20
        shot.thumbnail((inner_w, inner_h), Image.Resampling.LANCZOS)
        sx = frame_box[0] + (frame_box[2] - frame_box[0] - shot.width) // 2
        sy = frame_box[1] + (frame_box[3] - frame_box[1] - shot.height) // 2
        img.paste(shot, (sx, sy))

    # Bottom caption strip + timeline progress bar
    draw.rectangle((0, HEIGHT - 150, WIDTH, HEIGHT), fill=BG_PANEL)
    draw.line((0, HEIGHT - 150, WIDTH, HEIGHT - 150), fill=BORDER, width=2)
    cap_lines = wrap_lines(draw, slide.narration, f_cap, WIDTH - 192)
    cy = HEIGHT - 122 if len(cap_lines) > 1 else HEIGHT - 102
    for line in cap_lines[:2]:
        lw = draw.textlength(line, font=f_cap)
        draw.text(((WIDTH - lw) / 2, cy), line, font=f_cap, fill=TEXT)
        cy += 34

    prog = (idx + 1) / max(1, total)
    draw.rectangle((96, HEIGHT - 32, WIDTH - 96, HEIGHT - 22), fill=BG_PANEL_ALT)
    bar_end = 96 + int((WIDTH - 192) * prog)
    draw.rectangle((96, HEIGHT - 32, bar_end, HEIGHT - 22), fill=slide.accent)
    draw.rectangle((bar_end - 2, HEIGHT - 38, bar_end + 2, HEIGHT - 16), fill=PLAYHEAD)

    img.save(out_path)


def probe_duration(path: Path) -> float:
    out = subprocess.check_output(
        [
            "ffprobe",
            "-v",
            "error",
            "-show_entries",
            "format=duration",
            "-of",
            "default=noprint_wrappers=1:nokey=1",
            str(path),
        ],
        text=True,
    ).strip()
    return float(out)


async def _edge_tts_save(text: str, dest: Path, voice: str, rate: str) -> None:
    import edge_tts  # type: ignore

    comm = edge_tts.Communicate(text, voice=voice, rate=rate)
    await comm.save(str(dest))


def synthesize_audio(text: str, dest_wav: Path, no_tts: bool, voice: str, rate: str, min_seconds: float) -> float:
    if not no_tts:
        try:
            mp3 = dest_wav.with_suffix(".mp3")
            asyncio.run(_edge_tts_save(text, mp3, voice, rate))
            subprocess.check_call(
                ["ffmpeg", "-y", "-i", str(mp3), "-ar", str(SAMPLE_RATE), "-ac", "2", str(dest_wav)],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
            return max(min_seconds, probe_duration(dest_wav) + 0.6)
        except Exception:
            pass
        if shutil.which("espeak-ng"):
            raw = dest_wav.with_suffix(".raw.wav")
            subprocess.check_call(["espeak-ng", "-v", "en-gb", "-w", str(raw), text])
            subprocess.check_call(
                ["ffmpeg", "-y", "-i", str(raw), "-ar", str(SAMPLE_RATE), "-ac", "2", str(dest_wav)],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
            return max(min_seconds, probe_duration(dest_wav) + 0.6)

    # Silent AAC-ready fallback track for offline / --no-tts renders.
    duration = max(min_seconds, round(len(text.split()) / 2.6, 1))
    subprocess.check_call(
        [
            "ffmpeg",
            "-y",
            "-f",
            "lavfi",
            "-i",
            f"anullsrc=r={SAMPLE_RATE}:cl=stereo",
            "-t",
            f"{duration:.2f}",
            str(dest_wav),
        ],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    return duration


def build_video(name: str, out_dir: Path, no_tts: bool, voice: str, rate: str) -> Path:
    title, slides = VIDEOS[name]
    out_mp4 = out_dir / f"{name}.mp4"
    with tempfile.TemporaryDirectory(prefix=f"montage-{name}-") as tmp:
        tdir = Path(tmp)
        segments: list[Path] = []
        for idx, slide in enumerate(slides):
            png = tdir / f"slide-{idx:02d}.png"
            wav = tdir / f"slide-{idx:02d}.wav"
            seg = tdir / f"seg-{idx:02d}.mp4"
            render_slide(title, slide, idx, len(slides), png)
            dur = synthesize_audio(slide.narration, wav, no_tts, voice, rate, slide.min_seconds)
            fade_out = max(0.0, dur - 0.25)
            subprocess.check_call(
                [
                    "ffmpeg",
                    "-y",
                    "-loop",
                    "1",
                    "-framerate",
                    str(FPS),
                    "-i",
                    str(png),
                    "-i",
                    str(wav),
                    "-t",
                    f"{dur:.2f}",
                    "-vf",
                    f"format=yuv420p,fade=t=in:st=0:d=0.2,fade=t=out:st={fade_out:.2f}:d=0.25",
                    "-c:v",
                    "libx264",
                    "-preset",
                    "veryfast",
                    "-crf",
                    "21",
                    "-c:a",
                    "aac",
                    "-b:a",
                    "128k",
                    "-shortest",
                    str(seg),
                ],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
            segments.append(seg)
        concat_list = tdir / "concat.txt"
        concat_list.write_text("".join(f"file '{s}'\n" for s in segments), encoding="utf-8")
        subprocess.check_call(
            [
                "ffmpeg",
                "-y",
                "-f",
                "concat",
                "-safe",
                "0",
                "-i",
                str(concat_list),
                "-c",
                "copy",
                "-movflags",
                "+faststart",
                str(out_mp4),
            ],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
    return out_mp4


def main() -> int:
    parser = argparse.ArgumentParser(description="Build 1080p walkthrough videos for Montage beta.")
    parser.add_argument("--out", type=Path, default=ROOT / "build" / "walkthroughs", help="Output directory")
    parser.add_argument("--only", choices=sorted(VIDEOS), help="Render a single named video")
    parser.add_argument("--no-tts", action="store_true", help="Render silent captioned videos (offline)")
    parser.add_argument("--voice", default=DEFAULT_VOICE, help="edge-tts voice name")
    parser.add_argument("--rate", default=DEFAULT_RATE, help="edge-tts speaking rate")
    parser.add_argument("--list", action="store_true", help="List available walkthrough videos")
    args = parser.parse_args()

    if args.list:
        for name, (title, slides) in VIDEOS.items():
            print(f"{name}: {title} ({len(slides)} slides)")
        return 0

    for tool in ("ffmpeg", "ffprobe"):
        if not shutil.which(tool):
            print(f"error: {tool} not found on PATH", file=sys.stderr)
            return 1

    args.out.mkdir(parents=True, exist_ok=True)
    targets = [args.only] if args.only else list(VIDEOS)
    for name in targets:
        mp4 = build_video(name, args.out, args.no_tts, args.voice, args.rate)
        dur = probe_duration(mp4)
        print(f"wrote {mp4} ({math.ceil(dur)} s, {mp4.stat().st_size // 1024} KiB)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
