#!/bin/sh
# SPINEL_SCHED: finds a seed under which test/race/account.rb overdraws,
# then checks that the replay string it prints makes the same run five times.
set -u
cd "$(dirname "$0")/.." || exit 1
tmp=$(mktemp -d "${TMPDIR:-/tmp}/race_replay.XXXXXX") || exit 1
trap 'rm -rf "$tmp"' EXIT
(cd test/race && ../../bin/spinel-race account.rb -o "$tmp/account") >/dev/null 2>&1 ||
  { echo "replay-test: build failed"; exit 1; }
cd test/race || exit 1
replay=
for s in $(seq 1 40); do
  SPINEL_SCHED=random:$s "$tmp/account" >"$tmp/out" 2>&1
  if grep -q overdrawn "$tmp/out"; then
    replay=$(sed -n 's/^spinel: to run this schedule again: SPINEL_SCHED=//p' "$tmp/out")
    echo "replay-test: random:$s overdraws; $replay"
    break
  fi
done
[ -n "$replay" ] || { echo "replay-test: no seed in 1..40 overdraws"; exit 1; }
SPINEL_SCHED=$replay "$tmp/account" >"$tmp/first" 2>&1
grep -q overdrawn "$tmp/first" || { echo "replay-test: the replay does not overdraw"; exit 1; }
for i in 1 2 3 4 5; do
  SPINEL_SCHED=$replay "$tmp/account" >"$tmp/again" 2>&1
  cmp -s "$tmp/first" "$tmp/again" || { echo "replay-test: run $i differs"; diff "$tmp/first" "$tmp/again"; exit 1; }
done
echo "replay-test: 5 replays the same"

# replay v2 (a schedule file): a run of more than 130,000 choices, recorded
# and replayed from the file, gives the same output.
cat >"$tmp/long.rb" <<'RB'
class Box
  def initialize
    @a = 0
    @log = []
  end

  def step(i)
    @a += 1
    @log << i if @a % 9973 == 0
  end

  attr_reader :log
end
b = Box.new
m = Mutex.new
ts = 2.times.map { |t| Thread.new { 35_000.times { |i| m.synchronize { b.step(t * 100_000 + i) } } } }
ts.each(&:join)
p b.log
RB
../../bin/spinel-race --no-tsan "$tmp/long.rb" -o "$tmp/long" >/dev/null 2>&1 || { echo "replay-test: long build failed"; exit 1; }
SPINEL_SCHED=random:7 SPINEL_SCHED_LOG="$tmp/long.sched" "$tmp/long" >"$tmp/long1" 2>/dev/null
n=$(sed -n 's/^choices //p' "$tmp/long.sched")
[ "${n:-0}" -gt 130000 ] || { echo "replay-test: only ${n:-no} choices recorded"; exit 1; }
SPINEL_SCHED="replay:@$tmp/long.sched" "$tmp/long" >"$tmp/long2" 2>/dev/null ||
  { echo "replay-test: the long replay failed"; exit 1; }
cmp -s "$tmp/long1" "$tmp/long2" || { echo "replay-test: the long replay differs"; exit 1; }
echo "replay-test: $n choices in $(wc -c <"$tmp/long.sched" | tr -d ' ') bytes, replayed the same"
