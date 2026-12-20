/* Small tools the pieces share. */
#include "sr.h"
#include <errno.h>
#include <sys/stat.h>

uint64_t sr_hash64(uint64_t x) {
  x ^= x >> 33; x *= 0xff51afd7ed558ccdULL;
  x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ULL;
  return x ^ (x >> 33);
}
uint64_t sr_hash_str(uint64_t h, const char *s) {
  /* FNV-1a, then mixed */
  if (!h) h = 0xcbf29ce484222325ULL;
  for (; s && *s; s++) { h ^= (unsigned char)*s; h *= 0x100000001b3ULL; }
  h ^= 0xff; h *= 0x100000001b3ULL;   /* the end of one string */
  return h;
}

/* A lock of the bridge's own: atomics, which TSan does not see in this
   uninstrumented object, so they make no order between Ruby threads. */
void sr_spin_lock(int *l) {
  while (__atomic_exchange_n(l, 1, __ATOMIC_ACQUIRE))
    while (__atomic_load_n(l, __ATOMIC_RELAXED)) { }
}
void sr_spin_unlock(int *l) { __atomic_store_n(l, 0, __ATOMIC_RELEASE); }

#ifdef __APPLE__
const char *getprogname(void);
const char *sr_progname(void) { const char *p = getprogname(); return p && *p ? p : "prog"; }
#else
extern char *program_invocation_short_name;
const char *sr_progname(void) {
  return program_invocation_short_name && *program_invocation_short_name ? program_invocation_short_name : "prog";
}
#endif

int sr_mkdirs(const char *dir) {
  char buf[1024];
  size_t n = strlen(dir);
  if (n == 0 || n >= sizeof buf) return -1;
  memcpy(buf, dir, n + 1);
  for (char *p = buf + 1; *p; p++) {
    if (*p != '/') continue;
    *p = 0;
    if (mkdir(buf, 0777) != 0 && errno != EEXIST) return -1;
    *p = '/';
  }
  return mkdir(buf, 0777) != 0 && errno != EEXIST ? -1 : 0;
}

char *sr_read_file(const char *path, size_t *len) {
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  size_t cap = 4096, n = 0;
  char *b = malloc(cap);
  for (;;) {
    if (!b) { fclose(f); return NULL; }
    n += fread(b + n, 1, cap - n - 1, f);
    if (n < cap - 1) break;
    cap *= 2;
    b = realloc(b, cap);
  }
  fclose(f);
  b[n] = 0;
  if (len) *len = n;
  return b;
}
