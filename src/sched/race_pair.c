/* Policies that steer a run toward one bug and tell whether it happened.

   race:A,B[:ORDER] (RaceFuzzer, Sen PLDI 2008): A and B are sites
   ("file:line" or site numbers). A thread whose pending operation is an
   access at A or B stops there. When another thread comes to the other
   site and touches the same place, and one of the two writes, the two run
   in ORDER: "ab" (the access at A first, the default) or "ba". A stopped
   thread runs again when nothing else can, so the run never stalls. The
   race is reported as confirmed: both accesses were enabled at once.

   atom:R,W[,O] (AtomFuzzer, Park and Sen FSE 2008): a thread that read at
   R in one critical section and has left it stops at its next switch
   point, until another thread writes the place at O (any site when O is
   left out). Then it goes on to its write at W. When that happened the
   atomicity violation is reported as confirmed. */
#include "sched.h"

static uint64_t rng = 0x9E3779B97F4A7C15ULL;

/* ---- race ---- */
static int site_a = -1, site_b = -1, a_first = 1;
static char where_a[256], where_b[256];
static sr_ctx *held;          /* the thread stopped at A or B */
static sr_pending held_op;
static sr_ctx *go_first, *go_next;   /* the order of the race, once found */
static int found;

static int race_site(int s) { return s >= 0 && (s == site_a || s == site_b); }

static void race_init(const char *arg) {
  char buf[600];
  snprintf(buf, sizeof buf, "%s", arg ? arg : "");
  char *comma = strchr(buf, ',');
  if (!comma) { fprintf(stderr, "spinel: SPINEL_SCHED=race:A,B[:ORDER]: two sites\n"); exit(70); }
  *comma = 0;
  char *b = comma + 1;
  size_t lb = strlen(b);
  if (lb > 3 && (!strcmp(b + lb - 3, ":ab") || !strcmp(b + lb - 3, ":ba"))) {
    a_first = b[lb - 2] == 'a';
    b[lb - 3] = 0;
  }
  snprintf(where_a, sizeof where_a, "%s", buf);
  snprintf(where_b, sizeof where_b, "%s", b);
  site_a = sr_site_lookup(where_a);
  site_b = sr_site_lookup(where_b);
  if (site_a < 0 || site_b < 0)
    fprintf(stderr, "spinel-race: race: no access at %s\n", site_a < 0 ? where_a : where_b);
}

static void race_report(sr_ctx *first, const sr_pending *fop, sr_ctx *second, const sr_pending *sop) {
  sr_report r;
  sr_report_init(&r, SR_REP_DATA_RACE);
  r.confirmed = 1;
  r.nacc = 2;
  const sr_ctx *t[2] = { second, first };
  const sr_pending *o[2] = { sop, fop };   /* the current access leads, as TSan's */
  for (int i = 0; i < 2; i++) {
    r.acc[i].site = o[i]->site;
    r.acc[i].write = o[i]->kind == SR_OP_WRITE;
    r.acc[i].thread = t[i];
    int n = (int)(t[i]->depth < SR_NFRAMES ? t[i]->depth : SR_NFRAMES);
    for (int f = n - 1; f >= 0 && r.acc[i].nframes < SR_NFRAMES; f--) r.acc[i].frames[r.acc[i].nframes++] = t[i]->frames[f];
    int k = t[i]->nheld < SR_REC_LOCKS ? t[i]->nheld : SR_REC_LOCKS;
    for (int j = 0; j < k; j++) { r.acc[i].locks[j] = t[i]->held[j]; r.acc[i].lock_sites[j] = t[i]->held_site[j]; }
    r.acc[i].nlocks = k;
  }
  r.alloc_site = sr_alloc_site_of(fop->addr, &r.alloc_thread);
  sr_report_emit(&r);
}

static int is_access(int k) { return k == SR_OP_READ || k == SR_OP_WRITE; }

