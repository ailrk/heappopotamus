/*
 * asked NAME MS ASK... -- PROGRAM [ARGS...]: what a runtime (NAME, as a spec's `describe` has it) answers of a program's heap
 * by type, without the map: for the tests of a runtime, and for whoever writes one. The program is started, and asked about MS
 * milliseconds later. Each ASK, in turn, after a look and a count by type:
 *
 *   types                  every type there is some of: KEY  COUNT  BYTES  WHOSE  (and KEY -> KEY  COUNT, each link)
 *   values KEY SKIP MOST   objects of a type, with their fields
 *   again KEY              the first object of a type, asked for once more by its address and its mark: is it the same?
 *   held KEY NTH           what holds the NTH object of a type (from 0)
 *   wait MS                nothing is asked for so long
 */
#define _GNU_SOURCE
#include "heap.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

internal void object_print(HeapObject const *o, char const *before) {
    printf("%s%.*s  %u B  %.*s\n", before, Str8Expand(o->key), o->size, Str8Expand(o->says));
    for (u32 i = 0; i < o->field_count; i++) {
        ObjectField const *f = &o->fields[i];
        printf("%s  %.*s = %.*s%s%.*s\n", before, Str8Expand(f->name), Str8Expand(f->says), f->to ? "  -> " : "",
               Str8Expand(f->to_key));
    }
}

int main(int argc, char **argv) {
    Arena *arena = ArenaAlloc(GB(8));
    String8 error = { 0 };
    int end = 3;
    while (end < argc && strcmp(argv[end], "--"))
        end++;
    if (end + 1 >= argc)
        return printf("asked NAME MS ASK... -- PROGRAM [ARGS...]\n"), 2;
    u32 pargc = (u32)(argc - end - 1);
    String8 *pargv = PushArray(arena, String8, pargc + 1);
    for (u32 i = 0; i < pargc; i++)
        pargv[i] = Str8C(argv[end + 1 + i]);
    Proc *p = Proc_Start(pargv, pargc, Str8(0, 0), Str8(0, 0), 1u << 18, arena, &error);
    if (!p || !Proc_Continue(p, &error)) /* (without a tap it waits before its exec) */
        return printf("asked: %.*s\n", Str8Expand(error)), 1;
    usleep((useconds_t)atoi(argv[2]) * 1000);
    Runtime const *rt = 0;
    u32 allocator = 0;
    for (u32 id = 0; id < Alloc_Count() && !rt; id++)
        if (Str8Match(Alloc_Get(id)->describe, Str8C(argv[1])))
            rt = Runtime_Of(id), allocator = id;
    if (!rt || !rt->types)
        return printf("asked: no runtime %s that answers by type\n", argv[1]), 1;
    arena = ScratchGet(0, 0)
                .arena; /* as the map asks: an answer must stand though the runtime borrows such arenas itself */
    for (int a = 3; a < end; a++) {
        if (!strcmp(argv[a], "wait") && a + 1 < end) {
            usleep((useconds_t)atoi(argv[++a]) * 1000);
            continue;
        }
        u32 n = 0;
        Chunk *chunks = rt->walk ? rt->walk(p, Proc_Maps(p, arena), allocator, arena, &n) : 0;
        HeapTypes t;
        if (!rt->types(p, chunks, n, arena, &t)) {
            printf("asked: it can't say (%u chunks)\n", n);
            continue;
        }
        String8 key = a + 1 < end ? Str8C(argv[a + 1]) : Str8(0, 0);
        if (!strcmp(argv[a], "types")) {
            for (u32 i = 0; i < t.count; i++)
                if (t.types[i].count || t.types[i].bytes)
                    printf("type\t%.*s\t%llu\t%llu\t%u\n", Str8Expand(t.types[i].key),
                           (unsigned long long)t.types[i].count, (unsigned long long)t.types[i].bytes,
                           t.types[i].whose);
            for (u32 i = 0; i < t.link_count; i++)
                printf("link\t%.*s\t%.*s\t%llu\n", Str8Expand(t.types[t.links[i].from].key),
                       Str8Expand(t.types[t.links[i].to].key), (unsigned long long)t.links[i].count);
            for (u32 i = 0; i < t.room_count; i++)
                printf("room\t%.*s\t%llu\t%.*s\n", Str8Expand(t.rooms[i].name), (unsigned long long)t.rooms[i].bytes,
                       Str8Expand(t.rooms[i].note));
            printf("unread\t%llu\nend\n", (unsigned long long)t.unread);
        } else if (!strcmp(argv[a], "values") && a + 3 < end) {
            u32 most = (u32)atoi(argv[a + 3]);
            HeapObject *out = PushArray(arena, HeapObject, most + 1);
            u32 got = rt->values(p, chunks, n, arena, key, strtoull(argv[a + 2], 0, 10), most, out);
            printf("%u of them\n", got);
            for (u32 i = 0; i < got; i++)
                object_print(&out[i], "");
            a += 3;
        } else if (!strcmp(argv[a], "again") && a + 1 < end) {
            HeapObject one, two;
            b32 had = rt->values(p, chunks, n, arena, key, 0, 1, &one) == 1;
            b32 same = had && rt->value_at(p, chunks, n, arena, key, one.addr, one.mark, one.when, &two) &&
                       two.addr == one.addr && Str8Match(one.says, two.says);
            b32 moved = had && rt->value_at(p, chunks, n, arena, key, one.addr + 8, one.mark, one.when + 2, &two) &&
                        two.mark == one.mark;
            b32 other = had && rt->value_at(p, chunks, n, arena, key, one.addr, one.mark ^ 0x10, one.when + 2, &two);
            printf("again\t%s\t%s\t%s\n", same ? "same" : "not the same",
                   moved ? "found elsewhere" : "not found elsewhere",
                   other ? "another given for it" : "no other given for it");
            a += 1;
        } else if (!strcmp(argv[a], "held") && a + 2 < end) {
            HeapObject one, by[16];
            ObjectField of[16];
            MemZero(of, sizeof(of));
            if (rt->values(p, chunks, n, arena, key, strtoull(argv[a + 2], 0, 10), 1, &one) != 1) {
                printf("held: there is none\n");
            } else {
                object_print(&one, "");
                u32 count = rt->held_by(p, chunks, n, arena, one.addr, 16, by, of);
                printf("held by %u\n", count);
                for (u32 i = 0; i < Min(count, 16u); i++) {
                    object_print(&by[i], "  ");
                    if (of[i].name.size)
                        printf("    by its %.*s\n", Str8Expand(of[i].name));
                }
            }
            a += 2;
        }
    }
    Proc_Stop(p);
    return 0;
}
