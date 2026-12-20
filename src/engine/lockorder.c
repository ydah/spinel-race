/* E2: lock order (DESIGN.md §5.3.2), the Goodlock idea.

   When a thread takes Mutex m while it holds h, the edge h -> m goes into a
   graph, with the thread, the places the two were taken, and the other
   Mutexes it held (gates). At exit the cycles of 2 and 3 edges of distinct
   threads are potential deadlocks, unless every edge was made under one
   common gate, or two of the edges are ordered by Thread.new and #join
   (a vector clock over those only). Each is reported with the
   deadlock:... schedule that tries to make it happen (sched/deadlock.c). */
#include "../core/sr.h"

typedef struct { uint32_t *v; uint32_t n; } vclock;
static vclock *vc_of(sr_ctx *c) {
  vclock *v = c->engine_data[SR_ED_LOCKORDER];
  if (!v) {
    v = calloc(1, sizeof *v);
    if (!v) abort();
    c->engine_data[SR_ED_LOCKORDER] = v;
  }
  return v;
}
static uint32_t *vc_at(vclock *v, uint32_t i) {
  if (i >= v->n) {
    uint32_t n = v->n ? v->n : 8;
    while (n <= i) n *= 2;
    uint32_t *a = realloc(v->v, n * sizeof *a);
    if (!a) abort();
    memset(a + v->n, 0, (n - v->n) * sizeof *a);
    v->v = a; v->n = n;
  }
  return &v->v[i];
}

#define SR_MAXEDGES 4096
#define SR_GATES 4
typedef struct {
  const void *h, *m;
  uint32_t tid;
  int sh, sm;
  const void *gate[SR_GATES]; int ngate;
  uint32_t *vc; uint32_t nvc;
  int frames[SR_NFRAMES]; int nframes;
} edge;
static edge *edges;
static int nedges, lock;

static void lo_init(void) {
  sr_ctx *m = sr_main_ctx();
  *vc_at(vc_of(m), 0) = 1;
}

static void lo_thread(sr_ctx *c, int ev, sr_ctx *other) {
  if (c->id == UINT32_MAX || !other || other->id == UINT32_MAX) return;
  sr_spin_lock(&lock);
  if (ev == SR_TH_CREATE) {
    vclock *p = vc_of(c), *k = vc_of(other);
    for (uint32_t i = 0; i < p->n; i++) *vc_at(k, i) = p->v[i];
    *vc_at(k, other->id) = 1;
    (*vc_at(p, c->id))++;
  } else if (ev == SR_TH_JOIN) {
    vclock *j = vc_of(c), *k = vc_of(other);
    for (uint32_t i = 0; i < k->n; i++) if (*vc_at(j, i) < k->v[i]) *vc_at(j, i) = k->v[i];
  }
  sr_spin_unlock(&lock);
}

static void lo_acquire(sr_ctx *c, const void *m, int kind) {
  if (kind != SR_SYNC_MUTEX || c->id == UINT32_MAX || !c->nheld) return;
  int sm = c->pending.kind == SR_OP_LOCK ? c->pending.site : c->last_site;
  int top = c->nheld < SR_NHELD ? c->nheld : SR_NHELD;
  sr_spin_lock(&lock);
  for (int i = 0; i < top; i++) {
    const void *h = c->held[i];
    if (h == m) continue;
    int dup = 0;
    for (int k = 0; k < nedges && !dup; k++)
      dup = edges[k].h == h && edges[k].m == m && edges[k].tid == c->id && edges[k].sh == c->held_site[i] && edges[k].sm == sm;
    if (dup || nedges >= SR_MAXEDGES) continue;
    if (!edges) { edges = calloc(SR_MAXEDGES, sizeof *edges); if (!edges) abort(); }
    edge *e = &edges[nedges++];
    e->h = h; e->m = m; e->tid = c->id; e->sh = c->held_site[i]; e->sm = sm;
    for (int g = 0; g < top && e->ngate < SR_GATES; g++) if (g != i) e->gate[e->ngate++] = c->held[g];
    vclock *v = vc_of(c);
    e->nvc = v->n;
    e->vc = malloc(sizeof *e->vc * (v->n ? v->n : 1));
    if (e->vc && v->n) memcpy(e->vc, v->v, sizeof *e->vc * v->n);
    int n = (int)(c->depth < SR_NFRAMES ? c->depth : SR_NFRAMES);
    for (int f = n - 1; f >= 0; f--) e->frames[e->nframes++] = c->frames[f];
  }
  sr_spin_unlock(&lock);
}

