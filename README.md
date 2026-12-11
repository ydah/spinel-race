# spinel-race

A data race detector and a reproducible scheduler for programs compiled by
[Spinel](https://github.com/matz/spinel), the Ruby AOT compiler.

```
$ bin/spinel-race --run test/race/counter.rb
spinel-race: data race
  write at counter.rb:8 by Thread.new at counter.rb:17
  previous write at counter.rb:8 by Thread.new at counter.rb:17
  hint: two threads run this line with nothing ordering them (an update such as
        +=, ||= or << is a read and a write); hold one Mutex around it
true
$ echo $?
66
```

It reports in Ruby terms: the two accesses' lines and the `Thread.new` that
made each thread. It uses ThreadSanitizer (TSan) for the analysis and
Spinel's event and access hooks for what TSan cannot see by itself
(docs/design.md, docs/r0.md).

A program that fails only under some thread schedules can be run under one
chosen schedule, and run under it again:

```
$ SPINEL_SCHED=random:10 ./account
spinel: SPINEL_SCHED=random:10: 1 worker, switching at synchronization points
...
  to run this schedule again: SPINEL_SCHED=replay:1011...
$ SPINEL_SCHED=replay:1011... ./account     # the same interleaving, every time
```

`SPINEL_SCHED` is Spinel's own (`random:SEED`, `replay:STRING`); this
library adds `pct:SEED[:DEPTH[:STEPS]]`, a schedule with few, randomly placed
switches.

## Status

The hooks this needs are **not in matz/spinel yet**. They are on branches of
the fork [ydah/spinel](https://github.com/ydah/spinel), one branch per
proposed upstream pull request, each on top of the one before:

| PR | Branch | Milestones | What |
|----|--------|------------|------|
| PR1 | `event-hooks` | H1, H2 | runtime event hooks (`lib/sp_event.h`, `make event-hooks-archive`), tracer demo |
| PR2 | `sched-policy` | S1, S2, S3 | `SPINEL_SCHED` policies, switch points, replay |
| PR3 | `writes-recv-flag` | R1 | `BOPF_WRITES_RECV` on builtin rows that change their receiver |
| PR4 | `instrument-access` | H3 | `--instrument=access`, `lib/sp_access.h`, counting demo |

Where this repo goes around a Spinel problem instead of fixing it there:
[docs/spinel-workarounds.md](docs/spinel-workarounds.md).

`SPINEL_COMMIT` pins the tip of `instrument-access`, which carries all four.
`make build` checks the checkout for each hook and stops if one is missing.

| Milestone | Status | Notes |
|-----------|--------|-------|
| R0 decision | done | TSan path chosen; evidence in docs/r0.md |
| H1 event hooks | done | PR1 |
| H2 runtime sync hidden | done | not needed as a hook: the bridge ignores TSan's inferred sync (docs/r0.md) |
| H3 access instrumentation | partial | instance variables and Array/Hash builtin calls; not globals, class variables, captured locals, Strings (docs/design.md) |
| H4 shared bit | not done | every access is checked; overhead numbers below are without it |
| R1 writes-receiver flag | done | PR3 |
| S1-S3 scheduler policies, replay | done | PR2 |
| S4 virtual clock | not done | `sleep` and IO waits are not replayed |
| U1 `spinel --race` | not done | `bin/spinel-race` here plays its part |
| T1-T4 bridge, reports | done | `src/race.c` |
| T5 no false positives on Spinel's thread tests | partial | 3 true, 8 false of 517 (below); `tools/false_positives.sh` |
| T6 overhead | see below | `tools/overhead.sh` |
| T7 PCT policy | partial | `pct:SEED[:DEPTH[:STEPS]]`: change points without per-thread priorities |
| Ractor | n/a | Spinel has no Ractor |
| Fiber | n/a | fibers of one thread never run in parallel; they share the thread's identity |

## Results (macOS arm64, Apple clang 21)

`make test` (the samples and the replay test) also passes in CI on Linux
(ubuntu-latest, clang); docs/r0.md lists what Linux needed. The T5 and T6
numbers below are from macOS.

Detection (`make test`, test/race): the five racy samples (an instance
variable `+=`, `<<` to a shared Array, `||=`, two plain writes with
`SPINEL_WORKERS=1`, and a check-then-act) are reported at the right line
with exit 66; the three race-free ones (Mutex, Queue hand-off, join) are not.

Replay (`tools/replay_test.sh`): under `SPINEL_SCHED=random:SEED`,
test/race/account.rb overdraws for 14 of the seeds 1-40. The printed
`SPINEL_SCHED=replay:...` gave the same overdraft and the same output in 10
of 10 runs. `pct:SEED:3:16` overdraws for 7 of 40 seeds; with the default
`STEPS` of 64 (too many for this short program) for none.

False positives (T5, `tools/false_positives.sh`): 517 of Spinel's threaded
tests ran under the detector; 11 reported:

| Tests | Cause | Kind |
|-------|-------|------|
| sched_busy_threads_all_start, sched_busy_worker_still_takes_turns, symbol_pool_grows_thread | a flag Array written by a thread and polled by main with no sync | true races (benign by intent) |
| thread_concurrent_alloc, thread_block_params_typed, io_select_set_parks_thread, format_io_opt_edge, io_waiters_leave_out_of_order | threads write different elements of one Array | false positive: Array accesses are per object |
| pool_recycle_parallel_sweep, gc_alloc_front_threads | an object's slot reused by another thread on a path with no alloc hook | false positive: missing hook |
| trap_before_first_thread | a `Signal.trap` handler runs on an internal thread; signal delivery has no hook | false positive: missing hook |

Six more tests print other output under TSan (stack overflow and fork
tests); none of them reports a race.

Overhead (T6, `tools/overhead.sh`, median of 3, wall seconds / peak MB):

| Program | plain | `--instrument=access` (no tool) | detector |
|---------|-------|------------------------|----------|
| bench/mutex_counter.rb | 0.04 s / 18.9 | 0.09 s / 18.9 | 2.32 s / 70.1 |
| bench/own_objects.rb | 0.09 s / 17.4 | 0.07 s / 17.5 | 2.27 s / 63.7 |
| Spinel benchmark/bm_threaded_render.rb | 0.60 s / 511 | 0.55 s / 491 | 46.1 s / 1367 |

The instrumentation alone costs little; TSan costs 25-77x time and 3-4x
memory. Without H4 (the shared bit) every instance variable access goes to
TSan, also on objects only one thread sees.

## Build

Needs clang with TSan (Apple clang on macOS, clang on Linux) and what Spinel
needs to build.

```sh
make build          # clones the fork at SPINEL_COMMIT into ./spinel and builds it
make test           # test/race/*.rb under the detector
bin/spinel-race prog.rb -o prog      # build
bin/spinel-race --run prog.rb args   # build and run
```

To use a Spinel you built: `make test SPINEL_DIR=/path/to/spinel`.
On Linux, TSan may need `sudo sysctl vm.mmap_rnd_bits=28`.

Exit code 66 means a race was reported. `SPINEL_RACE_TSAN_TEXT=1` keeps
TSan's own report text too; `TSAN_OPTIONS` works as usual.

See docs/development.md for the pin and the test commands, and
CONTRIBUTING.md.

## License

MIT
