#!/bin/sh
# The command line (cli/spinel-race.rb): hunt, minimize, replay, confirm,
# predict, explore and report, each on a sample whose answer is known.
set -u
here=$(cd "$(dirname "$0")/.." && pwd)
tmp=$(mktemp -d "${TMPDIR:-/tmp}/race_cli.XXXXXX") || exit 1
trap 'rm -rf "$tmp"' EXIT
cp "$here"/test/race/account.rb "$here"/test/race/counter.rb "$here"/test/race/predicted.rb \
   "$here"/test/race/split_sync.rb "$here"/test/race/lock_order.rb "$tmp"/
cd "$tmp" || exit 1
# lock_order.rb without the Queue that keeps its threads apart: it can deadlock
sed -e 's/; turn << :done//' -e 's/turn.pop; //' lock_order.rb >deadlock.rb
R="$here/bin/spinel-race"
pass=0 fail=0
check() {   # NAME EXPECTED-EXIT PATTERN COMMAND...
  name=$1 want=$2 pat=$3; shift 3
  "$@" >out 2>&1; got=$?
  if [ "$got" = "$want" ] && grep -q -- "$pat" out; then pass=$((pass + 1))
  else fail=$((fail + 1)); echo "FAIL $name (exit $got, want $want; /$pat/)"; cat out; fi
}
check hunt 1 'overdrawn' "$R" hunt account.rb --mode=fuzz --schedules=40 --jobs=4
sched=$(ls .spinel-race/schedules/account-*.sched | head -1)
check minimize 0 'switches -> ' "$R" minimize account.rb "$sched"
check replay 1 'overdrawn' "$R" replay account.rb "${sched%.sched}.min.sched" --no-tsan
check hunt-race 66 'reports: 1 unique' "$R" hunt counter.rb --schedules=4 --jobs=4
check sarif 0 '1 report in' "$R" report --format=sarif .spinel-race/reports/counter.jsonl -o counter.sarif
check sarif-rule 0 'spinel-race/data-race' cat counter.sarif
check confirm-pair 66 'end differently' "$R" confirm account.rb --pair=account.rb:9,account.rb:10
check confirm-atom 66 'confirmed' "$R" confirm split_sync.rb --atom=split_sync.rb:11,split_sync.rb:12,split_sync.rb:12
check confirm-deadlock 66 'deadlock confirmed' "$R" confirm deadlock.rb '--deadlock=deadlock.rb:22>deadlock.rb:23,deadlock.rb:22>deadlock.rb:23'
check confirm-no-deadlock 0 'not confirmed' "$R" confirm lock_order.rb '--deadlock=lock_order.rb:22>lock_order.rb:23,lock_order.rb:22>lock_order.rb:23'
check predict 66 'predicted race between predicted.rb:16 and predicted.rb:22, confirmed' "$R" predict predicted.rb --confirm
check explore 1 'overdrawn' "$R" explore account.rb --bound=1
echo "cli-test: $pass passed, $fail failed"
[ "$fail" = 0 ]
