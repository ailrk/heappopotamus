#ifndef HEAP_WHEN_H
#define HEAP_WHEN_H

/*
 * When a program is to be halted: conditions on what it allocates and frees. This file only judges, event after event, in
 * the order they happened: nothing here knows a process, a tap or a map. The model asks it (Model_HaltWhen), and the tap
 * lets a call that may meet one wait for the answer (tap.h, TapAsk), so the program stands in that very call.
 */

#include "heap.h"
#include "heap_code_ranges.h"

#define WHEN_MOST 16 /* conditions at once */

typedef enum {
    When_Allocated = 1, /* one more from these call paths */
    /* more than `most` from these live. After that at each new high alone: what is at its limit goes below and over it all the time */
    When_MoreLive,
    When_Freed,       /* the block at `addr` goes back (or realloc takes it); once, as another may get the address */
    When_FreedTwice,  /* what is freed isn't a block: it was freed already, or malloc never gave it out */
    When_AllocatedAt, /* one that the program asked for at some lines of its code */
} WhenKind;

/* The innermost calls that led to an allocation, and how big it was. A chunk is of it if its stack begins so; size 0: of any
 * size. What a type's or a call site's chunks have in common is said by a few of these */
typedef struct {
    u32 nframes;
    u64 frames[TAP_FRAMES], size;
} CallPath;

/* From chunks that are there: by which call paths those that are wanted can be told from the others. A path is as short as that
 * allows, and never shorter than `least`: so calls from places not seen yet count, too, where nothing speaks against it */
typedef struct {
    Stack const *stack;
    u32 least; /* so many of its calls at least: up to the one that says whose the chunk is */
    u64 size;
    b32 wanted;
} WhenSeen;
/* sized: the size belongs to the path (a type's); else any size will do (a call site's). *unsure: so many of the wanted can't be
 * told from others by their calls and size, and are in none */
CallPath *When_Paths(Arena *arena, WhenSeen const *seen, u32 count, b32 sized, u32 *path_count, u32 *unsure);

typedef struct {
    WhenKind kind;
    u32 tag; /* who asks knows it again by this: WhenMet.tag */
    u64 addr,
        born_ns; /* When_Freed: the block, and when it was made, as its address may be another's by now; 0: whichever it is */
    u64 most;              /* When_MoreLive */
    u64 high;              /* When_MoreLive: that so many live was told already. 0: nothing was */
    CallPath const *paths; /* When_Allocated, When_MoreLive */
    u32 path_count;
    b32 seen_only; /* When_FreedTwice: only what was seen freed before; not all blocks are known (attached) */
    CodeRanges own,
        lines; /* When_AllocatedAt: Code_Step's; they are the caller's, and kept until others are asked for */
} WhenCond;

/* one was met */
typedef struct {
    u64 nth;       /* the program's halts are counted: which one this is */
    u32 cond, tag; /* which, in the order they were given, and its tag */
    WhenKind kind;
    u64 addr, size;   /* the block; size 0: not known */
    u64 live;         /* When_MoreLive: so many, with this one */
    Stack stack;      /* the call it stands in */
    b32 freed_before; /* When_FreedTwice: it was freed already, */
    Stack before;     /* here. Else nothing is known of it, or that was long ago */
} WhenMet;

/* a call that is judged. One that may meet a condition waits for the word on it, but not for long (heap_bpf.bpf.c) */
typedef enum {
    Call_Over,   /* it didn't wait: made before it was asked to, say */
    Call_GaveUp, /* it waited, and went on before we came to it */
    Call_Stands  /* the program can be halted in it */
} WhenCall;

typedef struct When When;
When *When_Make(WhenCond const *conds, u32 count);
void When_Release(When *w);
/* What the one before knows of blocks that were freed goes over to this one, if both are asked for what is freed twice. So does one that
 * was and wasn't told yet; and as no call waits while the tap is asked anew, one that didn't is told from now on, too */
void When_Remembers(When *w, When *before);
/* events were lost: what was freed may have been made anew since, and nothing of it is known any more */
void When_Forget(When *w);
/* a chunk that lives as the conditions are set: it counts among the living */
void When_There(When *w, Stack const *stack, u64 size);
/* what happens, in order. b_true: a condition is met (the first of them, if several are). Only a call
 * that stands can meet one; any other counts */
b32 When_Alloc(When *w, u64 addr, u64 size, WhenCall call, Stack const *stack, WhenMet *met);
/* by: who frees. made, size: who allocated it, and how much; 0: there is no such block */
b32 When_Free(When *w, u64 addr, WhenCall call, Stack const *by, Stack const *made, u64 size, WhenMet *met);
/* What was waited for and is over, each told once: an allocation that was one, in a call that gave up; a When_Freed's block was freed in a call that didn't stand, and it can't be met any
 * more; or a block was freed twice in one that gave up (or see When_Remembers). The program mostly ends by that: so met says who freed it, both times */
void When_Miss(When *w, u32 cond);
b32 When_Missed(When *w, WhenMet *met);
u64 When_Live(When const *w, u32 cond); /* so many live now of a When_MoreLive's */
/* When_AllocatedAt: of so many allocations it isn't known whether they are from there: their calls aren't kept so far out */
u64 When_Unsure(When const *w, u32 cond);
/* which calls may meet one, for the tap: all others needn't wait. b_true: what is freed twice is among it */
b32 When_Asks(When const *w, TapAsk *ask);

/* A program opened with the tap is halted when one of these is met, in that very call; 0 of them: never. In place of those
 * before. false: nothing can wait there (Model_CanHalt), or what is freed twice can't be told there: none is asked for then */
b32 Model_HaltWhen(Model *m, WhenCond const *conds, u32 count);
/* Who feeds it (Model_Feed) can let calls wait: `ask` is told which, under the model's lock; false: it couldn't. A call that waits is
 * fed as soon as it is made, and goes on when Model_Feed has returned: by then whoever is told (Model_OnHalt) holds the program,
 * as here nothing else does. 0: it can't */
void Model_AskedBy(Model *m, b32 (*ask)(void *ctx, TapAsk const *what, b32 freed_twice), void *ctx);
b32 Model_CanHalt(Model *m); /* by one or the other */
/* Does it stand, and by what? *tid: the thread in whose call that was; 0: it hasn't told yet. Its other threads stand from
 * their next malloc or free on. No other condition is told before it goes on */
b32 Model_Halted(Model *m, WhenMet *met, u32 *tid);
/* told by the thread that reads the ring, as soon as it stands. 0: nobody any more */
void Model_OnHalt(Model *m, void (*told)(void *ctx), void *ctx);
/* what was waited for was over before the program could be halted (When_Missed) */
b32 Model_Missed(Model *m, WhenMet *met);
void Model_GoOn(Model *m, u64 nth); /* that halt, if it still stands (WhenMet.nth); 0: whichever */
/* It goes on by itself if this isn't said again within so long (HALT_FOR_MS as it begins): whoever asked for it may be gone */
#define HALT_FOR_MS 30000
void Model_HaltFor(Model *m, u64 ms);
u64 Model_WhenLive(Model *m, u32 cond);
u64 Model_WhenUnsure(Model *m, u32 cond);

#endif /* HEAP_WHEN_H */
