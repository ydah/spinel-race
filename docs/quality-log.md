# Quality log

One entry per hypothesis: what was suspected, how it was checked, and the
result.

## Q1. An index write with an operator is not instrumented

- Hypothesis: `h[k] += 1` or `a[0] += 1` from two threads is not reported:
  `--instrument=access` covers `[]=` but not IndexOperatorWriteNode,
  IndexOrWriteNode or IndexAndWriteNode.
- Checked: probes for each access kind (class variable, String `<<`,
  attr writer, `[]=`, `h[k] += 1`, `a[0] += 1`, `h[j] ||= k`) under
  `bin/spinel-race`. The first four reported. The three index op-assigns
  exited 0 with no report.
- Result: fixed in ydah/spinel#5 (base `access-coverage`). New test
  `test/instrument_access/index_write.rb` fails without the change.

## Q2. On Linux a report left out still fails the run

- Hypothesis: on Linux, `__tsan_on_finalize` is never called, so a report
  that `__tsan_on_report` leaves out (runtime code only, or a mutex check)
  still makes the program exit 66.
- Checked: on Linux, `nm -D` of a spinel-race program does not list
  `__tsan_on_finalize`, and TSan looks it up with dlsym. With
  `TSAN_OPTIONS=report_mutex_bugs=1`, mutex_ok.rb printed no report and
  exited 66. With `SPINEL_RACE_TSAN_TEXT=1`, the "left out" line that
  `__tsan_on_finalize` prints never appeared.
- Result: fixed by defining TSan's weak `__tsan::OnFinalize` on Linux.
  New test `test/race/mutex_checks_left_out` fails on Linux without the
  change (exit 66) and passes with it.

## Q3. A raise out of a trap proc reaches main late with one worker

- Hypothesis: trap_single_worker_running_main and
  trap_single_worker_sibling_pass differ under the detector because of the
  detector.
- Checked: the same delay shows with `spinel -g` of matz/spinel 08c8b1274
  and no detector. The proc runs at once, but its raise reaches main's
  loop 0.5 to 6 s later. CRuby delivers it at once. trap_raise.rb:

  ```ruby
  ENV['SPINEL_WORKERS'] = '1'
  x = 0
  $t0 = Time.now
  $in = 0.0
  trap('INT') { $in = Time.now - $t0; raise Interrupt }
  Thread.new { sleep 5 }
  Process.spawn('sh', '-c', "sleep 0.3; kill -INT #{Process.pid}")
  begin
    x += 1 while Time.now - $t0 < 3
    puts "loop ran to the end"
  rescue Interrupt
    d = (Time.now - $t0) - $in
    puts "raise reached the loop #{d < 0.1 ? 'at once' : "#{d.round(2)} s after the proc"}"
  end
  Process.wait
  ```

- Result: a Spinel bug, not in this repo. Sent to the coordinator with a
  reproducer. Recorded as W8 in docs/spinel-workarounds.md.

## Q4. PCT finds the check-then-act race less often than random

- Hypothesis: the PCT change points are drawn from more steps than a run
  has, so most of them never fire.
- Checked: a run of bench/check_then_act.rb makes 13 to 16 scheduling
  decisions (the length of its replay string), which matches STEPS=16. The
  bug needs one switch between a read and its write. Random hits it in
  about 1/3 of seeds. PCT's bound for depth 2 is 1/(2*16), and it measured
  11% (33/300 for `:2:16`).
- Result: rejected. PCT does what it promises. Random is simply better at
  a shallow bug like this one.

## Q5. The Linux suppressions are no longer needed

- Hypothesis: since the runtime runs with accesses ignored (and the ignore
  is set again after the overflow handler), the `race:sp_` / `mem*` / TLS
  suppressions hide nothing that the report callback does not leave out.
- Checked: Linux CI T5 with only `race:sp_fiber_fault_handler` (run
  49095931383), and then with no suppressions on top of Q2 (run
  49100542121). Both matched the run with the full list: 523 run, 18
  reported, 1 output differs. In the aarch64 container, `make test` passes
  11/11, and the overflow tests print their expected output with exit
  0 and 1.
- Result: the suppressions are removed (this PR, stacked on Q2's).
