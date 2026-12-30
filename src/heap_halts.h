#ifndef HEAP_HALTS_H
#define HEAP_HALTS_H

/*
 * What a reader wants the program to be halted at, as it is set on the map: on a box ("more than 1000 of these live"), a
 * chunk ("it is freed"), the program ("a block is freed twice"). From the boxes' ids and the look of the moment come the
 * conditions that the tap waits at (heap_when.h); from what was met, a sentence and a place.
 */

#include "heap_look.h"
#include "heap_when.h"

typedef struct Halts Halts;
Halts *Halts_Make(void);
void Halts_Release(Halts *h);

/* the rows of a box's tab: what can be asked there, and what is */
typedef struct {
    String8 says, value; /* `more than so many live`, `no` */
    String8 beside;      /* `now 1,000` */
    String8 edit;        /* the id its value is changed by (Halts_Set) */
} HaltRow;
/* is there anything to be asked of this box? */
b32 Halts_For(String8 id);
HaltRow *Halts_Rows(Halts *h, Look *look, Proc *p, Arena *arena, String8 id, u32 *count);
b32 Halts_IsEdit(String8 edit);
b32 Halts_Set(Halts *h, Look *look, Arena *arena, String8 edit, String8 text, String8 *undo, String8 *message);
/* after a look: by which calls the boxes' chunks are known may be known better now. look: 0 as soon as nothing is asked.
 * b_false: what is freed twice can't be told of this program: that isn't asked for any more, the others are */
b32 Halts_Arm(Halts *h, Look *look, Proc *p);
/* it stands: why, in a sentence, and at which box. Once for each halt */
void Halts_Met(Halts *h, WhenMet const *met, Arena *arena, String8 *why, String8 *place);
/* that isn't asked for any more (WhenCond.tag). Its box; empty: it wasn't */
String8 Halts_Unset(Halts *h, u32 tag, Arena *arena);
/* Another program runs in its place: nothing is asked for any more of the boxes and blocks of the one before. Of how many was it? */
u32 Halts_Another(Halts *h);

/* the program's own calls of a stack: without the tap's, which come first */
Stack Halts_Calls(Look const *look, Proc *p, Stack const *stack);
/* that tab, written (heap_page_source.c). why: it stands, and `stack` is the call; before: where the block was freed the first time; 0:
 * not known. gdb: the command that goes on from here in gdb; empty: there is none */
void Map_HaltPage(Map *map, Proc *p, Arena *arena, HaltRow const *rows, u32 count, String8 why, Stack const *stack,
                  Stack const *before, String8 gdb, String8 *text, String8 *spans);
/* a block was freed twice, and the program couldn't be halted at it (Model_Missed): that in a sentence, with who freed it. look: 0 if
 * there is none */
String8 Map_FreedTwice(Look const *look, Proc *p, WhenMet const *gone, Arena *arena);

/* what a chunk is of, as the program calls it (heap_page_panel.c); empty: nobody knows */
String8 Map_ChunkType(Map *map, Proc *p, Arena *arena, u64 addr);

#endif /* HEAP_HALTS_H */
