#!/bin/sh
# T7: how many of the seeds 1..N make bench/check_then_act.rb build twice,
# under random:SEED and pct:SEED[:DEPTH:STEPS], and the first seed that does.
#   tools/pct_compare.sh [N] [PCTARGS]      (default 1000, ":3:16")
set -u
cd "$(dirname "$0")/.." || exit 1
n=${1:-1000} pa=${2:-:3:16}
tmp=$(mktemp -d "${TMPDIR:-/tmp}/pct_cmp.XXXXXX") || exit 1
trap 'rm -rf "$tmp"' EXIT
bin/spinel-race bench/check_then_act.rb -o "$tmp/cta" >/dev/null || exit 1
for pol in random pct; do
  hit=0 first=
  s=1
  while [ "$s" -le "$n" ]; do
    arg=$s; [ $pol = pct ] && arg=$s$pa
    out=$(SPINEL_SCHED=$pol:$arg TSAN_OPTIONS=report_bugs=0 "$tmp/cta" 2>/dev/null)
    if [ "$out" = 2 ]; then hit=$((hit + 1)); [ -n "$first" ] || first=$s; fi
    s=$((s + 1))
  done
  echo "$pol: $hit of $n seeds build twice; first seed ${first:-none}"
done
