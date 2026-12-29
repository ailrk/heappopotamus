/* spread [TOY]: the counting of heap_spread.c. First on made-up groups, against a count that looks at each byte's line; then on
 * TOY (toys/spread.c), which says itself what is true of it; and what a million chunks cost. Prints what is wrong. (Built with
 * all of heappopotamus but main.c, as tests/props.c is.) */
#define _GNU_SOURCE
#include "heap_look.h"
#include "heap_memory.h"
#include "heap_spread.h"

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static u32 wrong;
#define EXPECT(what, is, should)                                                                                       \
    do {                                                                                                               \
        u64 a_ = (u64)(is), b_ = (u64)(should);                                                                        \
        if (a_ != b_ && ++wrong < 20)                                                                                  \
            printf("%s: %llu, not %llu\n", what, (unsigned long long)a_, (unsigned long long)b_);                      \
    } while (0)

/* the slow count: a mark for each unit */
internal u64 marked(u8 *marks, u64 n, Chunk const *c, u32 count, u32 const *group, u32 g, u32 unit) {
    u64 found = 0;
    MemZero(marks, n);
    for (u32 i = 0; i < count; i++)
        for (u64 b = 0; group[i] == g && b < c[i].size; b++)
            marks[(c[i].addr + b) / unit] = 1;
    for (u64 i = 0; i < n; i++)
        found += marks[i];
    return found;
}

/* of each group (group[i]: which chunk i is in; NONE: in none) */
#define NONE 0xffffffffu
internal void count_all(Arena *arena, SpreadUnits units, Chunk const *c, u32 n, u32 const *group, u32 groups,
                        Spread *out) {
    SpreadCount *all = PushArray(arena, SpreadCount, groups + 1);
    for (u32 i = 0; i < n; i++)
        if (group[i] < groups)
            Spread_Add(&all[group[i]], units, c[i].addr, c[i].size);
    for (u32 g = 0; g < groups; g++)
        out[g] = Spread_Told(&all[g], units);
}

/* the steps of a walk, as a shape has it (Look.from, Look.via), and how many lead to another page */
internal u64 walk(SpreadUnits units, Chunk const *c, u32 n, u32 const *from, u32 const *via, u64 *far) {
    u64 steps = 0;
    *far = 0;
    for (u32 i = 0; i < n; i++) {
        if (from[i] >= n)
            continue;
        steps++;
        *far += Spread_Far(units, c[from[i]].addr + (via ? via[i] : 0), c[i].addr);
    }
    return steps;
}

internal void made_up(Arena *arena) {
    for (u32 seed = 1; seed <= 400; seed++) {
        ArenaTemp t = ArenaTempBegin(arena);
        srand(seed);
        SpreadUnits units = { 16u << (rand() % 5), 4096u << (rand() % 3) };
        u32 n = (u32)rand() % 60, groups = 1 + (u32)rand() % 4;
        Chunk *c = PushArray(arena, Chunk, n + 1);
        u32 *group = PushArray(arena, u32, n + 1);
        u64 at = (u64)rand() % 300;
        for (u32 i = 0; i < n; i++) {
            c[i].addr = at;
            c[i].size = rand() % 9 ? (u64)rand() % 200 : (u64)rand() % 20000;
            /* one after another, with room between, now and then none; and a run of size 0 */
            at += c[i].size + (rand() % 3 ? (u64)rand() % 100 : rand() % 5 ? 0 : (u64)rand() % 30000);
            group[i] = rand() % 6 ? (u32)rand() % groups : NONE;
        }
        Spread out[4];
        count_all(arena, units, c, n, group, groups, out);
        u64 room = at / 16 + 8;
        u8 *marks = PushArray(arena, u8, room);
        for (u32 g = 0; g < groups; g++) {
            u64 bytes = 0, count = 0;
            for (u32 i = 0; i < n; i++) {
                if (group[i] != g)
                    continue;
                bytes += c[i].size, count++;
            }
            EXPECT("made up: count", out[g].count, count);
            EXPECT("made up: bytes", out[g].bytes, bytes);
            EXPECT("made up: lines", out[g].lines, marked(marks, room, c, n, group, g, units.line));
            EXPECT("made up: no more would do than there are", out[g].lines_least <= out[g].lines, 1);
        }
        /* two stretches, the higher one first: as many as the lower first, but for the line both may be on */
        SpreadCount back = { 0 };
        u32 cut = n / 2;
        for (u32 i = 0; i < n; i++) {
            Chunk const *x = &c[(i + cut) % Max(n, 1u)];
            Spread_Add(&back, units, x->addr, x->size);
        }
        u32 *one = PushArray(arena, u32, n + 1);
        Spread up;
        count_all(arena, units, c, n, one, 1, &up);
        EXPECT("back: lines", back.is.lines - up.lines <= 1, 1);
        EXPECT("back: bytes", back.is.bytes, up.bytes);
        u64 a = (u64)rand(), b = a + (u64)(rand() % 20000) - 10000;
        EXPECT("made up: a step", Spread_Far(units, a, b), a / units.page != b / units.page);
        ArenaTempEnd(t);
    }
}

