/* spinel-race: what the pieces of the bridge share (DESIGN.md §4).

   The observation core (core/) takes Spinel's hooks, keeps one context per
   Ruby thread and hands the events to the analysis engines (engine/). The
   schedule control (sched/) adds SPINEL_SCHED policies. The report model
   (report/) prints what the engines find. src/race.c builds all of it with
   the TSan engine into build/race.o; src/sched.c builds it without TSan
   into build/sched.o. */
#ifndef SR_H
#define SR_H
#define _GNU_SOURCE   /* dladdr, Dl_info on Linux */
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SR_API __attribute__((visibility("default"), used))
#define SR_WEAK __attribute__((weak))
#define SR_LIKELY(x) __builtin_expect(!!(x), 1)
#define SR_UNLIKELY(x) __builtin_expect(!!(x), 0)

/* ---- Spinel (lib/sp_access.h, lib/sp_sched.h, lib/sp_event.h) ---- */
extern const char *const sp_acc_sites[] SR_WEAK;
extern const int sp_acc_nsites SR_WEAK;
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

/* Versions and capabilities (DESIGN.md §5.1.1). A runtime or a program
   without them is ABI 1: the hooks every pin so far had. */
/* (core/sites.c defines each weak as 0: a runtime or program that has it wins) */
extern const int sp_event_abi;
extern const unsigned long sp_event_caps;
extern const int sp_access_abi;
enum {
  SP_EVCAP_THREAD = 1 << 0, SP_EVCAP_SYNC = 1 << 1, SP_EVCAP_ALLOC = 1 << 2,
  SP_EVCAP_TRAP = 1 << 3, SP_EVCAP_INTERRUPT = 1 << 4, SP_EVCAP_IO = 1 << 5,
  SP_EVCAP_QCLEAR = 1 << 6, SP_EVCAP_TNAME = 1 << 7,
};
#define SR_ABI1_CAPS (SP_EVCAP_THREAD | SP_EVCAP_SYNC | SP_EVCAP_ALLOC | SP_EVCAP_TRAP | \
                      SP_EVCAP_INTERRUPT | SP_EVCAP_IO)
/* The site information table (§5.1.2), indexed as sp_acc_sites. */
enum {
  SP_ACC_K_UNKNOWN, SP_ACC_K_IVAR, SP_ACC_K_GVAR, SP_ACC_K_CVAR, SP_ACC_K_CELL, SP_ACC_K_ELEM,
  SP_ACC_K_HASH, SP_ACC_K_STRUCT, SP_ACC_K_CALL, SP_ACC_K_DEF, SP_ACC_K_SYNC, SP_ACC_K_NEW,
};
typedef struct sp_acc_site_info {
  const char *file;
  int line, col;
  unsigned char kind;
  const char *name;
  const char *owner;
} sp_acc_site_info;
extern const sp_acc_site_info sp_acc_site_infos[];

/* ---- the observation core (core/) ---- */

/* What a thread stopped at a switch point does when it runs again (§5.2.2). */
enum {
  SR_OP_NONE, SR_OP_UNKNOWN, SR_OP_READ, SR_OP_WRITE, SR_OP_LOCK, SR_OP_UNLOCK, SR_OP_PUSH,
  SR_OP_POP, SR_OP_WAIT, SR_OP_SIGNAL, SR_OP_JOIN, SR_OP_SPAWN,
};
typedef struct sr_pending {
  uint8_t kind;
  const void *addr;
  int site;
} sr_pending;
int sr_conflict(const sr_pending *a, const sr_pending *b);
const char *sr_op_name(int kind);

#define SR_NHELD 8
#define SR_NFRAMES 16
typedef struct sr_ctx {
  void *fiber;          /* TSan's fiber (race.o only) */
  int ignoring;         /* TSan: sync ignored in this context */
  long depth;           /* method frames open (sp_acc_enter) */
  uint32_t id;          /* 0 is the main thread; indexes sr_ctxs */
  const void *rt;       /* the runtime's thread: the id a policy is given */
  const char *file;     /* the Thread.new site, or NULL */
  long line;
  char name[64];        /* "Thread.new at f.rb:3", "the main thread" */
  char tname[48];       /* Thread#name, or "" */
  sr_pending pending;
  int nheld;            /* Ruby Mutexes held, oldest first */
  const void *held[SR_NHELD];
  int held_site[SR_NHELD];
  int frames[SR_NFRAMES];   /* the def site of each open frame below SR_NFRAMES */
  int last_site;        /* the last access's site, or -1 */
  uint32_t frame_serial[SR_NFRAMES];   /* which call each open frame is */
  uint64_t nsteps;      /* switch points it passed (sched/: SURW) */
  void *engine_data[4]; /* per engine (SR_ED_*) */
} sr_ctx;
enum { SR_ED_LOCKORDER, SR_ED_ATOMICITY, SR_ED_TRACE, SR_ED_SCHED };

sr_ctx *sr_cur(void);
sr_ctx *sr_main_ctx(void);
sr_ctx *sr_ctx_of(const void *rt);   /* a policy's id; the main thread when unknown */
sr_ctx *sr_ctx_by_id(uint32_t id);
uint32_t sr_nctx(void);
int sr_on_main_os(void);

