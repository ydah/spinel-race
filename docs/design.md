# Design

spinel-race checks a Spinel program for data races with ThreadSanitizer
(TSan). R0 (docs/r0.md) chose TSan over an own detector.

DESIGN.md (at the top) is the full design; this page is the short form.

## Pieces

| Piece | Where | What |
|-------|-------|------|
| Event hooks (H1, H2) | Spinel `lib/sp_event.h`, built with `-DSP_EVENT_HOOKS` into `libspinel_rt_mt_ev.a` | thread create/switch/begin/end/join, Mutex, Queue, ConditionVariable, allocation, I/O, interrupts |
| Access hooks (H3, R1) | Spinel `--instrument=access`, `lib/sp_access.h` | `sp_acc_read` / `sp_acc_write` before instance variable, global, class variable, captured local and attr accesses, and before builtin calls on Arrays (per element), Strings and Hashes (`BOPF_WRITES_RECV` tells a write) |
| Scheduling policies (S1-S3) | Spinel `SPINEL_SCHED=NAME[:ARG]` | one worker, switch points, recorded choices, `replay:STRING` |
| Observation core | `src/core/` | the hooks, one context per Ruby thread, sites, pending operations, allocation sites, reads-from coverage |
| Engines | `src/engine/` | `tsan.c` (data races), `lockorder.c` (deadlocks), `atomicity.c`, `trace.c` (for `tools/predict`) |
| Policies | `src/sched/` | replay v2, shrink, pct, pos, surw, rff, race, atom, deadlock, explore |
| Reports | `src/report/` | one model; text, JSON Lines, fingerprints, suppressions |
| Bridges | `build/race.o` (`src/race.c` + all, TSan), `build/sched.o` (`src/sched.c` + all but TSan) | |
| Driver, command line | `bin/spinel-race`, `cli/spinel-race.rb` | build, hunt, replay, minimize, confirm, predict, explore, show, coverage, report |

## How the bridge maps Ruby to TSan

- One TSan fiber per Ruby thread. A worker that switches threads switches
  fibers without synchronization.
- Every context ignores the synchronization TSan would infer from the
  runtime's locks and atomics. Happens-before comes only from Ruby events:
  Thread.new (create to begin), Thread#join and #value (end to join), Mutex
  (unlock to lock), Queue (push to pop), ConditionVariable (signal to wait).
- Each access passes its site number as its PC. The report callback turns
  it back into `file:line` through the program's `sp_acc_sites` table.
- A reused heap slot is new memory to TSan (`AnnotateNewMemory`).

## Limits

- Queue synchronization is per queue, not per element: a pop is ordered
  after every earlier push to that queue. A race through a Queue can be
  missed; none is reported falsely. `SPINEL_RACE_QUEUE=element` orders a
  pop after its own element's push, with a runtime that has the
  queue-clear hook.
- Not instrumented: calls whose receiver is an expression (an instance
  variable as a receiver too), String predicates such as `empty?`, stores
  inside an expression. Races on those are missed (docs/defaults.md).
- A Hash is one address: two threads writing different keys of one Hash
  are reported. Array elements are per element.
- `||=` and `&&=` count as a write only when the slot changed; a hoisted one
  in value position may miss its write.
- Fibers inside one Ruby thread share its TSan identity (they never run in
  parallel).
- Ractor is not supported by Spinel, so there is nothing to check.
- A finished thread's TSan fiber is kept, not destroyed (one per thread).
- Races TSan sees inside the runtime itself are suppressed (`sp_*`, `mem*`);
  a race between a program access and a runtime memcpy is suppressed too.
