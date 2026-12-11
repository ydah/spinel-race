# Spinel workarounds

Each place where this repo goes around a problem that Spinel itself should
fix. Add an entry here whenever a new one is added, and remove the
workaround when the entry is fixed upstream.

Commits: `c37cf0644` is the matz/spinel master these branches start from;
`a93b3ad66` is the fork's `instrument-access` (the pin in `SPINEL_COMMIT`);
`9c5bbbc5e` is a later matz/spinel checkout.

## W1. Compiler SIGSEGV on `@x ||= { ... }` read through `[]` in a thread block

- Seen at: `c37cf0644` (fork branches on it), `9c5bbbc5e`; checked again on
  the fork's `shared-bit` (`1852c8a8a`): exit 139.
- Symptom: `spinel -c` crashes; no output, no flags needed.

  ```ruby
  class Config
    def settings
      @settings ||= { "mode" => "fast" }
    end
  end
  cfg = Config.new
  t = Thread.new { cfg.settings["mode"] }
  t.join
  ```

  ```
  spinel -c v2.rb -o v2.c; echo $?    # 139
  ```

- What this repo does: `test/race/cache_or_assign.rb` uses a String
  (`@mode ||= "fast"`) instead of a Hash read with `[]`.
- What should change in Spinel: the crash is in codegen; the backtrace runs
  `emit_or_take_back` -> `emit_op_hash_aref` -> ... -> `emit_object_call`
  (`src/codegen_call_*.c`).
- Status: open.

## W2. Linux: the runtime's libc accesses reported as races

- Seen at: `c37cf0644`, Linux CI only (ubuntu-latest, clang): CI run
  48569302518 and the runs up to `181bc58`. Not reproducible on macOS,
  where the interceptors do not see these accesses, so it is not rechecked
  locally, and CI runs with the suppressions on.
- Symptom: reports inside `memcpy` of a fiber switch and in TLS set-up of
  the runtime. Reproducer: `make test` on Linux with
  `__tsan_default_suppressions` in `src/race.c` returning "".
- What this repo does: `__tsan_default_suppressions` suppresses
  `race:sp_`, `race:memcpy`, `race:memmove`, `race:memset`,
  `race:__tsan_tls_initialization` (`src/race.c`).
- What should change in Spinel: the fiber switch copies (`lib/sp_fiber.c`)
  and worker TLS set-up happen under the scheduler's lock but TSan sees no
  order for them; annotating them (`__tsan_acquire`/`__tsan_release`
  behind `SP_EVENT_HOOKS`) would remove the need.
- Status: open.

## W3. Linux: a runtime lock taken on one fiber is released on another

- Seen at: `c37cf0644`, Linux CI only (run 48569302518); same note as W2.
- Symptom: TSan reports "unlock of an unlocked mutex" / mutex misuse: a
  runtime lock taken while one Ruby thread's fiber runs is released after a
  switch, on another fiber. Reproducer: `make test` on Linux without
  `report_mutex_bugs=0` in `__tsan_default_options`.
- What this repo does: `report_mutex_bugs=0` (`src/race.c`).
- What should change in Spinel: the lock hand-off across a switch in
  `lib/sp_sched.c` (the switch path keeps the run-queue lock across
  `sp_fiber_switch`).
- Status: open.

## W4. Races in Spinel's own threaded tests

- Seen at: `c37cf0644`; checked on `1852c8a8a`.
- Symptom: three tests poll a flag Array or local written by another thread
  with no synchronization. They pass, but they are data races:

  ```
  SPINEL_DIR=../spinel-race-core sh tools/false_positives.sh \
    $SPINEL_DIR/test/sched_busy_threads_all_start.rb \
    $SPINEL_DIR/test/sched_busy_worker_still_takes_turns.rb \
    $SPINEL_DIR/test/symbol_pool_grows_thread.rb
  # 3 run, 3 reported
  ```

  For example `sched_busy_threads_all_start.rb`: line 19 reads `stop` in the
  spinners, line 26 writes it on main.
- What this repo does: README's T5 table lists them as true races and the
  zero false-positive count excludes them.
- What should change in Spinel: these tests (in `test/`) could use a Queue
  or a Mutex for the flag; they test the scheduler's busy-loop behaviour,
  so the race may be intended.
- Status: open (not reported upstream).

## Fixed on fork branches

These were found as missing pieces of Spinel and are fixed on the fork's
branches (one per planned pull request), not worked around here:

| Problem | Branch |
|---------|--------|
| no runtime event hooks for thread start/join, Mutex, Queue, CV, Fiber switch | `event-hooks` |
| no reproducible scheduling | `sched-policy` |
| builtin rows do not say whether they write their receiver | `writes-recv-flag` |
| no access instrumentation | `instrument-access` |
| Array accesses per object (threads writing different elements reported); no alloc hook on slab payloads and pool slot reuse; no hook when a `Signal.trap` proc runs; globals, class variables, captured locals, Strings, attrs not instrumented | `access-coverage` |
| `sleep` and timed waits on the real clock under a policy; a policy could not tell threads apart (PCT priorities) | `sched-clock` |
| every object checked, even ones no other thread can reach | `shared-bit` |
| no `spinel --race` / `spin test --race` | `race-driver` |
