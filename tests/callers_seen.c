/* callers_seen: the walk that finds who made a call a probe has seen (src/heap_callers.c), tried on stacks made here, of functions that keep a
 * frame pointer and of such that don't. Prints what is wrong. Built and run by run.sh */
#include "arch.h"
#include "heap_callers.h"

#include <stdio.h>

enum {
    FROM = 0x7000,
    WORDS = 32
};

/* the functions, by the hundreds of an address; how they are called is Unwind_Frame's answer for all of a function */
enum {
    New = 1,
    Order,
    Loop,
    Main,
    Bare,
    Uses,
    Signal,
    Jit,
    Start,
    Nowhere
};
static CallerRule rules(void *ctx, u64 at) {
    (void)ctx;
    CallerRule const keeps = { { Unwind_Step, b_true, b_true, 16, -8, -16 }, b_true };
    switch (at / 0x100) {
    case New: /* push rbx; call malloc */
        return (CallerRule){ { Unwind_Step, b_false, b_false, 16, -8, 0 }, b_true };
    case Bare: /* sub rsp, 40; call */
        return (CallerRule){ { Unwind_Step, b_false, b_false, 48, -8, 0 }, b_true };
    case Uses: /* push rbp, which it uses for a number; push rbx; call */
        return (CallerRule){ { Unwind_Step, b_false, b_true, 24, -8, -16 }, b_true };
    case Order:
    case Loop:
    case Main:
        return keeps;
    case Signal:
        return (CallerRule){ { .kind = Unwind_Unclear }, b_true };
    case Jit:
        return (CallerRule){ { 0 }, b_true };
    case Start:
        return (CallerRule){ { .kind = Unwind_Ends }, b_true };
    default:
        return (CallerRule){ { 0 }, b_false };
    }
}

static u32 g_wrong;
/* kernel, words and want end with 0 (a word that is 0 is written 1) */
static void tried(char const *what, u64 const *kernel, u64 fp, u64 const *words, u64 const *want, b32 cut_wanted) {
    u64 stack[WORDS] = { 0 }, out[TAP_FRAMES];
    CallSeen s = { .kernel = kernel, .sp = FROM + 8, .fp = fp, .words = stack, .low = FROM };
    while (kernel[s.count])
        s.count++;
    for (; words[s.word_count]; s.word_count++)
        stack[s.word_count] = words[s.word_count];
    b32 cut;
    u32 n = Callers_Walk(&s, rules, 0, out, TAP_FRAMES, &cut), wanted = 0;
    b32 same = cut == cut_wanted;
    for (; want[wanted]; wanted++)
        same = same && wanted < n && out[wanted] == want[wanted];
    if (same && n == wanted)
        return;
    g_wrong++;
    printf("%s: cut %u, wanted %u:", what, cut, cut_wanted);
    for (u32 i = 0; i < n; i++)
        printf(" %llx", (unsigned long long)out[i]);
    printf("; ");
}
#define LIST(...) ((u64 const[]){ __VA_ARGS__, 0 })
#define AT(f)     ((u64)(f) * 0x100 + 0x10)
#define S(i)      ((u64)FROM + 8 * (i)) /* the address of word i */

int main(void) {
    if (Arch_Here()->link_step) /* (these are stacks as x86-64 has them) */
        return 0;
    /* malloc <- New <- Order <- Loop <- Main <- Start: the kernel hasn't got Order, as New keeps no frame pointer */
    tried("a function that keeps none, and who called it", LIST(AT(New), AT(Loop), AT(Main), AT(Start)), S(4),
          LIST(AT(New), 1, AT(Order), 1, S(8), AT(Loop)), LIST(AT(New), AT(Order), AT(Loop), AT(Main), AT(Start)),
          b_false);
    tried("all keep one", LIST(AT(Order), AT(Loop), AT(Main), AT(Start)), S(4),
          LIST(AT(Order), 1, 1, 1, S(8), AT(Loop)), LIST(AT(Order), AT(Loop), AT(Main), AT(Start)), b_false);
    tried("one farther out keeps none, and the words reach it", LIST(AT(Order), AT(Bare), AT(Main), AT(Start)), S(2),
          LIST(AT(Order), 1, S(12), AT(Bare), 1, 1, 1, 1, 1, AT(Loop), 1, 1, S(20), AT(Main)),
          LIST(AT(Order), AT(Bare), AT(Loop), AT(Main), AT(Start)), b_false);
    tried("and they don't: it ends there", LIST(AT(Order), AT(Bare), AT(Main), AT(Start)), S(2),
          LIST(AT(Order), 1, S(12), AT(Bare), 1, 1), LIST(AT(Order), AT(Bare)), b_true);
    /* Uses has the number S(9) in the register, which leads to something that looks like a record */
    tried("a number that looks like a frame pointer", LIST(AT(Uses), AT(Signal), AT(Main)), S(9),
          LIST(AT(Uses), 1, S(12), AT(Loop), 1, 1, 1, 1, 1, S(20), AT(Signal), 1, S(16), AT(Main), 1, 1, 1, AT(Start)),
          LIST(AT(Uses), AT(Loop), AT(Main), AT(Start)), b_false);
    tried("... and the words end before the caller's", LIST(AT(Uses), AT(Signal), AT(Main)), S(9),
          LIST(AT(Uses), 1, S(12), AT(Loop), 1), LIST(AT(Uses), AT(Loop)), b_true);
    tried("code without tables: by the frame pointer, as nobody knows better",
          LIST(AT(Jit), AT(Jit) + 1, AT(Order), AT(Start)), S(2), LIST(AT(Jit), 1, S(6), AT(Jit) + 1),
          LIST(AT(Jit), AT(Jit) + 1, AT(Order), AT(Start)), b_false);
    tried("a signal's frame ends it", LIST(AT(Order), AT(Signal), AT(Main)), S(2), LIST(AT(Order), 1, S(6), AT(Signal)),
          LIST(AT(Order), AT(Signal)), b_true);
    tried("an address without code isn't a caller", LIST(AT(Jit), AT(Nowhere), AT(Main)), S(2),
          LIST(AT(Jit), 1, S(6), AT(Nowhere)), LIST(AT(Jit)), b_true);
    tried("the kernel's list and the words don't agree", LIST(AT(Order), AT(Main), AT(Start)), S(2),
          LIST(AT(Order), 1, S(6), AT(Loop)), LIST(AT(Order)), b_true);
    tried("no words at all", LIST(AT(New), AT(Loop), AT(Main)), S(4), LIST(0), LIST(AT(New)), b_true);
    tried("no words, and all keep one", LIST(AT(Order), AT(Loop), AT(Main), AT(Start)), S(4), LIST(0),
          LIST(AT(Order), AT(Loop), AT(Main), AT(Start)), b_false);
    return g_wrong != 0;
}
