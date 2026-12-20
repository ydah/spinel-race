/* The hooks: Spinel's runtime events (lib/sp_event.h) and the program's
   accesses (--instrument=access, lib/sp_access.h), handed to the engines.

   The default is the TSan engine alone; then an access goes to it without
   the engine table (DESIGN.md §5.2.3). Which engines run is decided once,
   at start-up: SPINEL_RACE_ENGINES=tsan,lockorder,trace,atomicity. */
#include "sr.h"

extern __thread sr_ctx *sr_cur_ctx;
sr_ctx *sr_ctx_new(const void *rt, const char *file, long line);
void sr_ctx_set_main_os(void);

sr_config sr_cfg;
static const sr_engine *engines[4];
static int nengines;
static int tsan_on;

#define EACH(fn, ...) do { \
    for (int i_ = 0; i_ < nengines; i_++) if (engines[i_]->fn) engines[i_]->fn(__VA_ARGS__); \
  } while (0)

static void sr_acquire(sr_ctx *c, const void *a, int kind) { EACH(acquire, c, a, kind); }
static void sr_release(sr_ctx *c, const void *a, int kind) { EACH(release, c, a, kind); }

/* The trap procs (sp_hook_trap_enter): the order they share with the main
   thread, and how many have ended. Main acquires it once per new end. */
static char sr_trap;
static long sr_trap_gen;
static long sr_trap_seen;   /* the main thread's */
static void sr_main_sees_traps(sr_ctx *c) {
  long g = __atomic_load_n(&sr_trap_gen, __ATOMIC_ACQUIRE);
  if (g != sr_trap_seen) { sr_trap_seen = g; sr_acquire(c, &sr_trap, SR_SYNC_TRAP); }
}
#define SR_IS_MAIN(c) ((c) == sr_main_ctx() && sr_on_main_os())

static void sr_exit(void);

static int sr_engine_named(const char *list, const char *name) {
  size_t n = strlen(name);
  for (const char *p = list; p && *p;) {
    const char *e = strchr(p, ',');
    size_t k = e ? (size_t)(e - p) : strlen(p);
    if (k == n && !strncmp(p, name, n)) return 1;
    p = e ? e + 1 : NULL;
  }
  return 0;
}

static void sr_check_abi(void) {
  int abi = sp_event_abi ? sp_event_abi : 1;
  sr_cfg.caps = abi >= 2 ? sp_event_caps : SR_ABI1_CAPS;
  /* what every engine needs */
  unsigned long need = SP_EVCAP_THREAD | SP_EVCAP_SYNC | SP_EVCAP_ALLOC;
  if ((sr_cfg.caps & need) != need) {
    fprintf(stderr, "spinel-race: the runtime lacks hooks this bridge needs:%s%s%s (sp_event_caps %#lx)\n",
            sr_cfg.caps & SP_EVCAP_THREAD ? "" : " thread", sr_cfg.caps & SP_EVCAP_SYNC ? "" : " sync",
            sr_cfg.caps & SP_EVCAP_ALLOC ? "" : " alloc", sr_cfg.caps);
    exit(2);
  }
}

__attribute__((constructor)) static void sr_init(void) {
  sr_ctx_set_main_os();
  sr_check_abi();
  sr_cfg.has_tsan = sr_tsan_available();
  const char *d = getenv("SPINEL_RACE_DIR");
  sr_cfg.dir = d && *d ? d : ".spinel-race";
  const char *q = getenv("SPINEL_RACE_QUEUE");
  if (q && !strcmp(q, "element")) {
    if (sr_cfg.caps & SP_EVCAP_QCLEAR) sr_cfg.queue_element = 1;
    else fprintf(stderr, "spinel-race: SPINEL_RACE_QUEUE=element needs sp_hook_queue_clear; "
                         "Queues stay ordered per queue\n");
  }
  const char *list = getenv("SPINEL_RACE_ENGINES");
  extern const char sr_default_engines[];
  if (!list || !*list) list = sr_default_engines;
  /* race.o always runs TSan: it is linked, and it would see the runtime's
     own synchronization otherwise */
  if (sr_cfg.has_tsan) { engines[nengines++] = &sr_engine_tsan; tsan_on = 1; }
  if (sr_engine_named(list, "lockorder")) engines[nengines++] = &sr_engine_lockorder;
  if (sr_engine_named(list, "trace")) engines[nengines++] = &sr_engine_trace;
  if (sr_engine_named(list, "atomicity")) engines[nengines++] = &sr_engine_atomicity;
  sr_cfg.only_tsan = tsan_on && nengines == 1;
  sr_report_setup();
  atexit(sr_exit);
  EACH(init);
}

