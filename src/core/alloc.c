/* Where each object was made (sp_acc_new, DESIGN.md §5.3.1), for the
   object line of a report. A program built without sp_acc_new calls
   leaves the table empty. A slot the runtime reuses drops its entry
   (sp_hook_alloc). */
#include "sr.h"

static struct { const void *obj; int site; uint32_t tid; } *tab;
static size_t cap, len;
static int lock;

static size_t slot(const void *obj) {
  size_t i = sr_hash64((uint64_t)(uintptr_t)obj) & (cap - 1);
  while (tab[i].obj && tab[i].obj != obj) i = (i + 1) & (cap - 1);
  return i;
}
static void put(const void *obj, int site, uint32_t tid) {
  if ((len + 1) * 2 > cap) {
    size_t ocap = cap;
    __typeof__(tab) old = tab;
    cap = cap ? cap * 2 : 4096;
    tab = calloc(cap, sizeof *tab);
    if (!tab) abort();
    len = 0;
    for (size_t i = 0; i < ocap; i++) if (old[i].obj && old[i].site >= 0) put(old[i].obj, old[i].site, old[i].tid);
    free(old);
  }
  size_t i = slot(obj);
  if (!tab[i].obj) len++;
  tab[i].obj = obj; tab[i].site = site; tab[i].tid = tid;
}

SR_API void sp_acc_new(const void *obj, int site) {
  if (!obj) return;
  sr_spin_lock(&lock);
  put(obj, site, sr_cur()->id);
  sr_spin_unlock(&lock);
}

/* A reused slot: its old object is gone. (A tombstone: site -1.) */
void sr_alloc_forget(void *p, size_t n) {
  (void)n;
  if (!len) return;
  sr_spin_lock(&lock);
  size_t i = slot(p);
  if (tab[i].obj == p) tab[i].site = -1;
  sr_spin_unlock(&lock);
}

/* The object an address is in: the nearest made object at or below it,
   within 4 KiB (an instance variable's slot is in its object).
   ponytail: a probe per 8 bytes below the address; an interval tree if
   reports get slow. */
int sr_alloc_site_of(const void *addr, const char **thread) {
  if (!len) return -1;
  int site = -1;
  sr_spin_lock(&lock);
  for (uintptr_t a = (uintptr_t)addr & ~(uintptr_t)7, k = 0; k < 512 && a; a -= 8, k++) {
    size_t i = slot((const void *)a);
    if (tab[i].obj == (const void *)a && tab[i].site >= 0) {
      site = tab[i].site;
      if (thread) { sr_ctx *c = sr_ctx_by_id(tab[i].tid); *thread = c ? c->name : NULL; }
      break;
    }
  }
  sr_spin_unlock(&lock);
  return site;
}
