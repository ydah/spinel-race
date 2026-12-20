/* SPINEL_SCHED=explore:@PLAN (DESIGN.md §5.4.3): the choices of PLAN (a
   replay v2 file, followed as shrink does), then the default choice (0:
   go on, or the first runnable thread). Each choice is written to
   SPINEL_RACE_EXPLORE_LOG (default PLAN.log), with the pending operations
   of the threads it chose among, for the CLI's bounded search
   (spinel-race explore):

     y RUN OP ADDR SITE CHOSEN                  a switch point: RUN may go on (0) or give way (1)
     p N CHOSEN ID OP ADDR SITE ID OP ADDR SITE ...   a pick of one of N runnable threads

   ID is the thread's context id (0 is main), OP its pending operation
   (SR_OP_*), ADDR the place or sync object in hex. */
#include "sched.h"

static FILE *log_f;

static void ex_init(const char *arg) {
  if (!arg || *arg != '@') { fprintf(stderr, "spinel: SPINEL_SCHED=explore:@PLAN\n"); exit(70); }
  sr_replay_plan(arg);
  const char *lp = getenv("SPINEL_RACE_EXPLORE_LOG");
  char buf[1024];
  if (!lp || !*lp) { snprintf(buf, sizeof buf, "%s.log", arg + 1); lp = buf; }
  log_f = fopen(lp, "w");
  if (!log_f) fprintf(stderr, "spinel-race: cannot write %s\n", lp);
}
static int ex_next(int n) { return sr_replay_has_next() ? sr_replay_next(n) : 0; }
static int ex_choose(int n, int kind) {
  int c = ex_next(n);
  if (log_f && kind == SP_SCHED_YIELD) fprintf(log_f, "y 0 1 0 -1 %d\n", c);
  else if (log_f) fprintf(log_f, "p %d %d\n", n, c);
  return c;
}
static void op(sr_ctx *c) {
  fprintf(log_f, " %u %d %llx %d", c->id == UINT32_MAX ? 0 : c->id, c->pending.kind,
          (unsigned long long)(uintptr_t)c->pending.addr, c->pending.site);
}
static int ex_choose_threads(int n, int kind, const void *const *ids, int nids) {
  int c = ex_next(n);
  if (!log_f) return c;
  if (kind == SP_SCHED_YIELD) {
    fprintf(log_f, "y");
    op(SR_CTX(ids[0]));
    fprintf(log_f, " %d\n", c);
  } else {
    fprintf(log_f, "p %d %d", n, c);
    for (int i = 0; i < n && i < nids; i++) op(SR_CTX(ids[i]));
    fputc('\n', log_f);
  }
  return c;
}
static void ex_fini(void) { if (log_f) fclose(log_f); log_f = NULL; }
const sr_policy sr_p_explore = { { "explore", ex_init, ex_choose, ex_choose_threads }, NULL, ex_fini };
