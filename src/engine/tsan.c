/* E1: ThreadSanitizer (DESIGN.md §5.3.1), the default engine.

   The program's C and Spinel's runtime are not compiled with
   -fsanitize=thread: TSan sees only what this file tells it (docs/design.md).

   - Each Ruby thread is one TSan fiber. A worker switching threads switches
     fibers without synchronization, so two threads that ran one after the
     other on one worker are still unordered.
   - Every TSan context ignores the synchronization it would infer from the
     runtime's own pthread locks and atomics (AnnotateIgnoreSyncBegin). The
     happens-before edges come only from the Ruby-level events, each made
     with the ignore lifted for one call.
   - It ignores memory accesses too, but for the program's own (sp_acc_*):
     the runtime's memcpy and friends, which TSan's Linux interceptors see,
     are not Ruby accesses.
   - Ruby accesses carry a site number as their PC. The report callback maps
     the numbers back to Ruby files and lines.

   Every TSan interface the bridge uses is in this file (DESIGN.md §11). */
#include "../core/sr.h"
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>

void *__tsan_get_current_fiber(void);
void *__tsan_create_fiber(unsigned flags);
void __tsan_switch_to_fiber(void *fiber, unsigned flags);
void __tsan_set_fiber_name(void *fiber, const char *name);
void __tsan_read8_pc(void *addr, void *pc);
void __tsan_write8_pc(void *addr, void *pc);
void __tsan_func_entry(void *pc);
void __tsan_func_exit(void);
void AnnotateIgnoreSyncBegin(const char *file, int line);
void AnnotateIgnoreSyncEnd(const char *file, int line);
/* reads and writes; unlike AnnotateIgnoreReads*, no trace events */
void __tsan_ignore_thread_begin(void);
void __tsan_ignore_thread_end(void);
void AnnotateHappensBefore(const char *file, int line, void *addr);
void AnnotateHappensAfter(const char *file, int line, void *addr);
void __tsan_java_init(uintptr_t heap_begin, uintptr_t heap_size);
void __tsan_java_alloc(uintptr_t ptr, uintptr_t size);
void __tsan_java_free(uintptr_t ptr, uintptr_t size);
int __tsan_get_report_data(void *report, const char **description, int *count, int *stack_count,
                           int *mop_count, int *loc_count, int *mutex_count, int *thread_count,
                           int *unique_tid_count, void **sleep_trace, size_t trace_size);
int __tsan_get_report_mop(void *report, size_t idx, int *tid, void **addr, int *size, int *write,
                          int *atomic, void **trace, size_t trace_size);
int __tsan_get_report_thread(void *report, size_t idx, int *tid, uint64_t *os_id, int *running,
                             const char **name, int *parent_tid, void **trace, size_t trace_size);
void __sanitizer_set_report_fd(void *fd);
#define SR_NO_SYNC 1   /* __tsan_switch_to_fiber_no_sync */

int sr_tsan_available(void) { return 1; }

/* An OS thread's own context ends its ignore before the thread ends: TSan
   on Linux stops the program when a thread finishes with sync ignored. Its
   key destructors run before TSan's own end of the thread. */
static pthread_key_t sr_os_key;
static void sr_os_exit(void *arg) {
  (void)arg;
  sr_ctx *c = sr_cur();
  if (c->ignoring) { c->ignoring = 0; AnnotateIgnoreSyncEnd(__FILE__, __LINE__); __tsan_ignore_thread_end(); }
}

/* The context the worker is in ignores runtime synchronization. */
static void sr_ignore_sync(sr_ctx *c) {
  if (!c->ignoring) {
    c->ignoring = 1;
    AnnotateIgnoreSyncBegin(__FILE__, __LINE__);
    __tsan_ignore_thread_begin();
    if (!c->fiber) pthread_setspecific(sr_os_key, (void *)1);
  }
}
static void tsan_release(sr_ctx *c, const void *a, int kind) {
  (void)kind;
  sr_ignore_sync(c);
  AnnotateIgnoreSyncEnd(__FILE__, __LINE__);
  AnnotateHappensBefore(__FILE__, __LINE__, (void *)a);
  AnnotateIgnoreSyncBegin(__FILE__, __LINE__);
}
static void tsan_acquire(sr_ctx *c, const void *a, int kind) {
  (void)kind;
  sr_ignore_sync(c);
  AnnotateIgnoreSyncEnd(__FILE__, __LINE__);
  AnnotateHappensAfter(__FILE__, __LINE__, (void *)a);
  AnnotateIgnoreSyncBegin(__FILE__, __LINE__);
}

