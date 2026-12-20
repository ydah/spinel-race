/* SPINEL_SCHED=pos:SEED, Partial Order Sampling (Yuan, Yang, Gu, CAV 2018).

   Each thread's pending operation has a random priority, and the thread
   with the highest runs. After an operation runs, the priorities of the
   operations that conflict with it are drawn again, and so is the one of
   the thread that ran it (it has a new pending operation). Operations that
   do not conflict keep their order, so schedules that differ only in the
   order of independent operations are not sampled over and over. */
#include "sched.h"

static uint64_t rng;
static sr_slots prio;
static sr_ctx *last;
static sr_pending last_op;

static uint64_t *pos_prio(sr_ctx *c) {
  uint32_t id = c->id == UINT32_MAX ? 0 : c->id;
  uint64_t *p = sr_slot(&prio, id);
  if (!prio.set[id]) { prio.set[id] = 1; *p = sr_rng_next(&rng) | 1; }
  return p;
}
static void redraw(sr_ctx *c) { *pos_prio(c) = sr_rng_next(&rng) | 1; }

/* The operation the last chosen thread ran: what conflicts with it moves. */
static void commit(const void *const *ids, int nids) {
  if (!last) return;
  redraw(last);
  for (int i = 0; i < nids; i++) {
    sr_ctx *c = SR_CTX(ids[i]);
    if (c != last && sr_conflict(&c->pending, &last_op)) redraw(c);
  }
  last = NULL;
}
static void chose(sr_ctx *c) { last = c; last_op = c->pending; }

static void pos_init(const char *arg) { rng = sr_rng_seed(arg, NULL); }
static int pos_choose(int n, int kind) { (void)kind; return (int)(sr_rng_next(&rng) % (uint64_t)n); }
static int pos_choose_threads(int n, int kind, const void *const *ids, int nids) {
  commit(ids, nids);
  if (kind == SP_SCHED_YIELD) {
    sr_ctx *run = SR_CTX(ids[0]);
    uint64_t mine = *pos_prio(run);
    for (int i = 1; i < nids; i++) if (*pos_prio(SR_CTX(ids[i])) > mine) return 1;
    chose(run);
    return 0;
  }
  int best = 0;
  for (int i = 1; i < n && i < nids; i++)
    if (*pos_prio(SR_CTX(ids[i])) > *pos_prio(SR_CTX(ids[best]))) best = i;
  chose(SR_CTX(ids[best]));
  return best;
}
const sr_policy sr_p_pos = { { "pos", pos_init, pos_choose, pos_choose_threads }, NULL, NULL };
