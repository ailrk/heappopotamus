/*
 * Whose a place in the program's memory is: the call site that got the chunk it is in, a runtime's part of its heap, a
 * thread's stack, a file's variables; or nobody's any more. It is asked of every text a search finds, by address mostly, so
 * who was found last is tried first.
 *
 * The answers are numbers, the same over all looks at one program, so that what a search counted at one look is told right
 * at a later one. What can't be told is not known: it is never guessed from what stands beside.
 */
#pragma once
#include "heap_look.h"

typedef struct Whose Whose;

#define WHOSE_UNKNOWN 0u
#define WHOSE_FREED   1u      /* malloc has it back: in no chunk, and its own headers say so, too */
#define WHOSE_MOST    0x7fffu /* no more are told apart: the rest is not known */

Whose *Whose_Make(void);
void Whose_Release(Whose *w);
/* what is asked from now on is answered by this look, which must outlive it. all_seen: every malloc of the program was seen, from
 * its start on; only then is what is in no chunk known to be freed */
void Whose_Look(Whose *w, Look const *look, Proc *p, b32 all_seen);
u32 Whose_At(void *w, u64 addr); /* (void: a search asks it, which knows nothing of looks) */
String8 Whose_Name(Whose *w,
                   u32 whose); /* `parse_row`, `the main thread's stack`, `libssl.so's data`, `freed`, `not known` */
/* in how many of a search's places it is found, the most first */
typedef struct {
    u32 whose;
    u64 count;
} WhoseCount;
WhoseCount *Whose_Counted(Whose *w, Arena *arena, u64 const *counts, u32 *count);
u64 *Whose_Counts(Arena *arena);                          /* room to count in, by number: all 0 */
String8 Whose_Variable(Whose *w, Arena *arena, u64 addr); /* the variable of a file's that is there; empty: none */
