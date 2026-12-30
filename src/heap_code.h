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

/* The rule of Code_From as numbers, for whoever has a stack while a call waits: addresses in the running program, read before. From
 * the allocator out, each return address less 1 goes to Code_Step, until it says something else than CodeStep_Further */
enum {
    /* what the lines asked about have; `Handed`: if the walk came through nothing but functions that hand memory on */
    CodeRange_On = 1,
    CodeRange_OnHanded = 2,
    /* what all the program has: here is code of its own that is no wrapper; */
    CodeRange_Stops = 1,
    CodeRange_StopsHanded = 2,
    CodeRange_Ends = 4, /* it goes on, but this doesn't hand memory on */
};
typedef struct {
    u64 low, high; /* high is not in it */
    u8 is;
} CodeRange;
typedef struct {
    CodeRange *at; /* by address */
    u32 count;
} CodeRanges;
/* file: of that one alone, by its Mapping.path; empty: of all. What ends the walk is read once for each file; it is to be asked for again
 * when a library was loaded */
CodeRanges Code_OwnRanges(Proc *p, Mappings maps, String8 file, Arena *arena);
/* and where the lines are; `known` and `moved` as in CodeFrom */
CodeRanges Code_LineRanges(Proc *p, Mappings maps, String8 file, CodeLines const *of, Arena *arena, CodeKnown *known,
                           b32 *moved);

typedef enum {
    CodeStep_Further,
    CodeStep_On,   /* it comes from these lines */
    CodeStep_Past, /* it doesn't: something nearer is the program's own */
} CodeStep;
static inline u8 Code_RangeAt(CodeRanges const *in, u64 pc) {
    u32 lo = 0, hi = in->count;
    while (lo < hi) {
        u32 mid = lo + (hi - lo) / 2;
        if (in->at[mid].low <= pc)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo && pc < in->at[lo - 1].high ? in->at[lo - 1].is : 0;
}
/* other: b_false before the first address; it is this function's to keep */
static inline CodeStep Code_Step(CodeRanges const *own, CodeRanges const *lines, u64 pc, b32 *other) {
    if (Code_RangeAt(lines, pc) & (*other ? CodeRange_On : CodeRange_OnHanded))
        return CodeStep_On;
    u8 is = Code_RangeAt(own, pc);
    if (is & (*other ? CodeRange_Stops : CodeRange_StopsHanded))
        return CodeStep_Past;
    *other = *other || (is & CodeRange_Ends);
    return CodeStep_Further;
}
