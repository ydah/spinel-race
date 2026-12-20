/* SPINEL_SCHED=rff:SEED[@FILE], the scheduler of a reads-from fuzzer (RFF,
   Wolff et al., ASPLOS 2024). FILE is an abstract schedule: lines
   "+ WSITE RSITE" ask that a read at RSITE reads the value written at
   WSITE by another thread, "- WSITE RSITE" that it does not. A thread whose
   pending read would make a wanted pair runs first; one whose read would
   make an unwanted pair waits while something else can run. Other choices
   are random. The CLI (spinel-race hunt --policy=rff) keeps the schedules
   that made new reads-from pairs (SPINEL_RACE_COVERAGE) and mutates them. */
#include "sched.h"

static uint64_t rng;
static struct { int want, w, r; } *rules;
static int nrules;

static void rff_init(const char *arg) {
  rng = sr_rng_seed(arg, NULL);
  sr_cov_on = 1;   /* the last writes, for the pending reads */
  const char *at = arg ? strchr(arg, '@') : NULL;
  if (!at) return;
  char *text = sr_read_file(at + 1, NULL);
  if (!text) { fprintf(stderr, "spinel: SPINEL_SCHED=rff: cannot read %s\n", at + 1); exit(70); }
  for (char *p = text; p && *p;) {
    char *e = strchr(p, '\n');
    if (e) *e = 0;
    char sign[4], w[300], r[300];
    if (sscanf(p, "%3s %299s %299s", sign, w, r) == 3 && (sign[0] == '+' || sign[0] == '-')) {
      int ws = sr_site_lookup(w), rs = sr_site_lookup(r);
      if (ws >= 0 && rs >= 0) {
        __typeof__(rules) nr = realloc(rules, sizeof *rules * (size_t)(nrules + 1));
        if (nr) { rules = nr; rules[nrules].want = sign[0] == '+'; rules[nrules].w = ws; rules[nrules].r = rs; nrules++; }
      }
    }
    p = e ? e + 1 : NULL;
  }
  free(text);
}

/* 1: the pending read makes a wanted pair, -1: an unwanted one, 0: neither */
static int score(sr_ctx *c) {
  if (c->pending.kind != SR_OP_READ || !nrules) return 0;
  int ws;
  uint32_t tid;
  if (!sr_cov_last_write(c->pending.addr, &ws, &tid) || tid == c->id) return 0;
  for (int i = 0; i < nrules; i++)
    if (rules[i].w == ws && rules[i].r == c->pending.site) return rules[i].want ? 1 : -1;
  return 0;
}

static int rff_choose(int n, int kind) { (void)kind; return (int)(sr_rng_next(&rng) % (uint64_t)n); }
static int rff_choose_threads(int n, int kind, const void *const *ids, int nids) {
  int m = kind == SP_SCHED_YIELD ? nids : (n < nids ? n : nids);
  int best = -1, ok = 0;
  for (int i = 0; i < m; i++) {
    int s = score(SR_CTX(ids[i]));
    if (s > 0 && best < 0) best = i;
    if (s >= 0) ok++;
  }
  if (kind == SP_SCHED_YIELD) {
    if (best >= 0) return best != 0;
    if (score(SR_CTX(ids[0])) < 0 && ok > 0) return 1;
    return (int)(sr_rng_next(&rng) & 1);
  }
  if (best >= 0) return best;
  int k = (int)(sr_rng_next(&rng) % (uint64_t)m);
  if (score(SR_CTX(ids[k])) < 0)
    for (int i = 0; i < m; i++) if (score(SR_CTX(ids[i])) >= 0) return i;
  return k;
}
const sr_policy sr_p_rff = { { "rff", rff_init, rff_choose, rff_choose_threads }, NULL, NULL };
