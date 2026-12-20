# Development

## The spinel of the tests

`SPINEL_COMMIT` names the commit of spinel that `make test` builds and uses.
The hooks this tool needs are not in matz/spinel yet. Until they are, the
pin is a commit of the branch `sync-hooks` of the fork
[ydah/spinel](https://github.com/ydah/spinel), which carries them all
(README.md lists the branches). `make spinel` clones it into `spinel/` and
builds it there. To use a spinel you built, give `SPINEL_DIR`:

```sh
make test SPINEL_DIR=$HOME/src/spinel
```

`make build` checks that the checkout has the hooks (`lib/sp_event.h`,
`lib/sp_access.h` with `--instrument=access`, and `sp_sched_register_policy`)
and stops with a message naming the missing one.

| Command | What it does |
|---|---|
| `make build` | checks the hooks, builds `build/race.o`, `build/sched.o`, `build/predict`, `build/spinel-race` and spinel's `libspinel_rt_mt_ev.a` |
| `make test` | `tools/race_test.sh`: each `test/race/*.rb` under the detector (`.env` sets its environment, `.build` its build options), against its `.race` file; `tools/replay_test.sh`; `tools/cli_test.sh`: the command line |
| `make upgrade_spinel` | writes the tip of `SPINEL_BRANCH` to `SPINEL_COMMIT` and runs `make test` |
| `make check-spinel-master` | runs the tests on the master of matz/spinel in `build/spinel-master`, without moving the pin |
| `tools/false_positives.sh` | T5: spinel's own threaded tests under the detector; no report may appear |
| `tools/overhead.sh` | T6: time and memory of programs with and without the detector |

CI runs `make test` on the pin at every push on Linux x86-64, Linux arm64
and macOS arm64, `make check-spinel-master` every week, and counts every
day the files a merge into matz/spinel master would conflict in
(`upstream-drift`). The weekly job fails at `check-hooks` until the hooks are
upstream; after that a failure tells that the next `make upgrade_spinel`
needs work.

## Moving the pin

1. `make upgrade_spinel`.
2. When the test passes, commit `SPINEL_COMMIT` alone.
3. When it fails, find the case in the table below, fix it, and commit the
   fix with `SPINEL_COMMIT`.
4. Once the hooks are in matz/spinel, set `SPINEL_REPO` and `SPINEL_BRANCH`
   in the Makefile to matz/spinel and master.

## When a change of spinel breaks a check

A failure that Spinel should fix, and that this repo goes around instead,
gets an entry in [spinel-workarounds.md](spinel-workarounds.md).

| What fails | Likely cause | What to do |
|---|---|---|
| `make spinel` | the build of spinel changed (a new `make deps` step, a renamed target) | follow the README of spinel and change the target `spinel` of the Makefile |
| `check-hooks` | a hook file or option was renamed, or the hooks are not in that spinel | read spinel's `docs/internals/events.md` and `lib/sp_access.h`; follow the new names in `src/core/` and the Makefile |
| link of a test program | a hook changed its signature, or `sp_acc_sites` moved | compare `src/core/dispatch.c` with `lib/sp_event.h` and `lib/sp_access.h` |
| a `.race` file differs by a line number | the sample was edited, or spinel reports the site of another node | check the new line is the access; when it is, write it to the `.race` file |
| a no-race sample reports | spinel has a new sync primitive or path without a hook (a false positive) | add the hook call in spinel's runtime (`docs/internals/events.md` lists where threads wait), then map it in `src/core/dispatch.c` |
| a race sample stops reporting | the access emitters moved (`emit_ivar_cvar_gvar_expr`, `emit_stmt_inner`) or `BOPF_WRITES_RECV` lost rows | `make writes-recv-check` in spinel; follow the emitter in `src/codegen_*.c` |
| `pct` is unknown | `sp_sched_policy` changed | follow `lib/sp_sched.h` in `src/sched/` |
