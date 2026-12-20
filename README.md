# spinel-race

A data race detector and a reproducible scheduler for programs compiled by
[Spinel](https://github.com/matz/spinel), the Ruby AOT compiler.

```
$ bin/spinel-race --run test/race/counter.rb
spinel-race: data race
  write at counter.rb:8 by Thread.new at counter.rb:17
    in the method defined at counter.rb:7
  previous write at counter.rb:8 by Thread.new at counter.rb:17
    in the method defined at counter.rb:7
  locks held: none / none
  hint: two threads run this line with nothing ordering them (an update such as
        +=, ||= or << is a read and a write); hold one Mutex around it
spinel-race summary: 1 report (1 data race)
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
library adds the policies below.

The command line runs many schedules, keeps the failing ones and makes
them small:

```
$ bin/spinel-race hunt account.rb --mode=fuzz --schedules=40 --minimize
spinel-race hunt: 40 schedules of account.rb (random, fuzz, 8 jobs) in 12.4 s
  29 ok, 11 failed (1 kind)
  FAIL exit 1: account.rb:in `<main>': overdrawn: -N (RuntimeError)
       11 schedules; first: .spinel-race/schedules/account-2.sched
minimizing .spinel-race/schedules/account-2.sched
spinel-race minimize: 12 switches -> 3 (10 runs), in .spinel-race/schedules/account-2.min.sched
  after the read at account.rb:9, switched to Thread.new at account.rb:20 [2]
  ...
$ bin/spinel-race replay account.rb .spinel-race/schedules/account-2.min.sched
```

| Command | What it does |
|---|---|
| `hunt prog.rb [--schedules=N] [--policy=P] [--jobs=J] [--mode=race\|fuzz] [--minimize]` | N schedules in parallel; failures grouped by kind, each with its first schedule; reports in `.spinel-race/reports/PROG.jsonl`. `race` runs under TSan, `fuzz` without it (the program's own failures, fast) |
| `replay prog.rb FILE` | the run a schedule file recorded |
| `minimize prog.rb FILE` | the same failure with fewer switches (delta debugging), and where they are |
| `show prog.rb FILE [--html=OUT]` | a schedule as one column per thread |
| `confirm prog.rb --pair=A,B \| --atom=R,W[,O] \| --deadlock=A1>B1,A2>B2` | steers a run into a reported race (both orders), atomicity violation or deadlock |
| `predict prog.rb [--confirm]` | races another order of the critical sections would make, from one run's trace (WCP) |
| `explore prog.rb [--bound=K]` | every schedule with at most K preemptions |
| `coverage prog.rb [--schedules=N]` | the reads-from pairs the schedules make |
| `report [--format=text\|sarif] IN.jsonl [-o OUT]` | the reports, deduplicated, as text or SARIF |

The command line is Ruby (cli/spinel-race.rb), compiled by Spinel into
build/spinel-race. `action.yml` is a GitHub Action that hunts and uploads
the reports to code scanning.

Policies (`SPINEL_SCHED=NAME:ARG`, also `hunt --policy=NAME`):

| Policy | What |
|---|---|
| `pct:SEED[:DEPTH[:STEPS]]` | few, randomly placed priority changes (PCT); STEPS defaults to the last run's |
| `pos:SEED` | random priorities, changed when a thread's pending access conflicts (POS) |
| `surw:SEED` | each thread weighted by its steps left (SURW) |
| `rff:SEED[@FILE]` | aims at reads-from pairs: `+ W R` to make, `- W R` to avoid (RFF) |
| `race:A,B[:ab\|ba]` | holds the thread at A until another reaches B (RaceFuzzer) |
| `atom:R,W[,O]` | holds a thread between its read R and write W while another writes (AtomFuzzer) |
| `deadlock:A1>B1,...` | holds each thread after its first lock of a cycle (DeadlockFuzzer) |
| `replay:@FILE`, `shrink:@FILE` | a recorded schedule (v2 file), strictly or loosely |
| `explore:@PLAN` | a prefix, then the default choice, logged for `explore` |

Engines (`SPINEL_RACE_ENGINES=tsan,lockorder,atomicity,trace`; TSan is
always on in a TSan build):

| Engine | Reports |
|---|---|
| `tsan` | data races (happens-before) |
| `lockorder` | potential deadlocks: a cycle of Mutexes taken in opposite orders (Goodlock), not gated, not ordered by fork/join |
| `atomicity` | a read and a write back in two critical sections of one lock, with another thread's write under that lock |
| `trace` | a trace of the run for `predict` |

Reports: `SPINEL_RACE_REPORT=text,jsonl:FILE`; `SPINEL_RACE_FAIL_ON=race,deadlock,atomicity,predicted,all,none,unconfirmed`
(default: confirmed races and deadlocks fail with exit 66);
`.spinel-race-suppressions` (or `SPINEL_RACE_SUPPRESSIONS`) has lines of
`KIND SITE[,SITE] REASON`; a line with no reason is an error.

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
| H3 access instrumentation | done | PR4, PR4b: ivars, globals, class variables, captured locals, Strings, attrs, Array elements (a Hash is one address), method frames |
| H4 shared bit | done | PR5: only objects reachable by another thread are checked; `SPINEL_ACC_ALL=1` checks all |
| R1 writes-receiver flag | done | PR3 |
| S1-S3 scheduler policies, replay | done | PR2 |
| S4 virtual clock | done | PR2b: `sleep` and timed waits run on a virtual clock under a policy |
| U1 `spinel --race` | done | PR6: `spinel --race`, `spin test --race --schedules=N` |
| T1-T4 bridge, reports | done | `src/` (core, engines, policies, reports) |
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

Overhead (T6, `tools/overhead.sh`, at the pin, median of 3, wall seconds / peak MB;
`bridge` is `--no-tsan`, `all` is the detector with the shared bit off; `empty` starts one thread and does nothing):

| Program | plain | `--instrument=access` | bridge | detector | all |
|---------|-------|-----------------------|--------|----------|-----|
| empty | 0.01 / 13.7 | 0.01 / 13.7 | 0.06 / 9.7 | 0.56 / 55.6 | 0.27 / 55.3 |
| bench/check_then_act.rb | 0.00 / 14.9 | 0.00 / 14.8 | 0.07 / 16.0 | 0.71 / 61.8 | 0.58 / 62.3 |
| bench/mutex_counter.rb | 0.08 / 18.9 | 0.05 / 18.9 | 0.09 / 19.2 | 0.54 / 75.0 | 0.57 / 75.4 |
| bench/own_objects.rb | 0.03 / 17.3 | 0.01 / 17.5 | 0.15 / 18.7 | 0.39 / 72.5 | 0.48 / 73.1 |
| Spinel benchmark/bm_threaded_render.rb | 0.65 / 567 | 0.70 / 549 | 0.82 / 517 | 1.63 / 1697 | 1.47 / 1762 |

The instrumentation alone costs nothing measurable, the bridge little.
The fixed cost of a run under TSan was about 2.2 s, nearly all of it TSan's
sleep at exit (`atexit_sleep_ms`), which the bridge now turns off: a run
starts and ends in about 0.3-0.5 s. After that, TSan costs about 2.5x time
and 3x memory on the render benchmark. Under a policy (one worker) the
bridge without TSan runs a schedule in tens of milliseconds, which is what
`hunt --mode=fuzz` and the steering policies use.

Benchmark (`tools/bench.sh`, 41 problems in 138 variants, 50 schedules;
docs/defaults.md): the policies make 90 of the 116 buggy variants fail
(random, median first seed 2), and with TSan and the other engines 112 of
116 are found; nothing is reported on the 22 race-free variants. Mutation
(`tools/mutate.sh`): 79 of 213 variants of Spinel's thread tests with one
`synchronize` taken out are caught, many of the rest being equivalent.

## Build

Needs clang with TSan (Apple clang on macOS, clang on Linux) and what Spinel
needs to build.

```sh
make build          # clones the fork at SPINEL_COMMIT into ./spinel and builds it
make test           # test/race/*.rb under the detector
bin/spinel-race prog.rb -o prog      # build
bin/spinel-race --run prog.rb args   # build and run
bin/spinel-race --no-tsan prog.rb    # build without TSan (policies, the other engines)
bin/spinel-race hunt prog.rb         # the command line (above)
```

To use a Spinel you built: `make test SPINEL_DIR=/path/to/spinel`.
On Linux, TSan may need `sudo sysctl vm.mmap_rnd_bits=28`.

Exit code 66 means a race was reported. `SPINEL_RACE_TSAN_TEXT=1` keeps
TSan's own report text too; `TSAN_OPTIONS` works as usual.

See docs/development.md for the pin and the test commands, and
CONTRIBUTING.md.

## License

MIT