/* At exit: the engines' last reports, the schedule log, the summary. The
   TSan engine ends its ignore last: TSan checks it next (its exit handler
   was registered before this one). Without TSan the bridge decides the
   exit status itself. */
static void sr_exit(void) {
  for (int i = nengines - 1; i >= 0; i--) if (engines[i]->fini && engines[i] != &sr_engine_tsan) engines[i]->fini();
  sr_sched_fini();
  sr_report_fini();
  if (tsan_on) { sr_engine_tsan.fini(); return; }
  if (sr_report_failed()) { fflush(NULL); _exit(66); }
}

/* ---- runtime events ---- */
SR_API void sp_hook_thread_create(void *t, void **data, const char *file, long line) {
  sr_ctx *me = sr_cur();
  sr_ctx *c = sr_ctx_new(t, file, line);
  *data = c;
  EACH(thread, me, SR_TH_CREATE, c);
  sr_release(me, t, SR_SYNC_THREAD);
}
SR_API void sp_hook_thread_switch(void *t, void **data) {
  (void)t;
  sr_ctx *to = data ? (sr_ctx *)*data : NULL;
  if (to == sr_cur_ctx) return;
  sr_ctx *from = sr_cur();
  if (SR_IS_MAIN(from)) sr_release(from, &sr_trap, SR_SYNC_TRAP);   /* main stops: a trap may run */
  sr_cur_ctx = to;
  sr_ctx *now = sr_cur();
  EACH(thread, from, SR_TH_SWITCH, now);
  if (SR_IS_MAIN(now)) sr_main_sees_traps(now);
}
SR_API void sp_hook_thread_begin(void *t) {
  sr_ctx *c = sr_cur();
  sr_acquire(c, t, SR_SYNC_THREAD);
  EACH(thread, c, SR_TH_BEGIN, c);
}
/* A trap proc runs on a thread of its own (lib/sp_cold.c), where CRuby
   runs it on the main thread, between two of main's steps: it is ordered
   after main's last stop (a switch away from main) and before main's next
   access. */
SR_API void sp_hook_trap_enter(void) { sr_acquire(sr_cur(), &sr_trap, SR_SYNC_TRAP); }
SR_API void sp_hook_trap_leave(void) {
  sr_release(sr_cur(), &sr_trap, SR_SYNC_TRAP);
  __atomic_fetch_add(&sr_trap_gen, 1, __ATOMIC_RELEASE);
}
SR_API void sp_hook_thread_end(void *t) {
  sr_ctx *c = sr_cur();
  EACH(thread, c, SR_TH_END, c);
  sr_release(c, t, SR_SYNC_THREAD);
}
SR_API void sp_hook_thread_join(void *t) {
  sr_ctx *c = sr_cur();
  sr_acquire(c, t, SR_SYNC_THREAD);
  EACH(thread, c, SR_TH_JOIN, sr_ctx_of(t));
}
SR_API void sp_hook_thread_name(void *t, const char *name) {
  sr_ctx *c = sr_ctx_of(t);
  if (c == sr_main_ctx() && t) return;   /* not a thread the bridge saw made */
  snprintf(c->tname, sizeof c->tname, "%s", name ? name : "");
  EACH(thread, sr_cur(), SR_TH_NAME, c);
}

/* The Ruby Mutexes a thread holds, for the lock-order engine and the
   reports. The site is the sync call's (sp_acc_sync), or the thread's last
   access before it. */
