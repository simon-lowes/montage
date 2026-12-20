#!/usr/bin/env bash
# Starts a Linux package of Montage and checks that it works: montage-cli makes a project of a short generated clip
# and renders a frame of it, which must be that frame of the clip; then the editor starts under Xvfb on the package's
# own xcb plug-in, opens the project at that frame, saves a screenshot of its window and quits by itself.
#
#   scripts/check-linux-package.sh folder <dist/Montage> <work-dir>      the self-contained folder, through AppRun
#   scripts/check-linux-package.sh appimage <file.AppImage> <work-dir>
#   scripts/check-linux-package.sh flatpak <app id> <work-dir>          installed with flatpak install
#   scripts/check-linux-package.sh installed <prefix> <work-dir>        what cmake --install wrote
#
# The folder, the AppImage and the install run with an emptied environment (HOME, PATH and what the run needs), so
# nothing of the build's (LD_LIBRARY_PATH, QT_PLUGIN_PATH) helps them. Needs ffmpeg (the system's, for the clip and
# the comparison), python3 and xvfb-run.
set -euo pipefail
SELF=$(readlink -f "$0")

KIND=${1:?folder, appimage, flatpak or installed}
WHAT=${2:?the package}
WORK=${3:?a work folder}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
case "$KIND" in
  folder | appimage | installed) WHAT=$(readlink -f "$WHAT") ;;
esac
HOMEDIR="$WORK/home"
mkdir -p "$HOMEDIR"

# Runs one of the package's programs (montage or montage-cli) with the arguments after it.
run() {
  local prog=$1
  shift
  case "$KIND" in
    folder | appimage)
      local fuse=()
      # (an AppImage mounts itself with FUSE 2: its libfuse.so.2 and fusermount; where the machine has not got them
      # it unpacks itself instead, as MONTAGE_CHECK_EXTRACT=1 asks)
      if [ "$KIND" = appimage ]; then
        if [ -n "${MONTAGE_CHECK_EXTRACT:-}" ] || [ ! -e /dev/fuse ] || ! command -v fusermount > /dev/null ||
          ! /sbin/ldconfig -p 2> /dev/null | grep -q 'libfuse\.so\.2 '; then
          fuse=(APPIMAGE_EXTRACT_AND_RUN=1)
        fi
      fi
      local entry=$WHAT
      [ "$KIND" = folder ] && entry="$WHAT/AppRun"
      if [ "$prog" = montage-cli ]; then set -- montage-cli "$@"; fi
      env -i HOME="$HOMEDIR" PATH=/usr/bin:/bin ${DISPLAY:+DISPLAY=$DISPLAY} ${XAUTHORITY:+XAUTHORITY=$XAUTHORITY} \
        QT_QPA_PLATFORM="$PLATFORM" "${fuse[@]}" "$entry" "$@"
      ;;
    installed)
      env -i HOME="$HOMEDIR" PATH=/usr/bin:/bin ${DISPLAY:+DISPLAY=$DISPLAY} ${XAUTHORITY:+XAUTHORITY=$XAUTHORITY} \
        QT_QPA_PLATFORM="$PLATFORM" "$WHAT/bin/$prog" "$@"
      ;;
    flatpak)
      flatpak run --env=QT_QPA_PLATFORM="$PLATFORM" --command="$prog" "$WHAT" "$@"
      ;;
    *) echo "Unknown kind $KIND" >&2; exit 2 ;;
  esac
}

# PNG's width and height, from its header.
png_size() {
  python3 -I -c 'import struct, sys
d = open(sys.argv[1], "rb").read(24)
assert d[:8] == b"\x89PNG\r\n\x1a\n", "not a PNG"
print("%dx%d" % struct.unpack(">II", d[16:24]))' "$1"
}

if [ -n "${MONTAGE_CHECK_EDITOR:-}" ]; then
  PLATFORM=xcb
  run montage "$WORK/check.montage" --frame 25 --screenshot "$WORK/window.png"
  exit
fi

# A two-second clip of a moving test picture, kept exact (PNG frames in a QuickTime file), and its frame 25 as the
# system's FFmpeg decodes it.
ffmpeg -nostdin -v error -y -f lavfi -i testsrc2=size=320x180:rate=25 -t 2 -c:v png "$WORK/clip.mov"
ffmpeg -nostdin -v error -y -i "$WORK/clip.mov" -vf 'select=eq(n\,25)' -frames:v 1 "$WORK/reference.png"

PLATFORM=offscreen
# (both programs say the version they are: the one the source names)
VERSION=$(sed -n 's/^project(Montage VERSION \([0-9.]*\).*/\1/p' "$(dirname "$SELF")/../CMakeLists.txt")
for prog in montage-cli montage; do
  said=$(run "$prog" --version)
  echo "$prog --version: $said"
  [ "$said" = "Montage $VERSION" ] || { echo "$prog --version said \"$said\", not \"Montage $VERSION\"" >&2; exit 1; }
done
run montage-cli presets > "$WORK/presets.txt"
[ -s "$WORK/presets.txt" ] || { echo "montage-cli listed no presets" >&2; exit 1; }
rm -f "$WORK/check.montage" "$WORK/frame.png"
run montage-cli new -o "$WORK/check.montage" "$WORK/clip.mov"
run montage-cli frame "$WORK/check.montage" --at 00:00:01:00 -o "$WORK/frame.png"
[ "$(png_size "$WORK/frame.png")" = 320x180 ] || { echo "The frame is $(png_size "$WORK/frame.png"), not 320x180" >&2; exit 1; }
psnr=$(ffmpeg -nostdin -v info -i "$WORK/frame.png" -i "$WORK/reference.png" -lavfi '[0][1]psnr' -f null - 2>&1 |
  sed -n 's/.*PSNR.* average:\([0-9.inf]*\).*/\1/p' | tail -1)
echo "The rendered frame against the clip's own: PSNR $psnr dB"
python3 -I -c 'import sys; v = sys.argv[1]; sys.exit(0 if v == "inf" or float(v) >= 35 else 1)' "${psnr:-0}" ||
  { echo "montage-cli frame did not render frame 25 of the clip (PSNR ${psnr:-?} dB)" >&2; exit 1; }

# The editor, on the X server Xvfb gives it: it opens the project at frame 25, saves its window and quits.
# (xvfb-run starts this script again, with MONTAGE_CHECK_EDITOR set, for that part alone: its shell passes on no bash
# functions)
rm -f "$WORK/window.png"
MONTAGE_CHECK_EDITOR=1 timeout 300 xvfb-run -a -s '-screen 0 1920x1080x24' bash "$SELF" "$KIND" "$WHAT" "$WORK"
size=$(png_size "$WORK/window.png")
echo "The editor's window: $size"
[ "${size%x*}" -ge 640 ] && [ "${size#*x}" -ge 400 ] || { echo "The window's screenshot is only $size" >&2; exit 1; }
echo "$KIND $WHAT: montage-cli rendered the frame, and the editor started, opened the project and quit"
