/* A report as text on stderr (DESIGN.md §5.5.2). The lines tools read stay
   as they were: the first starts with "spinel-race:", and each access of a
   race is "  write at FILE:LINE by ..." (tools/race_test.sh). */
#include "../core/sr.h"

static void thread_desc(const sr_access_rec *a, char *buf, size_t n) {
  const sr_ctx *t = a->thread;
  if (!t) snprintf(buf, n, "%s", a->thread_name ? a->thread_name : "a thread");
  else if (t->tname[0]) snprintf(buf, n, "\"%s\" (%s)", t->tname, t->name);
  else snprintf(buf, n, "%s", t->name);
}

static void frame_line(int def) {
  const sp_acc_site_info *si = sr_site_info(def);
  const char *at = sr_site(def);
  if (!at) return;
  if (si && si->name && si->owner) fprintf(stderr, "    in %s#%s (%s)\n", si->owner, si->name, at);
  else if (si && si->name) fprintf(stderr, "    in %s (%s)\n", si->name, at);
  else fprintf(stderr, "    in the method defined at %s\n", at);
}

static void locks_desc(const sr_access_rec *a, char *buf, size_t n) {
  if (a->nlocks < 0) { snprintf(buf, n, "not known"); return; }
  if (a->nlocks == 0) { snprintf(buf, n, "none"); return; }
  size_t k = 0;
  buf[0] = 0;
  for (int i = 0; i < a->nlocks && i < SR_REC_LOCKS && k + 1 < n; i++) {
    const char *at = sr_site(a->lock_sites[i]);
    int w = at ? snprintf(buf + k, n - k, "%sthe Mutex locked at %s", i ? ", " : "", at)
               : snprintf(buf + k, n - k, "%sa Mutex", i ? ", " : "");
    if (w < 0) break;
    k += (size_t)w;
  }
}

static const char *title(const sr_report *r) {
  switch (r->kind) {
  case SR_REP_DATA_RACE: return "data race";
  case SR_REP_DEADLOCK: return r->confirmed ? "deadlock" : "potential deadlock";
  case SR_REP_ATOMICITY: return "atomicity violation";
  default: return "predicted data race";
  }
}

void sr_text_write(const sr_report *r) {
  fprintf(stderr, "spinel-race: %s", title(r));
  if (r->slot && r->kind != SR_REP_DEADLOCK) {
    fprintf(stderr, " on %s", r->slot);
    if (r->object_class) fprintf(stderr, " of %s", r->object_class);
  }
  if (r->confirmed && r->kind != SR_REP_DATA_RACE && r->kind != SR_REP_DEADLOCK) fprintf(stderr, ", confirmed");
  fputc('\n', stderr);
  for (int i = 0; i < r->nacc && i < SR_REC_MAX; i++) {
    const sr_access_rec *a = &r->acc[i];
    char th[128];
    thread_desc(a, th, sizeof th);
    const char *at = sr_site(a->site);
    if (a->what) fprintf(stderr, "  %s at %s by %s\n", a->what, at ? at : "(runtime code)", th);
    else
      fprintf(stderr, "  %s%s at %s by %s\n", i && r->kind == SR_REP_DATA_RACE ? "previous " : "",
              a->write ? "write" : "read", at ? at : "(runtime code)", th);
    for (int f = 0; f < a->nframes; f++) frame_line(a->frames[f]);
    if (r->kind != SR_REP_DATA_RACE && a->nlocks > 0) {
      char l[512];
      locks_desc(a, l, sizeof l);
      fprintf(stderr, "    holding %s\n", l);
    }
  }
  if (r->alloc_site >= 0 && sr_site(r->alloc_site))
    fprintf(stderr, "  object: %s allocated at %s by %s\n", r->object_class ? r->object_class : "the object",
            sr_site(r->alloc_site), r->alloc_thread ? r->alloc_thread : "a thread");
  if (r->kind == SR_REP_DATA_RACE && r->nacc == 2) {
    char l0[512], l1[512];
    locks_desc(&r->acc[0], l0, sizeof l0);
    locks_desc(&r->acc[1], l1, sizeof l1);
    fprintf(stderr, "  locks held: %s / %s\n", l0, l1);
  }
  if (r->hint) fprintf(stderr, "  hint: %s\n", r->hint);
  if (r->hint2) fprintf(stderr, "  hint: %s\n", r->hint2);
  const char *replay = sp_sched_replay();
  const char *log = sr_sched_log_path();
  if (replay && (!log || strlen(replay) <= 4096))
    fprintf(stderr, "  to run this schedule again: SPINEL_SCHED=replay:%s\n", replay);
  if (replay && log) fprintf(stderr, "  schedule: %s\n", log);
}