static uint32_t at(const edge *e, uint32_t t) { return t < e->nvc && e->vc ? e->vc[t] : 0; }
/* a before b by Thread.new and #join */
static int hb(const edge *a, const edge *b) { return at(a, a->tid) && at(a, a->tid) <= at(b, a->tid); }
static int ordered(const edge *a, const edge *b) { return hb(a, b) || hb(b, a); }
static int gated(const edge *const *e, int n) {
  for (int g = 0; g < e[0]->ngate; g++) {
    int all = 1;
    for (int k = 1; k < n && all; k++) {
      int has = 0;
      for (int j = 0; j < e[k]->ngate; j++) if (e[k]->gate[j] == e[0]->gate[g]) has = 1;
      all = has;
    }
    if (all) return 1;
  }
  return 0;
}

static void report(const edge *const *e, int n) {
  sr_report r;
  sr_report_init(&r, SR_REP_DEADLOCK);
  r.confirmed = 0;
  r.nacc = n;
  static char how[1200];
  size_t k = (size_t)snprintf(how, sizeof how, "to steer the threads into it: SPINEL_SCHED=deadlock:");
  for (int i = 0; i < n; i++) {
    r.acc[i].site = e[i]->sm;
    r.acc[i].thread = sr_ctx_by_id(e[i]->tid);
    r.acc[i].what = "takes a Mutex";
    for (int f = 0; f < e[i]->nframes; f++) r.acc[i].frames[r.acc[i].nframes++] = e[i]->frames[f];
    r.acc[i].locks[0] = e[i]->h;
    r.acc[i].lock_sites[0] = e[i]->sh;
    r.acc[i].nlocks = 1;
    const char *a = sr_site(e[i]->sh), *b = sr_site(e[i]->sm);
    if (k < sizeof how)
      k += (size_t)snprintf(how + k, sizeof how - k, "%s%s>%s", i ? "," : "", a ? a : "?", b ? b : "?");
  }
  r.hint = "each thread takes a Mutex another one holds while it holds the next one;\n"
           "        take the Mutexes in one order everywhere";
  r.hint2 = how;
  sr_report_emit(&r);
}

static void lo_fini(void) {
  for (int a = 0; a < nedges; a++) {
    const edge *x = &edges[a];
    for (int b = a + 1; b < nedges; b++) {
      const edge *y = &edges[b];
      if (x->tid == y->tid) continue;
      if (x->m == y->h && y->m == x->h) {
        const edge *c2[2] = { x, y };
        if (!ordered(x, y) && !gated(c2, 2)) report(c2, 2);
        continue;
      }
      if (x->m != y->h) continue;
      for (int c = 0; c < nedges; c++) {
        const edge *z = &edges[c];
        if (c == a || c == b || z->tid == x->tid || z->tid == y->tid) continue;
        if (y->m != z->h || z->m != x->h || x->h == y->h || y->h == z->h) continue;
        const edge *c3[3] = { x, y, z };
        if (!ordered(x, y) && !ordered(y, z) && !ordered(x, z) && !gated(c3, 3)) report(c3, 3);
      }
    }
  }
}

const sr_engine sr_engine_lockorder = { "lockorder", lo_init, NULL, lo_acquire, NULL, lo_thread, NULL, lo_fini };
