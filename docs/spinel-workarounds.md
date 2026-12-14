# Spinel workarounds

Each place where this repo goes around a problem that Spinel itself should
fix. Add an entry here whenever a new one is added, and remove the
workaround when the entry is fixed upstream.

Commits: `08c8b1274` is the matz/spinel master (PR #14755) merged into
every fork branch; `09f2bb05a` is the fork's `sync-hooks` after that
merge, and `891b9d502` is its tip now (the pin in `SPINEL_COMMIT`). Before that the branches started from
`c37cf0644` and the pin was `7d05e0575`; `9c5bbbc5e` is a later matz/spinel
checkout.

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

- What this repo did: `test/race/cache_or_assign.rb` used a String
  (`@mode ||= "fast"`) instead of a Hash read with `[]`.
- What should change in Spinel: the crash is in codegen; the backtrace runs
  `emit_or_take_back` -> `emit_op_hash_aref` -> ... -> `emit_object_call`
  (`src/codegen_call_*.c`).
- Status: fixed upstream in 574782ae8c (PR #14689); workaround removed in
  de5b4df (the sample is the Hash form again; the pin has the
  fix).

## W2. Linux: the runtime's libc accesses reported as races

- Seen at: `c37cf0644`, Linux CI only (ubuntu-latest, clang): CI run
  48569302518 and the runs up to `181bc58`. Not reproducible on macOS,
  where the interceptors do not see these accesses, so it is not rechecked
  locally, and CI runs with the suppressions on.
- Symptom: reports inside `memcpy` of a fiber switch and in TLS set-up of
  the runtime. Reproducer: `make test` on Linux with
  `__tsan_default_suppressions` in `src/race.c` returning "".
- What this repo did: `__tsan_default_suppressions` suppressed
  `race:sp_`, `race:memcpy`, `race:memmove`, `race:memset`,
  `race:__tsan_tls_initialization` (`src/race.c`).
- What should change in Spinel: the fiber switch copies (`lib/sp_fiber.c`)
  and worker TLS set-up happen under the scheduler's lock but TSan sees no
  order for them; annotating them (`__tsan_acquire`/`__tsan_release`
  behind `SP_EVENT_HOOKS`) would remove the need.
- Status: open. Since 1c54c33 and 73fce00 the runtime runs with
  `__tsan_ignore_thread_begin` on, and `make test` passes on Linux with no
  suppressions, but TSan turns checking back on inside a signal handler, and
  the stack overflow handler leaves by a longjmp. Checked at `09f2bb05a` on
  Linux (aarch64 container): without the suppressions
  `test/thread_stack_overflow_rescued.rb` of Spinel reports races in
  `sigemptyset` (`sp_fiber_fault_handler`) and `memcpy`
  (`sp_fiber_restore_roots`) and exits 66; on Linux CI (x86_64) printing
  them ran past the 60 s limit (run 48932140240). The removal (ebe0b53) was
  reverted in a2f753f. The `memcpy` one came from the ignore TSan drops for
  the handler; `sp_hook_signal_escape` now sets it again.
  Not needed any more: workaround removed in the drop-suppressions change
  (quality log Q5). The `sigemptyset` report is left out by the report
  callback, and since Q2 a report left out no longer fails the run on Linux.
  Linux CI T5 with no suppressions (run 49100542121) matches the run with
  them: 523 run, 18 reported (W4), 1 output differs (`-g`).

## W3. Linux: a runtime lock taken on one fiber is released on another

- Seen at: `c37cf0644`, Linux CI only (run 48569302518); checked again at
  `09f2bb05a` on Linux (aarch64 container): with `report_mutex_bugs=1`,
  4 of 11 race tests fail (elements_ok, join_ok, mutex_ok,
  queue_handoff). Not seen on macOS.
- Symptom: TSan reports "unlock of an unlocked mutex" / mutex misuse: a
  runtime lock taken while one Ruby thread's fiber runs is released after a
  switch, on another fiber. Reproducer: `make test` on Linux without
  `report_mutex_bugs=0` in `__tsan_default_options`.
- What this repo does: `report_mutex_bugs=0` (`src/race.c`).
- What should change in Spinel: the lock hand-off across a switch in
  `lib/sp_sched.c` (the switch path keeps the run-queue lock across
  `sp_fiber_switch`).
- Status: open. Since the bridge defines `__tsan::OnFinalize` on Linux
  (quality log Q2), these reports are left out like other runtime ones
  and no longer fail a run: `make test` passes on Linux with
  `report_mutex_bugs=1`. The option stays, so TSan does not do the work.

## W4. Races in Spinel's own threaded tests

- Seen at: `c37cf0644`; checked on `7d05e0575` and `09f2bb05a`.
- Symptom: 19 tests poll a flag written by another thread with no
  synchronization (`until stop`, `Thread.pass until $go`,
  `break if $stop`), or order two threads by `sleep` alone. They pass, but
  they are data races:

  ```
  SPINEL_DIR=../spinel-race-core sh tools/false_positives.sh \
    $SPINEL_DIR/test/sched_busy_threads_all_start.rb   # 1 run, 1 reported
  ```

  The 19: fiber_kill_self, int_walks_chunked_polls,
  io_nonblock_toggle_beside_write_nonblock, iter_chunked_polls,
  loop_chunked_polls, range_each_chunked_polls,
  sched_busy_threads_all_start, sched_busy_worker_still_takes_turns,
  sched_workers_one_io_while_queue_busy,
  sched_workers_one_main_runs_threads, slow_pass_safepoint,
  symbol_pool_grows_thread, thread_io_beside_busy_threads,
  thread_park_keeps_returned_string,
  thread_pass_child_of_blocked_helper(_at_cap), thread_preempt_after_io_wake,
  thread_stop_wakeup, thread_wake_preempt. For example
  `sched_busy_threads_all_start.rb`: line 19 reads `stop` in the spinners,
  line 26 writes it on main.
- What this repo does: README's T5 table lists them as true races; the
  false-positive count excludes them.
- What should change in Spinel: these tests (in `test/`) could use a Queue
  or a Mutex for the flag; they test the scheduler's busy-loop behaviour,
  so the race may be intended.
- Status: open (not reported upstream).

## W5. TSan takes SIGSEGV before Spinel's stack overflow handler

- Seen at: `7d05e0575`, `09f2bb05a` (macOS arm64).
- Symptom: under the detector a stack overflow kills the program
  ("ThreadSanitizer: stack-overflow ... ABORTING", exit 66) where Spinel
  raises SystemStackError. Spinel installs its SIGSEGV/SIGBUS handler only
  where no SA_SIGINFO handler is installed yet, and TSan's is.

  ```
  TSAN_OPTIONS=handle_segv=1 ./prog    # prog: bin/spinel-race of test/thread_stack_overflow_rescued.rb
  # ThreadSanitizer:DEADLYSIGNAL ... stack-overflow, exit 66
  ```

- What this repo does: `handle_segv=0:handle_sigbus=0` in
  `__tsan_default_options` (`src/race.c`), so Spinel's handler is the one.
- What should change in Spinel: nothing needed for the detector; a way to
  make the runtime's handler take over (or chain to the one it finds)
  would make the option unnecessary.
- Status: open.

## W6. A fork child restarts the scheduler's threads

- Seen at: `7d05e0575`, `09f2bb05a` (macOS arm64).
- Symptom: TSan stops a forked child that starts threads: "starting new
  threads after multi-threaded fork is not supported. Dying". Spinel's
  child of `fork` starts its workers and monitor again.

  ```
  TSAN_OPTIONS=die_after_fork=1 ./prog # prog: bin/spinel-race of test/fork_child_scheduler.rb
  # the child dies; its lines are missing from the output
  ```

- What this repo does: `die_after_fork=0` in `__tsan_default_options`.
- What should change in Spinel: nothing; recorded because the option hides
  TSan's warning.
- Status: open.

## W7. Linux: a longjmp across Fiber stacks loses TSan's jump buffer

- Seen at: `7d05e0575`, `09f2bb05a` (Linux only; CI run 48785262801 and
  the aarch64 container).
- Symptom: Fiber tests and stack overflow tests die with "ThreadSanitizer:
  can't find longjmp buf" or SIGSEGV, or report "signal-unsafe call inside
  of a signal" after the overflow handler longjmps. TSan's interceptor
  keeps one jump buffer list per OS thread; Spinel's `raise` longjmps
  between Fiber stacks, which TSan does not know about. Reproducer: build
  `src/race.c` without the `#ifdef __linux__` longjmp overrides and run
  `test/fiber_new_block_arg.rb` of Spinel with `bin/spinel-race`.
- What this repo does: on Linux `src/race.c` defines `longjmp`,
  `siglongjmp` and `_longjmp` itself and calls libc's through
  `dlsym(RTLD_NEXT)`, so the TSan interceptor does not run; plus
  `report_signal_unsafe=0` in `__tsan_default_options`.
- What should change in Spinel: a hook on each Fiber stack switch and on a
  raise that jumps would let the bridge tell TSan (`__tsan_switch_to_fiber`
  is already called at the switch; the jump has no hook).
- Status: open.

## W8. One worker: a raise out of a trap proc reaches main late

- Seen at: `08c8b1274` (matz/spinel master), macOS arm64, with
  `spinel -g`; not with the default flags.
- Symptom: with `SPINEL_WORKERS=1`, a `Signal.trap` proc that raises runs
  at once, but its raise reaches main's running loop 0.5 to 6 s later.
  CRuby delivers it at once. Spinel's
  trap_single_worker_running_main.rb and
  trap_single_worker_sibling_pass.rb check "< 2 s" and fail in some runs
  of a `-g` build, so they differ in T5 too (`--race` builds with `-g`).
  Reproducer: quality-log Q3 (`trap_raise.rb`).
- What this repo does: nothing in code. README's T5 notes list the two
  tests as expected to differ.
- Cause: in a `-g` build every rescue formats its backtrace, starting
  `atos` or `addr2line` through `popen`; the delay is that format, not
  the signal delivery or the poll.
- What should change in Spinel: format the backtrace when it is read.
  Proposed fix: https://github.com/matz/spinel/pull/15356 (fork:
  https://github.com/ydah/spinel/pull/21).
- Status: fix proposed upstream (matz/spinel#15356), not merged.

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
| no hook for `#raise`/`#kill`/`abort_on_exception` delivery, for data through pipes and sockets, or for a fault handler that leaves by a raise; sharing walked the roots of running threads; finalizer runs not ordered by the hooks | `sync-hooks` |
