#!/bin/sh
# Runs each fuzz target for a fixed time: run-fuzz.sh <build dir> <seconds a target> [target ...] (all by default).
# Each starts from its seeds (montage_fuzz_seeds's files, tests/data per seeds.txt, and tests/data/fuzz/<target>/, what
# earlier runs found). A crash, a report from a sanitizer or a hang writes the input to <build dir>/fuzz-finds/ and
# fails the run (after every target has had its time); keep such an input in tests/data/fuzz/<target>/ with the fix.
set -u
build=$1
seconds=$2
shift 2
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
bin=$build/tests/fuzz
work=$build/fuzz-work
finds=$build/fuzz-finds
rm -rf "$work"
mkdir -p "$work" "$finds"
if [ $# -eq 0 ]; then
  set -- $(sed -n '/^set(MONTAGE_FUZZ_TARGETS/,/)/p' "$here/targets.cmake" | sed 's/set(MONTAGE_FUZZ_TARGETS//; s/)//')
fi
"$bin/montage_fuzz_seeds" "$work/written" || { echo "montage_fuzz_seeds failed" >&2; exit 1; }
failed=""
for t in "$@"; do
  seeds=$work/seeds-$t
  corpus=$work/corpus-$t
  mkdir -p "$seeds" "$corpus"
  [ -d "$work/written/$t" ] && cp "$work/written/$t"/* "$seeds"/ 2>/dev/null
  [ -d "$root/tests/data/fuzz/$t" ] && cp "$root/tests/data/fuzz/$t"/* "$seeds"/ 2>/dev/null
  globs=$(sed -n "s/^$t: //p" "$here/seeds.txt")
  for g in $globs; do
    for f in $root/$g; do [ -f "$f" ] && cp "$f" "$seeds"/; done
  done
  dict=""
  [ -f "$here/dicts/$t.dict" ] && dict="-dict=$here/dicts/$t.dict"
  echo "== fuzz_$t: $(ls "$seeds" | wc -l) seeds, $seconds s"
  if ! "$bin/fuzz_$t" -max_total_time="$seconds" -timeout=25 -rss_limit_mb=4096 -print_final_stats=1 \
       -artifact_prefix="$finds/$t-" $dict "$corpus" "$seeds" > "$work/$t.log" 2>&1; then
    failed="$failed $t"
    tail -60 "$work/$t.log"
  else
    tail -3 "$work/$t.log"
  fi
done
if [ -n "$failed" ]; then
  echo "Fuzz targets that found a fault:$failed (inputs in $finds)" >&2
  exit 1
fi
echo "Every fuzz target ran $seconds s without a find"
