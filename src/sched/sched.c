/* Schedule control (DESIGN.md §5.4): the policies the bridge adds to
   Spinel's SPINEL_SCHED, replay v2 (§6.1), and the schedule log.

   Spinel keeps 8 policies and looks them up in the order they were
   registered; its own (random, replay) go in at start-up, after the
   bridge's constructors. The bridge registers only the policy SPINEL_SCHED
   names, so its replay (which reads replay v2 files as well as strings)
   is found before Spinel's. Every choice any policy makes is recorded by
   Spinel (sp_sched_replay), so a schedule found under any of them can be
   replayed. */
#include "../core/sr.h"
#include "sched.h"
#include <sys/stat.h>

int sr_sched_watch;
static const sr_policy *active;

/* ---- replay v2 ---- */
static const char digits[] = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
int sr_digit(char c) {
  const char *d = c ? strchr(digits, c) : NULL;
  return d ? (int)(d - digits) : -1;
}
char sr_digit_char(int v) { return v >= 0 && v < 62 ? digits[v] : '0'; }

/* Runs of 3 or more of one choice are "D*N"; the choices between them go
   as they are, up to 24 to a token. Lines stay under 72 columns. */
char *sr_sched_encode(const char *choices, const char *policy) {
  size_t n = strlen(choices);
  size_t cap = 256 + n * 2 + (policy ? strlen(policy) : 0), k, col = 0;
  char *out = malloc(cap);
  if (!out) return NULL;
  k = (size_t)snprintf(out, cap, "spinel-sched 2\npolicy %s\nchoices %zu\n", policy ? policy : "", n);
  for (size_t i = 0; i < n;) {
    char tok[32];
    size_t j = i;
    while (j < n && choices[j] == choices[i]) j++;
    int w;
    if (j - i >= 3) w = snprintf(tok, sizeof tok, "%c*%zu", choices[i], j - i);
    else {
      j = i;
      while (j < n && j - i < 24) {
        size_t e = j;
        while (e < n && choices[e] == choices[j]) e++;
        if (e - j >= 3) break;
        j = e;
      }
      if (j - i > 24) j = i + 24;
      w = snprintf(tok, sizeof tok, "%.*s", (int)(j - i), choices + i);
    }
    if (col && col + (size_t)w + 1 > 72) { out[k++] = '\n'; col = 0; }
    else if (col) { out[k++] = ' '; col++; }
    memcpy(out + k, tok, (size_t)w);
    k += (size_t)w; col += (size_t)w;
    i = j;
  }
  out[k++] = '\n';
  out[k] = 0;
  return out;
}

/* The choices of a replay v2 text, or of a plain replay string. The lines
   before the body (program, spinel, policy, choices) are the CLI's. */
char *sr_sched_decode(const char *text, char **policy) {
  size_t cap = 1024, n = 0;
  char *out = malloc(cap);
  if (!out) return NULL;
  if (policy) *policy = NULL;
  const char *p = text;
  if (!strncmp(p, "spinel-sched", 12)) {
    while (*p) {
      const char *e = strchr(p, '\n');
      size_t len = e ? (size_t)(e - p) : strlen(p);
      if (len > 7 && !strncmp(p, "policy ", 7) && policy) *policy = strndup(p + 7, len - 7);
      int header = !strncmp(p, "spinel-sched", 12) || !strncmp(p, "program ", 8) || !strncmp(p, "spinel ", 7) ||
                   !strncmp(p, "policy ", 7) || !strncmp(p, "choices ", 8) || len == 0;
      if (!header) break;
      p = e ? e + 1 : p + len;
    }
  }
  while (*p) {
    if (*p == ' ' || *p == '\n' || *p == '\t' || *p == '\r') { p++; continue; }
    int d = sr_digit(*p);
    if (d < 0) { free(out); return NULL; }
    char c = *p++;
    unsigned long run = 1;
    if (*p == '*') { run = strtoul(p + 1, (char **)&p, 10); }
    if (n + run + 1 > cap) {
      while (n + run + 1 > cap) cap *= 2;
      char *o = realloc(out, cap);
      if (!o) { free(out); return NULL; }
      out = o;
    }
    memset(out + n, c, run);
    n += run;
  }
  out[n] = 0;
  return out;
}

