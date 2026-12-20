/* spinel-race: a data race detector for Spinel programs.

   build/race.o is this file, the pieces in core/, engine/, sched/ and
   report/ (DESIGN.md §4.3) and the TSan engine (engine/tsan.c), linked
   into one object (make build). It defines the event hooks of Spinel's
   runtime (lib/sp_event.h) and the access hooks of its code generator
   (--instrument=access), and forwards them to ThreadSanitizer and the
   other engines. src/sched.c is the root of build/sched.o, the same
   without TSan. */
#include "core/sr.h"

/* the engines a run uses when SPINEL_RACE_ENGINES does not say */
const char sr_default_engines[] = "tsan";
