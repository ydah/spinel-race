/* SPINEL_SCHED=surw:SEED, a selectively uniform random walk (SURW, Zhao et
   al., ASPLOS 2025). Each run of a program through its switch points is
   one interleaving of the threads' steps; picking the next thread with a
   chance in proportion to the steps it has left samples the interleavings
   uniformly, where a random choice at each point favours the ones that
   switch early. The steps of each thread are those of this program's last
   run (.spinel-race/steps/PROG.threads); a thread with none counts 1. */
#include "sched.h"

static uint64_t rng;
static sr_ctx *target;

static void surw_init(const char *arg) { rng = sr_rng_seed(arg, NULL); }
static uint64_t left(sr_ctx *c) {
  long all = sr_sched_prev_thread_steps(c->id == UINT32_MAX ? 0 : c->id);
  long done = (long)c->nsteps;
  return all > done ? (uint64_t)(all - done) : 1;
}
static int pick(const void *const *ids, int m) {
  uint64_t sum = 0;
  for (int i = 0; i < m; i++) sum += left(SR_CTX(ids[i]));
  uint64_t r = sr_rng_next(&rng) % (sum ? sum : 1);
  for (int i = 0; i < m; i++) {
    uint64_t w = left(SR_CTX(ids[i]));
    if (r < w) return i;
    r -= w;
  }
  return 0;
}
static int surw_choose(int n, int kind) { (void)kind; return (int)(sr_rng_next(&rng) % (uint64_t)n); }
static int surw_choose_threads(int n, int kind, const void *const *ids, int nids) {
  if (kind == SP_SCHED_YIELD) {
    int k = pick(ids, nids);
    target = k ? SR_CTX(ids[k]) : NULL;
    return k != 0;
  }
  int m = n < nids ? n : nids;
  for (int i = 0; target && i < m; i++) if (SR_CTX(ids[i]) == target) { target = NULL; return i; }
  target = NULL;
  return pick(ids, m);
}
const sr_policy sr_p_surw = { { "surw", surw_init, surw_choose, surw_choose_threads }, NULL, NULL };
