#ifndef HEAP_FOLDERS_H
#define HEAP_FOLDERS_H

/*
 * The folders of this machine that a running program belongs to: where its code is. lopan puts the agents first that work in
 * one, or around it (docs/remote.md there: FOLDERS in the answer to `open`). It is a guess, and orders a list, no more.
 */

#include "heap.h"

/* whole paths, the likeliest first, each once; how many (none: nothing is known). Before there is a look */
#define FOLDERS_MOST 4
u32 Folders_Of(Proc *p, Mappings maps, Arena *arena, String8 out[FOLDERS_MOST]);

#endif /* HEAP_FOLDERS_H */
