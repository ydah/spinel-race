#!/bin/sh
# The benchmark (DESIGN.md §8, ROADMAP.md P2.1): for each problem of
# bench/problems and each variant of it in bench/variants.txt,
#   - each policy: the first of the seeds 1..N whose schedule makes the
#     program fail (a raise, a deadlock, a hang), without TSan;
#   - the engines: the most reports of three runs under TSan with lockorder
#     and atomicity on (random:1..3). A run that deadlocks or loses an
#     update can hide what the engines need (a lock never taken, a write
#     of the value already there), so one run is not enough.
# A problem of kind none must never fail and never be reported.
# One JSON line per variant goes to OUT (default bench/results/DATE.jsonl),
# and a table per policy and engine to stdout.
#   tools/bench.sh [-n N] [-p "random pct pos surw"] [-o OUT] [problem ...]
set -u
cd "$(dirname "$0")/.." || exit 1
here=$(pwd)
n=50 policies="random pct pos surw" out=
while [ $# -gt 0 ]; do
  case $1 in
    -n) n=$2; shift 2 ;;
    -p) policies=$2; shift 2 ;;
    -o) out=$2; shift 2 ;;
    *) break ;;
  esac
done
mkdir -p bench/results
[ -n "$out" ] || out=bench/results/$(date +%Y-%m-%d).jsonl
: >"$out"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/race_bench.XXXXXX") || exit 1
trap 'rm -rf "$tmp"' EXIT
[ $# -gt 0 ] || set -- bench/problems/*.rb
# variants: "NAME [THREADS=K] [WORK=W]" per line; a problem with no line runs as written
variants() {
  name=$1
  if grep -q "^$name\( \|$\)" bench/variants.txt 2>/dev/null; then grep "^$name\( \|$\)" bench/variants.txt
  else echo "$name"; fi
}
for rb in "$@"; do
  name=$(basename "$rb" .rb)
  kind=$(sed -n 's/^# kind: //p' "$rb")
  variants "$name" | while read -r _ a b; do
    id=$name threads= work=
    for kv in $a $b; do
      case $kv in
        THREADS=*) threads=${kv#THREADS=}; id=$id-t$threads ;;
        WORK=*) work=${kv#WORK=}; id=$id-w$work ;;
      esac
    done
    src=$tmp/$id.rb
    sed -e "${threads:+s/^THREADS = .*/THREADS = $threads/}" -e "${work:+s/^WORK = .*/WORK = $work/}" "$rb" >"$src"
    if ! bin/spinel-race --no-tsan "$src" -o "$tmp/$id.sched" >"$tmp/log" 2>&1 ||
       ! bin/spinel-race "$src" -o "$tmp/$id.race" >>"$tmp/log" 2>&1; then
      echo "$id: build failed"; sed -n 1,5p "$tmp/log"; continue
    fi
    json="{\"problem\":\"$name\",\"variant\":\"$id\",\"kind\":\"$kind\",\"schedules\":$n"
    for pol in $policies; do
      first=null fails=0 s=1
      while [ $s -le "$n" ]; do
        SPINEL_SCHED=$pol:$s SPINEL_RACE_DIR=$tmp/work perl -e 'alarm 10; exec @ARGV' "$tmp/$id.sched" \
          >/dev/null 2>&1 </dev/null
        if [ $? != 0 ]; then
          fails=$((fails + 1))
          [ $first = null ] && first=$s
          [ "$kind" = none ] || break
        fi
        s=$((s + 1))
      done
      json="$json,\"$pol\":{\"first\":$first,\"fails\":$fails}"
    done
    races=0 deadlocks=0 atoms=0
    for k in 1 2 3; do
      SPINEL_SCHED=random:$k SPINEL_RACE_ENGINES=lockorder,atomicity SPINEL_RACE_FAIL_ON=none \
        perl -e 'alarm 30; exec @ARGV' "$tmp/$id.race" >/dev/null 2>"$tmp/err" </dev/null
      c=$(grep -c '^spinel-race: data race' "$tmp/err"); [ "$c" -gt $races ] && races=$c
      c=$(grep -c '^spinel-race: \(potential \)\{0,1\}deadlock' "$tmp/err"); [ "$c" -gt $deadlocks ] && deadlocks=$c
      c=$(grep -c '^spinel-race: atomicity violation' "$tmp/err"); [ "$c" -gt $atoms ] && atoms=$c
    done
    echo "$json,\"tsan\":$races,\"lockorder\":$deadlocks,\"atomicity\":$atoms}" >>"$out"
    echo "$id $kind: $(echo "$json" | sed 's/.*"schedules":[0-9]*,//') tsan $races lockorder $deadlocks atomicity $atoms"
  done
done
echo
sh tools/bench_table.sh "$out"
