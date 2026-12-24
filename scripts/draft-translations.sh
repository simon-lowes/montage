#!/bin/sh
# The interface's main words from their table (translations/main-words.csv), then machine drafts for every other text
# of Montage's interface that has no translation yet, in each language in translations/ (or the languages named), then
# Qt Linguist's checks with the drafts put right where they can be.
# Run it again whenever the interface has new texts: lupdate brings the .ts files up to date first. Drafts stay
# unfinished until a speaker of the language checks them (translations/README.md, "Review by a speaker").
#
#   scripts/draft-translations.sh [--build DIR] [LANGUAGE...]      (LANGUAGE as in translations/montage_LANGUAGE.ts)
#
# Needs a build in DIR (default: build) and the Opus-MT models, from
#   scripts/fetch-models.sh --interface-translations <dir>
# with MONTAGE_TRANSLATION_MODELS=<dir>/translate (else the app's own model folder). A whole language takes from
# minutes to an hour on the CPU; drafting is done again only for texts still untranslated.
set -eu
cd "$(dirname "$0")/.."
build=build
while [ $# -gt 0 ]; do
    case "$1" in
        --build) build="$2"; shift 2 ;;
        -h|--help) sed -n '2,13p' "$0"; exit 0 ;;
        *) break ;;
    esac
done
cmake --build "$build" --target montage_lupdate montage-cli
cli="$build/src/montage-cli"
if [ $# -eq 0 ]; then
    for ts in translations/montage_*.ts; do
        lang=${ts#translations/montage_}
        set -- "$@" "${lang%.ts}"
    done
fi
files=
stale=
for lang in "$@"; do
    ts="translations/montage_$lang.ts"
    [ -f "$ts" ] || { echo "no $ts" >&2; exit 1; }
    # (a row whose text is gone from the interface is listed, and the others are still used)
    "$cli" apply-main-words translations/main-words.csv "$ts" || stale=1
    "$cli" draft-interface "$ts"
    files="$files $ts"
done
# (word-split on purpose: the files' names have no spaces)
# shellcheck disable=SC2086
"$cli" check-interface --fix $files
[ -z "$stale" ] || { echo "translations/main-words.csv has rows to put right: see \"not used\" above" >&2; exit 1; }
