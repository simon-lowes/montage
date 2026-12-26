#!/usr/bin/env bash
# Tries a finished Linux package on another distribution than the one it was built on: run as root in a container of
# that distribution (.github/workflows/package.yml does, for each it lists), with the package and this repository there
# to read.
#
#   scripts/try-linux-package.sh <folder> <work-dir>            the folder has Montage/ (the .tar.xz unpacked) and
#                                                              the Montage-*.AppImage
#   scripts/try-linux-package.sh <folder> <work-dir> too-old    a distribution whose C library is older than the
#                                                              package needs: it must say so, and not just fail
#
# First only the libraries that every desktop installation of the distribution has are installed (the lists below, read
# from what its GNOME and KDE installations install), and with those alone every library the package leaves to the
# system must be found and both programs must start. Then the tools of the check itself (FFmpeg, Xvfb, Python), which
# bring libraries of their own, and scripts/check-linux-package.sh does the rest, on the folder and on the AppImage.
set -euo pipefail

PACKAGE=$(cd "${1:?the folder with the package}" && pwd)
mkdir -p "${2:?a work folder}"
WORK=$(cd "$2" && pwd)
EXPECT=${3:-runs}
HERE=$(cd "$(dirname "$0")" && pwd)
APPRUN="$PACKAGE/Montage/AppRun"
[ -x "$APPRUN" ] || { echo "No Montage/AppRun in $PACKAGE" >&2; exit 1; }
APPIMAGE=$(ls "$PACKAGE"/Montage-*.AppImage 2> /dev/null | head -1)
[ -n "$APPIMAGE" ] || { echo "No Montage-*.AppImage in $PACKAGE" >&2; exit 1; }

# shellcheck source=/dev/null
. /etc/os-release
echo "== ${PRETTY_NAME:-$ID}, $(uname -m), $(getconf GNU_LIBC_VERSION 2> /dev/null || echo 'not glibc')"

if [ "$EXPECT" = too-old ]; then
  status=0
  said=$(env -i HOME="$WORK" PATH=/usr/bin:/bin "$APPRUN" montage-cli --version 2>&1) || status=$?
  echo "$said"
  [ "$status" -ne 0 ] || { echo "It started, on a C library thought too old for it" >&2; exit 1; }
  case "$said" in
    *"needs glibc "*"has $(getconf GNU_LIBC_VERSION | sed 's/.* //')"*) echo "It says why it cannot start here" ;;
    *) echo "It does not say that the C library is too old" >&2; exit 1 ;;
  esac
  exit 0
fi

# (a mirror that fails is asked again)
again() {
  local n
  for n in 1 2 3 4 5; do
    "$@" > "$WORK/install.log" 2>&1 && return 0
    echo "$1 failed (try $n)"
    sleep $((n * 10))
  done
  tail -n 40 "$WORK/install.log" >&2
  return 1
}

