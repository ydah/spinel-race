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
| PR4b | `access-coverage` | H3 | globals, class variables, captured locals, Strings, attrs, Array elements, method frames, alloc hook on slab and pool reuse |
| PR2b | `sched-clock` | S4, T7 | virtual clock under a policy; `choose_threads` (thread ids for a priority policy); trap hooks |
| PR5 | `shared-bit` | H4 | `shared` bit in `sp_gc_hdr`; only shared objects are checked |
| PR6 | `race-driver` | U1 | `spinel --race`, `spin test --race --schedules=N`, `docs/race.md`, `make race-test` |
| PR7 | `sync-hooks` | T5 | hooks for `#raise`/`#kill`/`abort_on_exception` delivery, pipe and socket data, a fault handler that raises, finalizer runs; sharing reads only the program's globals |

Where this repo goes around a Spinel problem instead of fixing it there:
[docs/spinel-workarounds.md](docs/spinel-workarounds.md).

`SPINEL_COMMIT` pins the tip of `sync-hooks`, which carries all of them.
`make build` checks the checkout for each hook and stops if one is missing.

| Milestone | Status | Notes |
|-----------|--------|-------|
| R0 decision | done | TSan path chosen; evidence in docs/r0.md |
| H1 event hooks | done | PR1, PR7 |
| H2 runtime sync hidden | done | not needed as a hook: the bridge ignores TSan's inferred sync (docs/r0.md) |
| H3 access instrumentation | done | PR4, PR4b: ivars, globals, class variables, captured locals, Strings, attrs, Array/Hash elements, method frames |
| H4 shared bit | done | PR5: only objects reachable by another thread are checked; `SPINEL_ACC_ALL=1` checks all |
| R1 writes-receiver flag | done | PR3 |
| S1-S3 scheduler policies, replay | done | PR2 |
| S4 virtual clock | done | PR2b: `sleep` and timed waits run on a virtual clock under a policy |
| U1 `spinel --race` | done | PR6: `spinel --race`, `spin test --race --schedules=N` |
| T1-T4 bridge, reports | done | `src/race.c` |
| T5 no false positives on Spinel's thread tests | done | 0 false of 523 on macOS and on Linux; 19 true races (below) |
| T6 overhead | done | below, `tools/overhead.sh` |
| T7 PCT policy | done | `pct:SEED[:DEPTH[:STEPS]]` with per-thread priorities (`choose_threads`) |
| Ractor | n/a | Spinel has no Ractor |
| Fiber | n/a | fibers of one thread never run in parallel; they share the thread's identity |

## Results (macOS arm64, Apple clang 21)

`make test` (the samples and the replay test) also passes in CI on Linux
(ubuntu-latest, clang); docs/r0.md lists what Linux needed. The T5 job
also runs in CI on demand (`false-positives`, workflow_dispatch).

Detection (`make test`, test/race): the racy samples (an instance variable
`+=`, `<<` to a shared Array, `||=`, a captured local, a global, two plain
writes with `SPINEL_WORKERS=1`, a check-then-act) are reported at the right
line with exit 66; the race-free ones (Mutex, Queue hand-off, join,
per-thread elements) are not.

Replay (`tools/replay_test.sh`): under `SPINEL_SCHED=random:SEED`,
test/race/account.rb overdraws for some seeds; the printed
`SPINEL_SCHED=replay:...` gives the same overdraft and output every run.
Under a policy, `sleep` and timed waits use a virtual clock (S4): of 1599
runs of Spinel's tests under `random:1..3`, run twice each, 10 differed
between the two runs, all waiting on a socket, a pipe or a blocking C call
(52 before the virtual clock).

Schedules (T7, `tools/pct_compare.sh 1000`, bench/check_then_act.rb, seeds
that make the check-then-act build twice):

| Policy | seeds of 1000 | first seed |
|--------|---------------|------------|
| `random:SEED` | 330 | 2 |
| `pct:SEED:3:16` | 184 | 3 |
| `pct:SEED:2:16` | 121 | 2 |

False positives (T5, `tools/false_positives.sh`, the 539 tests in
test/race/existing.txt, at the pin on matz/spinel 08c8b1274): 523 ran
(16 use no Thread, so there is nothing to check), 18 reported on macOS
and 18 on Linux CI (run 49019908981); which polling races show up
varies from run to run.
All 19 are true races in the tests: a flag polled with no sync
(`until stop`, `Thread.pass until $go`, `break if $stop`), or two threads
ordered by `sleep` alone (docs/spinel-workarounds.md W4). One test prints
other output: backtrace_locations_raise_frame expects a release build's
backtrace, and `--race` builds with `-g` (as `spinel -g` does).
trap_single_worker_running_main and trap_single_worker_sibling_pass
expect a raise out of a trap proc within 2 s; a slower build misses it
sometimes (`spinel -g` of matz/spinel too: 1 in 10 under load).

The earlier false positives and what fixed them: per-element Array access
(PR4b), alloc hooks on slot reuse (PR4b), `Signal.trap` procs (PR4b),
`abort_on_exception` and `#raise` delivery, data through a pipe,
finalizers run by two threads one after the other (PR7).

Overhead (T6, `tools/overhead.sh`, at the earlier pin `7d05e0575`, median of 3, wall seconds / peak MB;
`all` is the detector with the shared bit off):

| Program | plain | `--instrument=access` | detector | all |
|---------|-------|-----------------------|----------|-----|
| bench/check_then_act.rb | 0.00 / 14.9 | 0.00 / 14.9 | 1.88 / 60.9 | 1.40 / 61.2 |
| bench/mutex_counter.rb | 0.02 / 19.0 | 0.03 / 19.0 | 2.44 / 75.2 | 2.45 / 74.5 |
| bench/own_objects.rb | 0.00 / 17.5 | 0.00 / 17.5 | 2.21 / 72.4 | 2.22 / 72.6 |
| Spinel benchmark/bm_threaded_render.rb | 0.33 / 449 | 0.33 / 522 | 3.10 / 1834 | 3.05 / 1608 |

The instrumentation alone costs nothing measurable. The detector costs
about 2 s of TSan start-up, then about 10x time and 4x memory. The
shared bit does not change these numbers: the time is TSan's own.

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
