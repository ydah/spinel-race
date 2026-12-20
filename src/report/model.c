/* The report model (DESIGN.md §5.5): every engine fills an sr_report; this
   file removes duplicates and suppressed ones, counts them, decides the
   exit status, and hands each to the text and JSON Lines writers.

   Fingerprints (§5.5.5): the first hashes the kind and the sorted
   "file:line" of the accesses, and removes duplicates within a run. The
   stable one leaves the lines out (the files, the names of the slot and
   the methods), so it stays when lines move; SARIF uses it. */
#include "../core/sr.h"

void sr_text_write(const sr_report *r);
void sr_jsonl_open(const char *path);
void sr_jsonl_write(const sr_report *r);
int sr_suppress_load(void);
int sr_suppressed(const sr_report *r);

static int lock;
static int shown[SR_REP_NKINDS], dups[SR_REP_NKINDS], suppressed, failing;
static unsigned fail_kinds = 1u << SR_REP_DATA_RACE | 1u << SR_REP_DEADLOCK;
static int fail_unconfirmed;
static uint64_t *seen;
static size_t seen_cap, seen_len;

static const char *const kind_names[] = { "race", "deadlock", "atomicity", "predicted" };

void sr_report_setup(void) {
  const char *f = getenv("SPINEL_RACE_FAIL_ON");
  if (f && *f) {
    fail_kinds = 0;
    for (const char *p = f; p && *p;) {
      const char *e = strchr(p, ',');
      size_t k = e ? (size_t)(e - p) : strlen(p);
      for (int i = 0; i < SR_REP_NKINDS; i++)
        if (strlen(kind_names[i]) == k && !strncmp(p, kind_names[i], k)) fail_kinds |= 1u << i;
      if (k == 3 && !strncmp(p, "all", 3)) fail_kinds = ~0u;
      if (k == 11 && !strncmp(p, "unconfirmed", 11)) fail_unconfirmed = 1;
      if (k == 4 && !strncmp(p, "none", 4)) fail_kinds = 0;
      p = e ? e + 1 : NULL;
    }
  }
  /* SPINEL_RACE_REPORT=text,jsonl:FILE (the text always goes to stderr) */
  const char *o = getenv("SPINEL_RACE_REPORT");
  for (const char *p = o; p && *p;) {
    const char *e = strchr(p, ',');
    size_t k = e ? (size_t)(e - p) : strlen(p);
    if (k > 6 && !strncmp(p, "jsonl:", 6)) {
      char path[1024];
      size_t n = k - 6 < sizeof path - 1 ? k - 6 : sizeof path - 1;
      memcpy(path, p + 6, n);
      path[n] = 0;
      sr_jsonl_open(path);
    }
    p = e ? e + 1 : NULL;
  }
  if (sr_suppress_load() < 0) exit(2);
}

void sr_report_init(sr_report *r, int kind) {
  memset(r, 0, sizeof *r);
  r->kind = kind;
  r->confirmed = kind == SR_REP_DATA_RACE;   /* TSan saw both accesses */
  r->alloc_site = -1;
  for (int i = 0; i < SR_REC_MAX; i++) r->acc[i].site = -1;
}

static int cmp_str(const void *a, const void *b) {
  const char *x = *(const char *const *)a, *y = *(const char *const *)b;
  return strcmp(x ? x : "", y ? y : "");
}

static const char *method_name(int def_site, char *buf, size_t n) {
  const sp_acc_site_info *si = sr_site_info(def_site);
  if (!si || !si->name) return NULL;
  if (si->owner) snprintf(buf, n, "%s#%s", si->owner, si->name);
  else snprintf(buf, n, "%s", si->name);
  return buf;
}

static void fingerprints(sr_report *r) {
  const char *s[SR_REC_MAX];
  int n = r->nacc < SR_REC_MAX ? r->nacc : SR_REC_MAX;
  for (int i = 0; i < n; i++) s[i] = sr_site(r->acc[i].site);
  qsort(s, (size_t)n, sizeof *s, cmp_str);
  uint64_t h = sr_hash_str(0, kind_names[r->kind]);
  for (int i = 0; i < n; i++) h = sr_hash_str(h, s[i] ? s[i] : "(runtime)");
  snprintf(r->fingerprint, sizeof r->fingerprint, "%016llx", (unsigned long long)sr_hash64(h));
  /* stable: file, slot and method names; the lines only when no names */
  char keys[SR_REC_MAX][256];
  const char *k[SR_REC_MAX];
  for (int i = 0; i < n; i++) {
    const sr_access_rec *a = &r->acc[i];
    char file[200] = "", m[128] = "";
    sr_site_file(a->site, file, sizeof file);
    const sp_acc_site_info *si = sr_site_info(a->site);
    const char *meth = a->nframes ? method_name(a->frames[0], m, sizeof m) : NULL;
    if (si && si->name) snprintf(keys[i], sizeof keys[i], "%s|%s|%s", file, si->name, meth ? meth : "");
    else snprintf(keys[i], sizeof keys[i], "%s", sr_site(a->site) ? sr_site(a->site) : "(runtime)");
    k[i] = keys[i];
  }
  qsort(k, (size_t)n, sizeof *k, cmp_str);
  h = sr_hash_str(0, kind_names[r->kind]);
  for (int i = 0; i < n; i++) h = sr_hash_str(h, k[i]);
  snprintf(r->stable_fingerprint, sizeof r->stable_fingerprint, "%016llx", (unsigned long long)sr_hash64(h));
}

