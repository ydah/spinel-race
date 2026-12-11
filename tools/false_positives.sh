#!/bin/sh
# T5: runs spinel's own threaded tests under the detector. Those tests are
# race-free by intent, so every report is a false positive (or a real race
# in a test). Prints one line per test that reports, then a count.
#   tools/false_positives.sh [test.rb ...]   (default: test/race/existing.txt,
#   paths in SPINEL_DIR: its tests that use threads)
set -u
cd "$(dirname "$0")/.." || exit 1
here=$(pwd)
: "${SPINEL_DIR:=$here/spinel}"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/race_fp.XXXXXX") || exit 1
trap 'rm -rf "$tmp"' EXIT
[ $# -gt 0 ] || set -- $(sed "s|^|$SPINEL_DIR/|" test/race/existing.txt)
ran=0 reported=0 skipped=0 differ=0
for rb in "$@"; do
  name=$(basename "$rb" .rb)
  if [ -f "$rb.args" ] || [ -f "$rb.stdin" ] || [ -f "$rb.opt" ] || [ ! -f "$rb.expected" ]; then
    skipped=$((skipped + 1)); continue
  fi
  # from the directory above the test, as spinel's own harness runs it
  root=$(dirname "$(dirname "$rb")") rel=$(basename "$(dirname "$rb")")/$name.rb
  if ! (cd "$root" && "$here/bin/spinel-race" "$rel" -o "$tmp/$name") >/dev/null 2>&1; then skipped=$((skipped + 1)); continue; fi
  (cd "$root" && perl -e 'alarm 60; exec @ARGV' "$tmp/$name") >"$tmp/out" 2>"$tmp/err" </dev/null
  ran=$((ran + 1))
  if grep -q '^spinel-race:' "$tmp/err"; then
    reported=$((reported + 1))
    echo "REPORT $rb: $(grep -c '^spinel-race:' "$tmp/err")"
    sed -n '/^spinel-race:/,/^  previous/p' "$tmp/err" | head -3
  fi
  cmp -s "$tmp/out" "$rb.expected" || { differ=$((differ + 1)); echo "OUTPUT $rb differs"; }
  rm -f "$tmp/$name"
done
echo "false-positives: $ran run, $reported reported, $differ output differs, $skipped skipped"