static int race_choose(int n, int kind) { (void)kind; return (int)(sr_rng_next(&rng) % (uint64_t)n); }
static int race_choose_threads(int n, int kind, const void *const *ids, int nids) {
  if (kind == SP_SCHED_YIELD) {
    sr_ctx *run = SR_CTX(ids[0]);
    if (go_next && run == go_first) return 0;
    if (!found && is_access(run->pending.kind) && race_site(run->pending.site)) {
      if (!held) { held = run; held_op = run->pending; return 1; }
      if (held != run && held_op.addr == run->pending.addr &&
          (held_op.kind == SR_OP_WRITE || run->pending.kind == SR_OP_WRITE) &&
          (site_a == site_b || held_op.site != run->pending.site)) {
        found = 1;
        /* which of the two is at A */
        int run_at_a = run->pending.site == site_a;
        int run_first = run_at_a ? a_first : !a_first;
        sr_ctx *first = run_first ? run : held, *second = run_first ? held : run;
        sr_pending fo = run_first ? run->pending : held_op, so = run_first ? held_op : run->pending;
        fprintf(stderr, "spinel-race steer: race at %s and %s on one place: running %s first\n",
                sr_site(fo.site) ? sr_site(fo.site) : "?", sr_site(so.site) ? sr_site(so.site) : "?",
                first->name);
        race_report(first, &fo, second, &so);
        if (run_first) { go_first = run; go_next = held; held = NULL; return 0; }
        go_first = held; go_next = run; held = NULL;
        return 1;
      }
    }
    return 0;
  }
  /* PICK: the order of a race found; else anyone but the held thread */
  if (go_first) {
    for (int i = 0; i < n && i < nids; i++) if (SR_CTX(ids[i]) == go_first) { go_first = go_next; go_next = NULL; return i; }
  }
  int k = (int)(sr_rng_next(&rng) % (uint64_t)n);
  if (held && SR_CTX(ids[k]) == held) {
    for (int i = 0; i < n && i < nids; i++) if (SR_CTX(ids[i]) != held) return i;
    held = NULL;   /* nothing else can run */
  }
  return k;
}
static void race_fini(void) {
  if (!found) fprintf(stderr, "spinel-race summary: race at %s and %s not reached\n", where_a, where_b);
}
const sr_policy sr_p_race = { { "race", race_init, race_choose, race_choose_threads }, NULL, race_fini };

/* ---- atom ---- */
static int at_r = -1, at_w = -1, at_o = -1;
static sr_ctx *at_t;          /* the thread that read at R */
static const void *at_addr, *at_lock;
static int at_stopped, at_done, at_confirmed;
static sr_ctx *at_other;
static int at_other_site;

static void atom_init(const char *arg) {
  char buf[800];
  snprintf(buf, sizeof buf, "%s", arg ? arg : "");
  char *p[3] = { buf, NULL, NULL };
  for (int i = 1; i < 3; i++) { char *c = p[i - 1] ? strchr(p[i - 1], ',') : NULL; if (c) { *c = 0; p[i] = c + 1; } }
  at_r = sr_site_lookup(p[0]);
  at_w = p[1] ? sr_site_lookup(p[1]) : -1;
  at_o = p[2] ? sr_site_lookup(p[2]) : -1;
  if (at_r < 0 || at_w < 0) fprintf(stderr, "spinel-race: atom:R,W[,O]: no access at %s\n", at_r < 0 ? p[0] : p[1] ? p[1] : "(W)");
}
static void atom_access(sr_ctx *c, const void *addr, int site, int write) {
  if (at_done) return;
  if (!at_t && !write && site == at_r && c->nheld > 0) {
    at_t = c; at_addr = addr; at_lock = c->held[c->nheld - 1];
    return;
  }
  if (at_t && c != at_t && write && addr == at_addr && (at_o < 0 || site == at_o) && at_stopped) {
    at_other = c; at_other_site = site; at_stopped = 0;
  }
  if (at_t && c == at_t && write && site == at_w && addr == at_addr) {
    at_done = 1;
    if (at_other) at_confirmed = 1;
  }
}
static int atom_holds(sr_ctx *c, const void *m) {
  for (int i = 0; i < c->nheld && i < SR_NHELD; i++) if (c->held[i] == m) return 1;
  return 0;
}
static int atom_choose_threads(int n, int kind, const void *const *ids, int nids) {
  if (kind == SP_SCHED_YIELD) {
    sr_ctx *run = SR_CTX(ids[0]);
    if (at_t == run && !at_done && !at_other && !atom_holds(run, at_lock) && !at_stopped) { at_stopped = 1; return 1; }
    return 0;
  }
  int k = (int)(sr_rng_next(&rng) % (uint64_t)n);
  if (at_stopped && SR_CTX(ids[k]) == at_t) {
    for (int i = 0; i < n && i < nids; i++) if (SR_CTX(ids[i]) != at_t) return i;
    at_stopped = 0;
  }
  return k;
}
static void atom_fini(void) {
  if (!at_confirmed) {
    fprintf(stderr, "spinel-race summary: atomicity violation at %s, %s not reached\n",
            sr_site(at_r) ? sr_site(at_r) : "?", sr_site(at_w) ? sr_site(at_w) : "?");
    return;
  }
  sr_report r;
  sr_report_init(&r, SR_REP_ATOMICITY);
  r.confirmed = 1;
  r.nacc = 3;
  r.acc[0] = (sr_access_rec){ .site = at_r, .thread = at_t, .what = "reads" };
  r.acc[1] = (sr_access_rec){ .site = at_other_site, .write = 1, .thread = at_other, .what = "then writes" };
  r.acc[2] = (sr_access_rec){ .site = at_w, .write = 1, .thread = at_t, .what = "then writes back" };
  r.hint = "the read and the write back are in two critical sections; another thread's\n"
           "        write came between them. Hold the Mutex across both";
  sr_report_emit(&r);
}
const sr_policy sr_p_atom = { { "atom", atom_init, race_choose, atom_choose_threads }, atom_access, atom_fini };