/* ---- replay:STRING, replay:@FILE, shrink:@FILE ----
   replay stops at the first choice the run cannot make, as Spinel's does
   (exit 70). shrink takes 0 there and goes on (§5.4.4). */
static char *rp_choices;
static size_t rp_at, rp_len;
static int rp_lenient;
static void rp_load(const char *arg, const char *who) {
  if (arg && *arg == '@') {
    char *text = sr_read_file(arg + 1, NULL);
    if (!text) { fprintf(stderr, "spinel: SPINEL_SCHED=%s: cannot read %s\n", who, arg + 1); exit(70); }
    rp_choices = sr_sched_decode(text, NULL);
    free(text);
    if (!rp_choices) { fprintf(stderr, "spinel: SPINEL_SCHED=%s: %s is no schedule\n", who, arg + 1); exit(70); }
  } else {
    rp_choices = sr_sched_decode(arg ? arg : "", NULL);
    if (!rp_choices) { fprintf(stderr, "spinel: SPINEL_SCHED=%s: not a replay string\n", who); exit(70); }
  }
  rp_len = strlen(rp_choices);
}
static void replay_init(const char *arg) { rp_load(arg, "replay"); }
static void shrink_init(const char *arg) { rp_lenient = 1; rp_load(arg, "shrink"); }
int sr_replay_next(int n) {
  int c = rp_at < rp_len ? sr_digit(rp_choices[rp_at]) : -1;
  if (c < 0 || c >= n) {
    if (rp_lenient) { rp_at++; return 0; }
    fprintf(stderr, "spinel: SPINEL_SCHED replay diverged at choice %zu (%s of %d)\n", rp_at,
            rp_at < rp_len ? "choice out" : "no choice left", n);
    exit(70);
  }
  rp_at++;
  return c;
}
static int replay_choose(int n, int kind) { (void)kind; return sr_replay_next(n); }
static const sr_policy p_replay = { { "replay", replay_init, replay_choose, NULL }, NULL, NULL };
static const sr_policy p_shrink = { { "shrink", shrink_init, replay_choose, NULL }, NULL, NULL };
/* the plan a policy follows first (explore), with shrink's leniency */
void sr_replay_plan(const char *arg) { rp_lenient = 1; rp_load(arg, "plan"); }
int sr_replay_has_next(void) { return rp_at < rp_len; }

/* ---- the policies ---- */
extern const sr_policy sr_p_pct, sr_p_pos, sr_p_race, sr_p_deadlock, sr_p_atom, sr_p_explore, sr_p_surw,
    sr_p_rff;
static const sr_policy *const all[] = { &p_replay, &p_shrink, &sr_p_pct, &sr_p_pos, &sr_p_race, &sr_p_deadlock,
                                        &sr_p_atom, &sr_p_explore, &sr_p_surw, &sr_p_rff };

__attribute__((constructor)) static void sr_sched_register(void) {
  const char *e = getenv("SPINEL_SCHED");
  if (!e || !*e) return;
  const char *colon = strchr(e, ':');
  size_t len = colon ? (size_t)(colon - e) : strlen(e);
  for (size_t i = 0; i < sizeof all / sizeof *all; i++) {
    if (strlen(all[i]->policy.name) != len || strncmp(all[i]->policy.name, e, len)) continue;
    active = all[i];
    if (active->on_access) sr_sched_watch = 1;
    sp_sched_register_policy(&active->policy);
    return;
  }
}
void sr_sched_on_mutex(sr_ctx *c, const void *m, int lock) {
  if (active && active->on_mutex) active->on_mutex(c, m, lock);
}
void sr_sched_on_access(sr_ctx *c, const void *addr, int site, int write) {
  if (active && active->on_access) active->on_access(c, addr, site, write);
}

