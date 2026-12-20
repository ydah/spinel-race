/* Sites: the program's sp_acc_sites ("file:line") and, when the program
   has it, the site information table (DESIGN.md §5.1.2). */
#include "sr.h"

/* What a runtime or a program before ABI 2 does not define. Weak
   definitions, not weak references: Mach-O links no undefined symbol. */
SR_WEAK const int sp_event_abi = 0;
SR_WEAK const unsigned long sp_event_caps = 0;
SR_WEAK const int sp_access_abi = 0;
SR_WEAK const sp_acc_site_info sp_acc_site_infos[1];

const char *sr_site(int site) {
  if (!sp_acc_sites || site < 0 || site >= sp_acc_nsites) return NULL;
  return sp_acc_sites[site];
}

const sp_acc_site_info *sr_site_info(int site) {
  if (sp_access_abi < 2 || !sr_site(site)) return NULL;
  return &sp_acc_site_infos[site];
}

const char *sr_site_file(int site, char *buf, size_t n) {
  const char *s = sr_site(site);
  if (!s || n == 0) return NULL;
  const char *colon = strrchr(s, ':');
  size_t k = colon ? (size_t)(colon - s) : strlen(s);
  if (k >= n) k = n - 1;
  memcpy(buf, s, k);
  buf[k] = 0;
  return buf;
}

int sr_site_line(int site) {
  const char *s = sr_site(site);
  const char *colon = s ? strrchr(s, ':') : NULL;
  return colon ? atoi(colon + 1) : 0;
}

/* "file:line" names a site when the site's place ends with it at a path
   boundary: "counter.rb:8" names "test/race/counter.rb:8". A bare number
   is a site number. */
int sr_site_match(int site, const char *where) {
  const char *s = sr_site(site);
  if (!s || !where || !*where) return 0;
  const char *e = where;
  while (*e >= '0' && *e <= '9') e++;
  if (!*e) return atoi(where) == site;
  size_t ls = strlen(s), lw = strlen(where);
  if (lw > ls || strcmp(s + ls - lw, where) != 0) return 0;
  return lw == ls || s[ls - lw - 1] == '/';
}

int sr_site_lookup(const char *where) {
  if (!sp_acc_sites) return -1;
  for (int i = 0; i < sp_acc_nsites; i++)
    if (sr_site_match(i, where)) return i;
  return -1;
}
