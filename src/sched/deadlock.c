/* SPINEL_SCHED=deadlock:A1>B1,A2>B2[,A3>B3] (DeadlockFuzzer, Joshi et al.
   PLDI 2009): makes the threads take Mutexes in the order of a cycle the
   lock-order engine found (E2, DESIGN.md §5.3.2). Ai is where a thread took
   its first Mutex, Bi where it takes the second, as "file:line".

   A thread that holds a Mutex taken at some Ai, for a step of the cycle no
   other thread has, stops at its next switch point. When every step has
   its thread, they all go on, each to its Bi: if the cycle is real they
   wait for each other there. The deadlock is confirmed when a thread of
   the cycle lets go of its first Mutex having taken no other since they
   went on: the end of the run (the runtime's "deadlock detected", then
   the threads killed) unwinds it. */
#include "sched.h"

#define SR_DL_MAX 4
static struct { char a[256], b[256]; sr_ctx *t; const void *lock; int site_b; } step[SR_DL_MAX];
static int nstep, released, progressed, realized;
static uint64_t rng = 0x2545F4914F6CDD1DULL;

static void dl_init(const char *arg) {
  char buf[1200];
  snprintf(buf, sizeof buf, "%s", arg ? arg : "");
  for (char *p = buf; p && *p && nstep < SR_DL_MAX;) {
    char *comma = strchr(p, ',');
    if (comma) *comma = 0;
    char *gt = strchr(p, '>');
    if (gt) *gt = 0;
    snprintf(step[nstep].a, sizeof step[nstep].a, "%s", p);
    snprintf(step[nstep].b, sizeof step[nstep].b, "%s", gt ? gt + 1 : "");
    step[nstep].site_b = gt ? sr_site_lookup(gt + 1) : -1;
    nstep++;
    p = comma ? comma + 1 : NULL;
  }
  if (nstep < 2) { fprintf(stderr, "spinel: SPINEL_SCHED=deadlock:A1>B1,A2>B2: two steps at least\n"); exit(70); }
}

static int stopped(sr_ctx *c) {
  if (released) return 0;
  for (int k = 0; k < nstep; k++) if (step[k].t == c) return 1;
  return 0;
}
/* Does c hold, for a free step, the Mutex it takes first? */
static int claim(sr_ctx *c) {
  if (released || stopped(c)) return 0;
  for (int i = 0; i < c->nheld && i < SR_NHELD; i++) {
    for (int k = 0; k < nstep; k++) {
      if (step[k].t || !sr_site_match(c->held_site[i], step[k].a)) continue;
      int used = 0;
      for (int j = 0; j < nstep; j++) if (step[j].lock == c->held[i]) used = 1;
      if (used) continue;
      step[k].t = c;
      step[k].lock = c->held[i];
      int all = 1;
      for (int j = 0; j < nstep; j++) if (!step[j].t) all = 0;
      if (all) {
        released = 1;
        fprintf(stderr, "spinel-race: deadlock: every thread of the cycle holds its first Mutex\n");
      }
      return 1;
    }
  }
  return 0;
}

static int dl_choose(int n, int kind) { (void)kind; return (int)(sr_rng_next(&rng) % (uint64_t)n); }
static int dl_choose_threads(int n, int kind, const void *const *ids, int nids) {
  if (kind == SP_SCHED_YIELD) {
    sr_ctx *run = SR_CTX(ids[0]);
    if (claim(run) && !released) return 1;
    return stopped(run) ? 1 : 0;
  }
  int k = (int)(sr_rng_next(&rng) % (uint64_t)n);
  if (stopped(SR_CTX(ids[k]))) {
    for (int i = 0; i < n && i < nids; i++) if (!stopped(SR_CTX(ids[i]))) return i;
    /* nothing else can run: the cycle cannot close in this run */
    for (int j = 0; j < nstep; j++) { step[j].t = NULL; step[j].lock = NULL; }
  }
  return k;
}

static void dl_mutex(sr_ctx *c, const void *m, int lock) {
  if (!released || realized || progressed) return;
  for (int k = 0; k < nstep; k++) {
    if (step[k].t != c) continue;
    if (lock && m != step[k].lock) progressed = 1;
    else if (!lock && m == step[k].lock) realized = 1;
  }
}
static void dl_fini(void) {
  if (!realized) {
    fprintf(stderr, "spinel-race summary: deadlock %s the cycle did not close in this run\n",
            released ? "steered, but" : "not steered:");
    return;
  }
  sr_report r;
  sr_report_init(&r, SR_REP_DEADLOCK);
  r.confirmed = 1;
  r.nacc = nstep;
  for (int k = 0; k < nstep; k++) {
    sr_ctx *t = step[k].t;
    r.acc[k].site = step[k].site_b;
    r.acc[k].thread = t;
    r.acc[k].what = "waits for a Mutex";
    int n = (int)(t->depth < SR_NFRAMES ? t->depth : SR_NFRAMES);
    for (int f = n - 1; f >= 0 && r.acc[k].nframes < SR_NFRAMES; f--) r.acc[k].frames[r.acc[k].nframes++] = t->frames[f];
    r.acc[k].locks[0] = step[k].lock;
    r.acc[k].lock_sites[0] = sr_site_lookup(step[k].a);
    r.acc[k].nlocks = 1;
  }
  r.hint = "each thread holds a Mutex the next one waits for; take the Mutexes in one\n"
           "        order everywhere";
  sr_report_emit(&r);
}
const sr_policy sr_p_deadlock = { { "deadlock", dl_init, dl_choose, dl_choose_threads }, NULL, dl_fini, dl_mutex };
