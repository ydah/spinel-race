/* E4: atomicity violations (DESIGN.md §5.3.4).

   A candidate: in one call of a method, a thread reads x in a critical
   section of Mutex m, leaves it, and writes x in a later critical section
   of m. When another thread writes x under a Mutex too, its write could
   come between the two and be lost: the candidate is reported (not
   confirmed) with the atom:R,W,O schedule that tries to make that happen
   (sched/race_pair.c). Accesses with no Mutex held are data races, E1's. */
#include "../core/sr.h"

#define SR_RING 64
typedef struct { const void *addr, *m; int site; uint32_t cs, depth, serial; } readrec;
typedef struct {
  const void *lk[SR_NHELD]; uint32_t cs[SR_NHELD]; int n;
  uint32_t next_cs;
  readrec ring[SR_RING]; int at;
} tstate;

static tstate *st_of(sr_ctx *c) {
  tstate *s = c->engine_data[SR_ED_ATOMICITY];
  if (!s) {
    s = calloc(1, sizeof *s);
    if (!s) abort();
    c->engine_data[SR_ED_ATOMICITY] = s;
  }
  return s;
}

#define SR_NCAND 256
static struct { int r, w; const void *addr; uint32_t tid; } cand[SR_NCAND];
static int ncand;
/* writes under a Mutex, per place: who and where (a few each) */
#define SR_WTAB 65536
static struct { const void *addr; uint32_t tid[4]; int site[4]; int n; } wtab[SR_WTAB];
static int lock;

static void at_acquire(sr_ctx *c, const void *m, int kind) {
  if (kind != SR_SYNC_MUTEX) return;
  tstate *s = st_of(c);
  if (s->n < SR_NHELD) { s->lk[s->n] = m; s->cs[s->n] = ++s->next_cs; }
  s->n++;
}
static void at_release(sr_ctx *c, const void *m, int kind) {
  if (kind != SR_SYNC_MUTEX) return;
  tstate *s = st_of(c);
  int top = s->n < SR_NHELD ? s->n : SR_NHELD;
  for (int i = top - 1; i >= 0; i--) {
    if (s->lk[i] != m) continue;
    for (int j = i; j + 1 < top; j++) { s->lk[j] = s->lk[j + 1]; s->cs[j] = s->cs[j + 1]; }
    s->n--;
    return;
  }
  if (s->n > SR_NHELD) s->n--;
}

static void at_access(sr_ctx *c, const void *addr, int site, int write) {
  if (c->id == UINT32_MAX) return;
  tstate *s = st_of(c);
  if (!s->n || s->n > SR_NHELD) return;
  const void *m = s->lk[s->n - 1];
  uint32_t cs = s->cs[s->n - 1];
  uint32_t depth = (uint32_t)c->depth;
  uint32_t serial = depth > 0 && depth <= SR_NFRAMES ? c->frame_serial[depth - 1] : 0;
  if (!write) {
    s->ring[s->at] = (readrec){ addr, m, site, cs, depth, serial };
    s->at = (s->at + 1) % SR_RING;
    return;
  }
  sr_spin_lock(&lock);
  size_t i = ((uintptr_t)addr >> 3) & (SR_WTAB - 1);
  if (wtab[i].addr != addr) { wtab[i].addr = addr; wtab[i].n = 0; }
  int known = 0;
  for (int k = 0; k < wtab[i].n; k++) if (wtab[i].tid[k] == c->id) known = 1;
  if (!known && wtab[i].n < 4) { wtab[i].tid[wtab[i].n] = c->id; wtab[i].site[wtab[i].n] = site; wtab[i].n++; }
  /* the thread's last read of x decides: read again in this critical
     section (a wait loop's check after the wake-up), the write is
     based on what it holds now. A read at the write's own site is the
     write's statement reading x (`@x = ...` checks it first). */
  for (int k = 1; k <= SR_RING; k++) {
    readrec *r = &s->ring[(s->at - k + SR_RING) % SR_RING];
    if (r->addr != addr || (r->site == site && r->cs == cs)) continue;
    if (r->m == m && r->cs != cs && r->depth == depth && r->serial == serial) {
      int dup = 0;
      for (int j = 0; j < ncand && !dup; j++) dup = cand[j].r == r->site && cand[j].w == site;
      if (!dup && ncand < SR_NCAND) cand[ncand++] = (__typeof__(cand[0])){ r->site, site, addr, c->id };
    }
    r->addr = NULL;
    break;
  }
  sr_spin_unlock(&lock);
}

static void at_fini(void) {
  for (int i = 0; i < ncand; i++) {
    size_t k = ((uintptr_t)cand[i].addr >> 3) & (SR_WTAB - 1);
    if (wtab[k].addr != cand[i].addr) continue;
    int other = -1;
    for (int j = 0; j < wtab[k].n; j++) if (wtab[k].tid[j] != cand[i].tid) other = j;
    if (other < 0) continue;
    sr_report r;
    sr_report_init(&r, SR_REP_ATOMICITY);
    r.confirmed = 0;
    r.nacc = 3;
    sr_ctx *t = sr_ctx_by_id(cand[i].tid), *o = sr_ctx_by_id(wtab[k].tid[other]);
    r.acc[0] = (sr_access_rec){ .site = cand[i].r, .thread = t, .what = "reads" };
    r.acc[1] = (sr_access_rec){ .site = cand[i].w, .write = 1, .thread = t, .what = "then writes back" };
    r.acc[2] = (sr_access_rec){ .site = wtab[k].site[other], .write = 1, .thread = o, .what = "while another thread writes" };
    r.hint = "the read and the write back are in two critical sections of one Mutex;\n"
             "        a write of another thread between them is lost. Hold the Mutex across both";
    static char how[800];
    const char *a = sr_site(cand[i].r), *b = sr_site(cand[i].w), *c = sr_site(wtab[k].site[other]);
    snprintf(how, sizeof how, "to steer a write in between: SPINEL_SCHED=atom:%s,%s,%s", a ? a : "?", b ? b : "?",
             c ? c : "?");
    r.hint2 = how;
    sr_report_emit(&r);
  }
}

const sr_engine sr_engine_atomicity = { "atomicity", NULL, at_access, at_acquire, at_release, NULL, NULL, at_fini };