DESKTOP=()
TOOLS=()
case " $ID ${ID_LIKE:-} " in
  *" debian "*)
    export DEBIAN_FRONTEND=noninteractive
    again apt-get update
    install() { again apt-get install -y -q --no-install-recommends "$@"; }
    DESKTOP=(libopengl0 libglx0 libegl1 libice6 libsm6 libx11-6 libx11-xcb1 libasound2t64 libdbus-1-3 libexpat1
      libfontconfig1 libfreetype6 libharfbuzz0b libsystemd0 libuuid1 libwayland-client0 libwayland-cursor0
      libwayland-egl1 libxcb-glx0 libxcb-randr0 libxcb-render0 libxcb-shape0 libxcb-shm0 libxcb-sync1 libxcb-xfixes0
      libxcb-xkb1 libxcb1 zlib1g libstdc++6 fonts-dejavu-core fuse3)
    TOOLS=(ffmpeg python3 xvfb xauth)
    ;;
  *" fedora "*)
    # (without the repository of one codec's binaries, on another server: FFmpeg takes the distribution's stand-in for it)
    install() { again dnf install -y -q --setopt=install_weak_deps=False --disablerepo=fedora-cisco-openh264 "$@"; }
    DESKTOP=(libglvnd-opengl libglvnd-glx libglvnd-egl libICE libSM libX11 libX11-xcb alsa-lib dbus-libs expat fontconfig
      freetype harfbuzz systemd-libs libuuid libwayland-client libwayland-cursor libwayland-egl libxcb zlib-ng-compat
      libstdc++ google-noto-sans-vf-fonts fuse3 findutils)
    TOOLS=(ffmpeg-free python3 xorg-x11-server-Xvfb xauth)
    ;;
  *" suse "* | *" opensuse "*)
    # (its lists of packages first and by themselves: an installation without them only says that nothing is known, not
    # which server failed. One list of several may be missing and the installation still work, so it decides)
    again zypper --non-interactive refresh || echo "Not every list of packages came"
    install() { again zypper --non-interactive install --no-recommends "$@"; }
    DESKTOP=(libglvnd Mesa-libGL1 Mesa-libEGL1 libICE6 libSM6 libX11-6 libX11-xcb1 libasound2 libdbus-1-3 libexpat1
      fontconfig libfreetype6 libharfbuzz0 libsystemd0 libuuid1 libwayland-client0 libwayland-cursor0 libwayland-egl1
      libxcb-glx0 libxcb-randr0 libxcb-render0 libxcb-shape0 libxcb-shm0 libxcb-sync1 libxcb-xfixes0 libxcb-xkb1
      libxcb1 libz1 libstdc++6 dejavu-fonts fuse3 findutils)
    TOOLS=(ffmpeg python3 xvfb-run xauth)
    ;;
  *" arch "*)
    # (a rolling release: brought up to date as a whole, as Arch asks)
    install() { again pacman -Syu --noconfirm --needed "$@"; }
    DESKTOP=(libglvnd mesa libice libsm libx11 alsa-lib dbus expat fontconfig freetype2 harfbuzz systemd-libs
      util-linux-libs wayland libxcb zlib gcc-libs ttf-dejavu fuse3)
    TOOLS=(ffmpeg python xorg-server-xvfb xorg-xauth)
    ;;
  *) echo "No package names known for ${ID:-this distribution}" >&2; exit 2 ;;
esac

echo "== A desktop installation's libraries"
install "${DESKTOP[@]}"

# Every library a program, library or plug-in of the package asks for, in the package or on the system.
missing=$(find "$PACKAGE/Montage/usr" -type f \( -perm -u+x -o -name '*.so*' \) | while read -r f; do
  [ "$(head -c 4 "$f" | tr -d '\0' | tail -c 3)" = ELF ] || continue
  { ldd "$f" 2>&1 || true; } | sed -n -e 's/^[[:space:]]*\([^ ]*\) => not found.*/\1/p' -e "s/.*version \`\([^']*\)' not found.*/\1/p" |
    sed "s|\$| (${f#"$PACKAGE/Montage/"})|"
done | sort -u)
if [ -n "$missing" ]; then
  echo "Missing on ${PRETTY_NAME:-$ID}:" >&2
  echo "$missing" >&2
  exit 1
fi
echo "Every library is found"
for prog in montage montage-cli; do
  args=(--version)
  [ "$prog" = montage ] || args=("$prog" --version)
  said=$(env -i HOME="$WORK" PATH=/usr/bin:/bin QT_QPA_PLATFORM=offscreen "$APPRUN" "${args[@]}")
  echo "$prog --version: $said"
done

echo "== The check's own tools"
install "${TOOLS[@]}"
bash "$HERE/check-linux-package.sh" folder "$PACKAGE/Montage" "$WORK/folder"
bash "$HERE/check-linux-package.sh" appimage "$APPIMAGE" "$WORK/appimage"
echo "== ${PRETTY_NAME:-$ID}: the folder and the AppImage work"
