/* spinel-race: a data race detector for Spinel programs.

   It defines the event hooks of Spinel's runtime (lib/sp_event.h) and the
   access hooks of its code generator (--instrument=access), and forwards
   them to the ThreadSanitizer runtime. The program's C and Spinel's runtime
   are not compiled with -fsanitize=thread: TSan sees only what this file
   tells it (docs/design.md).

   - Each Ruby thread is one TSan fiber. A worker switching threads switches
     fibers without synchronization, so two threads that ran one after the
     other on one worker are still unordered.
   - Every TSan context ignores the synchronization it would infer from the
     runtime's own pthread locks and atomics (AnnotateIgnoreSyncBegin). The
     happens-before edges come only from the Ruby-level events below, each
     made with the ignore lifted for one call.
   - It ignores memory accesses too, but for the program's own (sp_acc_*):
     the runtime's memcpy and friends, which TSan's Linux interceptors see,
     are not Ruby accesses.
   - Ruby accesses carry a site number as their PC. The report callback maps
     the numbers back to Ruby files and lines. */
#define _GNU_SOURCE   /* dladdr, Dl_info on Linux */
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#define SR_API __attribute__((visibility("default"), used))

/* ---- the TSan runtime ---- */
void *__tsan_get_current_fiber(void);
void *__tsan_create_fiber(unsigned flags);
void __tsan_func_entry(void *pc);
void __tsan_func_exit(void);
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
#define SR_NO_SYNC 1   /* __tsan_switch_to_fiber_no_sync */

/* ---- Spinel (lib/sp_access.h, lib/sp_sched.h) ---- */
extern const char *const sp_acc_sites[] __attribute__((weak));
extern const int sp_acc_nsites __attribute__((weak));
void sp_sched_point(void);
const char *sp_sched_replay(void);
enum { SP_SCHED_YIELD, SP_SCHED_PICK };
typedef struct sp_sched_policy {
  const char *name;
  void (*init)(const char *arg);
  int (*choose)(int n, int kind);
  int (*choose_threads)(int n, int kind, const void *const *ids, int nids);
} sp_sched_policy;
void sp_sched_register_policy(const sp_sched_policy *p);

/* A Ruby thread's TSan context. Never freed: the thread's word in the
   runtime may still point at it. */
struct sr_thread {
  void *fiber;
  int ignoring;    /* AnnotateIgnoreSyncBegin done in this context */
  long depth;      /* method frames open (sp_acc_enter) */
  char name[64];
};

/* the context the running OS thread is in: NULL is the OS thread's own one,
   which is the main Ruby thread's on the main OS thread */
static __thread struct sr_thread *cur;
static __thread int os_ignoring;
static __thread int sr_on_main_os;   /* this OS thread is the main one */
static __thread long os_depth;

/* An OS thread's own context ends its ignore before the thread ends: TSan
   on Linux stops the program when a thread finishes with sync ignored. Its
   key destructors run before TSan's own end of the thread. */
static pthread_key_t sr_os_key;
static void sr_os_exit(void *arg) {
  (void)arg;
  if (os_ignoring && !cur) { os_ignoring = 0; AnnotateIgnoreSyncEnd(__FILE__, __LINE__); __tsan_ignore_thread_end(); }
}

/* The context the worker is in ignores runtime synchronization. */
static void sr_ignore_sync(void) {
  int *flag = cur ? &cur->ignoring : &os_ignoring;
  if (!*flag) {
    *flag = 1;
    AnnotateIgnoreSyncBegin(__FILE__, __LINE__);
    __tsan_ignore_thread_begin();
    if (!cur) pthread_setspecific(sr_os_key, (void *)1);
  }
}
static void sr_release(void *a) {
  sr_ignore_sync();
  AnnotateIgnoreSyncEnd(__FILE__, __LINE__);
  AnnotateHappensBefore(__FILE__, __LINE__, a);
  AnnotateIgnoreSyncBegin(__FILE__, __LINE__);
}
static void sr_acquire(void *a) {
  sr_ignore_sync();
  AnnotateIgnoreSyncEnd(__FILE__, __LINE__);
  AnnotateHappensAfter(__FILE__, __LINE__, a);
  AnnotateIgnoreSyncBegin(__FILE__, __LINE__);
}