static int sync_site_of(sr_ctx *c) {
  return c->pending.kind == SR_OP_LOCK || c->pending.kind == SR_OP_WAIT ? c->pending.site : c->last_site;
}
SR_API void sp_hook_mutex_lock(void *m) {
  sr_ctx *c = sr_cur();
  sr_acquire(c, m, SR_SYNC_MUTEX);
  if (c->nheld < SR_NHELD) { c->held[c->nheld] = m; c->held_site[c->nheld] = sync_site_of(c); }
  c->nheld++;
  sr_sched_on_mutex(c, m, 1);
}
SR_API void sp_hook_mutex_unlock(void *m) {
  sr_ctx *c = sr_cur();
  sr_sched_on_mutex(c, m, 0);
  sr_release(c, m, SR_SYNC_MUTEX);
  int top = c->nheld < SR_NHELD ? c->nheld : SR_NHELD;
  for (int i = top - 1; i >= 0; i--) {
    if (c->held[i] != m) continue;
    for (int j = i; j + 1 < top; j++) { c->held[j] = c->held[j + 1]; c->held_site[j] = c->held_site[j + 1]; }
    c->nheld--;
    return;
  }
  if (c->nheld > SR_NHELD) c->nheld--;   /* one past the table */
}

/* Queues. Per queue by default: a pop is ordered after every earlier push
   to that queue. Per element with SPINEL_RACE_QUEUE=element: the k-th pop
   after the k-th push only (FIFO). Both hooks run under the queue's lock,
   so the counts agree with the queue; Queue#clear moves the pop count on
   (sp_hook_queue_clear). The sync address of (queue, k) is a byte of a
   table: a collision adds an order, never a false report. */
#define SR_NQSLOTS 65536
static char sr_qslots[SR_NQSLOTS];
static struct { const void *q; uint64_t push, pop; } *qcount;
static size_t qcap, qlen;
static int qlock;
static uint64_t *sr_qcounter(const void *q, int pop) {
  if ((qlen + 1) * 2 > qcap) {
    size_t ocap = qcap, ncap = qcap ? qcap * 2 : 256;
    __typeof__(qcount) old = qcount;
    qcount = calloc(ncap, sizeof *qcount);
    if (!qcount) abort();
    qcap = ncap; qlen = 0;
    for (size_t i = 0; i < ocap; i++) {
      if (!old[i].q) continue;
      size_t j = sr_hash64((uint64_t)(uintptr_t)old[i].q) & (qcap - 1);
      while (qcount[j].q) j = (j + 1) & (qcap - 1);
      qcount[j] = old[i]; qlen++;
    }
    free(old);
  }
  size_t i = sr_hash64((uint64_t)(uintptr_t)q) & (qcap - 1);
  while (qcount[i].q && qcount[i].q != q) i = (i + 1) & (qcap - 1);
  if (!qcount[i].q) { qcount[i].q = q; qlen++; }
  return pop ? &qcount[i].pop : &qcount[i].push;
}
static const void *sr_qslot(const void *q, int pop) {
  sr_spin_lock(&qlock);
  uint64_t k = (*sr_qcounter(q, pop))++;
  sr_spin_unlock(&qlock);
  return &sr_qslots[sr_hash64((uint64_t)(uintptr_t)q ^ sr_hash64(k)) % SR_NQSLOTS];
}
SR_API void sp_hook_queue_push(void *q) {
  sr_release(sr_cur(), sr_cfg.queue_element ? sr_qslot(q, 0) : q, SR_SYNC_QUEUE);
}
SR_API void sp_hook_queue_pop(void *q) {
  sr_acquire(sr_cur(), sr_cfg.queue_element ? sr_qslot(q, 1) : q, SR_SYNC_QUEUE);
}
SR_API void sp_hook_queue_clear(void *q, long n) {
  if (!sr_cfg.queue_element || n <= 0) return;
  sr_spin_lock(&qlock);
  *sr_qcounter(q, 1) += (uint64_t)n;
  sr_spin_unlock(&qlock);
}
SR_API void sp_hook_cond_signal(void *cv) { sr_release(sr_cur(), cv, SR_SYNC_COND); }
SR_API void sp_hook_cond_wait(void *cv) { sr_acquire(sr_cur(), cv, SR_SYNC_COND); }
/* An interrupt (#raise, #kill, an exception passed on to main) is a message
   from the sender to the fiber that takes it. */
