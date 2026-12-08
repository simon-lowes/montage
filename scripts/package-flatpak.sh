#!/usr/bin/env bash
# Makes Montage's Flatpak bundle from the folder scripts/package-linux.sh made, with flatpak-builder and the manifest
# packaging/linux/com.simonlowes.montage.yml (the Freedesktop runtime and SDK come from Flathub).
#
#   scripts/package-flatpak.sh   -> dist/Montage-<version>-linux-<arch>.flatpak
#
# Install it with `flatpak install --user Montage-<version>-linux-<arch>.flatpak` (Flathub must be a remote, for the
# runtime) and start it from the menu or with `flatpak run com.simonlowes.montage`; `flatpak run
# --command=montage-cli com.simonlowes.montage ...` runs the command-line tool. Needs flatpak and flatpak-builder;
# MONTAGE_FLATPAK_WORK names the folder it builds in (default: a temporary one).
set -euo pipefail

VERSION=$(sed -n 's/^project(Montage VERSION \([0-9.]*\).*/\1/p' CMakeLists.txt)
ARCH=$(uname -m)
ID=com.simonlowes.montage
BUNDLE="dist/Montage-$VERSION-linux-$ARCH.flatpak"
FLATHUB=https://dl.flathub.org/repo/flathub.flatpakrepo

[ -x dist/Montage/usr/bin/montage ] || { echo "No dist/Montage: run scripts/package-linux.sh first" >&2; exit 1; }
WORK=${MONTAGE_FLATPAK_WORK:-$(mktemp -d)}
mkdir -p "$WORK"
rm -f "$BUNDLE"

flatpak remote-add --user --if-not-exists flathub "$FLATHUB"
# (no rofiles-fuse: a CI runner may have no FUSE for it)
flatpak-builder --user --install-deps-from=flathub --force-clean --disable-rofiles-fuse \
  --state-dir="$WORK/state" --repo="$WORK/repo" "$WORK/build" packaging/linux/$ID.yml
flatpak build-bundle --runtime-repo="$FLATHUB" "$WORK/repo" "$BUNDLE" "$ID"
[ -n "${MONTAGE_FLATPAK_WORK:-}" ] || rm -rf "$WORK"
echo "Wrote $BUNDLE ($(du -h "$BUNDLE" | cut -f1))"
