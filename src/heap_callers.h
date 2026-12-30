/*
 * Who made a call that a probe has seen (heap_callers.c). The kernel follows frame pointers, and a function that keeps none is
 * skipped by that, or rather its caller is: libstdc++'s `operator new` may be such a one, and then who called `new` was missing, and
 * the next one out stood there as if it were sure. So the probe takes along the registers and the first words of the stack, and
 * the program's unwind tables say what they mean.
 *
 * The words are the program's own data: they are looked at for return addresses, and nothing of them is kept or said.
 */
#pragma once
#include "heap.h"
#include "heap_unwind.h"

/* what the probe saw as the function was called */
typedef struct {
    u64 const *
        kernel; /* the kernel's list, the caller first; the next is what lies at the frame pointer's record, and so on */
    u32 count;
    b32 full;         /* it has as many as were asked for: it may go on */
    u64 sp, fp;       /* as they are in the caller, once the function has returned */
    u64 const *words; /* the stack from `low` on */
    u32 word_count;
    u64 low;
} CallSeen;

/* what the tables say of the code before a return address (heap_unwind.h). Unwind_Unknown: it has none, and is code; `code`
 * b_false: there is no code there */
typedef struct {
    UnwindFrame frame;
    b32 code;
} CallerRule;
typedef CallerRule CallerRules(void *ctx, u64 returns_to);

/* The callers into out, at most `cap`; how many. *cut: there are more, further out, that couldn't be found for sure. None between
 * two of them is missing, as far as the code has tables; where it has none, the frame pointer is trusted, as nobody knows better */
u32 Callers_Walk(CallSeen const *seen, CallerRules *rules, void *ctx, u64 *out, u32 cap, b32 *cut);

/* the tables of one running program, for the thread that reads its probes: what is asked of an address is kept, until the program has
 * other files mapped, which is looked for once in a while (now_ms: any clock that goes on) */
typedef struct Callers Callers;
Callers *Callers_Make(Arena *arena, Proc *p);
u32 Callers_Of(Callers *c, CallSeen const *seen, u64 now_ms, u64 *out, u32 cap, b32 *cut);
void Callers_Release(Callers *c);
