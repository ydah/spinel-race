/* Race prediction from a trace of one run (DESIGN.md §5.3.3): the races
   another order of the critical sections would have, which happens-before
   misses because it keeps the order the run took.

     predict [--all] TRACE     the races, one per line:
                               "predicted WSITE RSITE" (or "observed ...", with --all)
     predict --dump TRACE      the records: "TID KIND SITE ADDR"

   WCP (Kini, Mathur, Viswanathan, PLDI 2017): a release is ordered before
   a later access in a critical section of the same lock that conflicts
   with an access of the earlier one (rule a), releases follow the order
   of their critical sections' acquires (rule b), and both compose with
   happens-before. Two conflicting accesses of two threads that WCP does
   not order are a predicted race (sound for the first one). Thread.new,
   #join, Queues, ConditionVariables and the rest order as happens-before
   does, a stronger order than WCP needs: fewer predictions, none false.
   SITE is a site number; the trace's .sites file names them.
   ponytail: per-place and per-(lock, place) clocks are kept for the whole
   run; a window if traces get too big for memory. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { TR_READ, TR_WRITE, TR_ACQ, TR_REL, TR_FORK, TR_JOIN, TR_PUSH, TR_POP, TR_SIGNAL, TR_WAIT };
typedef struct { uint64_t addr; uint32_t site, tid; uint8_t kind, pad[7]; } rec;

static uint32_t T;   /* threads */
typedef uint32_t *vc;
static vc vnew(void) { vc v = calloc(T, sizeof *v); if (!v) abort(); return v; }
static void vjoin(vc a, const uint32_t *b) { for (uint32_t i = 0; i < T; i++) if (b[i] > a[i]) a[i] = b[i]; }
static int vle(const uint32_t *a, const uint32_t *b) { for (uint32_t i = 0; i < T; i++) if (a[i] > b[i]) return 0; return 1; }

/* a map from a 64-bit key to a pointer */
typedef struct { uint64_t *k; void **v; size_t cap, n; } map;
static uint64_t mix(uint64_t x) { x ^= x >> 33; x *= 0xff51afd7ed558ccdULL; x ^= x >> 33; return x; }
static void **mget(map *m, uint64_t key) {
  key = key ? key : 1;
  if ((m->n + 1) * 2 > m->cap) {
    map o = *m;
    m->cap = m->cap ? m->cap * 2 : 1024;
    m->k = calloc(m->cap, sizeof *m->k); m->v = calloc(m->cap, sizeof *m->v);
    if (!m->k || !m->v) abort();
    m->n = 0;
    for (size_t i = 0; i < o.cap; i++) if (o.k[i]) *mget(m, o.k[i]) = o.v[i];
    free(o.k); free(o.v);
  }
  size_t i = mix(key) & (m->cap - 1);
  while (m->k[i] && m->k[i] != key) i = (i + 1) & (m->cap - 1);
  if (!m->k[i]) { m->k[i] = key; m->n++; }
  return &m->v[i];
}

/* a queue of clocks */
typedef struct { vc *a; size_t head, n, cap; } vq;
static void qpush(vq *q, const uint32_t *v) {
  if (q->head + q->n == q->cap) {
    if (q->head) { memmove(q->a, q->a + q->head, q->n * sizeof *q->a); q->head = 0; }
    else { q->cap = q->cap ? q->cap * 2 : 16; q->a = realloc(q->a, q->cap * sizeof *q->a); if (!q->a) abort(); }
  }
  vc c = vnew();
  memcpy(c, v, T * sizeof *c);
  q->a[q->head + q->n++] = c;
}
static vc qfront(vq *q) { return q->n ? q->a[q->head] : NULL; }
static vc qpop(vq *q) { vc c = q->a[q->head++]; q->n--; return c; }

typedef struct { vc H, P; vq *acq, *rel; } lockst;   /* acq/rel: one queue per thread */
typedef struct { uint64_t lock; uint64_t *rd, *wr; size_t nrd, nwr, crd, cwr; } held;
typedef struct { vc H, P; held *h; size_t nh, ch; } thr;
typedef struct { uint32_t wt, wc, ws; int has_w; uint32_t *rc, *rs; } var;   /* rc[t]: read clock + 1, 0: none */

