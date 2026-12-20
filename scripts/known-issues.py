#!/usr/bin/env python3
# Montage — writes docs/known-issues.md, the Known Issues page of Help › Manual, from every phase's "Not done" in
# PROGRESS.md: under each phase, each item's title and what it left undone, word for word.
#
# A clause that names another company's product (a camera, a card, a service, another editor) is left out of the page:
# Montage's own pages name no other vendor's products (PROGRESS.md keeps every clause). A clause is a part of a "Not
# done" separated by "; " outside brackets, or one of its own bullet points.
#
#   scripts/known-issues.py            writes docs/known-issues.md
#   scripts/known-issues.py --stdout   prints the page instead
#   scripts/known-issues.py --check    fails (1) when docs/known-issues.md is not the page PROGRESS.md makes now
#
# Run it again whenever PROGRESS.md gains or changes a "Not done" (test_app helpOpensAtThePanelsPage checks the page
# built into the app is the one PROGRESS.md makes).
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# Other companies' products, services and hardware named in PROGRESS.md (whole words).
OTHERS = [
    "AJA", "ARRI", "Adobe", "After Effects", "Android", "Apple", "Atomos", "Audio Units?", "Avid", "Baselight",
    "Blackmagic", "CUDA", "Canon", "Chrome", "Chromium", "Cryptomatte", "DJI", "DRX", "DXGI", "DaVinci", "DeckLink",
    "Desktop Video", "Dolby", "Editor Keyboard", "FCP", "FCPXML", "Final Cut", "Final Draft", "Firefox", "Frame.io",
    "Fujifilm", "GPMF", "GoPro", "Google", "HERO[0-9]*", "IOSurface", "Insta360", "Leica", "Loupedeck", "MLV App",
    "Media Composer", "Meta", "Metal", "Microsoft", "NDI", "NVIDIA", "Netflix", "Nikon", "Nuke", "Photon",
    "PowerGrade", "Premiere", "Pro Tools", "ProRes RAW", "RED", "Resolve", "Safari", "Sony", "Speed Editor",
    "Stream Deck", "Tangent", "TikTok", "VideoToolbox", "Vimeo", "Vision Pro", "VocAlign", "XAVC", "YouTube", "Zoom",
    "iOS", "iPhone",
]
OTHER = re.compile(r"(?<![\w-])(" + "|".join(OTHERS) + r")(?![\w-])")
MARKER = re.compile(r"(\*\*)?Not done( yet| or out of reach| \([0-9a-f]+\))?:(\*\*)?\s*")
END = re.compile(r"\s\*\*[A-Z][^*]{0,40}:\*\*| Tests?:")  # (a later part of the same line: "**Tests:**", " Tests:")
ITEM = re.compile(r"^- \[[ x~]\] (\d+[a-z]?)\. (.*)$")


def indent(line):
    return len(line) - len(line.lstrip(" "))


def clauses(text):
    """Splits at "; " outside brackets."""
    out, depth, start = [], 0, 0
    for i, c in enumerate(text):
        if c in "([":
            depth += 1
        elif c in ")]":
            depth = max(0, depth - 1)
        elif c == ";" and depth == 0 and text[i + 1:i + 2] == " ":
            out.append(text[start:i].strip())
            start = i + 2
    out.append(text[start:].strip())
    return [c for c in out if c]


def title_of(rest):
    """An item's title: its words up to the size in brackets, "**Done.**" or the first full stop."""
    rest = re.sub(r"\*\*", "", rest)
    m = re.match(r"(.*?)(\s\((S|M|L|XL|S–M|M–L|S-M|M-L)\)|\sDone\.|\.\s|$)", rest)
    t = (m.group(1) if m else rest).strip().rstrip(".:")
    return t if len(t) <= 160 else t[:157].rsplit(" ", 1)[0] + "…"


def collect(progress):
    lines = progress.split("\n")
    phases = []  # [(phase heading, [(item number, title, [units...], left out)])]
    phase, item = None, None
    i = 0
    while i < len(lines):
        line = lines[i]
        if line.startswith("# "):
            phase = [line[2:].strip(), []]
            phases.append(phase)
            item = None
        m = ITEM.match(line)
        if m and phase is not None:
            item = [m.group(1), title_of(m.group(2)), [], 0]
            phase[1].append(item)
        found = MARKER.search(line)
        if found and phase is not None:
            if item is None:
                item = ["", phase[0], [], 0]
                phase[1].append(item)
            units = []
            text = line[found.end():]
            end = END.search(text)
            whole_line = line.lstrip().startswith(("- Not done", "- **Not done"))
            if end:
                text = text[:end.start()]
            if text.strip():
                units.append(text.strip())
            if whole_line and not end:
                # Continuation lines and sub-bullets indented under the "Not done" bullet.
                base = indent(line)
                j = i + 1
                while j < len(lines) and lines[j].strip() and indent(lines[j]) > base:
                    nxt = lines[j].strip()
                    if nxt.startswith("- "):
                        units.append(nxt[2:].strip())
                    elif units:
                        units[-1] += " " + nxt
                    else:
                        units.append(nxt)
                    j += 1
                i = j - 1
            for u in units:
                kept = []
                for c in clauses(u):
                    if OTHER.search(c):
                        item[3] += 1
                    else:
                        kept.append(c)
                if kept:
                    item[2].append("; ".join(kept))
        i += 1
    return phases


def page(progress):
    out = [
        "# Known issues",
        "",
        "What this beta of Montage does not do yet, or does only in part, as each part of it was finished. Issues that",
        "concern other companies' products (cameras, cards, services) are left out here; the project's PROGRESS.md has",
        "them all. Anything else that goes wrong: see the release notes for how to report it.",
        "",
    ]
    total = 0
    for name, items in collect(progress):
        shown = [it for it in items if it[2]]
        if not shown:
            continue
        out += ["## " + name, ""]
        for number, title, units, _ in shown:
            # (a title that names another company's product: its number alone)
            label = (number + ". " if number else "") + (title if not OTHER.search(title) else "")
            label = label.strip() or name
            out.append("- **" + label + "**")
            for u in units:
                out.append("  - " + u)
                total += 1
        out.append("")
    out.insert(6, "%d issues in all." % total)
    out.insert(7, "")
    return "\n".join(out).rstrip("\n") + "\n"


def main():
    with open(os.path.join(ROOT, "PROGRESS.md"), encoding="utf-8") as f:
        text = page(f.read().replace("\r\n", "\n"))
    target = os.path.join(ROOT, "docs", "known-issues.md")
    if "--stdout" in sys.argv:
        sys.stdout.buffer.write(text.encode("utf-8"))
        return 0
    if "--check" in sys.argv:
        try:
            with open(target, encoding="utf-8") as f:
                same = f.read().replace("\r\n", "\n") == text
        except OSError:
            same = False
        if not same:
            print("docs/known-issues.md is out of date: run scripts/known-issues.py", file=sys.stderr)
        return 0 if same else 1
    with open(target, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
