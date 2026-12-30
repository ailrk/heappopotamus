/*
 * Between a program's heap and its source (heap_code.c): which lines some chunks come from, and which stacks come by a file's
 * lines. Found when somebody asks, from the stacks a look's chunks were allocated from; no look and no map waits for it.
 */
#pragma once
#include "heap_look.h"

enum {
    CODE_PLACES = 16 /* so many are said of some chunks at most */
};

/* Where these chunks were asked for, the nearest first: the line that did, then those that the function is called on, whether the
 * compiler put it in there or it is truly called. Of several stacks the one with the most bytes goes first, and each one's
 * nearest before any one's second. The program's own code goes before libraries', and last what only wraps the allocator. How many */
u32 Code_Of(Look const *look, Proc *p, u32 const *chunks, u32 count, Arena *arena, CodePlace **out);

/* does a stack come by the lines asked about? */
typedef enum {
    CodeBy_No,
    CodeBy_Through, /* it does, but something nearer to the chunk is the program's own, too, and no wrapper */
    CodeBy_Here,
} CodeBy;
typedef struct {
    u8 *by; /* CodeBy, by stack (Chunk.stack), of those that have chunks now */
    u32 stack_count;
    b32 any;
    b32 moved;       /* the lines are another's now: it is the function of that name, elsewhere in the file */
    CodeKnown known; /* asked only if there is none, or a name was given */
} CodeFrom;
void Code_From(Look const *look, Proc *p, CodeLines const *of, Arena *arena, CodeFrom *out);
CodeBy Code_ChunkBy(Look const *look, CodeFrom const *from, u32 chunk);
b32 Code_SameFile(String8 a, String8 b);
/* the files that places may name, each once, by name; and a number that is another whenever they are, found without reading them.
 * named: so many more a runtime has named */
String8 *Code_Files(Look const *look, Proc *p, Arena *arena, u32 *count);
u64 Code_FilesMark(Look const *look, u32 named);
