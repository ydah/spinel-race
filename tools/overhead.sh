#!/bin/sh
# T6: wall time and peak memory of programs built three ways:
#   plain      spinel as is
#   access     --instrument=access with the program's do-nothing hooks
#   detector   bin/spinel-race (hooks runtime, bridge, TSan)
#   all        the detector with SPINEL_ACC_ALL=1: every object checked,
#              not only the shared ones (the shared bit off)
# Each run is repeated N times (default 3); the median is printed.
#   tools/overhead.sh [-n N] [prog.rb ...]   (default: bench/*.rb and spinel's bm_threaded_render.rb)
set -u
cd "$(dirname "$0")/.." || exit 1
here=$(pwd)
: "${SPINEL_DIR:=$here/spinel}"
n=3
if [ "${1:-}" = -n ]; then n=$2; shift 2; fi
[ $# -gt 0 ] || set -- bench/*.rb "$SPINEL_DIR/benchmark/bm_threaded_render.rb"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/race_oh.XXXXXX") || exit 1
trap 'rm -rf "$tmp"' EXIT
# median wall seconds and max RSS (MB) of n runs of a binary
measure() {
  i=0
  : >"$tmp/times"
  while [ $i -lt "$n" ]; do
    env $2 /usr/bin/time -l "$1" >/dev/null 2>"$tmp/t" </dev/null
    awk '/ real / { t = $1 } /maximum resident set size/ { m = $1 } END { printf "%s %.1f\n", t, m / 1048576 }' "$tmp/t" >>"$tmp/times"
    i=$((i + 1))
  done
  sort -n "$tmp/times" | awk -v k=$(( (n + 1) / 2 )) 'NR == k'
}
printf '%-22s %10s %8s %10s %8s %10s %8s %10s %8s\n' program plain_s MB access_s MB detector_s MB all_s MB
for rb in "$@"; do
  name=$(basename "$rb" .rb)
  "$SPINEL_DIR/spinel" "$rb" -o "$tmp/$name.plain" >/dev/null 2>&1 || { echo "$name: build failed"; continue; }
  "$SPINEL_DIR/spinel" --instrument=access "$rb" -o "$tmp/$name.access" >/dev/null 2>&1 || { echo "$name: build failed"; continue; }
  bin/spinel-race "$rb" -o "$tmp/$name.det" >/dev/null 2>&1 || { echo "$name: build failed"; continue; }
  set -- $(measure "$tmp/$name.plain" X=) $(measure "$tmp/$name.access" X=) $(measure "$tmp/$name.det" X=) \
    $(measure "$tmp/$name.det" SPINEL_ACC_ALL=1)
  printf '%-22s %10s %8s %10s %8s %10s %8s %10s %8s\n' "$name" "$1" "$2" "$3" "$4" "$5" "$6" "$7" "$8"
done
