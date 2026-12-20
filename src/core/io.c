/* The sync address of a file, a pipe or a socket. Both ends of a pipe are
   one file (st_dev, st_ino); each file gets a byte of sr_files.
   ponytail: a fixed table of 4096 files, shared when full (a few extra
   orders, never a false report). */
#include "sr.h"
#include <sys/stat.h>

#define SR_NFILES 4096
static char sr_files[SR_NFILES];
/* The two ends of a pipe or socket pair are two files: sp_hook_io_pair
   maps each end (by fd, checked by inode) to the first end's address. */
#define SR_NFDS 1024
static struct { uint64_t ino; const void *addr; } sr_pairs[SR_NFDS];

const void *sr_file_addr(int fd) {
  struct stat st;
  if (fstat(fd, &st) != 0) return NULL;
  if (fd >= 0 && fd < SR_NFDS && sr_pairs[fd].addr && sr_pairs[fd].ino == (uint64_t)st.st_ino)
    return sr_pairs[fd].addr;
  uint64_t k = ((uint64_t)st.st_dev * 0x9E3779B97F4A7C15ULL) ^ (uint64_t)st.st_ino;
  return &sr_files[(k ^ (k >> 29)) % SR_NFILES];
}

void sr_io_pair(int a, int b) {
  const void *p = sr_file_addr(a);
  struct stat st;
  if (!p || b < 0 || b >= SR_NFDS || a < 0 || a >= SR_NFDS || fstat(b, &st) != 0) return;
  sr_pairs[b].ino = (uint64_t)st.st_ino; sr_pairs[b].addr = p;
  if (fstat(a, &st) == 0) { sr_pairs[a].ino = (uint64_t)st.st_ino; sr_pairs[a].addr = p; }
}
