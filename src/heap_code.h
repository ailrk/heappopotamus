/*
 * Between a program's heap and its source (heap_code.c): which lines some chunks come from, and which stacks come by a file's
 * lines. Found when somebody asks, from the stacks a look's chunks were allocated from; no look and no map waits for it.
 */
#pragma once
#include "heap_code_ranges.h"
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
    b32 unsure;      /* of some blocks not all callers are known: any may have come by the lines, too */
    b32 far;         /* as many are kept of each as there is room for (TAP_FRAMES), and some had more than that */
    b32 before;      /* some were there before anybody looked: of those no caller is */
    CodeKnown known; /* asked only if there is none, or a name was given */
} CodeFrom;
void Code_From(Look const *look, Proc *p, CodeLines const *of, Arena *arena, CodeFrom *out);
CodeBy Code_ChunkBy(Look const *look, CodeFrom const *from, u32 chunk);
b32 Code_SameFile(String8 a, String8 b);
/* can a line of the program's code ask malloc for memory? Not where it is a runtime's that has a heap of its own: `memory` of these
 * lines, or of all there are */
b32 Code_AsksMalloc(Look const *look, CodeMemory memory);
CodeMemory Code_Memory(Look const *look, Proc *p);
/* the files that places may name, each once, by name; and a number that is another whenever they are, found without reading them.
 * named: so many more a runtime has named */
String8 *Code_Files(Look const *look, Proc *p, Arena *arena, u32 *count);
u64 Code_FilesMark(Look const *look, u32 named);

/* The rule of Code_From as numbers (heap_code_ranges.h).
 * file: of that one alone, by its Mapping.path; empty: of all. What ends the walk is read once for each file; it is to be asked for again
 * when a library was loaded */
CodeRanges Code_OwnRanges(Proc *p, Mappings maps, String8 file, Arena *arena);
/* and where the lines are; `known` and `moved` as in CodeFrom */
CodeRanges Code_LineRanges(Proc *p, Mappings maps, String8 file, CodeLines const *of, Arena *arena, CodeKnown *known,
                           b32 *moved);

/* the lines that an address is of, the nearest that is one of `of`; false: none is */
b32 Code_PlaceOn(Proc *p, Mappings maps, CodeLines const *of, u64 pc, Arena *arena, CodePlace *out);
/* Where the program itself asked for what this stack led to: what ends the walk, or before that a place on the lines `of` (0: none are
 * looked for), a wrapper's say. false: its calls aren't known so far out */
b32 Code_Nearest(Look const *look, Proc *p, Stack const *stack, CodeLines const *of, Arena *arena, CodePlace *out);
