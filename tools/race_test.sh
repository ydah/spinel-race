#!/bin/sh
# Runs each test/race/*.rb under the detector and checks what it reports.
# X.race lists the exit code and the Ruby places of the accesses the reports
# name, sorted: a data race's as FILE:LINE, another report's step as
# "VERB FILE:LINE" ("takes a Mutex d.rb:9"). X.env, when present, holds
# environment settings for the run; X.build, the options of bin/spinel-race
# (--no-tsan).
#   tools/race_test.sh [test/race/X.rb ...]
set -u
cd "$(dirname "$0")/.." || exit 1
tmp=$(mktemp -d "${TMPDIR:-/tmp}/race_test.XXXXXX") || exit 1
trap 'rm -rf "$tmp"' EXIT
[ $# -gt 0 ] || set -- test/race/*.rb
pass=0 fail=0
for rb in "$@"; do
  name=$(basename "$rb" .rb)
  dir=$(dirname "$rb")
  bopts=$(cat "$dir/$name.build" 2>/dev/null || true)
  if ! (cd "$dir" && ../../bin/spinel-race $bopts "$name.rb" -o "$tmp/$name") >"$tmp/$name.build" 2>&1; then
    echo "FAIL $rb (build)"; tail -5 "$tmp/$name.build"; fail=$((fail + 1)); continue
  fi
  envs=$(cat "$dir/$name.env" 2>/dev/null || true)
  (cd "$dir" && env $envs perl -e 'alarm 60; exec @ARGV' "$tmp/$name") >"$tmp/$name.out" 2>"$tmp/$name.err" </dev/null
  code=$?
  { echo "exit $code"
    { sed -En 's/^  (previous )?(read|write) at ([^ ]*) by .*/\3/p' "$tmp/$name.err"
      sed -En '/^  (previous )?(read|write) at /d; s/^  ([a-z][A-Za-z ]*[a-z]) at ([^ ]*) by .*/\1 \2/p' "$tmp/$name.err"
    } | sort -u
  } >"$tmp/$name.race"
  if cmp -s "$tmp/$name.race" "$dir/$name.race"; then
    pass=$((pass + 1))
  else
    echo "FAIL $rb"; diff "$dir/$name.race" "$tmp/$name.race"; cat "$tmp/$name.err" | head -20
    fail=$((fail + 1))
  fi
done
echo "race-test: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