SR_API void sp_hook_interrupt_send(void *f) { sr_release(sr_cur(), f, SR_SYNC_INTERRUPT); }
SR_API void sp_hook_interrupt_take(void *f) { sr_acquire(sr_cur(), f, SR_SYNC_INTERRUPT); }

/* Bytes written to a pipe, a socket or a file and read back order the
   writer before the reader (core/io.c finds the file's sync address). */
const void *sr_file_addr(int fd);
void sr_io_pair(int a, int b);
SR_API void sp_hook_io_pair(int a, int b) { sr_io_pair(a, b); }
SR_API void sp_hook_io_write(int fd) { const void *a = sr_file_addr(fd); if (a) sr_release(sr_cur(), a, SR_SYNC_IO); }
SR_API void sp_hook_io_read(int fd) { const void *a = sr_file_addr(fd); if (a) sr_acquire(sr_cur(), a, SR_SYNC_IO); }

/* TSan clears the ignore when it calls a signal handler and sets it back
   when the handler returns. A stack overflow handler raises instead. */
SR_API void sp_hook_signal_escape(void) { sr_ctx *c = sr_cur(); EACH(thread, c, SR_TH_SIGESC, c); }

/* sp_hook_fiber_jump (§5.1.3): a longjmp across Fiber stacks. TSan's own
   longjmp is kept out on Linux (engine/tsan.c, W7); nothing else needs it. */
SR_API void sp_hook_fiber_jump(void *from, void *to) { (void)from; (void)to; }

void sr_alloc_forget(void *p, size_t n);
SR_API void sp_hook_alloc(void *p, size_t n) {
  sr_alloc_forget(p, n);
  EACH(alloc, p, n);
}

/* ---- accesses ----
   Under a SPINEL_SCHED policy an access is a switch point: the thread
   stops there with the access as its pending operation, and a lost update
   shows when a switch falls between a read and its write. */
static inline void sr_access(const void *addr, int site, int write) {
  sr_ctx *c = sr_cur();
  c->pending = (sr_pending){ (uint8_t)(write ? SR_OP_WRITE : SR_OP_READ), addr, site };
  sp_sched_point();
  c->pending.kind = SR_OP_UNKNOWN;
  c->last_site = site;
  c->nsteps++;
  if (SR_IS_MAIN(c)) sr_main_sees_traps(c);
  if (SR_UNLIKELY(sr_cov_on)) sr_cov_access(c, addr, site, write);
  if (SR_UNLIKELY(sr_sched_watch)) sr_sched_on_access(c, addr, site, write);
  if (SR_LIKELY(sr_cfg.only_tsan)) { sr_tsan_access(c, addr, site, write); return; }
  EACH(access, c, addr, site, write);
}
SR_API void sp_acc_read(const void *addr, int site) { sr_access(addr, site, 0); }
SR_API void sp_acc_write(const void *addr, int site) { sr_access(addr, site, 1); }

/* A sync call is next (§5.1.3): its kind (SR_OP_LOCK ...), its object and
   its site are the thread's pending operation at the runtime's own switch
   point in the call. */
SR_API void sp_acc_sync(const void *obj, int kind, int site) {
  sr_ctx *c = sr_cur();
  c->pending = (sr_pending){ (uint8_t)kind, obj, site };
}

/* A method's frame. TSan keeps its own stack per fiber; the core keeps the
   def sites of the outer SR_NFRAMES for the other engines' reports. */
void sr_tsan_enter(sr_ctx *c, int site);
void sr_tsan_leave(sr_ctx *c);
SR_API long sp_acc_enter(int site) {
  sr_ctx *c = sr_cur();
  static uint32_t serial;
  if (c->depth < SR_NFRAMES) { c->frames[c->depth] = site; c->frame_serial[c->depth] = __atomic_add_fetch(&serial, 1, __ATOMIC_RELAXED); }
  if (tsan_on) sr_tsan_enter(c, site);
  return c->depth++;
}
SR_API void sp_acc_leave(long *depth) {
  sr_ctx *c = sr_cur();
  while (c->depth > *depth) { c->depth--; if (tsan_on) sr_tsan_leave(c); }
}
