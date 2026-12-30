/* code MS PROGRAM [ARGS]: where a program's chunks come from in its source (heap_code.c), as the debug info has it. Starts the
 * program under the tap, waits MS, and prints, tab-separated:
 *   stack ID CHUNKS BYTES SITE                    each stack with live chunks
 *   frame ID N FILE ADDR SYMBOL                   its frames, the innermost first; ADDR in FILE's own numbers, in the call
 *   at ID N PATH LINE NAME FLAGS                  the functions of that frame, those put into others first; FLAGS: o own, w wraps
 *   of ID PATH LINE NAME                          what is said of the stack's chunks (Code_Of)
 *   file PATH                                     the files that places may name
 * And the other way round: of every place, whether the stacks that have it are those that Code_From finds (stderr: `back:`) */
#define _GNU_SOURCE
#include "heap_code.h"
#include "os.h"

#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

internal double ms_now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

typedef struct {
    u32 stack;
    CodePlace is;
} At;

int main(int argc, char **argv) {
    if (argc < 3)
        return 2;
    Arena *arena = ArenaAlloc(GB(16));
    String8 error = { 0 };
    u32 pargc = (u32)(argc - 2);
    String8 *pargv = PushArray(arena, String8, pargc + 1);
    for (u32 i = 0; i < pargc; i++)
        pargv[i] = Str8C(argv[2 + i]);
    Proc *p = Proc_Start(pargv, pargc, Tap_Path(arena), Str8(0, 0), 1u << 18, arena, &error);
    if (!p)
        return fprintf(stderr, "code: %.*s\n", Str8Expand(error)), 1;
    Model *m = Model_Start(p);
    usleep((useconds_t)atoi(argv[1]) * 1000);
    Look *look = Look_Take(Watch_Make(p, m), b_false);

    u32 stacks = 0, at_count = 0;
    for (u32 i = 0; i < look->count; i++)
        stacks = Max(stacks, look->chunks[i].stack + 1);
    u32 *chunks = PushArray(arena, u32, look->count + 1), n;
    At *all = PushArray(arena, At, 1 << 20);
    u8 *live = PushArray(arena, u8, stacks + 1);
    double first = 0, again = 0, worst = 0;
    for (u32 s = 0; s < stacks; s++) {
        u64 bytes = 0;
        n = 0;
        for (u32 i = 0; i < look->count; i++)
            if (look->chunks[i].stack == s && !look->chunks[i].allocator) {
                chunks[n++] = i;
                bytes += look->chunks[i].size;
            }
        if (!n)
            continue;
        live[s] = 1;
        ArenaTemp t = ScratchGet(&arena, 1);
        printf("stack\t%u\t%u\t%llu\t%.*s\n", s, n, (unsigned long long)bytes,
               Str8Expand(look->sites[look->site[chunks[0]]].name));
        CodePlace *of;
        double from = ms_now();
        u32 count = Code_Of(look, p, chunks, n, t.arena, &of);
        double took = ms_now() - from;
        first += took;
        worst = Max(worst, took);
        from = ms_now();
        Code_Of(look, p, chunks, n, t.arena, &of);
        again += ms_now() - from;
        Stack stack = Model_Stack(m, s);
        for (u32 i = 0; i < stack.nframes; i++) {
            String8 file = { 0 };
            u64 vaddr = 0;
            Proc_FileAddress(p, look->maps, stack.frames[i] - 1, &file, &vaddr);
            Symbol sym = Proc_Symbol(p, look->maps, stack.frames[i], t.arena);
            printf("frame\t%u\t%u\t%.*s\t%llx\t%.*s\n", s, i, Str8Expand(file), (unsigned long long)vaddr,
                   Str8Expand(sym.name));
            CodePlace const *places;
            u32 deep = Dwarf_Places(p, look->maps, stack.frames[i] - 1, t.arena, &places);
            b32 tap = Str8HasPrefix(Str8PathBase(file), Str8Lit("libheappopotamus"));
            for (u32 k = 0; k < deep; k++) {
                CodePlace const *is = &places[k];
                printf("at\t%u\t%u\t%.*s\t%u\t%.*s\t%s%s\n", s, i, Str8Expand(is->file), is->line, Str8Expand(is->name),
                       is->own ? "o" : "", is->wraps ? "w" : "");
                if (!tap && at_count < 1 << 20)
                    all[at_count++] = (At){ s, *is };
            }
        }
        for (u32 i = 0; i < count; i++)
            printf("of\t%u\t%.*s\t%u\t%.*s\n", s, Str8Expand(of[i].file), of[i].line, Str8Expand(of[i].name));
        ScratchRelease(t);
    }
    fprintf(stderr, "of: %.1f ms for all stacks the first time (at most %.1f for one), %.1f ms again\n", first, worst,
            again);

    /* back: a sample of the places, each by its line, and by its function's name with a line where it isn't */
    u32 asked = 0, wrong = 0;
    double back = 0, back_worst = 0;
    u8 *has = PushArray(arena, u8, stacks + 1);
    for (u32 i = 0; i < at_count; i += Max(at_count / 300, 1u)) {
        CodePlace const *is = &all[i].is;
        ArenaTemp t = ScratchGet(&arena, 1);
        MemZero(has, stacks);
        for (u32 k = 0; k < at_count; k++)
            if (all[k].is.line == is->line && Str8Match(all[k].is.file, is->file))
                has[all[k].stack] = 1;
        CodeFrom found;
        CodeLines ask = { is->file, is->line, is->line, Str8(0, 0) };
        double from = ms_now();
        Code_From(look, p, &ask, t.arena, &found);
        double took = ms_now() - from;
        back += took;
        back_worst = Max(back_worst, took);
        asked++;
        for (u32 s = 0; s < stacks; s++)
            if (live[s] && has[s] != (s < found.stack_count && found.by[s] != CodeBy_No)) {
                wrong++;
                fprintf(stderr, "back: %.*s:%u and stack %u\n", Str8Expand(is->file), is->line, s);
                break;
            }
        ScratchRelease(t);
    }
    /* and a line that has nothing now, and a file that isn't there */
    CodeFrom none;
    double from = ms_now();
    CodeLines nowhere = { Str8Lit("/no/such/file.c"), 1, 9, Str8(0, 0) };
    Code_From(look, p, &nowhere, arena, &none);
    fprintf(
        stderr, "back: %u places asked, %u wrong; %.2f ms each, at most %.1f; a file that isn't there: %s, %.1f ms\n",
        asked, wrong, asked ? back / asked : 0, back_worst, none.known.file ? "known" : "not known", ms_now() - from);
    u32 files;
    from = ms_now();
    String8 *names = Dwarf_SourceFiles(p, look->maps, arena, &files);
    fprintf(stderr, "files: %u, %.1f ms\n", files, ms_now() - from);
    for (u32 i = 0; i < files; i++)
        printf("file\t%.*s\n", Str8Expand(names[i]));
    /* asked on stdin: PATH LINE0 LINE1 [NAME], what is said of it */
    char line[4096];
    while (!isatty(0) && fgets(line, sizeof(line), stdin)) {
        char path[2048], name[512] = "";
        u32 lo, hi;
        if (sscanf(line, "%2047s %u %u %511s", path, &lo, &hi, name) < 3)
            continue;
        CodeLines ask = { Str8C(path), lo, hi, Str8C(name) };
        CodeFrom found;
        Code_From(look, p, &ask, arena, &found);
        u32 here = 0, through = 0;
        for (u32 s = 0; s < found.stack_count; s++) {
            here += found.by[s] == CodeBy_Here;
            through += found.by[s] == CodeBy_Through;
        }
        printf("asked\t%s\t%u\t%u\t%s\there %u\tthrough %u%s\t%s\n", path, lo, hi, name, here, through,
               found.moved ? "\tmoved" : "",
               found.any          ? "alive"
               : found.known.code ? "nothing alive"
               : found.known.file ? "no code"
                                  : "no such file");
    }
    fflush(stdout);
    Model_Stop(m);
    Proc_Stop(p);
    _exit(0);
}