internal void cost(Arena *arena) {
    enum {
        MANY = 1000000
    };
    Chunk *c = PushArray(arena, Chunk, MANY);
    u32 *group = PushArray(arena, u32, MANY), *from = PushArray(arena, u32, MANY);
    Spread *out = PushArray(arena, Spread, 5000);
    for (u32 i = 0; i < MANY; i++) {
        c[i].addr = 0x7f0000000000ull + (u64)i * 80;
        c[i].size = 56;
        group[i] = (u32)rand() % 5000;
        from[i] = i ? (u32)rand() % i : ~0u;
    }
    SpreadUnits units = Spread_Units();
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    count_all(arena, units, c, MANY, group, 5000, out);
    u64 far, steps = walk(units, c, MANY, from, 0, &far);
    clock_gettime(CLOCK_MONOTONIC, &b);
    printf("a million chunks in 5,000 groups, and as many steps: %.1f ms (lines of %u, pages of %u)\n",
           (f64)(b.tv_sec - a.tv_sec) * 1e3 + (f64)(b.tv_nsec - a.tv_nsec) / 1e6, units.line, units.page);
    EXPECT("cost: steps", steps, MANY - 1);
    EXPECT("cost: far ones", far > MANY / 2, 1);
}

internal void toy(Arena *arena, char const *program) {
    String8 args[] = { Str8C(program) }, error = Str8(0, 0), log = Str8F(arena, "%s.log", program);
    Proc *p = Proc_Start(args, 1, Tap_Path(arena), log, 1u << 18, arena, &error);
    Model *m = p ? Model_Start(p) : 0;
    if (!m) {
        printf("not started: %.*s\n", Str8Expand(error));
        wrong++;
        return;
    }
    nanosleep(&(struct timespec){ 1, 0 }, 0);
    Watch *watch = Watch_Make(p, m);
    Look *look = Look_Take(watch, b_false);
    Memory *memory = Memory_Live(p);
    SpreadUnits units = Spread_Units();
    Spread *out = PushArray(arena, Spread, look->site_count + 1);
    count_all(arena, units, look->chunks, look->count, look->site, look->site_count, out);
    String8 said = OS_FileRead(arena, log);
    u32 lists = 0;
    while (said.size) {
        String8 line = Str8Eat(&said, '\n'), name = Str8Eat(&line, ' ');
        if (Str8Match(name, Str8Lit("ready")))
            break;
        u64 is[2]; /* lines, steps to another page */
        for (u32 i = 0; i < 2; i++)
            is[i] = Str8ToU64(Str8Eat(&line, ' '), 10);
        String8 site = Str8Cat2(arena, name, Str8Lit("_new"));
        for (u32 s = 0; s < look->site_count; s++) {
            if (!Str8Match(look->sites[s].name, site))
                continue;
            lists++;
            printf("%-9.*s %llu chunks on %llu lines, %llu would do; %u.%02u times\n", Str8Expand(name),
                   (unsigned long long)out[s].count, (unsigned long long)out[s].lines,
                   (unsigned long long)out[s].lines_least, Spread_Loose(&out[s]) / 100, Spread_Loose(&out[s]) % 100);
            EXPECT("toy: chunks", out[s].count, 2000);
            EXPECT("toy: lines", out[s].lines, is[0]);
            /* the list as a shape: the steps from each to the next */
            Look *shape = Shape_Look(look, memory, (ShapeFrom){ .site = site });
            u64 far, steps = walk(units, shape->chunks, shape->count, shape->from, shape->via, &far);
            printf("          %llu steps, %llu to another page\n", (unsigned long long)steps, (unsigned long long)far);
            EXPECT("toy: steps", steps, 1999);
            EXPECT("toy: steps to another page", far, is[1]);
            Look_Release(shape);
        }
    }
    EXPECT("toy: lists", lists, 5);
    Look_Release(look);
    Watch_Release(watch);
    Model_Stop(m);
    Proc_Stop(p);
}

int main(int argc, char **argv) {
    Arena *arena = ArenaAlloc(GB(8));
    made_up(arena);
    cost(arena);
    if (argc > 1)
        toy(arena, argv[1]);
    printf(wrong ? "%u WRONG\n" : "all right\n", wrong);
    return wrong != 0;
}