/* the fingerprint set; answers 1 when fp is new */
static int seen_add(uint64_t fp) {
  if (!fp) fp = 1;
  if ((seen_len + 1) * 2 > seen_cap) {
    size_t ocap = seen_cap;
    uint64_t *old = seen;
    seen_cap = seen_cap ? seen_cap * 2 : 64;
    seen = calloc(seen_cap, sizeof *seen);
    if (!seen) abort();
    seen_len = 0;
    for (size_t i = 0; i < ocap; i++) if (old[i]) seen_add(old[i]);
    free(old);
  }
  size_t i = sr_hash64(fp) & (seen_cap - 1);
  while (seen[i] && seen[i] != fp) i = (i + 1) & (seen_cap - 1);
  if (seen[i]) return 0;
  seen[i] = fp;
  seen_len++;
  return 1;
}

static void fill_names(sr_report *r) {
  const sp_acc_site_info *si = sr_site_info(r->acc[0].site);
  if (si && !r->slot) r->slot = si->name;
  if (si && !r->object_class) r->object_class = si->owner;
  if (r->kind != SR_REP_DATA_RACE && r->kind != SR_REP_PREDICTED_RACE) return;
  const char *a = sr_site(r->acc[0].site), *b = r->nacc > 1 ? sr_site(r->acc[1].site) : NULL;
  if (!r->hint && r->acc[0].write + r->acc[1].write >= 1 && a && b && !strcmp(a, b))
    r->hint = "two threads run this line with nothing ordering them (an update such as\n"
              "        +=, ||= or << is a read and a write); hold one Mutex around it";
  if (!r->hint2 && r->global && r->acc[0].write && r->acc[1].write)
    r->hint2 = "a global or a class variable is checked in every thread; what is stored\n"
               "        in it is shared from then on. Set it before Thread.new, or under a Mutex";
}

int sr_report_emit(sr_report *r) {
  if (r->kind < 0 || r->kind >= SR_REP_NKINDS) return 0;
  fill_names(r);
  fingerprints(r);
  sr_spin_lock(&lock);
  int fresh = seen_add(strtoull(r->fingerprint, NULL, 16));
  if (!fresh) { dups[r->kind]++; sr_spin_unlock(&lock); return 0; }
  if (sr_suppressed(r)) { suppressed++; sr_spin_unlock(&lock); return 0; }
  shown[r->kind]++;
  if ((fail_kinds >> r->kind & 1) && (r->confirmed || fail_unconfirmed)) failing++;
  sr_text_write(r);
  sr_jsonl_write(r);
  sr_spin_unlock(&lock);
  return 1;
}

int sr_report_failed(void) { return failing > 0; }
int sr_report_count(int kind) { return kind >= 0 && kind < SR_REP_NKINDS ? shown[kind] : 0; }

/* One line at the end of a run that reported (not "spinel-race:", which
   tools count as reports). */
void sr_report_fini(void) {
  int total = 0, dup = 0;
  for (int i = 0; i < SR_REP_NKINDS; i++) { total += shown[i]; dup += dups[i]; }
  if (!total && !suppressed) return;
  fprintf(stderr, "spinel-race summary: %d report%s", total, total == 1 ? "" : "s");
  static const char *const words[] = { "data race", "potential deadlock", "atomicity violation",
                                       "predicted race" };
  const char *sep = " (";
  for (int i = 0; i < SR_REP_NKINDS; i++) {
    if (!shown[i]) continue;
    fprintf(stderr, "%s%d %s%s", sep, shown[i], words[i], shown[i] == 1 ? "" : "s");
    sep = ", ";
  }
  if (*sep == ',') fputc(')', stderr);
  if (dup) fprintf(stderr, ", %d duplicate%s left out", dup, dup == 1 ? "" : "s");
  if (suppressed) fprintf(stderr, ", %d suppressed", suppressed);
  fputc('\n', stderr);
}