#ifdef __linux__
extern char _end[];
#define SR_HEAP_LO (((uintptr_t)_end + 7) & ~(uintptr_t)7)
#else
#define SR_HEAP_LO 8
#endif
static uintptr_t sr_heap_lo = 8;
static void tsan_init(void) {
  sr_heap_lo = SR_HEAP_LO;
  pthread_key_create(&sr_os_key, sr_os_exit);
  sr_ignore_sync(sr_cur());
  /* The Java heap calls are the exported way to forget a range. The heap
     is all memory the runtime allocates from: it reuses slab slots and
     malloc blocks. A report on an address in it looks for the block below
     it, one word at a time, so on Linux the heap starts above the
     program's static data (globals) and the walk stays short. */
  __tsan_java_init(sr_heap_lo, ((uintptr_t)1 << 47) - sr_heap_lo);
  /* TSan's own report text goes to /dev/null: the report callback prints
     the Ruby one. SPINEL_RACE_TSAN_TEXT=1 keeps TSan's text too. */
  const char *keep = getenv("SPINEL_RACE_TSAN_TEXT");
  if (!keep || !*keep || *keep == '0') {
    int fd = open("/dev/null", O_WRONLY);
    if (fd >= 0) __sanitizer_set_report_fd((void *)(intptr_t)fd);
  }
}
/* At exit the main thread ends the ignore of the context it is in, which
   TSan checks next. */
static void tsan_fini(void) {
  sr_ctx *c = sr_cur();
  if (c->ignoring) { c->ignoring = 0; AnnotateIgnoreSyncEnd(__FILE__, __LINE__); __tsan_ignore_thread_end(); }
}

/* TSan's flags that differ from its defaults. abort_on_error is on by
   default on macOS, which would hide the exit status. Mutex checks are off:
   a runtime lock taken on one Ruby thread's fiber is released on another's.
   SIGSEGV and SIGBUS are the runtime's: its handler turns a stack overflow
   into SystemStackError, and installs itself only where no handler is.
   A child of fork starts its scheduler's threads again (die_after_fork).
   On Linux TSan does not see the overflow handler leave by a longjmp, and
   counts what runs after it as inside a signal (report_signal_unsafe).
   ignore_interceptors_accesses and ignore_noninstrumented_modules stay at
   the platform's default: on Linux either one also hides the program's own
   accesses (an interceptor's ignore begun on one fiber ends on another).
   The runtime's libc accesses that TSan sees there are left out by the
   report callback. TSan sleeps a second at exit (atexit_sleep_ms) for the
   threads still running to race with the exit; Spinel has stopped them by
   then, as CRuby does, and the sleep was most of the fixed cost of a run
   (2.2 s of an empty program's 2.3 s on macOS arm64). The exit status is
   __tsan_on_finalize's. The environment's
   TSAN_OPTIONS still overrides these. Not weak: the Linux runtime's own
   default is weak, and of two weak definitions the linker may keep that one. */
SR_API const char *__tsan_default_options(void) {
  return "abort_on_error=0:history_size=4:report_mutex_bugs=0:handle_segv=0:handle_sigbus=0:die_after_fork=0:report_signal_unsafe=0:"
         "atexit_sleep_ms=0";
}
/* Races TSan sees inside the runtime (through its libc interceptors on
   Linux: memcpy in a fiber switch, TLS set-up) are not the program's. A
   suppressed report does not count toward the exit status. A frame of the
   program's own accesses has no name, so none of these match it. */
SR_API const char *__tsan_default_suppressions(void) {
  return "race:sp_\nrace:memcpy\nrace:memmove\nrace:memset\nrace:__tsan_tls_initialization\n";
}

#ifdef __linux__
/* TSan's longjmp looks the jump buffer up in a list it keeps per context
   and drops on each setjmp the buffers of deeper frames, by stack address.
   A Fiber's stack shares its thread's context, so a setjmp on one stack
   drops the other's buffers, and the jump back stops the program ("can't
   find longjmp buf"). The program's longjmp goes to libc's; the bridge
   keeps its own frame depth (sp_acc_leave). TSan's are weak aliases (W7). */
typedef void (*sr_jump_fn)(void *, int);
static __attribute__((noreturn)) void sr_jump(const char *name, sr_jump_fn *fn, void *env, int val) {
  if (!*fn) *fn = (sr_jump_fn)dlsym(RTLD_NEXT, name);
  (*fn)(env, val);
  __builtin_unreachable();
}
static sr_jump_fn sr_longjmp_fn, sr_siglongjmp_fn, sr__longjmp_fn;
SR_API __attribute__((noreturn)) void longjmp(void *env, int val) { sr_jump("longjmp", &sr_longjmp_fn, env, val); }
SR_API __attribute__((noreturn)) void siglongjmp(void *env, int val) { sr_jump("siglongjmp", &sr_siglongjmp_fn, env, val); }
SR_API __attribute__((noreturn)) void _longjmp(void *env, int val) { sr_jump("_longjmp", &sr__longjmp_fn, env, val); }
#endif

