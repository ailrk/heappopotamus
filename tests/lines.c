/* lines LINE LINE_STR DIR [BROKEN]: heap_lines.c by itself. The addresses on stdin (hex, one a line), each
 * with the file and line of the table in LINE (a file's .debug_line; LINE_STR its .debug_line_str) as
 * addr2line says them. With BROKEN, that many times the table with some bytes changed or its end cut off, and
 * nothing said: it is only not to crash, nor to go on for ever */
#include "heap_lines.h"
#include "os.h"

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int main(int argc, char **argv) {
    if (argc < 4)
        return 2;
    Arena *arena = ArenaAlloc(GB(1));
    LineSections s = { OS_FileRead(arena, Str8C(argv[1])), OS_FileRead(arena, Str8C(argv[2])) };
    String8 dir = Str8C(argv[3]), path;
    u32 line;

    /* an instruction so long that its end comes round to its own beginning: read again and again for ever */
    if (argc > 4 && s.line.size > 64) {
        alarm(60);
        u8 *bytes = malloc(s.line.size);
        MemCopy(bytes, s.line.str, s.line.size);
        u32 header_at = GetLE(bytes + 4, 2) >= 5 ? 8 : 6;
        u64 program = header_at + 4 + GetLE(bytes + header_at, 4), after = program + 11, length = program - after;
        bytes[program] = 0;
        for (u32 i = 0; i < 10; i++)
            bytes[program + 1 + i] = (u8)((length >> (7 * i) & 0x7f) | (i < 9 ? 0x80 : 0));
        LineSections round = { Str8(bytes, s.line.size), s.line_str };
        if (Lines_At(&round, 0, dir, 1, arena, &path, &line))
            printf("a line from a broken table\n");
        free(bytes);
        alarm(0);
    }

    u64 seed = 1;
    for (int turn = 0; argc > 4 && turn < atoi(argv[4]); turn++) {
        ArenaTemp t = ScratchGet(&arena, 1);
        /* a copy with nothing after it, so that a read past its end is seen by the sanitizer */
        usize size = s.line.size;
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        if (turn % 3 == 0)
            size = (seed >> 33) % (size + 1);
        u8 *bytes = malloc(size ? size : 1);
        MemCopy(bytes, s.line.str, size);
        for (u32 i = 0; i < 1 + turn % 5 && size; i++) {
            seed = seed * 6364136223846793005ull + 1442695040888963407ull;
            /* the header mostly: what it says of sizes and counts is what is trusted */
            usize within = turn % 2 ? Min(size, (usize)120) : size;
            bytes[(seed >> 33) % within] = (u8)(seed >> 20);
        }
        LineSections broken = { Str8(bytes, size), s.line_str };
        Lines_At(&broken, 0, dir, seed % 0x4000, t.arena, &path, &line);
        Lines_File(&broken, 0, dir, seed % 5, t.arena);
        u32 count;
        Lines_All(&broken, 0, t.arena, &count);
        Lines_Files(&broken, 0, dir, t.arena, &count);
        free(bytes);
        ScratchRelease(t);
    }

    /* the table read whole says the same */
    u32 rows, files;
    LineStretch const *all = Lines_All(&s, 0, arena, &rows);
    String8 const *names = Lines_Files(&s, 0, dir, arena, &files);
    for (u32 i = 0; i < rows; i++) {
        b32 has = all[i].line && all[i].file < files && names[all[i].file].size;
        b32 one = Lines_At(&s, 0, dir, all[i].low, arena, &path, &line);
        if (one != has || (one && (line != all[i].line || !Str8Match(path, names[all[i].file]))))
            printf("0x%llx is of another line when the table is read whole\n", (unsigned long long)all[i].low);
    }

    char asked[64];
    while (fgets(asked, sizeof(asked), stdin)) {
        if (Lines_At(&s, 0, dir, strtoull(asked, 0, 16), arena, &path, &line))
            printf("%.*s:%u\n", Str8Expand(path), line);
        else
            printf("?\n");
    }
    return 0;
}
