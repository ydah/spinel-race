/* SPINEL_SCHED=pct:SEED[:DEPTH[:STEPS]]
   PCT, a probabilistic priority schedule (Burckhardt et al., ASPLOS 2010).
   Each thread gets a random priority when the scheduler first shows it, and
   the runnable thread with the highest one runs. At DEPTH - 1 change points,
   drawn from the first STEPS switch points, the running thread drops below
   every other. A bug that needs d ordered steps is found with probability
   at least 1 / (n * STEPS^(d-1)) per run, for n threads.
   STEPS should be about the number of switch points a run has: without it,
   the count of this program's last run (.spinel-race/steps), else 64. With
   a runtime that does not name the threads (no choose_threads), the change
   points alone decide. */
#include "sched.h"

#define SR_PCT_MAXD 16
static uint64_t rng;
static long step, change[SR_PCT_MAXD];
static int nchange;
static sr_slots prio;

static void pct_init(const char *arg) {
  char *end = NULL;
  rng = sr_rng_seed(arg, &end);
  long depth = 3, steps = 0;
  if (end && *end == ':') depth = strtol(end + 1, &end, 10);
  if (end && *end == ':') steps = strtol(end + 1, NULL, 10);
  if (steps < 1) steps = sr_sched_prev_steps();
  if (steps < 1) steps = 64;
  if (depth < 1) depth = 1;
  if (depth > SR_PCT_MAXD) depth = SR_PCT_MAXD;
  nchange = (int)depth - 1;
  for (int i = 0; i < nchange; i++) change[i] = (long)(sr_rng_next(&rng) % (uint64_t)steps);
}
/* The change point index + 1 at step s, or 0. */
static int pct_at(long s) {
  for (int i = 0; i < nchange; i++) if (change[i] == s) return i + 1;
  return 0;
}
/* A thread's priority, drawn the first time it is seen: above every value
   a change point gives (1 .. DEPTH - 1). */
static uint64_t *pct_prio(const void *id) {
  sr_ctx *c = SR_CTX(id);
  uint64_t *p = sr_slot(&prio, c->id);
  if (!prio.set[c->id == UINT32_MAX ? 0 : c->id]) {
    prio.set[c->id == UINT32_MAX ? 0 : c->id] = 1;
    *p = SR_PCT_MAXD + 1 + (sr_rng_next(&rng) >> 8);
  }
  return p;
}
static int pct_choose(int n, int kind) {
  int at = pct_at(step++);
  if (kind == SP_SCHED_YIELD) return at != 0;
  return at ? (int)(sr_rng_next(&rng) % (uint64_t)n) : 0;
}
static int pct_choose_threads(int n, int kind, const void *const *ids, int nids) {
  int at = pct_at(step++);
  if (kind == SP_SCHED_YIELD) {
    /* ids[0] runs; ids[1..] wait to */
    if (at) *pct_prio(ids[0]) = (uint64_t)(SR_PCT_MAXD - at);
    uint64_t mine = *pct_prio(ids[0]);
    for (int i = 1; i < nids; i++) if (*pct_prio(ids[i]) > mine) return 1;
    return 0;
  }
  int best = 0;
  for (int i = 1; i < n && i < nids; i++) if (*pct_prio(ids[i]) > *pct_prio(ids[best])) best = i;
  return best;
}
const sr_policy sr_p_pct = { { "pct", pct_init, pct_choose, pct_choose_threads }, NULL, NULL };
