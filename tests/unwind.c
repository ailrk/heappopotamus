/* unwind EH_FRAME ADDRESS REGISTER [BROKEN]: heap_unwind.c by itself. The addresses on stdin (hex, one a line), each
 * with where the register is saved there, from the canonical frame address, or `-`: as readelf says it; REGISTER
 * `canonical`: from which register that address is found, and how far above it, `7+16`. With
 * BROKEN, that many times the section with some bytes changed or its end cut off, and nothing said: it is only not
 * to crash, nor to go on for ever. With a register, the words that the tables lead to in a stack are read, too */
#include "heap_unwind.h"
#include "os.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

/* Where the tables say that the return address and the caller's frame pointer are, in a stack of which only `len` bytes from the
 * stack pointer on were read: a read beside them is seen by the sanitizer */
static u64 words(UnwindTables const *t, u64 pc, u32 sp_reg, u32 fp_reg) {
    static u32 const lens[] = { 0, 7, 8, 16, 24 };
    u64 const low = 0x7fff0000;
    u64 sum = 0;
    for (u32 i = 0; i < ArrayCount(lens); i++) {
        u8 *stack = malloc(lens[i] ? lens[i] : 1);
        for (u32 k = 0; k < lens[i]; k++)
            stack[k] = 1;
        i64 above, off;
        u32 reg;
        u64 word;
        if (Unwind_Canonical(t, pc, &reg, &above) && reg == sp_reg) {
            if (Unwind_Returns(t, pc, &off) && Unwind_Word(stack, lens[i], low, low + (u64)above + (u64)off, &word))
                sum += word;
            if (Unwind_Saved(t, pc, fp_reg, &off) &&
                Unwind_Word(stack, lens[i], low, low + (u64)above + (u64)off, &word))
                sum += word;
        }
        free(stack);
    }
    return sum;
}

#ifdef __aarch64__
/* The sanitizer keeps the stack of each call that returned for a while, to see who still uses it. On arm64 (gcc 13's, seen on
 * Ubuntu 24.04) that makes the broken tables take minutes, not seconds; heap_unwind.c gives nobody a place on its stack */
char const *__asan_default_options(void);
char const *__asan_default_options(void) {
    return "detect_stack_use_after_return=0";
}
#endif

/* where it is with the broken ones: said if its clock ends it */
static struct {
    int volatile turn;
    char const *volatile step;
    u32 volatile at, of;
    u64 volatile size, begun_ms, turn_ms, longest_ms;
} g_is;

static void says(char const *step, u32 of) {
    g_is.at = 0;
    g_is.of = of;
    g_is.step = step;
}

static void on_clock(int sig) {
    char line[256];
    u64 now = OS_NowMs();
    int n = snprintf(line, sizeof(line),
                     "the clock: broken %d (%llu bytes), %s, %u of %u, since %llu ms; all before %llu ms, longest %llu",
                     g_is.turn, (unsigned long long)g_is.size, g_is.step, g_is.at, g_is.of,
                     (unsigned long long)(now - g_is.turn_ms), (unsigned long long)(g_is.turn_ms - g_is.begun_ms),
                     (unsigned long long)g_is.longest_ms);
    if (write(2, line, (size_t)n) < 0)
        _exit(1);
    _exit(128 + sig);
}

int main(int argc, char **argv) {
    if (argc < 4)
        return 2;
    Arena *arena = ArenaAlloc(GB(1));
    String8 section = OS_FileRead(arena, Str8C(argv[1]));
    u64 address = strtoull(argv[2], 0, 16);
    b32 canonical = Str8Match(Str8C(argv[3]), Str8Lit("canonical"));
    u32 reg = (u32)atoi(argv[3]), from, sp_reg = reg == 29 ? 31 : 7;
    UnwindTables t = Unwind_Read(arena, section, address);
    i64 offset;

    u64 seed = 1;
    says("begins", 0);
    g_is.begun_ms = g_is.turn_ms = OS_NowMs();
    signal(SIGALRM, on_clock);
    alarm(60);
    for (int turn = 0; argc > 4 && turn < atoi(argv[4]); turn++) {
        u64 now = OS_NowMs();
        g_is.longest_ms = Max(g_is.longest_ms, now - g_is.turn_ms);
        g_is.turn_ms = now;
        g_is.turn = turn;
        says("copied", 0);
        ArenaTemp temp = ScratchGet(&arena, 1);
        usize size = section.size;
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        if (turn % 3 == 0)
            size = (seed >> 33) % (size + 1);
        /* a copy with nothing after it, so that a read past its end is seen by the sanitizer */
        g_is.size = size;
        u8 *bytes = malloc(size ? size : 1);
        MemCopy(bytes, section.str, size);
        for (u32 i = 0; i < 1 + turn % 20 && size; i++) {
            seed = seed * 6364136223846793005ull + 1442695040888963407ull;
            bytes[(seed >> 33) % size] = (u8)(seed >> 20);
        }
        says("read", 0);
        UnwindTables broken = Unwind_Read(temp.arena, Str8(bytes, size), address);
        says("saved", broken.count);
        for (u32 i = 0; i < broken.count; g_is.at = ++i)
            Unwind_Saved(&broken, broken.ranges[i].to - 1, reg, &offset);
        says("canonical", broken.count);
        for (u32 i = 0; i < broken.count; g_is.at = ++i)
            Unwind_Canonical(&broken, broken.ranges[i].to - 1, &from, &offset);
        says("words", broken.count);
        for (u32 i = 0; !canonical && i < broken.count; g_is.at = ++i)
            words(&broken, broken.ranges[i].to - 1, sp_reg, reg);
        says("let go", 0);
        free(bytes);
        ScratchRelease(temp);
    }
    alarm(0);

    char asked[64];
    while (fgets(asked, sizeof(asked), stdin)) {
        if (!canonical)
            words(&t, strtoull(asked, 0, 16), sp_reg, reg);
        if (canonical && Unwind_Canonical(&t, strtoull(asked, 0, 16), &from, &offset))
            printf("%u%+lld\n", from, (long long)offset);
        else if (!canonical && Unwind_Saved(&t, strtoull(asked, 0, 16), reg, &offset))
            printf("%lld\n", (long long)offset);
        else
            printf("-\n");
    }
    return 0;
}
