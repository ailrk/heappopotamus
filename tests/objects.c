/* objects RUNTIME LOG KEY MAX PROGRAM [ARGS...]: single objects of a runtime's heap, as it answers for them: the first MAX of the
 * type KEY with their fields, what holds the first, and then, some collections later, each once more. Lines: `object NUMBER
 * WHEN SIZE SAYS`, `field NAME OFF LEN SAYS KEY`, `held KEY NAME SAYS`, `again SAYS` or `gone`. (Built with all of heappopotamus but main.c, as
 * tests/props.c is.) */
#define _GNU_SOURCE
#include "heap_look.h"

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

internal void rest_ms(u32 ms) {
    nanosleep(&(struct timespec){ ms / 1000, ms % 1000 * 1000000 }, 0);
}

int main(int argc, char **argv) {
    if (argc < 6)
        return 2;
    Arena *arena = ArenaAlloc(GB(8));
    String8 args[16], error = Str8(0, 0), key = Str8C(argv[3]);
    u32 nargs = 0, max = (u32)Str8ToU64(Str8C(argv[4]), 10);
    for (i32 i = 5; i < argc && nargs < ArrayCount(args); i++)
        args[nargs++] = Str8C(argv[i]);
    Proc *p = Proc_Start(args, nargs, Str8(0, 0), Str8C(argv[2]), 0, arena, &error);
    if (!p || !Proc_Continue(p, &error)) {
        printf("not started: %.*s\n", Str8Expand(error));
        return 1;
    }
    char const *after = getenv("OBJECTS_AFTER"); /* ms */
    rest_ms(after ? (u32)Str8ToU64(Str8C(after), 10) : 2500);
    Runtime const *rt = 0;
    for (u32 id = 1; id < Alloc_Count() && !rt; id++)
        if (Str8Match(Alloc_Get(id)->describe, Str8C(argv[1])))
            rt = Runtime_Of(id);
    if (!rt || !rt->values) {
        printf("no such runtime, or it doesn't say\n");
        return 1;
    }
    u32 n = 0;
    Chunk *chunks = rt->walk ? rt->walk(p, Proc_Maps(p, arena), 1, arena, &n) : 0;
    HeapObject *x = PushArray(arena, HeapObject, max);
    for (u32 i = 0; i < 24 && rt->types; i++) {
        HeapTypes all = { 0 };
        u64 begun = OS_NowMs();
        b32 said = rt->types(p, chunks, n, arena, &all);
        printf("types\t%s\t%u\t%llu ms\n",
               said             ? "said"
               : all.never.size ? "never"
                                : "not now",
               said ? all.count : all.working, (unsigned long long)(OS_NowMs() - begun));
    }
    u64 t0 = OS_NowMs();
    u32 count = rt->values(p, chunks, n, arena, key, 0, max, x);
    printf("%u objects, %llu ms\n", count, (unsigned long long)(OS_NowMs() - t0));
    for (u32 i = 0; i < count; i++) {
        printf("object\t%u\t%llu\t%u\t%.*s\n", i, (unsigned long long)x[i].when, x[i].size, Str8Expand(x[i].says));
        for (u32 k = 0; k < x[i].field_count; k++) {
            ObjectField const *f = &x[i].fields[k];
            printf("field\t%.*s\t%u\t%u\t%.*s\t%.*s\n", Str8Expand(f->name), f->off, f->len, Str8Expand(f->says),
                   Str8Expand(f->to_key));
        }
    }
    if (count && rt->value_whole) {
        /* the first object's first value of which only the beginning is said */
        for (u32 k = 0; k < x[0].field_count; k++) {
            if (!x[0].fields[k].full)
                continue;
            u64 all = 0;
            String8 whole = rt->value_whole(p, chunks, n, arena, key, x[0].addr, x[0].mark, x[0].when, k, 100000, &all);
            printf("whole\t%.*s\t%llu\t%llu\t%.*s\n", Str8Expand(x[0].fields[k].name),
                   (unsigned long long)x[0].fields[k].full, (unsigned long long)all, Str8Expand(Str8Suffix(whole, 20)));
            break;
        }
    }
    if (count && rt->held_by) {
        HeapObject by[8];
        ObjectField of[8];
        u32 all = rt->held_by(p, chunks, n, arena, x[0].addr, 8, by, of);
        printf("holders\t%u\n", all);
        for (u32 i = 0; i < all && i < 8; i++)
            printf("held\t%.*s\t%.*s\t%.*s\n", Str8Expand(by[i].key), Str8Expand(of[i].name), Str8Expand(by[i].says));
    }
    rest_ms(1500);
    /* who holds the first now, by the address it had: at work the collector has been there since */
    if (count && rt->held_by) {
        HeapObject by[8];
        ObjectField of[8];
        u32 all = rt->held_by(p, chunks, n, arena, x[0].addr, 8, by, of);
        for (u32 i = 0; i < all && i < 8; i++)
            printf("later\t%.*s\t%.*s\t%.*s\n", Str8Expand(by[i].key), Str8Expand(of[i].name), Str8Expand(by[i].says));
    }
    for (u32 i = 0; i < count && rt->value_at; i++) {
        HeapObject now;
        if (rt->value_at(p, chunks, n, arena, key, x[i].addr, x[i].mark, x[i].when, &now))
            printf("again\t%u\t%llu\t%s\t%.*s\n", i, (unsigned long long)now.when,
                   now.addr == x[i].addr ? "there" : "moved", Str8Expand(now.says));
        else
            printf("gone\t%u\n", i);
    }
    Proc_Stop(p);
    return 0;
}