static void sr_fiber_name(sr_ctx *c) {
  /* TSan keeps 64 bytes of a name; the id leads, for the report */
  char nm[64];
  snprintf(nm, sizeof nm, "%u|%s", c->id, c->name);
  __tsan_set_fiber_name(c->fiber, nm);
}
static void tsan_thread(sr_ctx *c, int ev, sr_ctx *other) {
  static __thread void *os_fiber;
  switch (ev) {
  case SR_TH_CREATE:
    sr_ignore_sync(c);
    /* a new fiber starts with its creator's clock */
    other->fiber = __tsan_create_fiber(0);
    sr_fiber_name(other);
    break;
  case SR_TH_SWITCH:
    if (!os_fiber) os_fiber = __tsan_get_current_fiber();
    __tsan_switch_to_fiber(other->fiber ? other->fiber : os_fiber, SR_NO_SYNC);
    sr_ignore_sync(other);
    break;
  case SR_TH_SIGESC:
    c->ignoring = 0;
    sr_ignore_sync(c);
    break;
  case SR_TH_NAME:
    if (other->fiber) {
      char nm[64];
      snprintf(nm, sizeof nm, "%u|%s", other->id, other->tname);
      __tsan_set_fiber_name(other->fiber, nm);
    }
    break;
  }
  /* A finished thread's fiber is never destroyed: TSan stops the program
     when a fiber ends with its sync ignored, and ending the ignore first
     would let the runtime's locks order the dead thread before every other
     one.
     ponytail: one TSan fiber per Ruby thread leaks; pool them if programs
     start millions of threads. */
}

/* A reused slot must not keep the last owner's accesses.
   AnnotateNewMemory is a no-op in current TSan; java_alloc resets the
   range. The free first drops the block the last alloc made. */
static void tsan_alloc(void *p, size_t n) {
  uintptr_t b = (uintptr_t)p & ~(uintptr_t)7, e = ((uintptr_t)p + n + 7) & ~(uintptr_t)7;
  if (e <= b || b < sr_heap_lo) return;
  __tsan_java_free(b, e - b);
  __tsan_java_alloc(b, e - b);
}

/* The Mutexes held at the last access to an address made under one, for
   the previous access of a report (the current one's are the thread's own).
   ponytail: direct-mapped, best effort; a collision makes "not known". */
#define SR_LS 65536
static struct { const void *addr; uint32_t tid; uint8_t n; const void *l[2]; int s[2]; } sr_ls[SR_LS];
static inline void sr_ls_note(sr_ctx *c, const void *addr) {
  size_t i = ((uintptr_t)addr >> 3) & (SR_LS - 1);
  if (SR_LIKELY(!c->nheld)) { if (SR_UNLIKELY(sr_ls[i].addr == addr)) sr_ls[i].addr = NULL; return; }
  sr_ls[i].addr = addr; sr_ls[i].tid = c->id;
  sr_ls[i].n = (uint8_t)(c->nheld < 255 ? c->nheld : 255);
  for (int k = 0; k < 2; k++) { sr_ls[i].l[k] = k < c->nheld ? c->held[k] : NULL; sr_ls[i].s[k] = k < c->nheld ? c->held_site[k] : -1; }
}

#define SR_PC(site) ((void *)(uintptr_t)(((uintptr_t)(site) + 1) * 2))
void sr_tsan_access(sr_ctx *c, const void *addr, int site, int write) {
  sr_ignore_sync(c);
  sr_ls_note(c, addr);
  __tsan_ignore_thread_end();
  if (write) __tsan_write8_pc((void *)addr, SR_PC(site));
  else __tsan_read8_pc((void *)addr, SR_PC(site));
  __tsan_ignore_thread_begin();
}

/* A method's frame: TSan keeps a stack per fiber, so a report shows the
   methods each access ran in. That stack holds 64K frames; a deeper
   recursion (one that ends in SystemStackError) keeps the outer ones. */
#define SR_MAX_FRAMES 30000
void sr_tsan_enter(sr_ctx *c, int site) { if (c->depth < SR_MAX_FRAMES) __tsan_func_entry(SR_PC(site)); }
void sr_tsan_leave(sr_ctx *c) { if (c->depth < SR_MAX_FRAMES) __tsan_func_exit(); }

/* The site of a PC from a report's trace, or -1 for a PC no access of the
   program made. TSan may hand back pc - 1 (a return address). */