/* Sites (core/sites.c). */
const char *sr_site(int site);            /* "file:line", or NULL */
const sp_acc_site_info *sr_site_info(int site);   /* NULL without the table */
const char *sr_site_file(int site, char *buf, size_t n);   /* "file", into buf */
int sr_site_line(int site);
int sr_site_lookup(const char *where);    /* the first site at "file:line" (suffix match), or -1 */
int sr_site_match(int site, const char *where);   /* does "file:line" name this site */

/* What the hooks tell an engine. */
enum { SR_SYNC_THREAD, SR_SYNC_MUTEX, SR_SYNC_QUEUE, SR_SYNC_COND, SR_SYNC_TRAP, SR_SYNC_INTERRUPT,
       SR_SYNC_IO, SR_SYNC_FIN };
enum { SR_TH_CREATE, SR_TH_SWITCH, SR_TH_BEGIN, SR_TH_END, SR_TH_JOIN, SR_TH_SIGESC, SR_TH_NAME };
typedef struct sr_engine {
  const char *name;
  void (*init)(void);
  void (*access)(sr_ctx *, const void *addr, int site, int write);
  void (*acquire)(sr_ctx *, const void *sync, int kind);
  void (*release)(sr_ctx *, const void *sync, int kind);
  void (*thread)(sr_ctx *, int event, sr_ctx *other);
  void (*alloc)(void *p, size_t n);
  void (*fini)(void);
} sr_engine;
extern const sr_engine sr_engine_tsan, sr_engine_lockorder, sr_engine_trace, sr_engine_atomicity;

/* Configuration, read once at start-up (core/dispatch.c). */
typedef struct sr_config {
  int only_tsan;        /* the default: no engine but TSan; the fast path */
  int queue_element;    /* SPINEL_RACE_QUEUE=element (§5.3.1) */
  unsigned long caps;   /* sp_event_caps, or the ABI 1 set */
  int has_tsan;         /* race.o */
  const char *dir;      /* SPINEL_RACE_DIR, default ".spinel-race" */
} sr_config;
extern sr_config sr_cfg;

/* Small tools. */
uint64_t sr_hash64(uint64_t x);
uint64_t sr_hash_str(uint64_t h, const char *s);
void sr_spin_lock(int *l);
void sr_spin_unlock(int *l);
const char *sr_progname(void);
int sr_mkdirs(const char *dir);   /* mkdir -p; 0 on success */
char *sr_read_file(const char *path, size_t *len);   /* malloc'd, NUL-ended; NULL on failure */

/* ---- reports (report/) ---- */
enum { SR_REP_DATA_RACE, SR_REP_DEADLOCK, SR_REP_ATOMICITY, SR_REP_PREDICTED_RACE, SR_REP_NKINDS };
#define SR_REC_LOCKS 8
typedef struct sr_access_rec {
  int site;             /* -1: runtime code */
  int write;
  const sr_ctx *thread; /* NULL when not known */
  const char *thread_name;   /* display name when thread is NULL */
  int frames[SR_NFRAMES]; int nframes;   /* def sites, innermost first */
  const void *locks[SR_REC_LOCKS]; int nlocks;   /* -1: not known */
  int lock_sites[SR_REC_LOCKS];
  const char *what;     /* engine's word for this step ("acquires", "reads"), or NULL */
} sr_access_rec;
#define SR_REC_MAX 4
typedef struct sr_report {
  int kind;
  int confirmed;
  int nacc;             /* 2 for a race; the cycle's length for a deadlock */
  sr_access_rec acc[SR_REC_MAX];
  const char *object_class;
  const char *slot;
  int alloc_site;       /* -1 when not known */
  const char *alloc_thread;
  const char *hint;
  const char *hint2;
  char fingerprint[17];
  char stable_fingerprint[17];
  int global;           /* the location is static data (a global, a class variable) */
} sr_report;
void sr_report_init(sr_report *r, int kind);
/* Prints r unless it is a duplicate or suppressed; answers 1 when printed. */
int sr_report_emit(sr_report *r);
int sr_report_failed(void);   /* the run should exit 66 */
void sr_report_fini(void);    /* the summary */
void sr_report_setup(void);
int sr_report_count(int kind);

/* The alloc sites (sp_acc_new), for a report's object. */
int sr_alloc_site_of(const void *addr, const char **thread);

/* ---- schedules (sched/) ---- */
extern int sr_sched_watch;    /* a policy wants every access (sr_sched_on_access) */
void sr_sched_on_access(sr_ctx *c, const void *addr, int site, int write);
void sr_sched_on_mutex(sr_ctx *c, const void *m, int lock);
extern int sr_cov_on;         /* SPINEL_RACE_COVERAGE: reads-from pairs (core/coverage.c) */
void sr_cov_access(sr_ctx *c, const void *addr, int site, int write);
int sr_cov_last_write(const void *addr, int *site, uint32_t *tid);
void sr_sched_setup(void);    /* registers the policy SPINEL_SCHED names */
void sr_sched_fini(void);     /* SPINEL_SCHED_LOG, the switch point count */
const char *sr_sched_log_path(void);
long sr_sched_prev_steps(void);   /* switch points of this program's last run, or 0 */
/* the replay v2 text of choices (§6.1) */
char *sr_sched_encode(const char *choices, const char *policy);
char *sr_sched_decode(const char *text, char **policy);   /* the choices, or NULL */

/* ---- engines' entry points the core calls by name ---- */
void sr_tsan_access(sr_ctx *c, const void *addr, int site, int write);
void sr_trace_note_choice(int chosen_id);
int sr_tsan_available(void);
#endif
