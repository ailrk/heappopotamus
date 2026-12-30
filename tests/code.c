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

/* every so-many-th stretch of a file, against what is said of its first and its last address alone */
typedef struct {
    Look *look;
    Proc *p;
    u64 lo, hi, first; /* where it is mapped, and the file's own address there */
    u32 every, count, asked, wrong;
    u64 last;
} Stretch;

internal void stretch_tried(void *ctx, u64 low, u64 high, CodePlace const *places, u32 count) {
    Stretch *s = ctx;
    s->wrong += low >= high || low < s->last; /* by address, none over another */
    s->last = high;
    if (s->count++ % s->every || low < s->first || high > s->first + (s->hi - s->lo))
        return;
    for (u32 way = 0; way < 2; way++) {
        u64 pc = (way ? high - 1 : low) - s->first + s->lo;
        CodePlace const *is;
        ArenaTemp t = ScratchGet(0, 0);
        u32 n = Dwarf_Places(s->p, s->look->maps, pc, t.arena, &is);
        b32 same = n == count;
        for (u32 i = 0; i < n && same; i++)
            same = is[i].line == places[i].line && Str8Match(is[i].file, places[i].file) &&
                   Str8Match(is[i].name, places[i].name) && is[i].own == places[i].own &&
                   is[i].wraps == places[i].wraps && is[i].hands_on == places[i].hands_on;
        s->asked++;
        if (!same && s->wrong++ < 5)
            fprintf(stderr, "stretch: %llx: %u places, and alone %u (%s:%u)\n", (unsigned long long)pc, count, n,
                    n ? (char *)Str8F(t.arena, "%.*s%c", Str8Expand(is[0].file), 0).str : "", n ? is[0].line : 0);
        ScratchRelease(t);
    }
}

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
    /* the same as numbers, which a halt goes by: every stretch is what its addresses are, and each stack comes to the same */
    for (u32 i = 0; i < look->maps.count; i++) {
        Mapping const *map = &look->maps.maps[i];
        String8 path;
        Stretch s = { .look = look, .p = p, .lo = map->lo, .hi = map->hi };
        if (!map->inode || !map->executable || !Proc_FileAddress(p, look->maps, map->lo, &path, &s.first))
            continue;
        double at = ms_now();
        CodeRanges own = Code_OwnRanges(p, look->maps, path, arena);
        double took = ms_now() - at;
        Stretch all_of = s;
        all_of.every = ~0u;
        Dwarf_Stretches(p, look->maps, path, 0, stretch_tried, &all_of);
        s.every = all_of.count > 5000 ? 97 : 1;
        Dwarf_Stretches(p, look->maps, path, 0, stretch_tried, &s);
        if (s.count)
            fprintf(stderr, "ranges: %.*s: %u stretches, %u addresses asked, %u wrong; %u ranges, %.1f ms\n",
                    Str8Expand(Str8PathBase(path)), s.count, s.asked, s.wrong, own.count, took);
    }
    {
        double at = ms_now(), lines_ms = 0, lines_worst = 0, step_ms = 0;
        CodeRanges own = Code_OwnRanges(p, look->maps, Str8(0, 0), arena);
        double own_ms = ms_now() - at;
        u32 tried = 0, other_way = 0, steps = 0, asks = 0;
        for (u32 i = 0; i < at_count; i += Max(at_count / 60, 1u))
            for (u32 named = 0; named < 2; named++) {
                CodePlace const *is = &all[i].is;
                CodeLines ask = { is->file, is->line, is->line, named ? is->name : Str8(0, 0) };
                ArenaTemp t = ScratchGet(&arena, 1);
                CodeFrom found;
                CodeKnown known;
                b32 moved;
                Code_From(look, p, &ask, t.arena, &found);
                at = ms_now();
                CodeRanges lines = Code_LineRanges(p, look->maps, Str8(0, 0), &ask, t.arena, &known, &moved);
                double took = ms_now() - at;
                lines_ms += took;
                asks++;
                lines_worst = Max(lines_worst, took);
                at = ms_now();
                for (u32 s = 0; s < stacks; s++) {
                    if (!live[s])
                        continue;
                    Stack stack = Model_Stack(m, s);
                    b32 other = b_false;
                    CodeStep step = CodeStep_Further;
                    for (u32 f = 0; f < stack.nframes && step == CodeStep_Further; f++, steps++)
                        step = Code_Step(&own, &lines, stack.frames[f] - 1, &other);
                    tried++;
                    if ((step == CodeStep_On) != (found.by[s] == CodeBy_Here) && other_way++ < 5)
                        fprintf(stderr, "step: %.*s:%u %s, stack %u: %u and %u\n", Str8Expand(is->file), is->line,
                                named ? "named" : "", s, step, found.by[s]);
                }
                step_ms += ms_now() - at;
                ScratchRelease(t);
            }
        fprintf(
            stderr,
            "steps: %u stacks tried, %u wrong; own code %u ranges, %.1f ms again; lines %.1f ms each, at most %.1f; "
            "%.0f ns a step\n",
            tried, other_way, own.count, own_ms, asks ? lines_ms / asks : 0, lines_worst,
            steps ? step_ms * 1e6 / steps : 0);
        printf("ranges\t%u\t%u\n", tried, other_way);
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
