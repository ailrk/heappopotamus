/*
 * Runtimes heappopotamus knows from the inside: what a spec's `describe`
 * names. Each may
 *
 *   walk      list the chunks it keeps itself, as they are now (GHC's block
 *             groups, from the block descriptors at the start of each
 *             megablock): read each look, in place of what events said
 *   describe  say what each chunk shown is (a Python object's type, a GHC
 *             block group's generation and the closures in it)
 *   mapping   name a mapping of its own (Go's heap arenas)
 *   fields    say what each field of a page of a chunk is (lopan's cursor)
 *
 * They are in runtimes/, one file each, listed in runtimes/list.c: the rest
 * of heappopotamus knows none by name, only what its Runtime says.
 *
 * All of it is read from the program's memory (process_vm_readv) while it
 * runs: what is read may be half-written, so everything is checked as it
 * goes, and what does not look right is left unsaid.
 */

#define _GNU_SOURCE
#include "heap_rt.h"

/* ---- the runtimes: each in a file of its own (runtimes/), listed in runtimes/list.c ---- */

Runtime const *Runtime_Named(String8 name) {
    for (u32 i = 0; i < g_runtime_count; i++)
        if (Str8Match(Str8C(g_runtimes[i]->name), name))
            return g_runtimes[i];
    return 0;
}

Runtime const *Runtime_NoMalloc(u64 bits) {
    for (u32 id = 1; id < Alloc_Count() && id < 64; id++) {
        Runtime const *rt = bits >> id & 1 ? Runtime_Named(Alloc_Get(id)->describe) : 0;
        if (rt && rt->no_malloc)
            return rt;
    }
    return 0;
}

/* ---- what they share ---- */

u64 Rt_WordAt(u8 const *bytes, u32 got, u32 off) {
    return off + 8 <= got ? GetLE(bytes + off, 8) : 0;
}

/* n bytes at addr, into the arena; 0 if not all there */
u8 *Rt_ReadBytes(Proc *p, Arena *arena, u64 addr, u32 n) {
    u8 *dst = PushArrayNoZero(arena, u8, n + 8);
    u32 got = 0;
    Proc_ReadMany(p, &addr, &dst, &n, &got, 1);
    return got == n ? dst : 0;
}

u64 Rt_ReadWord(Proc *p, u64 addr, b32 *ok) {
    u8 buf[8];
    u8 *dst = buf;
    u32 n = 8, got = 0;
    Proc_ReadMany(p, &addr, &dst, &n, &got, 1);
    *ok = got == 8;
    return got == 8 ? GetLE(buf, 8) : 0;
}

/* a C string at addr, at most max bytes; empty if not readable */
String8 Rt_ReadCStr(Proc *p, Arena *arena, u64 addr, u32 max) {
    u8 *s = PushArray(arena, u8, max + 1);
    u32 got = 0;
    Proc_ReadMany(p, &addr, &s, &max, &got, 1);
    u32 n = 0;
    while (n < got && s[n] && s[n] >= 32 && s[n] < 127)
        n++;
    return n < got && !s[n] ? Str8(s, n) : Str8(0, 0);
}

RtCache Rt_CacheMake(Arena *arena, u32 cap) {
    RtCache c = { PushArray(arena, u64, cap), PushArray(arena, u64, cap), cap, 0 };
    return c;
}

u64 *Rt_CacheSlot(RtCache *c, u64 key, b32 *found) {
    u32 mask = c->cap - 1;
    for (u32 i = (u32)((key * 0x9e3779b97f4a7c15ull) >> 40) & mask;; i = (i + 1) & mask) {
        if (c->keys[i] == key) {
            *found = b_true;
            return &c->vals[i];
        }
        if (!c->keys[i]) {
            *found = b_false;
            if (c->count * 2 >= c->cap)
                return 0; /* full enough: not kept */
            c->keys[i] = key;
            c->count++;
            return &c->vals[i];
        }
    }
}

void Rt_TallyAdd(RtTally *tally, u32 *count, u32 max, String8 name) {
    u32 k = 0;
    while (k < *count && !Str8Match(tally[k].name, name))
        k++;
    if (k == *count && *count < max)
        tally[(*count)++] = (RtTally){ name, 0 };
    if (k < *count)
        tally[k].count++;
}

void Rt_TallySort(RtTally *tally, u32 count) {
    for (u32 a = 1; a < count; a++)
        for (u32 k = a; k > 0 && tally[k].count > tally[k - 1].count; k--) {
            RtTally sw = tally[k];
            tally[k] = tally[k - 1];
            tally[k - 1] = sw;
        }
}