static thr *th;
static map locks, vars, lx_r, lx_w, syncs;
static int all;
static map seen;

static uint64_t lxkey(uint64_t l, uint64_t x) { return mix(l) ^ (x * 0x9E3779B97F4A7C15ULL); }

static void cur(thr *t, uint32_t id, vc out) { memcpy(out, t->P, T * sizeof *out); out[id] = t->H[id]; }

static void race(uint32_t s1, uint32_t s2, int predicted) {
  if (!predicted && !all) return;
  uint32_t a = s1 < s2 ? s1 : s2, b = s1 < s2 ? s2 : s1;
  void **p = mget(&seen, ((uint64_t)a << 32 | b) + 1);
  if (*p) return;
  *p = (void *)1;
  printf("%s %u %u\n", predicted ? "predicted" : "observed", s1, s2);
}

static void access(uint32_t t, uint64_t x, uint32_t site, int write) {
  thr *me = &th[t];
  for (size_t i = 0; i < me->nh; i++) {
    uint64_t k = lxkey(me->h[i].lock, x);
    vc *w = (vc *)mget(&lx_w, k);
    if (*w) vjoin(me->P, *w);
    if (write) { vc *r = (vc *)mget(&lx_r, k); if (*r) vjoin(me->P, *r); }
    held *h = &me->h[i];
    if (write) {
      if (h->nwr == h->cwr) { h->cwr = h->cwr ? h->cwr * 2 : 8; h->wr = realloc(h->wr, h->cwr * sizeof *h->wr); }
      h->wr[h->nwr++] = x;
    } else {
      if (h->nrd == h->crd) { h->crd = h->crd ? h->crd * 2 : 8; h->rd = realloc(h->rd, h->crd * sizeof *h->rd); }
      h->rd[h->nrd++] = x;
    }
  }
  uint32_t C[T > 0 ? T : 1];
  cur(me, t, C);
  var **vp = (var **)mget(&vars, x);
  if (!*vp) { *vp = calloc(1, sizeof **vp); (*vp)->rc = calloc(T, sizeof(uint32_t)); (*vp)->rs = calloc(T, sizeof(uint32_t)); }
  var *v = *vp;
  if (v->has_w && v->wt != t && v->wc > C[v->wt]) race(v->ws, site, v->wc <= me->H[v->wt]);
  if (write) {
    for (uint32_t u = 0; u < T; u++)
      if (u != t && v->rc[u] && v->rc[u] - 1 > C[u]) race(v->rs[u], site, v->rc[u] - 1 <= me->H[u]);
    v->has_w = 1; v->wt = t; v->wc = me->H[t]; v->ws = site;
    memset(v->rc, 0, T * sizeof *v->rc);
  } else {
    v->rc[t] = me->H[t] + 1; v->rs[t] = site;
  }
}

