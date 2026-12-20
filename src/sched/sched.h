/* What the policies of sched/ share (sched/sched.c). */
#ifndef SR_SCHED_H
#define SR_SCHED_H
#include "../core/sr.h"

typedef struct sr_policy {
  sp_sched_policy policy;
  void (*on_access)(sr_ctx *c, const void *addr, int site, int write);   /* after each access, or NULL */
  void (*fini)(void);
  void (*on_mutex)(sr_ctx *c, const void *m, int lock);   /* after a lock, before an unlock, or NULL */
} sr_policy;

int sr_digit(char c);
char sr_digit_char(int v);
int sr_replay_next(int n);
void sr_replay_plan(const char *arg);
int sr_replay_has_next(void);
uint64_t sr_rng_next(uint64_t *s);
uint64_t sr_rng_seed(const char *arg, char **end);
long sr_sched_prev_thread_steps(uint32_t id);

typedef struct { uint64_t *v; uint8_t *set; size_t n; } sr_slots;
uint64_t *sr_slot(sr_slots *s, uint32_t id);

/* the context of a policy's id */
#define SR_CTX(id) sr_ctx_of(id)
#endif
