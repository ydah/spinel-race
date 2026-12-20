/* E3: the trace of a run (DESIGN.md §5.3.3, §6.2), for race prediction
   offline (tools/predict). Under a policy one worker runs everything, so
   the order of the records is the order of the run.

   The file starts with a 64-byte header line:
     spinel-trace 1 SITES_FINGERPRINT NSITES
   then 24-byte records: addr u64, site u32, tid u32, kind u8, 7 bytes pad.
   FILE.threads names the threads: "ID NAME" per line; FILE.sites holds
   the site table, one "file:line" per line, the site number its line - 1.
   SPINEL_RACE_TRACE=FILE, default .spinel-race/traces/PROG-PID.trace. */
#include "../core/sr.h"
#include <sys/stat.h>

enum { TR_READ, TR_WRITE, TR_ACQ, TR_REL, TR_FORK, TR_JOIN, TR_PUSH, TR_POP, TR_SIGNAL, TR_WAIT };
typedef struct { uint64_t addr; uint32_t site, tid; uint8_t kind, pad[7]; } rec;
_Static_assert(sizeof(rec) == 24, "a trace record is 24 bytes");

static FILE *f;
static char path[1024];
static int lock;

static void put(uint64_t addr, int site, sr_ctx *c, int kind) {
  if (!f) return;
  rec r = { addr, (uint32_t)site, c->id == UINT32_MAX ? 0 : c->id, (uint8_t)kind, { 0 } };
  sr_spin_lock(&lock);
  fwrite(&r, sizeof r, 1, f);
  sr_spin_unlock(&lock);
}

static void tr_init(void) {
  const char *p = getenv("SPINEL_RACE_TRACE");
  if (p && *p) snprintf(path, sizeof path, "%s", p);
  else {
    char d[1024];
    snprintf(d, sizeof d, "%s/traces", sr_cfg.dir);
    sr_mkdirs(d);
    snprintf(path, sizeof path, "%s/%s-%d.trace", d, sr_progname(), (int)getpid());
  }
  f = fopen(path, "wb");
  if (!f) { fprintf(stderr, "spinel-race: cannot write the trace %s\n", path); return; }
  uint64_t h = 0;
  int n = sp_acc_sites ? sp_acc_nsites : 0;
  for (int i = 0; i < n; i++) h = sr_hash_str(h, sp_acc_sites[i]);
  char head[64];
  memset(head, ' ', sizeof head);
  int k = snprintf(head, sizeof head, "spinel-trace 1 %016llx %d", (unsigned long long)sr_hash64(h), n);
  if (k < 63) head[k] = ' ';
  head[63] = '\n';
  fwrite(head, 1, sizeof head, f);
  char sp[1100];
  snprintf(sp, sizeof sp, "%s.sites", path);
  FILE *s = fopen(sp, "w");
  for (int i = 0; s && i < n; i++) fprintf(s, "%s\n", sp_acc_sites[i]);
  if (s) fclose(s);
}
static void tr_access(sr_ctx *c, const void *addr, int site, int write) {
  put((uint64_t)(uintptr_t)addr, site, c, write ? TR_WRITE : TR_READ);
}
static void tr_acquire(sr_ctx *c, const void *s, int kind) {
  if (kind == SR_SYNC_THREAD) return;   /* (the thread events) */
  int site = c->pending.kind >= SR_OP_LOCK ? c->pending.site : c->last_site;
  put((uint64_t)(uintptr_t)s, site, c, kind == SR_SYNC_MUTEX ? TR_ACQ : kind == SR_SYNC_QUEUE ? TR_POP : TR_WAIT);
}
static void tr_release(sr_ctx *c, const void *s, int kind) {
  if (kind == SR_SYNC_THREAD) return;
  put((uint64_t)(uintptr_t)s, c->last_site, c, kind == SR_SYNC_MUTEX ? TR_REL : kind == SR_SYNC_QUEUE ? TR_PUSH : TR_SIGNAL);
}
static void tr_thread(sr_ctx *c, int ev, sr_ctx *other) {
  if (!other || other->id == UINT32_MAX) return;
  if (ev == SR_TH_CREATE) put(other->id, c->last_site, c, TR_FORK);
  else if (ev == SR_TH_JOIN) put(other->id, c->last_site, c, TR_JOIN);
}
static void tr_fini(void) {
  if (!f) return;
  fclose(f);
  f = NULL;
  char tp[1100];
  snprintf(tp, sizeof tp, "%s.threads", path);
  FILE *t = fopen(tp, "w");
  if (!t) return;
  for (uint32_t i = 0; i < sr_nctx(); i++) {
    sr_ctx *c = sr_ctx_by_id(i);
    if (c) fprintf(t, "%u %s%s%s\n", i, c->name, c->tname[0] ? " " : "", c->tname);
  }
  fclose(t);
  if (getenv("SPINEL_RACE_TRACE_SAY")) fprintf(stderr, "spinel-race: trace in %s\n", path);
}

const sr_engine sr_engine_trace = { "trace", tr_init, tr_access, tr_acquire, tr_release, tr_thread, NULL, tr_fini };
