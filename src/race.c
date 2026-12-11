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
   - Ruby accesses carry a site number as their PC. The report callback maps
     the numbers back to Ruby files and lines. */
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SR_API __attribute__((visibility("default")))

/* ---- the TSan runtime ---- */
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
void AnnotateHappensBefore(const char *file, int line, void *addr);
void AnnotateHappensAfter(const char *file, int line, void *addr);
void AnnotateNewMemory(const char *file, int line, void *mem, size_t size);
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
} sp_sched_policy;
void sp_sched_register_policy(const sp_sched_policy *p);

/* A Ruby thread's TSan context. Never freed: the thread's word in the
   runtime may still point at it. */
struct sr_thread {
  void *fiber;
  int ignoring;    /* AnnotateIgnoreSyncBegin done in this context */
  char name[64];
};

/* the context the running OS thread is in: NULL is the OS thread's own one,
   which is the main Ruby thread's on the main OS thread */
static __thread struct sr_thread *cur;
static __thread int os_ignoring;

/* An OS thread's own context ends its ignore before the thread ends: TSan
   on Linux stops the program when a thread finishes with sync ignored. Its
   key destructors run before TSan's own end of the thread. */
static pthread_key_t sr_os_key;
static void sr_os_exit(void *arg) {
  (void)arg;
  if (os_ignoring && !cur) { os_ignoring = 0; AnnotateIgnoreSyncEnd(__FILE__, __LINE__); }
}

/* The context the worker is in ignores runtime synchronization. */
static void sr_ignore_sync(void) {
  int *flag = cur ? &cur->ignoring : &os_ignoring;
  if (!*flag) {
    *flag = 1;
    AnnotateIgnoreSyncBegin(__FILE__, __LINE__);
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

/* TSan's own report text goes to /dev/null: the report callback prints the
   Ruby one. SPINEL_RACE_TSAN_TEXT=1 keeps TSan's text too. */
/* At exit the main thread ends the ignore of the context it is in, which
   TSan checks next (its exit handler was registered before this one). */
static void sr_exit(void) {
  int *flag = cur ? &cur->ignoring : &os_ignoring;
  if (*flag) { *flag = 0; AnnotateIgnoreSyncEnd(__FILE__, __LINE__); }
}

__attribute__((constructor)) static void sr_init(void) {
  pthread_key_create(&sr_os_key, sr_os_exit);
  atexit(sr_exit);
  sr_ignore_sync();
  const char *keep = getenv("SPINEL_RACE_TSAN_TEXT");
  if (!keep || !*keep || *keep == '0') {
    int fd = open("/dev/null", O_WRONLY);
    if (fd >= 0) __sanitizer_set_report_fd((void *)(intptr_t)fd);
  }
}

/* TSan's flags that differ from its defaults. abort_on_error is on by
   default on macOS, which would hide the exit status. Mutex checks are off:
   a runtime lock taken on one Ruby thread's fiber is released on another's.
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

SR_API const char *__tsan_default_options(void) {
  return "abort_on_error=0:history_size=4:report_mutex_bugs=0";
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
  static __thread void *os_fiber;
  if (!os_fiber) os_fiber = __tsan_get_current_fiber();
  __tsan_switch_to_fiber(to ? to->fiber : os_fiber, SR_NO_SYNC);
  cur = to;
  sr_ignore_sync();
}
SR_API void sp_hook_thread_begin(void *t) { sr_acquire(t); }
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
SR_API void sp_hook_cond_wait(void *cv) { sr_acquire(cv); }
/* A reused slot starts clean: the accesses to the object that died there
   are forgotten. */
SR_API void sp_hook_alloc(void *p, size_t n) { AnnotateNewMemory(__FILE__, __LINE__, p, n); }

/* ---- accesses (--instrument=access, lib/sp_access.h) ----
   The site number is the access's PC, offset past 0 and kept even. Under a
   SPINEL_SCHED policy an access is a switch point too: a lost update only
   shows when a switch falls between a read and its write. */
#define SR_PC(site) ((void *)(uintptr_t)(((uintptr_t)(site) + 1) * 2))
SR_API void sp_acc_read(const void *addr, int site) {
  sp_sched_point();
  __tsan_read8_pc((void *)addr, SR_PC(site));
}
SR_API void sp_acc_write(const void *addr, int site) {
  sp_sched_point();
  __tsan_write8_pc((void *)addr, SR_PC(site));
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
  int tids[2] = { 0, 0 }, wr[2] = { 0, 0 };
  for (int i = 0; i < nmop && i < 2; i++) {
    int size, atomic;
    void *addr, *tr[8] = { 0 };
    if (!__tsan_get_report_mop(rep, (size_t)i, &tids[i], &addr, &size, &wr[i], &atomic, tr, 8)) continue;
    where[i] = sr_site(tr[0]);
  }
  if (!desc || strcmp(desc, "data-race") || (!where[0] && !where[1])) { sr_hidden++; return 0; }
  sr_shown++;
  fprintf(stderr, "spinel-race: data race\n");
  for (int i = 0; i < nmop && i < 2; i++)
    fprintf(stderr, "  %s%s at %s by %s\n", i ? "previous " : "", wr[i] ? "write" : "read",
            where[i] ? where[i] : "(runtime code)", sr_thread_name(rep, tids[i]));
  if (wr[0] + wr[1] >= 1 && where[0] && where[1] && !strcmp(where[0], where[1]))
    fprintf(stderr, "  hint: two threads run this line with nothing ordering them (an update such as\n"
                    "        +=, ||= or << is a read and a write); hold one Mutex around it\n");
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

/* ---- SPINEL_SCHED=pct:SEED[:DEPTH[:STEPS]] ----
   A probabilistic priority schedule after PCT (Burckhardt et al., ASPLOS
   2010), simplified: the threads run in order, and DEPTH - 1 change points,
   drawn from the first STEPS choices (default 64), are the only places a
   thread gives way or the pick is random. random:SEED switches so often that
   it rarely keeps one thread running long; this keeps it running up to a
   change point. STEPS should be about the number of choices a run makes. */
#define SR_PCT_MAXD 16
static uint64_t pct_rng;
static long pct_step, pct_change[SR_PCT_MAXD];
static int pct_n;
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
static int pct_choose(int n, int kind) {
  long s = pct_step++;
  int at = 0;
  for (int i = 0; i < pct_n; i++) at |= pct_change[i] == s;
  if (kind == SP_SCHED_YIELD) return at;
  return at ? (int)(pct_next() % (uint64_t)n) : 0;
}
static const sp_sched_policy sr_pct = { "pct", pct_init, pct_choose };
__attribute__((constructor)) static void sr_register(void) { sp_sched_register_policy(&sr_pct); }