void __sanitizer_set_report_fd(void *fd);

/* The trap procs (sp_hook_trap_enter): the order they share with the main
   thread, and how many have ended. Main acquires it once per new end. */
static char sr_trap;
static long sr_trap_gen;
static long sr_trap_seen;   /* the main thread's */
static void sr_main_sees_traps(void) {
  long g = __atomic_load_n(&sr_trap_gen, __ATOMIC_ACQUIRE);
  if (g != sr_trap_seen) { sr_trap_seen = g; sr_acquire(&sr_trap); }
}

/* TSan's own report text goes to /dev/null: the report callback prints the
   Ruby one. SPINEL_RACE_TSAN_TEXT=1 keeps TSan's text too. */
/* At exit the main thread ends the ignore of the context it is in, which
   TSan checks next (its exit handler was registered before this one). */
static void sr_exit(void) {
  int *flag = cur ? &cur->ignoring : &os_ignoring;
  if (*flag) { *flag = 0; AnnotateIgnoreSyncEnd(__FILE__, __LINE__); __tsan_ignore_thread_end(); }
}

#ifdef __linux__
extern char _end[];
#define SR_HEAP_LO (((uintptr_t)_end + 7) & ~(uintptr_t)7)
#else
#define SR_HEAP_LO 8
#endif
static uintptr_t sr_heap_lo = 8;
__attribute__((constructor)) static void sr_init(void) {
  sr_heap_lo = SR_HEAP_LO;
  pthread_key_create(&sr_os_key, sr_os_exit);
  sr_on_main_os = 1;
  atexit(sr_exit);
  sr_ignore_sync();
  /* The Java heap calls are the exported way to forget a range. The heap
     is all memory the runtime allocates from: it reuses slab slots and
     malloc blocks. A report on an address in it looks for the block below
     it, one word at a time, so on Linux the heap starts above the
     program's static data (globals) and the walk stays short. */
  __tsan_java_init(sr_heap_lo, ((uintptr_t)1 << 47) - sr_heap_lo);
  const char *keep = getenv("SPINEL_RACE_TSAN_TEXT");
  if (!keep || !*keep || *keep == '0') {
    int fd = open("/dev/null", O_WRONLY);
    if (fd >= 0) __sanitizer_set_report_fd((void *)(intptr_t)fd);
  }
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
   report callback. The exit status is __tsan_on_finalize's. The environment's
   TSAN_OPTIONS still overrides these. Not weak: the Linux runtime's own
   default is weak, and of two weak definitions the linker may keep that one. */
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
   keeps its own frame depth (sp_acc_leave). TSan's are weak aliases. */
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

SR_API const char *__tsan_default_options(void) {
  return "abort_on_error=0:history_size=4:report_mutex_bugs=0:handle_segv=0:handle_sigbus=0:die_after_fork=0:report_signal_unsafe=0";
}

/* ---- runtime events (lib/sp_event.h) ---- */
SR_API void sp_hook_thread_create(void *t, void **data, const char *file, long line) {
  struct sr_thread *r = calloc(1, sizeof *r);
  if (!r) abort();
  sr_ignore_sync();
  /* a new fiber starts with its creator's clock */
  r->fiber = __tsan_create_fiber(0);
  /* TSan keeps 64 bytes of a name: the file's base name */
  const char *base = file ? strrchr(file, '/') : NULL;
  if (file) snprintf(r->name, sizeof r->name, "Thread.new at %s:%ld", base ? base + 1 : file, line);
  else snprintf(r->name, sizeof r->name, "internal thread");
  __tsan_set_fiber_name(r->fiber, r->name);
  *data = r;
  sr_release(t);
}
SR_API void sp_hook_thread_switch(void *t, void **data) {
  (void)t;
  struct sr_thread *to = data ? (struct sr_thread *)*data : NULL;
  struct sr_thread *from = cur;
  if (to == from) return;
  if (!from && sr_on_main_os) sr_release(&sr_trap);   /* main stops: a trap may run */
  static __thread void *os_fiber;
  if (!os_fiber) os_fiber = __tsan_get_current_fiber();
  __tsan_switch_to_fiber(to ? to->fiber : os_fiber, SR_NO_SYNC);
  cur = to;
  sr_ignore_sync();
  if (!to && sr_on_main_os) sr_main_sees_traps();
}
SR_API void sp_hook_thread_begin(void *t) { sr_acquire(t); }
/* A trap proc runs on a thread of its own (lib/sp_cold.c), where CRuby
   runs it on the main thread, between two of main's steps: it is ordered
   after main's last stop (a switch away from main) and before main's next
   access. */
SR_API void sp_hook_trap_enter(void) { sr_acquire(&sr_trap); }
SR_API void sp_hook_trap_leave(void) {
  sr_release(&sr_trap);
  __atomic_fetch_add(&sr_trap_gen, 1, __ATOMIC_RELEASE);
}
/* A finished thread's fiber is never destroyed: TSan stops the program when
   a fiber ends with its sync ignored, and ending the ignore first would let
   the runtime's locks order the dead thread before every other one.
   ponytail: one TSan fiber per Ruby thread leaks; pool them if programs
   start millions of threads. */
SR_API void sp_hook_thread_end(void *t) { sr_release(t); }
SR_API void sp_hook_thread_join(void *t) { sr_acquire(t); }
SR_API void sp_hook_mutex_lock(void *m) { sr_acquire(m); }
SR_API void sp_hook_mutex_unlock(void *m) { sr_release(m); }
SR_API void sp_hook_queue_push(void *q) { sr_release(q); }
SR_API void sp_hook_queue_pop(void *q) { sr_acquire(q); }
SR_API void sp_hook_cond_signal(void *cv) { sr_release(cv); }
/* An interrupt (#raise, #kill, an exception passed on to main) is a message
   from the sender to the fiber that takes it. */
SR_API void sp_hook_interrupt_send(void *f) { sr_release(f); }
SR_API void sp_hook_interrupt_take(void *f) { sr_acquire(f); }
/* Bytes written to a pipe, a socket or a file and read back order the
   writer before the reader. Both ends of a pipe are one file (st_dev,
   st_ino); each file gets a byte of sr_files as its sync address.
   ponytail: a fixed table of 4096 files, shared when full (a few extra
   orders, never a false report). */
#define SR_NFILES 4096
static char sr_files[SR_NFILES];
/* The two ends of a pipe or socket pair are two files: sp_hook_io_pair
   maps each end (by fd, checked by inode) to the first end's address. */
#define SR_NFDS 1024
static struct { uint64_t ino; void *addr; } sr_pairs[SR_NFDS];
static void *sr_file_addr(int fd) {
  struct stat st;
  if (fstat(fd, &st) != 0) return NULL;
  if (fd >= 0 && fd < SR_NFDS && sr_pairs[fd].addr && sr_pairs[fd].ino == (uint64_t)st.st_ino)
    return sr_pairs[fd].addr;
  uint64_t k = ((uint64_t)st.st_dev * 0x9E3779B97F4A7C15ULL) ^ (uint64_t)st.st_ino;
  return &sr_files[(k ^ (k >> 29)) % SR_NFILES];
}
/* TSan clears the ignore when it calls a signal handler and sets it back
   when the handler returns. A stack overflow handler raises instead, so
   the ignore is set again here, before the runtime code the raise runs. */
SR_API void sp_hook_signal_escape(void) {
  if (cur) cur->ignoring = 0; else os_ignoring = 0;
  sr_ignore_sync();
}
SR_API void sp_hook_io_pair(int a, int b) {
  void *p = sr_file_addr(a);
  struct stat st;
  if (!p || b < 0 || b >= SR_NFDS || a < 0 || a >= SR_NFDS || fstat(b, &st) != 0) return;
  sr_pairs[b].ino = (uint64_t)st.st_ino; sr_pairs[b].addr = p;
  if (fstat(a, &st) == 0) { sr_pairs[a].ino = (uint64_t)st.st_ino; sr_pairs[a].addr = p; }
}
SR_API void sp_hook_io_write(int fd) { void *a = sr_file_addr(fd); if (a) sr_release(a); }
SR_API void sp_hook_io_read(int fd) { void *a = sr_file_addr(fd); if (a) sr_acquire(a); }
SR_API void sp_hook_cond_wait(void *cv) { sr_acquire(cv); }
/* A reused slot must not keep the last owner's accesses.
   AnnotateNewMemory is a no-op in current TSan; java_alloc resets the
   range. The free first drops the block the last alloc made. */
SR_API void sp_hook_alloc(void *p, size_t n) {
  uintptr_t b = (uintptr_t)p & ~(uintptr_t)7, e = ((uintptr_t)p + n + 7) & ~(uintptr_t)7;
  if (e <= b || b < sr_heap_lo) return;
  __tsan_java_free(b, e - b);
  __tsan_java_alloc(b, e - b);
}

/* ---- accesses (--instrument=access, lib/sp_access.h) ----
   The site number is the access's PC, offset past 0 and kept even. Under a
   SPINEL_SCHED policy an access is a switch point too: a lost update only
   shows when a switch falls between a read and its write. */
#define SR_PC(site) ((void *)(uintptr_t)(((uintptr_t)(site) + 1) * 2))
SR_API void sp_acc_read(const void *addr, int site) {
  sp_sched_point();
  if (!cur && sr_on_main_os) sr_main_sees_traps();
  sr_ignore_sync();
  __tsan_ignore_thread_end();
  __tsan_read8_pc((void *)addr, SR_PC(site));
  __tsan_ignore_thread_begin();
}
SR_API void sp_acc_write(const void *addr, int site) {
  sp_sched_point();
  if (!cur && sr_on_main_os) sr_main_sees_traps();
  sr_ignore_sync();
  __tsan_ignore_thread_end();
  __tsan_write8_pc((void *)addr, SR_PC(site));
  __tsan_ignore_thread_begin();
}

/* A method's frame (lib/sp_access.h): TSan keeps a stack per fiber, so a
   report shows the methods each access ran in. That stack holds 64K
   frames; a deeper recursion (one that ends in SystemStackError) keeps
   the outer ones. */
#define SR_MAX_FRAMES 30000
SR_API long sp_acc_enter(int site) {
  long *d = cur ? &cur->depth : &os_depth;
  if (*d < SR_MAX_FRAMES) __tsan_func_entry(SR_PC(site));
  return (*d)++;
}
SR_API void sp_acc_leave(long *depth) {
  long *d = cur ? &cur->depth : &os_depth;
  while (*d > *depth) { if (--(*d) < SR_MAX_FRAMES) __tsan_func_exit(); }
}

/* The Ruby place of a PC from a report's trace, or NULL for a PC no access
   of the program made. TSan may hand back pc - 1 (a return address). */
static const char *sr_site(void *pc) {
  uintptr_t v = (uintptr_t)pc;
  if (!sp_acc_sites || v < 1) return NULL;
  long site = (long)((v + 1) / 2) - 1;
  return site >= 0 && site < sp_acc_nsites ? sp_acc_sites[site] : NULL;
}

static const char *sr_thread_name(void *rep, int tid) {
  if (tid == 0) return "the main thread";
  for (size_t i = 0;; i++) {
    int t, running, parent;
    uint64_t os;
    const char *name = NULL;
    void *tr[1];
    if (!__tsan_get_report_thread(rep, i, &t, &os, &running, &name, &parent, tr, 1)) break;
    if (t == tid) return name && *name ? name : "a thread";
  }
  return "a thread";
}

/* TSan's report, in Ruby terms: where each of the two accesses is and which
   thread made it. TSan's own text follows, unless TSAN_OPTIONS hides it. */
/* Reports printed, and reports left out: one whose accesses are both
   outside the program's instrumented code (the runtime's own, which TSan
   sees through its libc interceptors on some platforms), or one that is not
   a data race (TSan's mutex checks know nothing of fibers). */
static int sr_shown, sr_hidden;
#define SR_FRAMES 16

/* TSan's report, in Ruby terms: where each of the two accesses is and which
   thread made it. */
SR_API int __tsan_on_report(void *rep) {
  const char *desc;
  int count, nstack, nmop, nloc, nmutex, nthread, nunique;
  void *sleep[1];
  if (!__tsan_get_report_data(rep, &desc, &count, &nstack, &nmop, &nloc, &nmutex, &nthread,
                              &nunique, sleep, 1))
    return 0;
  const char *where[2] = { NULL, NULL };
  int tids[2] = { 0, 0 }, wr[2] = { 0, 0 }, global = 0;
  void *trs[2][SR_FRAMES] = { { 0 } };
  for (int i = 0; i < nmop && i < 2; i++) {
    int size, atomic;
    void *addr;
    if (!__tsan_get_report_mop(rep, (size_t)i, &tids[i], &addr, &size, &wr[i], &atomic, trs[i], SR_FRAMES)) continue;
    where[i] = sr_site(trs[i][0]);
    /* a global or a class variable: the program's static data */
    Dl_info di;
    if (i == 0 && dladdr(addr, &di) && di.dli_fname) global = 1;
  }
  if (!desc || strcmp(desc, "data-race") || (!where[0] && !where[1])) { sr_hidden++; return 0; }
  sr_shown++;
  fprintf(stderr, "spinel-race: data race\n");
  for (int i = 0; i < nmop && i < 2; i++) {
    fprintf(stderr, "  %s%s at %s by %s\n", i ? "previous " : "", wr[i] ? "write" : "read",
            where[i] ? where[i] : "(runtime code)", sr_thread_name(rep, tids[i]));
    /* the methods it ran in, innermost first: each one's def */
    for (int f = 1; f < SR_FRAMES && trs[i][f]; f++) {
      const char *m = sr_site(trs[i][f]);
      if (m) fprintf(stderr, "    in the method defined at %s\n", m);
    }
  }
  if (wr[0] + wr[1] >= 1 && where[0] && where[1] && !strcmp(where[0], where[1]))
    fprintf(stderr, "  hint: two threads run this line with nothing ordering them (an update such as\n"
                    "        +=, ||= or << is a read and a write); hold one Mutex around it\n");
  if (global && wr[0] && wr[1])
    fprintf(stderr, "  hint: a global or a class variable is checked in every thread; what is stored\n"
                    "        in it is shared from then on. Set it before Thread.new, or under a Mutex\n");
  const char *replay = sp_sched_replay();
  if (replay) fprintf(stderr, "  to run this schedule again: SPINEL_SCHED=replay:%s\n", replay);
  return 0;
}

/* TSan asks at exit whether the run failed: it did when a race was
   printed, not for the reports left out. A failed run exits with TSan's
   exitcode, 66. */
SR_API int __tsan_on_finalize(int failed) {
  (void)failed;
  if (sr_hidden && getenv("SPINEL_RACE_TSAN_TEXT"))
    fprintf(stderr, "spinel-race: %d reports inside the runtime left out\n", sr_hidden);
  return sr_shown > 0;
}
#ifdef __linux__
/* On Linux TSan looks __tsan_on_finalize up with dlsym, which sees only the
   dynamic symbol table, and the program does not export it: the exit status
   counted the reports left out too. TSan's C++ hook is weak; this one wins. */
SR_API _Bool sr_on_finalize(_Bool failed) __asm__("_ZN6__tsan10OnFinalizeEb");
SR_API _Bool sr_on_finalize(_Bool failed) { return __tsan_on_finalize(failed) != 0; }
#endif

/* ---- SPINEL_SCHED=pct:SEED[:DEPTH[:STEPS]] ----
   PCT, a probabilistic priority schedule (Burckhardt et al., ASPLOS 2010).
   Each thread gets a random priority when the scheduler first shows it, and
   the runnable thread with the highest one runs. At DEPTH - 1 change points,
   drawn from the first STEPS switch points (default 64), the running thread
   drops below every other. A bug that needs d ordered steps is found with
   probability at least 1 / (n * STEPS^(d-1)) per run, for n threads.
   STEPS should be about the number of switch points a run has. With a
   runtime that does not name the threads (no choose_threads), the change
   points alone decide. */
#define SR_PCT_MAXD 16
#define SR_PCT_MAXT 4096
static uint64_t pct_rng;
static long pct_step, pct_change[SR_PCT_MAXD];
static int pct_n;
static struct { const void *id; uint64_t prio; } pct_t[SR_PCT_MAXT];
static int pct_nt;
static uint64_t pct_next(void) {
  pct_rng ^= pct_rng >> 12; pct_rng ^= pct_rng << 25; pct_rng ^= pct_rng >> 27;
  return pct_rng * 2685821657736338717ULL;
}
static void pct_init(const char *arg) {
  char *end = NULL;
  pct_rng = (arg ? strtoull(arg, &end, 10) : 1) * 0x9E3779B97F4A7C15ULL + 1;
  long depth = 3, steps = 64;
  if (end && *end == ':') depth = strtol(end + 1, &end, 10);
  if (end && *end == ':') steps = strtol(end + 1, NULL, 10);
  if (steps < 1) steps = 1;
  if (depth < 1) depth = 1;
  if (depth > SR_PCT_MAXD) depth = SR_PCT_MAXD;
  pct_n = (int)depth - 1;
  for (int i = 0; i < pct_n; i++) pct_change[i] = (long)(pct_next() % (uint64_t)steps);
}
/* The change point index + 1 at step s, or 0. */
static int pct_at(long s) {
  for (int i = 0; i < pct_n; i++) if (pct_change[i] == s) return i + 1;
  return 0;
}
/* A thread's priority, drawn the first time it is seen: above every value
   a change point gives (1 .. DEPTH - 1).
   ponytail: a linear table; a hash if programs run thousands of threads. */
static uint64_t *pct_prio(const void *id) {
  for (int i = 0; i < pct_nt; i++) if (pct_t[i].id == id) return &pct_t[i].prio;
  if (pct_nt == SR_PCT_MAXT) pct_nt = 0;   /* (forget the oldest) */
  pct_t[pct_nt].id = id;
  pct_t[pct_nt].prio = SR_PCT_MAXD + 1 + (pct_next() >> 8);
  return &pct_t[pct_nt++].prio;
}
static int pct_choose(int n, int kind) {
  int at = pct_at(pct_step++);
  if (kind == SP_SCHED_YIELD) return at != 0;
  return at ? (int)(pct_next() % (uint64_t)n) : 0;
}
static int pct_choose_threads(int n, int kind, const void *const *ids, int nids) {
  int at = pct_at(pct_step++);
  if (kind == SP_SCHED_YIELD) {
    /* ids[0] runs; ids[1..] wait to */
    if (at) *pct_prio(ids[0]) = (uint64_t)(SR_PCT_MAXD - at);
    uint64_t mine = *pct_prio(ids[0]);
    for (int i = 1; i < nids; i++) if (*pct_prio(ids[i]) > mine) return 1;
    return 0;
  }
  int best = 0;
  for (int i = 1; i < n && i < nids; i++) if (*pct_prio(ids[i]) > *pct_prio(ids[best])) best = i;
  return best;
}
static const sp_sched_policy sr_pct = { "pct", pct_init, pct_choose, pct_choose_threads };
__attribute__((constructor)) static void sr_register(void) { sp_sched_register_policy(&sr_pct); }
