# Defaults and why (ROADMAP.md P2.8)

Measured with the benchmark (`tools/bench.sh -n 50`, bench/problems and
bench/variants.txt: 138 variants, 116 with a bug, 22 without) on macOS
arm64 at the pin; the JSON lines are in bench/results/2026-12-21.jsonl,
the tables from `tools/bench_table.sh`.

## The policy: random

Variants with a bug whose failure the policy brought about within the
first K seeds (the program raised, deadlocked or hung; no TSan):

| policy | K=1 | 2 | 5 | 10 | 20 | 50 | median first seed |
|---|---|---|---|---|---|---|---|
| random | 47 | 61 | 75 | 84 | 88 | 90 | 2 |
| pct | 37 | 46 | 60 | 75 | 81 | 90 | 5 |
| pos | 56 | 65 | 80 | 83 | 83 | 89 | 2 |
| surw | 50 | 61 | 72 | 88 | 89 | 90 | 2 |

`random` stays the default of `hunt`. POS finds more in the first five
seeds but stops gaining after ten; SURW catches up by ten; PCT is behind at
every budget on these problems, which are small (two to four threads, a
bug of depth one or two): the case where a uniformly random switch already
lands often. P2.6's target (POS or PCT at half of random's median) is not
met here; it is worth measuring again when the benchmark has problems with
more threads and longer runs.

24 variants are missed by every policy: the `+=` of an instance, global
or class variable, a captured local or a Struct member (the read and the
write of one statement have no switch point between them under one
worker), and `string_once` (no hook on a String's `empty?` and `<<`).
TSan reports the `+=` ones in race mode; only `string_once` and
`use_before_init` (an instance variable as a call's receiver) are missed
by both, instrumentation that P2.3 adds upstream.

## The budget: 20 schedules

Twenty schedules find 88 of random's 90 within fifty. The GitHub Action
runs 20 per program; `hunt` defaults to 100 for a local run, where a run
costs tens of milliseconds without TSan and about half a second with it.

## The engines

| engine | kind | reported (most of 3 runs) |
|---|---|---|
| tsan | race, atomicity | 75 of 103 |
| lockorder | deadlock | 3 of 13 |
| atomicity | atomicity | 8 of 20 |

No report and no failure on the 22 variants without a bug. Only `tsan`
fails a run by default (`SPINEL_RACE_FAIL_ON=race,deadlock`, confirmed
reports): `lockorder` and `atomicity` report potential bugs, which
`confirm` steers into.

`lockorder` sees an edge when the second Mutex is taken: a run that
deadlocks takes neither, so it needs a run that gets through, and with
WORK all three runs deadlocked. A hook before the lock (`sp_acc_sync`,
P2.5 upstream) lets it see the attempt. Of the 13, six are not lock-order
deadlocks (a lost wake-up, a join under a lock), found by the policies
only. `atomicity` covers one Mutex; `twostage` (two Mutexes) and
`bounded_queue` (a Queue) are out of its reach.

## The mutation score

`tools/mutate.sh -s 3` on Spinel's thread tests that call `synchronize`
with a block: 71 tests (7 left out: they need arguments or input, or
report as they are), 213 variants with one block run without its Mutex,
79 caught (37%) within three schedules under the detector. Many of the
133 missed are equivalent: the test calls `synchronize` from one thread
only (a test of the compiler's typing of the block, not of threads), so
nothing races without the lock. Telling them apart needs a run of each
test that counts the threads touching the block's data; until then the
score is a lower bound to watch for drops, not a detection rate.