/* ---- the log and the switch point count ---- */
const char *sr_sched_log_path(void) {
  const char *p = getenv("SPINEL_SCHED_LOG");
  return p && *p ? p : NULL;
}

/* .spinel-race/steps/PROG: the choices of this program's last run, for
   pct and surw when no STEPS is given (§5.4.2). Written only when the
   directory .spinel-race (SPINEL_RACE_DIR) is there. */
static void steps_path(char *buf, size_t n, const char *suffix) {
  snprintf(buf, n, "%s/steps/%s%s", sr_cfg.dir, sr_progname(), suffix);
}
long sr_sched_prev_steps(void) {
  char p[1024];
  steps_path(p, sizeof p, "");
  char *t = sr_read_file(p, NULL);
  long v = t ? strtol(t, NULL, 10) : 0;
  free(t);
  return v;
}
/* per thread (by id, in creation order): its switch points */
long sr_sched_prev_thread_steps(uint32_t id) {
  static char *t;
  static int read;
  if (!read) { char p[1024]; steps_path(p, sizeof p, ".threads"); t = sr_read_file(p, NULL); read = 1; }
  for (const char *q = t; q && *q;) {
    char *e;
    unsigned long k = strtoul(q, &e, 10);
    long v = strtol(e, &e, 10);
    if (k == id) return v;
    q = strchr(e, '\n');
    if (q) q++;
  }
  return 0;
}

void sr_cov_fini(void);
void sr_sched_fini(void) {
  sr_cov_fini();
  if (active && active->fini) active->fini();
  const char *choices = sp_sched_replay();
  if (!choices) return;
  const char *log = sr_sched_log_path();
  if (log) {
    char *text = sr_sched_encode(choices, getenv("SPINEL_SCHED"));
    FILE *f = text ? fopen(log, "w") : NULL;
    if (f) { fputs(text, f); fclose(f); }
    else fprintf(stderr, "spinel-race: cannot write the schedule to %s\n", log);
    free(text);
  }
  struct stat st;
  if (stat(sr_cfg.dir, &st) == 0 && S_ISDIR(st.st_mode)) {
    char d[1024], p[1024];
    snprintf(d, sizeof d, "%s/steps", sr_cfg.dir);
    sr_mkdirs(d);
    steps_path(p, sizeof p, "");
    FILE *f = fopen(p, "w");
    if (f) { fprintf(f, "%zu\n", strlen(choices)); fclose(f); }
    steps_path(p, sizeof p, ".threads");
    f = fopen(p, "w");
    if (f) {
      for (uint32_t i = 0; i < sr_nctx(); i++) {
        sr_ctx *c = sr_ctx_by_id(i);
        if (c) fprintf(f, "%u %llu\n", i, (unsigned long long)c->nsteps);
      }
      fclose(f);
    }
  }
}

/* ---- what the policies share ---- */
uint64_t sr_rng_next(uint64_t *s) {
  *s ^= *s >> 12; *s ^= *s << 25; *s ^= *s >> 27;
  return *s * 2685821657736338717ULL;
}
uint64_t sr_rng_seed(const char *arg, char **end) {
  char *e = NULL;
  uint64_t v = arg ? strtoull(arg, &e, 10) : 1;
  if (end) *end = e;
  return v * 0x9E3779B97F4A7C15ULL + 1;
}

/* Per-thread numbers a policy keeps (priorities), by context id. */
uint64_t *sr_slot(sr_slots *s, uint32_t id) {
  if (id == UINT32_MAX) id = 0;
  if (id >= s->n) {
    size_t n = s->n ? s->n : 64;
    while (n <= id) n *= 2;
    uint64_t *v = realloc(s->v, n * sizeof *v);
    uint8_t *set = realloc(s->set, n);
    if (!v || !set) abort();
    memset(v + s->n, 0, (n - s->n) * sizeof *v);
    memset(set + s->n, 0, n - s->n);
    s->v = v; s->set = set; s->n = n;
  }
  return &s->v[id];
}
