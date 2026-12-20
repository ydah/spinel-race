/* Suppressions in Ruby places (DESIGN.md §5.5.6, §6.4).

     # .spinel-race-suppressions
     race       lib/stats.rb:30                   approximate stats; a lost update is fine
     race       lib/cache.rb:12,lib/cache.rb:20   built once at start; a second build is the same
     deadlock   lib/pool.rb:8,lib/pool.rb:20      ...

   One line: the kind (race, deadlock, atomicity, predicted, or all), one
   site or two joined by a comma, and the reason, which must be there. A
   site is "file:line", matched at the end of the report's place at a path
   boundary. One site matches a report when any of its accesses is there;
   two match when both are, in either order. The file is
   SPINEL_RACE_SUPPRESSIONS, or .spinel-race-suppressions when it exists. */
#include "../core/sr.h"
#include <ctype.h>

typedef struct { int kind; char a[256], b[256]; } rule;   /* kind -1: all */
static rule *rules;
static int nrules;

static int kind_of(const char *w) {
  static const char *const names[] = { "race", "deadlock", "atomicity", "predicted" };
  if (!strcmp(w, "all")) return -1;
  for (int i = 0; i < SR_REP_NKINDS; i++) if (!strcmp(w, names[i])) return i;
  return -2;
}

/* Parses one file; answers the rules read, or -1 after printing what is wrong. */
int sr_suppress_parse(const char *path, const char *text) {
  int lineno = 0;
  for (const char *p = text; p && *p;) {
    const char *e = strchr(p, '\n');
    size_t n = e ? (size_t)(e - p) : strlen(p);
    char line[1024];
    if (n >= sizeof line) n = sizeof line - 1;
    memcpy(line, p, n);
    line[n] = 0;
    p = e ? e + 1 : NULL;
    lineno++;
    char *hash = strchr(line, '#');
    if (hash) *hash = 0;
    char kind[32] = "", sites[600] = "";
    int used = 0;
    if (sscanf(line, " %31s %599s %n", kind, sites, &used) < 1) continue;
    const char *reason = sites[0] ? line + used : "";
    while (*reason && isspace((unsigned char)*reason)) reason++;
    int k = kind_of(kind);
    if (k == -2 || !sites[0] || !*reason) {
      fprintf(stderr, "spinel-race: %s:%d: %s\n", path, lineno,
              k == -2 ? "unknown kind (race, deadlock, atomicity, predicted, all)"
                      : !sites[0] ? "no site" : "no reason: say why this report is fine");
      return -1;
    }
    rule *r = realloc(rules, sizeof *rules * (size_t)(nrules + 1));
    if (!r) return -1;
    rules = r;
    r = &rules[nrules++];
    r->kind = k;
    char *comma = strchr(sites, ',');
    if (comma) *comma = 0;
    snprintf(r->a, sizeof r->a, "%s", sites);
    snprintf(r->b, sizeof r->b, "%s", comma ? comma + 1 : "");
  }
  return nrules;
}

int sr_suppress_load(void) {
  const char *path = getenv("SPINEL_RACE_SUPPRESSIONS");
  int named = path && *path;
  if (!named) path = ".spinel-race-suppressions";
  char *text = sr_read_file(path, NULL);
  if (!text) {
    if (named) { fprintf(stderr, "spinel-race: cannot read %s\n", path); return -1; }
    return 0;
  }
  int n = sr_suppress_parse(path, text);
  free(text);
  return n;
}

static int kind_matches(int rk, int kind) {
  if (rk == -1 || rk == kind) return 1;
  return rk == SR_REP_DATA_RACE && kind == SR_REP_PREDICTED_RACE;   /* "race" covers predicted ones */
}

int sr_suppressed(const sr_report *r) {
  for (int i = 0; i < nrules; i++) {
    const rule *u = &rules[i];
    if (!kind_matches(u->kind, r->kind)) continue;
    int ma = -1, mb = -1;
    for (int j = 0; j < r->nacc && j < SR_REC_MAX; j++) {
      if (ma < 0 && sr_site_match(r->acc[j].site, u->a)) ma = j;
      else if (u->b[0] && mb < 0 && sr_site_match(r->acc[j].site, u->b)) mb = j;
    }
    /* "a,a": both accesses at one place */
    if (u->b[0] && mb < 0 && ma >= 0)
      for (int j = 0; j < r->nacc && j < SR_REC_MAX; j++)
        if (j != ma && sr_site_match(r->acc[j].site, u->b)) mb = j;
    if (ma >= 0 && (!u->b[0] || mb >= 0)) return 1;
  }
  return 0;
}