static lockst *lock_of(uint64_t l) {
  lockst **p = (lockst **)mget(&locks, l);
  if (!*p) {
    *p = calloc(1, sizeof **p);
    (*p)->H = vnew(); (*p)->P = vnew();
    (*p)->acq = calloc(T, sizeof(vq)); (*p)->rel = calloc(T, sizeof(vq));
  }
  return *p;
}
static void acquire(uint32_t t, uint64_t l) {
  thr *me = &th[t];
  lockst *L = lock_of(l);
  vjoin(me->H, L->H);
  vjoin(me->P, L->P);
  uint32_t C[T];
  cur(me, t, C);
  for (uint32_t u = 0; u < T; u++) if (u != t) qpush(&L->acq[u], C);
  if (me->nh == me->ch) { me->ch = me->ch ? me->ch * 2 : 4; me->h = realloc(me->h, me->ch * sizeof *me->h); }
  me->h[me->nh++] = (held){ l, NULL, NULL, 0, 0, 0, 0 };
}
static void release(uint32_t t, uint64_t l) {
  thr *me = &th[t];
  lockst *L = lock_of(l);
  uint32_t C[T];
  cur(me, t, C);
  while (qfront(&L->acq[t]) && vle(qfront(&L->acq[t]), C) && L->rel[t].n) {
    free(qpop(&L->acq[t]));
    vc r = qpop(&L->rel[t]);
    vjoin(me->P, r);
    free(r);
    cur(me, t, C);
  }
  size_t i = me->nh;
  while (i > 0 && me->h[i - 1].lock != l) i--;
  if (i > 0) {
    held *h = &me->h[i - 1];
    for (size_t k = 0; k < h->nrd; k++) { vc *r = (vc *)mget(&lx_r, lxkey(l, h->rd[k])); if (!*r) *r = vnew(); vjoin(*r, me->H); }
    for (size_t k = 0; k < h->nwr; k++) { vc *w = (vc *)mget(&lx_w, lxkey(l, h->wr[k])); if (!*w) *w = vnew(); vjoin(*w, me->H); }
    free(h->rd); free(h->wr);
    memmove(h, h + 1, (me->nh - i) * sizeof *h);
    me->nh--;
  }
  memcpy(L->H, me->H, T * sizeof *L->H);
  memcpy(L->P, me->P, T * sizeof *L->P);
  for (uint32_t u = 0; u < T; u++) if (u != t) qpush(&L->rel[u], me->H);
  me->H[t]++;
}
/* happens-before only, and as strong for WCP */
static void hb_release(uint32_t t, uint64_t o) {
  vc *s = (vc *)mget(&syncs, o);
  if (!*s) *s = vnew();
  vjoin(*s, th[t].H);
  th[t].H[t]++;
}
static void hb_acquire(uint32_t t, uint64_t o) {
  vc *s = (vc *)mget(&syncs, o);
  if (!*s) return;
  vjoin(th[t].H, *s);
  vjoin(th[t].P, *s);
}

static const char *const kinds[] = { "read", "write", "acquire", "release", "fork", "join", "push", "pop",
                                     "signal", "wait" };

int main(int argc, char **argv) {
  int dump = 0;
  const char *path = NULL;
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "--dump")) dump = 1;
    else if (!strcmp(argv[i], "--all")) all = 1;
    else path = argv[i];
  }
  if (!path) { fprintf(stderr, "usage: predict [--all|--dump] TRACE\n"); return 2; }
  FILE *f = fopen(path, "rb");
  char head[64];
  if (!f || fread(head, 1, sizeof head, f) != sizeof head || strncmp(head, "spinel-trace 1 ", 15)) {
    fprintf(stderr, "predict: %s is not a spinel-race trace\n", path);
    return 2;
  }
  long start = ftell(f);
  rec r;
  uint32_t maxt = 0;
  while (fread(&r, sizeof r, 1, f) == 1) {
    if (dump) { printf("%u %s %u %llx\n", r.tid, r.kind < 10 ? kinds[r.kind] : "?", r.site, (unsigned long long)r.addr); continue; }
    if (r.tid > maxt) maxt = r.tid;
    if ((r.kind == TR_FORK || r.kind == TR_JOIN) && r.addr > maxt) maxt = (uint32_t)r.addr;
  }
  if (dump) return 0;
  T = maxt + 1;
  th = calloc(T, sizeof *th);
  for (uint32_t t = 0; t < T; t++) { th[t].H = vnew(); th[t].P = vnew(); th[t].H[t] = 1; }
  fseek(f, start, SEEK_SET);
  while (fread(&r, sizeof r, 1, f) == 1) {
    uint32_t t = r.tid;
    switch (r.kind) {
    case TR_READ: case TR_WRITE: access(t, r.addr, r.site, r.kind == TR_WRITE); break;
    case TR_ACQ: acquire(t, r.addr); break;
    case TR_REL: release(t, r.addr); break;
    case TR_FORK: {
      uint32_t u = (uint32_t)r.addr;
      vjoin(th[u].H, th[t].H); vjoin(th[u].P, th[t].H);
      th[t].H[t]++;
      break;
    }
    case TR_JOIN: {
      uint32_t u = (uint32_t)r.addr;
      vjoin(th[t].H, th[u].H); vjoin(th[t].P, th[u].H);
      break;
    }
    case TR_PUSH: case TR_SIGNAL: hb_release(t, r.addr); break;
    case TR_POP: case TR_WAIT: hb_acquire(t, r.addr); break;
    }
  }
  return 0;
}
