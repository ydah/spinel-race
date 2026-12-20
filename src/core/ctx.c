/* Thread contexts (DESIGN.md §5.2.1) and pending operations (§5.2.2).

   Each Ruby thread has one sr_ctx, made at its Thread.new and never freed:
   the thread's word in the runtime may still point at it. The main Ruby
   thread's is sr_main; a worker OS thread that runs no Ruby thread is in
   its own context (os_ctx). */
#include "sr.h"

static sr_ctx sr_main = { .id = 0, .name = "the main thread", .file = NULL, .last_site = -1,
                          .pending = { SR_OP_UNKNOWN, NULL, -1 } };
__thread sr_ctx *sr_cur_ctx;   /* NULL: the OS thread's own context */
static __thread sr_ctx os_ctx = { .id = UINT32_MAX, .name = "internal thread", .last_site = -1,
                                  .pending = { SR_OP_UNKNOWN, NULL, -1 } };
static __thread int on_main_os;

void sr_ctx_set_main_os(void) { on_main_os = 1; }
int sr_on_main_os(void) { return on_main_os; }
sr_ctx *sr_main_ctx(void) { return &sr_main; }
sr_ctx *sr_cur(void) { return sr_cur_ctx ? sr_cur_ctx : on_main_os ? &sr_main : &os_ctx; }

/* id -> context, in chunks that never move. */
#define SR_CHUNK 1024
#define SR_NCHUNKS 4096
static sr_ctx **chunks[SR_NCHUNKS];
static uint32_t nctx = 1;
static int table_lock;

/* runtime thread -> context, open addressing */
static struct { const void *rt; sr_ctx *c; } *rtmap;
static size_t rtcap, rtlen;

static void rtmap_put(const void *rt, sr_ctx *c) {
  if ((rtlen + 1) * 2 > rtcap) {
    size_t ncap = rtcap ? rtcap * 2 : 256;
    void *old = rtmap;
    size_t ocap = rtcap;
    rtmap = calloc(ncap, sizeof *rtmap);
    if (!rtmap) abort();
    rtcap = ncap; rtlen = 0;
    for (size_t i = 0; i < ocap; i++) {
      __typeof__(rtmap) o = old;
      if (o[i].rt) rtmap_put(o[i].rt, o[i].c);
    }
    free(old);
  }
  size_t i = sr_hash64((uint64_t)(uintptr_t)rt) & (rtcap - 1);
  while (rtmap[i].rt && rtmap[i].rt != rt) i = (i + 1) & (rtcap - 1);
  if (!rtmap[i].rt) rtlen++;
  rtmap[i].rt = rt;
  rtmap[i].c = c;
}

sr_ctx *sr_ctx_new(const void *rt, const char *file, long line) {
  sr_ctx *c = calloc(1, sizeof *c);
  if (!c) abort();
  c->rt = rt;
  c->file = file;
  c->line = line;
  c->last_site = -1;
  c->pending = (sr_pending){ SR_OP_UNKNOWN, NULL, -1 };
  const char *base = file ? strrchr(file, '/') : NULL;
  if (file) snprintf(c->name, sizeof c->name, "Thread.new at %s:%ld", base ? base + 1 : file, line);
  else snprintf(c->name, sizeof c->name, "internal thread");
  sr_spin_lock(&table_lock);
  c->id = nctx;
  uint32_t k = nctx / SR_CHUNK;
  if (k < SR_NCHUNKS) {
    if (!chunks[k]) chunks[k] = calloc(SR_CHUNK, sizeof(sr_ctx *));
    if (chunks[k]) { chunks[k][nctx % SR_CHUNK] = c; nctx++; }
  }
  rtmap_put(rt, c);
  sr_spin_unlock(&table_lock);
  return c;
}

sr_ctx *sr_ctx_by_id(uint32_t id) {
  if (id == 0) return &sr_main;
  if (id >= nctx) return NULL;
  sr_ctx **ch = chunks[id / SR_CHUNK];
  return ch ? ch[id % SR_CHUNK] : NULL;
}
uint32_t sr_nctx(void) { return nctx; }

sr_ctx *sr_ctx_of(const void *rt) {
  sr_ctx *c = NULL;
  sr_spin_lock(&table_lock);
  if (rtmap && rt) {
    size_t i = sr_hash64((uint64_t)(uintptr_t)rt) & (rtcap - 1);
    while (rtmap[i].rt && rtmap[i].rt != rt) i = (i + 1) & (rtcap - 1);
    c = rtmap[i].c;
  }
  sr_spin_unlock(&table_lock);
  return c ? c : &sr_main;
}

/* Two pending operations conflict when they touch one place and one of
   them writes, or one sync object, or when either is not known. */
static int sr_op_is_sync(int k) { return k >= SR_OP_LOCK && k <= SR_OP_SPAWN; }
int sr_conflict(const sr_pending *a, const sr_pending *b) {
  if (a->kind == SR_OP_UNKNOWN || b->kind == SR_OP_UNKNOWN) return 1;
  if (a->kind == SR_OP_NONE || b->kind == SR_OP_NONE) return 0;
  if (a->addr != b->addr) return 0;
  if (sr_op_is_sync(a->kind) || sr_op_is_sync(b->kind)) return sr_op_is_sync(a->kind) == sr_op_is_sync(b->kind);
  return a->kind == SR_OP_WRITE || b->kind == SR_OP_WRITE;
}

const char *sr_op_name(int kind) {
  static const char *const names[] = { "none", "unknown", "read", "write", "lock", "unlock", "push",
                                       "pop", "wait", "signal", "join", "spawn" };
  return kind >= 0 && kind <= SR_OP_SPAWN ? names[kind] : "?";
}
