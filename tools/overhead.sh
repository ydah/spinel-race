#!/bin/sh
# T6: wall time and peak memory of programs built four ways, which split
# the cost into its parts:
#   plain      spinel as is
#   access     --instrument=access with the program's do-nothing hooks (the hooks)
#   bridge     bin/spinel-race --no-tsan (hooks runtime and the bridge, no TSan)
#   detector   bin/spinel-race (hooks runtime, bridge, TSan)
#   all        the detector with SPINEL_ACC_ALL=1: every object checked,
#              not only the shared ones (the shared bit off)
# Each run is repeated N times (default 3); the median is printed. The first
# row, empty, is a program that starts one thread and does nothing: the
# fixed cost of a run. macOS (time -l) and Linux (GNU time -f).
#   tools/overhead.sh [-n N] [prog.rb ...]   (default: bench/*.rb and spinel's bm_threaded_render.rb)
set -u
cd "$(dirname "$0")/.." || exit 1
here=$(pwd)
: "${SPINEL_DIR:=$here/spinel}"
n=3
if [ "${1:-}" = -n ]; then n=$2; shift 2; fi
tmp=$(mktemp -d "${TMPDIR:-/tmp}/race_oh.XXXXXX") || exit 1
trap 'rm -rf "$tmp"' EXIT
printf 'Thread.new { 1 }.join\n' >"$tmp/empty.rb"
[ $# -gt 0 ] || set -- bench/*.rb "$SPINEL_DIR/benchmark/bm_threaded_render.rb"
set -- "$tmp/empty.rb" "$@"
if [ "$(uname)" = Darwin ]; then
  timeit() { /usr/bin/time -l "$@"; }
  parse='/ real / { t = $1 } /maximum resident set size/ { m = $1 / 1048576 }'
else
  [ -x /usr/bin/time ] || { echo "overhead: needs GNU time (apt-get install time)" >&2; exit 2; }
  timeit() { /usr/bin/time -f 'TIME %e %M' "$@"; }
  parse='/^TIME / { t = $2; m = $3 / 1024 }'
fi
# median wall seconds and max RSS (MB) of n runs of a binary
measure() {
  i=0
  : >"$tmp/times"
  while [ $i -lt "$n" ]; do
    timeit env $2 "$1" >/dev/null 2>"$tmp/t" </dev/null
    awk "$parse"' END { printf "%s %.1f\n", t, m }' "$tmp/t" >>"$tmp/times"
    i=$((i + 1))
  done
  sort -n "$tmp/times" | awk -v k=$(( (n + 1) / 2 )) 'NR == k'
}
row='%-22s %10s %8s %10s %8s %10s %8s %10s %8s %10s %8s\n'
printf "$row" program plain_s MB access_s MB bridge_s MB detector_s MB all_s MB
for rb in "$@"; do
  name=$(basename "$rb" .rb)
  "$SPINEL_DIR/spinel" "$rb" -o "$tmp/$name.plain" >/dev/null 2>&1 || { echo "$name: build failed"; continue; }
  "$SPINEL_DIR/spinel" --instrument=access "$rb" -o "$tmp/$name.access" >/dev/null 2>&1 || { echo "$name: build failed"; continue; }
  bin/spinel-race --no-tsan "$rb" -o "$tmp/$name.bridge" >/dev/null 2>&1 || { echo "$name: build failed"; continue; }
  bin/spinel-race "$rb" -o "$tmp/$name.det" >/dev/null 2>&1 || { echo "$name: build failed"; continue; }
  printf "$row" "$name" $(measure "$tmp/$name.plain" X=) $(measure "$tmp/$name.access" X=) \
    $(measure "$tmp/$name.bridge" X=) $(measure "$tmp/$name.det" X=) $(measure "$tmp/$name.det" SPINEL_ACC_ALL=1)
done
