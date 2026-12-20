#!/bin/sh
# Mutation (DESIGN.md §8, ROADMAP.md P2.2): from each of Spinel's thread
# tests that use Mutex#synchronize, variants with one synchronize block
# run without the lock (`m.synchronize { ... }` -> `__nosync { ... }`).
# A variant is caught when, within S schedules (random:1..S) under the
# detector, it is reported or its output differs from the test's expected
# output. Tests that report or differ as they are are left out.
#   tools/mutate.sh [-s S] [test.rb ...]   (default: the tests of
#   test/race/existing.txt that call synchronize with a block)
set -u
cd "$(dirname "$0")/.." || exit 1
here=$(pwd)
: "${SPINEL_DIR:=$here/spinel}"
s=3
if [ "${1:-}" = -s ]; then s=$2; shift 2; fi
tmp=$(mktemp -d "${TMPDIR:-/tmp}/race_mut.XXXXXX") || exit 1
trap 'rm -rf "$tmp"' EXIT
[ $# -gt 0 ] || set -- $(cd "$SPINEL_DIR" && grep -l '\.synchronize *\({\|do\)' $(cat "$here/test/race/existing.txt") |
  sed "s|^|$SPINEL_DIR/|")
# run DIR REL BIN: 0 when the run is clean under every schedule
clean() {
  k=1
  while [ $k -le "$s" ]; do
    (cd "$1" && SPINEL_SCHED=random:$k perl -e 'alarm 30; exec @ARGV' "$3") >"$tmp/out" 2>"$tmp/err" </dev/null
    grep -q '^spinel-race:' "$tmp/err" && return 1
    cmp -s "$tmp/out" "$4" || return 1
    k=$((k + 1))
  done
  return 0
}
tests=0 mutants=0 caught=0 skipped=0
for rb in "$@"; do
  [ -f "$rb.expected" ] && [ ! -f "$rb.args" ] && [ ! -f "$rb.stdin" ] || { skipped=$((skipped + 1)); continue; }
  name=$(basename "$rb" .rb) dir=$(dirname "$rb") root=$(dirname "$(dirname "$rb")")
  rel=$(basename "$dir")
  (cd "$root" && "$here/bin/spinel-race" "$rel/$name.rb" -o "$tmp/base") >/dev/null 2>&1 &&
    clean "$root" "" "$tmp/base" "$rb.expected" || { skipped=$((skipped + 1)); continue; }
  tests=$((tests + 1))
  nsites=$(ruby -e 'print File.read(ARGV[0]).lines.reject { |l| l =~ /^\s*#/ }.join.scan(/\.synchronize(?=\s*(\{|do\b))/).size' "$rb")
  i=0
  while [ $i -lt "$nsites" ]; do
    m=$rel/__mut_${name}_$i.rb
    ruby -e '
      k = Integer(ARGV[1]); n = -1
      src = File.read(ARGV[0]).lines.map do |l|
        next l if l =~ /^\s*#/
        l.gsub(/(?:@{0,2}|\$)[\w:]+(?:\.\w+)*\.synchronize(?=\s*(\{|do\b))/) { |x| (n += 1) == k ? "__nosync" : x }
      end
      src[0] = "def __nosync = yield; " + src[0]
      File.write(ARGV[2], src.join)' "$rb" "$i" "$root/$m"
    mutants=$((mutants + 1))
    if (cd "$root" && "$here/bin/spinel-race" "$m" -o "$tmp/mut") >/dev/null 2>&1; then
      if clean "$root" "" "$tmp/mut" "$rb.expected"; then echo "missed $name #$i"
      else caught=$((caught + 1)); fi
    else
      echo "build failed $name #$i"
    fi
    rm -f "$root/$m"
    i=$((i + 1))
  done
done
echo "mutation: $tests tests, $mutants mutants, $caught caught, $skipped tests skipped"
