#ifndef HEAP_RUNNING_H
#define HEAP_RUNNING_H

/*
 * The user's programs that run now and could be attached to: what lopan's new tab offers (docs/remote.md there, "What could be
 * opened"). From /proc alone: none is stopped, attached to or read. Whoever sees the list sees the names, so nothing of a command line is
 * in it.
 */

#include "base_arena.h"
#include "base_string.h"
#include "heap_units.h"

typedef struct {
    String8 name; /* its file's; both in letters that can be seen, and 60 of them at most */
    String8 says; /* "in shop, runs for 3 h, 412 MB" */
    i32 pid;
    BootTicks started; /* a pid is given away again once its program has ended: this one says whose it was */
} RunningProgram;

/* The most useful first: those whose file is where the user may write (what they build), then by the memory that is theirs alone. How
 * many. Left out: what isn't the user's or may not be looked into, heappopotamus, what it runs in, and what one of them has started */
u32 Running_List(Arena *arena, u32 most, RunningProgram *out);

#endif /* HEAP_RUNNING_H */
