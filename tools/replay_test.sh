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