static int sr_pc_site(void *pc) {
  uintptr_t v = (uintptr_t)pc;
  if (!sp_acc_sites || v < 1) return -1;
  long site = (long)((v + 1) / 2) - 1;
  return site >= 0 && site < sp_acc_nsites ? (int)site : -1;
}

static const sr_ctx *sr_report_thread(void *rep, int tid, const char **name) {
  *name = "a thread";
  if (tid == 0) { *name = "the main thread"; return sr_main_ctx(); }
  for (size_t i = 0;; i++) {
    int t, running, parent;
    uint64_t os;
    const char *nm = NULL;
    void *tr[1];
    if (!__tsan_get_report_thread(rep, i, &t, &os, &running, &nm, &parent, tr, 1)) break;
    if (t != tid || !nm || !*nm) continue;
    const char *bar = strchr(nm, '|');
    sr_ctx *c = bar ? sr_ctx_by_id((uint32_t)strtoul(nm, NULL, 10)) : NULL;
    if (c) return c;
    *name = nm;
  }
  return NULL;
}

/* TSan's report, in Ruby terms: where each of the two accesses is and which
   thread made it. One whose accesses are both outside the program's
   instrumented code (the runtime's own, which TSan sees through its libc
   interceptors on some platforms), or one that is not a data race (TSan's
   mutex checks know nothing of fibers), is left out. */
static int sr_hidden;
SR_API int __tsan_on_report(void *rep) {
  const char *desc;
  int count, nstack, nmop, nloc, nmutex, nthread, nunique;
  void *sleep[1];
  if (!__tsan_get_report_data(rep, &desc, &count, &nstack, &nmop, &nloc, &nmutex, &nthread,
                              &nunique, sleep, 1))
    return 0;
  sr_report r;
  sr_report_init(&r, SR_REP_DATA_RACE);
  void *addr0 = NULL;
  int any = 0;
  for (int i = 0; i < nmop && i < 2; i++) {
    int size, atomic, tid, wr;
    void *addr, *tr[SR_NFRAMES + 1] = { 0 };
    sr_access_rec *a = &r.acc[i];
    if (!__tsan_get_report_mop(rep, (size_t)i, &tid, &addr, &size, &wr, &atomic, tr, SR_NFRAMES + 1)) continue;
    r.nacc = i + 1;
    a->write = wr;
    a->site = sr_pc_site(tr[0]);
    if (a->site >= 0) any = 1;
    a->thread = sr_report_thread(rep, tid, &a->thread_name);
    for (int f = 1; f <= SR_NFRAMES && tr[f]; f++) {
      int s = sr_pc_site(tr[f]);
      if (s >= 0) a->frames[a->nframes++] = s;
    }
    if (i == 0) {
      addr0 = addr;
      /* a global or a class variable: the program's static data */
      Dl_info di;
      if (dladdr(addr, &di) && di.dli_fname) r.global = 1;
      sr_ctx *c = sr_cur();
      int n = c->nheld < SR_REC_LOCKS ? c->nheld : SR_REC_LOCKS;
      for (int k = 0; k < n; k++) { a->locks[k] = c->held[k]; a->lock_sites[k] = c->held_site[k]; }
      a->nlocks = n;
    } else {
      size_t k = ((uintptr_t)addr >> 3) & (SR_LS - 1);
      if (sr_ls[k].addr == addr && a->thread && sr_ls[k].tid == a->thread->id) {
        int n = sr_ls[k].n < 2 ? sr_ls[k].n : 2;
        for (int j = 0; j < n; j++) { a->locks[j] = sr_ls[k].l[j]; a->lock_sites[j] = sr_ls[k].s[j]; }
        a->nlocks = n;
      } else {
        a->nlocks = sr_ls[k].addr && sr_ls[k].addr != addr ? -1 : 0;
      }
    }
  }
  if (!desc || strcmp(desc, "data-race") || !any) { sr_hidden++; return 0; }
  r.alloc_site = sr_alloc_site_of(addr0, &r.alloc_thread);
  sr_report_emit(&r);
  return 0;
}

/* TSan asks at exit whether the run failed: it did when a report the run
   fails on was printed (--fail-on), not for the ones left out. A failed
   run exits with TSan's exitcode, 66. */
SR_API int __tsan_on_finalize(int failed) {
  (void)failed;
  if (sr_hidden && getenv("SPINEL_RACE_TSAN_TEXT"))
    fprintf(stderr, "spinel-race: %d reports inside the runtime left out\n", sr_hidden);
  return sr_report_failed();
}

const sr_engine sr_engine_tsan = {
  "tsan", tsan_init, sr_tsan_access, tsan_acquire, tsan_release, tsan_thread, tsan_alloc, tsan_fini,
};
