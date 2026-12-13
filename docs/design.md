# Design

spinel-race checks a Spinel program for data races with ThreadSanitizer
(TSan). R0 (docs/r0.md) chose TSan over an own detector.

## Pieces

| Piece | Where | What |
|-------|-------|------|
| Event hooks (H1, H2) | Spinel `lib/sp_event.h`, built with `-DSP_EVENT_HOOKS` into `libspinel_rt_mt_ev.a` | thread create/switch/begin/end/join, Mutex, Queue, ConditionVariable, allocation |
| Access hooks (H3, R1) | Spinel `--instrument=access`, `lib/sp_access.h` | `sp_acc_read` / `sp_acc_write` before instance variable accesses and before builtin calls on Arrays and Hashes (`BOPF_WRITES_RECV` tells a write) |
| Scheduling policies (S1-S3) | Spinel `SPINEL_SCHED=NAME[:ARG]` | one worker, switch points, recorded choices, `replay:STRING` |
| Bridge | `src/race.c` | defines the hooks and forwards them to TSan; prints the Ruby report; adds the `pct` policy |
| Driver | `bin/spinel-race` | compiles with `--instrument=access`, links the bridge, the hooks runtime and TSan |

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
  missed; none is reported falsely.
- Not instrumented: local variables captured by blocks, globals, class
  variables, Struct members and `attr_accessor` methods. Races on those are
  missed.
- Array and Hash accesses are per object: two threads writing different
  elements of one Array are reported.
- `||=` and `&&=` count as a write only when the slot changed; a hoisted one
  in value position may miss its write.
- Fibers inside one Ruby thread share its TSan identity (they never run in
  parallel).
- Ractor is not supported by Spinel, so there is nothing to check.
- A finished thread's TSan fiber is kept, not destroyed (one per thread).
- The runtime's own memory accesses are ignored: a Ruby thread runs with
  `__tsan_ignore_thread_begin` on, and only the program's access calls turn
  it off. A report TSan still makes with no program access in it (inside a
  signal handler, where TSan checks again) is left out and does not fail
  the run.
