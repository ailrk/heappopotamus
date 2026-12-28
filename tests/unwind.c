/* unwind EH_FRAME ADDRESS REGISTER [BROKEN]: heap_unwind.c by itself. The addresses on stdin (hex, one a line), each
 * with where the register is saved there, from the canonical frame address, or `-`: as readelf says it; REGISTER
 * `canonical`: from which register that address is found, and how far above it, `7+16`. With
 * BROKEN, that many times the section with some bytes changed or its end cut off, and nothing said: it is only not
 * to crash, nor to go on for ever */
#include "heap_unwind.h"
#include "os.h"

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int main(int argc, char **argv) {
    if (argc < 4)
        return 2;
    Arena *arena = ArenaAlloc(GB(1));
    String8 section = OS_FileRead(arena, Str8C(argv[1]));
    u64 address = strtoull(argv[2], 0, 16);
    b32 canonical = Str8Match(Str8C(argv[3]), Str8Lit("canonical"));
    u32 reg = (u32)atoi(argv[3]), from;
    UnwindTables t = Unwind_Read(arena, section, address);
    i64 offset;

    u64 seed = 1;
    alarm(60);
    for (int turn = 0; argc > 4 && turn < atoi(argv[4]); turn++) {
        ArenaTemp temp = ScratchGet(&arena, 1);
        usize size = section.size;
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        if (turn % 3 == 0)
            size = (seed >> 33) % (size + 1);
        /* a copy with nothing after it, so that a read past its end is seen by the sanitizer */
        u8 *bytes = malloc(size ? size : 1);
        MemCopy(bytes, section.str, size);
        for (u32 i = 0; i < 1 + turn % 20 && size; i++) {
            seed = seed * 6364136223846793005ull + 1442695040888963407ull;
            bytes[(seed >> 33) % size] = (u8)(seed >> 20);
        }
        UnwindTables broken = Unwind_Read(temp.arena, Str8(bytes, size), address);
        for (u32 i = 0; i < broken.count; i++)
            Unwind_Saved(&broken, broken.ranges[i].to - 1, reg, &offset);
        for (u32 i = 0; i < broken.count; i++)
            Unwind_Canonical(&broken, broken.ranges[i].to - 1, &from, &offset);
        free(bytes);
        ScratchRelease(temp);
    }
    alarm(0);

    char asked[64];
    while (fgets(asked, sizeof(asked), stdin)) {
        if (canonical && Unwind_Canonical(&t, strtoull(asked, 0, 16), &from, &offset))
            printf("%u%+lld\n", from, (long long)offset);
        else if (!canonical && Unwind_Saved(&t, strtoull(asked, 0, 16), reg, &offset))
            printf("%lld\n", (long long)offset);
        else
            printf("-\n");
    }
    return 0;
}
