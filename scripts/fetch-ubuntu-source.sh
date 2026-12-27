#!/usr/bin/env bash
# Fetches the Debian source package of a library the Linux packages bundle: its .dsc and every file that names.
#
#   scripts/fetch-ubuntu-source.sh <source package> <version> <folder>
#
# From apt's sources (deb-src) where they have that version. They have only the newest of each release pocket, while the
# machine Montage is built on may hold the version before it; Launchpad keeps every version Ubuntu ever published, so
# the rest come from there, each file checked against the SHA-256 in its .dsc.
set -euo pipefail

NAME=${1:?source package}
VERSION=${2:?version}
FOLDER=${3:?folder}
mkdir -p "$FOLDER"
cd "$FOLDER"
# (a file's name leaves out the version's epoch)
dsc="${NAME}_${VERSION#*:}.dsc"
if apt-get source --download-only -qq "$NAME=$VERSION" > /dev/null 2>&1 && [ -s "$dsc" ]; then exit 0; fi

url="https://launchpad.net/ubuntu/+archive/primary/+sourcefiles/$NAME/${VERSION//:/%3A}"
echo "$NAME $VERSION is not in apt's sources (any more): from Launchpad"
fetch() { curl -fsSL --retry 5 --retry-all-errors --max-time 900 -o "$1" "$url/$1"; }
fetch "$dsc" || { echo "$NAME $VERSION: no $url/$dsc" >&2; exit 1; }
files=$(awk '/^Checksums-Sha256:/ { on = 1; next } /^[^ ]/ { on = 0 } on && NF == 3 { print $1, $3 }' "$dsc")
[ -n "$files" ] || { echo "$dsc names no files" >&2; exit 1; }
while read -r sum file; do
  case "$file" in */* | .*) echo "$dsc names a file $file" >&2; exit 1 ;; esac
  # (one apt fetched before it failed, or that another version shares)
  if [ -f "$file" ] && echo "$sum  $file" | sha256sum --check --status; then continue; fi
  fetch "$file" || { echo "$NAME $VERSION: no $url/$file" >&2; exit 1; }
  echo "$sum  $file" | sha256sum --check --status || { echo "$file is not the one $dsc names" >&2; exit 1; }
done <<< "$files"
