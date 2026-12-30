/*
 * The rule of what comes from a line (heap_code.h) as numbers, for whoever has a stack while a call waits: addresses in the running
 * program, read before, and only compared here. From the allocator out, each return address less 1 goes to Code_Step, until it says
 * something else than CodeStep_Further
 */
#pragma once
#include "base_types.h"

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
