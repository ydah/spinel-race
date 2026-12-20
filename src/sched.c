/* spinel-race without ThreadSanitizer (build/sched.o, DESIGN.md §4.2): the
   observation core, the schedule policies and the engines that need no
   TSan (lock order, trace, atomicity), for running many schedules fast
   and looking for failures other than data races. A run that reported
   exits with 66, as under TSan. */
#include "core/sr.h"

const char sr_default_engines[] = "";
const sr_engine sr_engine_tsan = { "tsan", NULL, NULL, NULL, NULL, NULL, NULL, NULL };
int sr_tsan_available(void) { return 0; }
void sr_tsan_access(sr_ctx *c, const void *addr, int site, int write) { (void)c; (void)addr; (void)site; (void)write; }
void sr_tsan_enter(sr_ctx *c, int site) { (void)c; (void)site; }
void sr_tsan_leave(sr_ctx *c) { (void)c; }
