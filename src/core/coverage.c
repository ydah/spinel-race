/* Concurrency coverage (ROADMAP P3.4): the reads-from pairs a run made,
   a write at one site read at another by another thread. SPINEL_RACE_
   COVERAGE=FILE writes them at exit, one "WRITE_SITE READ_SITE" per line
   as "file:line". The rff policy reads the last writes too. */
#include "sr.h"

int sr_cov_on;
static int lock;
static struct { const void *addr; int site; uint32_t tid; } *last;   /* per address */
static size_t lcap, llen;
static uint64_t *pairs;   /* (wsite << 32 | rsite) + 1 */
static size_t pcap, plen;

static size_t lslot(const void *a) {
  size_t i = sr_hash64((uint64_t)(uintptr_t)a) & (lcap - 1);
  while (last[i].addr && last[i].addr != a) i = (i + 1) & (lcap - 1);
  return i;
}
static void lgrow(void) {
  size_t ocap = lcap;
  __typeof__(last) old = last;
  lcap = lcap ? lcap * 2 : 4096;
  last = calloc(lcap, sizeof *last);
  if (!last) abort();
  llen = 0;
  for (size_t i = 0; i < ocap; i++) if (old[i].addr) { last[lslot(old[i].addr)] = old[i]; llen++; }
  free(old);
}
static int padd(uint64_t k) {
  if ((plen + 1) * 2 > pcap) {
    size_t ocap = pcap;
    uint64_t *old = pairs;
    pcap = pcap ? pcap * 2 : 1024;
    pairs = calloc(pcap, sizeof *pairs);
    if (!pairs) abort();
    plen = 0;
    for (size_t i = 0; i < ocap; i++) if (old[i]) padd(old[i]);
    free(old);
  }
  size_t i = sr_hash64(k) & (pcap - 1);
  while (pairs[i] && pairs[i] != k) i = (i + 1) & (pcap - 1);
  if (pairs[i]) return 0;
  pairs[i] = k;
  plen++;
  return 1;
}

void sr_cov_access(sr_ctx *c, const void *addr, int site, int write) {
  sr_spin_lock(&lock);
  if ((llen + 1) * 2 > lcap) lgrow();
  size_t i = lslot(addr);
  if (write) {
    if (!last[i].addr) llen++;
    last[i].addr = addr; last[i].site = site; last[i].tid = c->id;
  } else if (last[i].addr && last[i].tid != c->id) {
    padd(((uint64_t)(uint32_t)last[i].site << 32 | (uint32_t)site) + 1);
  }
  sr_spin_unlock(&lock);
}

int sr_cov_last_write(const void *addr, int *site, uint32_t *tid) {
  int found = 0;
  sr_spin_lock(&lock);
  if (lcap) {
    size_t i = lslot(addr);
    if (last[i].addr) { *site = last[i].site; *tid = last[i].tid; found = 1; }
  }
  sr_spin_unlock(&lock);
  return found;
}

size_t sr_cov_npairs(void) { return plen; }

static const char *path;
__attribute__((constructor)) static void sr_cov_init(void) {
  path = getenv("SPINEL_RACE_COVERAGE");
  if (path && *path) sr_cov_on = 1;
}
/* (core/dispatch.c's sr_exit calls the schedule's fini, which calls this) */
void sr_cov_fini(void) {
  if (!path || !*path) return;
  FILE *f = fopen(path, "w");
  if (!f) { fprintf(stderr, "spinel-race: cannot write %s\n", path); return; }
  for (size_t i = 0; i < pcap; i++) {
    if (!pairs[i]) continue;
    uint64_t k = pairs[i] - 1;
    const char *w = sr_site((int)(k >> 32)), *r = sr_site((int)(uint32_t)k);
    fprintf(f, "%s %s\n", w ? w : "?", r ? r : "?");
  }
  fclose(f);
}
