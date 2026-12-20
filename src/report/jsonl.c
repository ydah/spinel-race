/* Reports as JSON Lines (DESIGN.md §5.5.3, §6.3): SPINEL_RACE_REPORT=
   jsonl:FILE appends one line per report. One write(2) per line on an
   O_APPEND file, so runs in parallel (spinel-race hunt) can share a file.
   Schema 1: fields may be added, never removed or changed in meaning. */
#include "../core/sr.h"
#include <fcntl.h>

static int fd = -1;

void sr_jsonl_open(const char *path) {
  fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0666);
  if (fd < 0) fprintf(stderr, "spinel-race: cannot write %s\n", path);
}

typedef struct { char *p; size_t n, cap; } buf;
static void put(buf *b, const char *s, size_t n) {
  if (b->n + n + 1 > b->cap) {
    size_t c = b->cap ? b->cap : 1024;
    while (b->n + n + 1 > c) c *= 2;
    char *q = realloc(b->p, c);
    if (!q) return;
    b->p = q; b->cap = c;
  }
  memcpy(b->p + b->n, s, n);
  b->n += n;
  b->p[b->n] = 0;
}
static void puts_(buf *b, const char *s) { put(b, s, strlen(s)); }
static void str(buf *b, const char *s) {
  if (!s) { puts_(b, "null"); return; }
  puts_(b, "\"");
  for (; *s; s++) {
    char e[8];
    unsigned char c = (unsigned char)*s;
    if (c == '"' || c == '\\') { e[0] = '\\'; e[1] = (char)c; put(b, e, 2); }
    else if (c == '\n' && s[1] == ' ') { put(b, " ", 1); while (s[1] == ' ') s++; }   /* a hint's line break */
    else if (c == '\n') puts_(b, "\\n");
    else if (c < 0x20) { snprintf(e, sizeof e, "\\u%04x", c); puts_(b, e); }
    else put(b, (const char *)&c, 1);
  }
  puts_(b, "\"");
}
static void num(buf *b, long v) { char t[32]; snprintf(t, sizeof t, "%ld", v); puts_(b, t); }
static void place(buf *b, int site) {
  const char *s = sr_site(site);
  if (!s) { puts_(b, "null"); return; }
  char file[512];
  sr_site_file(site, file, sizeof file);
  puts_(b, "{\"file\":"); str(b, file);
  puts_(b, ",\"line\":"); num(b, sr_site_line(site));
  const sp_acc_site_info *si = sr_site_info(site);
  if (si && si->col > 0) { puts_(b, ",\"col\":"); num(b, si->col); }
  puts_(b, "}");
}
static void thread(buf *b, const sr_access_rec *a) {
  const sr_ctx *t = a->thread;
  puts_(b, "{\"name\":");
  str(b, t && t->tname[0] ? t->tname : NULL);
  puts_(b, ",\"display\":");
  str(b, t ? t->name : a->thread_name);
  puts_(b, ",\"created_at\":");
  if (t && t->file) {
    puts_(b, "{\"file\":"); str(b, t->file); puts_(b, ",\"line\":"); num(b, t->line); puts_(b, "}");
  } else puts_(b, "null");
  puts_(b, ",\"main\":");
  puts_(b, t == sr_main_ctx() ? "true" : "false");
  puts_(b, "}");
}

void sr_jsonl_write(const sr_report *r) {
  if (fd < 0) return;
  static const char *const kinds[] = { "data-race", "deadlock", "atomicity", "predicted-race" };
  buf b = { 0 };
  puts_(&b, "{\"schema\":1,\"kind\":"); str(&b, kinds[r->kind]);
  puts_(&b, ",\"confirmed\":"); puts_(&b, r->confirmed ? "true" : "false");
  puts_(&b, ",\"fingerprint\":"); str(&b, r->fingerprint);
  puts_(&b, ",\"stable_fingerprint\":"); str(&b, r->stable_fingerprint);
  puts_(&b, ",\"program\":"); str(&b, sr_progname());
  puts_(&b, ",\"object\":{\"class\":"); str(&b, r->object_class);
  puts_(&b, ",\"slot\":"); str(&b, r->slot);
  puts_(&b, ",\"global\":"); puts_(&b, r->global ? "true" : "false");
  puts_(&b, ",\"allocated_at\":"); place(&b, r->alloc_site);
  puts_(&b, "},\"accesses\":[");
  for (int i = 0; i < r->nacc && i < SR_REC_MAX; i++) {
    const sr_access_rec *a = &r->acc[i];
    if (i) puts_(&b, ",");
    puts_(&b, "{\"op\":"); str(&b, a->what ? a->what : a->write ? "write" : "read");
    puts_(&b, ",\"site\":"); place(&b, a->site);
    puts_(&b, ",\"thread\":"); thread(&b, a);
    puts_(&b, ",\"frames\":[");
    for (int f = 0; f < a->nframes; f++) {
      if (f) puts_(&b, ",");
      const sp_acc_site_info *si = sr_site_info(a->frames[f]);
      char m[256];
      if (si && si->name) snprintf(m, sizeof m, "%s%s%s", si->owner ? si->owner : "", si->owner ? "#" : "", si->name);
      puts_(&b, "{\"method\":"); str(&b, si && si->name ? m : NULL);
      puts_(&b, ",\"def\":"); place(&b, a->frames[f]); puts_(&b, "}");
    }
    puts_(&b, "],\"locks\":");
    if (a->nlocks < 0) puts_(&b, "null");
    else {
      puts_(&b, "[");
      for (int k = 0; k < a->nlocks && k < SR_REC_LOCKS; k++) {
        if (k) puts_(&b, ",");
        puts_(&b, "{\"locked_at\":"); place(&b, a->lock_sites[k]); puts_(&b, "}");
      }
      puts_(&b, "]");
    }
    puts_(&b, "}");
  }
  puts_(&b, "],\"hint\":"); str(&b, r->hint);
  const char *pol = getenv("SPINEL_SCHED");
  const char *replay = sp_sched_replay();
  puts_(&b, ",\"schedule\":");
  if (replay) {
    puts_(&b, "{\"policy\":"); str(&b, pol);
    puts_(&b, ",\"file\":"); str(&b, sr_sched_log_path());
    puts_(&b, ",\"replay\":"); str(&b, strlen(replay) <= 4096 ? replay : NULL);
    puts_(&b, "}");
  } else puts_(&b, "null");
  puts_(&b, "}\n");
  if (b.p) { ssize_t w = write(fd, b.p, b.n); (void)w; }
  free(b.p);
}
