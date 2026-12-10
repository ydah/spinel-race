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
library adds `pct:SEED[:DEPTH]`, a schedule with few, randomly placed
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
| T5 no false positives on Spinel's thread tests | see below | `tools/false_positives.sh` |
| T6 overhead | see below | `tools/overhead.sh` |
| T7 PCT policy | partial | `pct:SEED[:DEPTH]`: change points without per-thread priorities |
| Ractor | n/a | Spinel has no Ractor |
| Fiber | n/a | fibers of one thread never run in parallel; they share the thread's identity |

RESULTS_PLACEHOLDER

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
