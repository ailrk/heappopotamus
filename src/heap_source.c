/*
 * Who can say a program's heap by type: a runtime of its own (Runtime.types and what comes with it), or, for memory of
 * malloc's, its debug info (heap_dwarf_heap.c). The map and its pages ask here and don't know which it is, so that what
 * is made for one is there for the other. See TypeSource in heap_look.h.
 */

#include "heap_look.h"
#include "heap_same.h"

/* the chunks an allocator's runtime answers for, in a look's order */
internal Chunk *chunks_of(Look const *look, u32 allocator, b32 malloc_too, Arena *arena, u32 *count, u32 *site) {
    Chunk *its = PushArrayNoZero(arena, Chunk, look->count + 1);
    u32 n = 0;
    for (u32 i = 0; i < look->count; i++) {
        Chunk const *c = &look->chunks[i];
        if (c->allocator != allocator && (c->allocator || !malloc_too))
            continue;
        if (site)
            site[n] = look->site[i];
        its[n++] = *c;
    }
    *count = n;
    return its;
}

String8 Source_Elsewhere(Look const *look, Arena *arena) {
    if (Look_TypesOf(look, 0))
        return Str8(0, 0);
    u64 mallocs = 0, others = 0, most = 0;
    u64 of[64] = { 0 };
    u32 by = 0;
    for (u32 i = 0; i < look->count; i++) {
        Chunk const *c = &look->chunks[i];
        if (!c->allocator) {
            mallocs += c->size;
        } else if (c->allocator < ArrayCount(of) && !Runtime_Of(c->allocator)) {
            others += c->size;
            of[c->allocator] += c->size;
            if (of[c->allocator] > most) {
                most = of[c->allocator];
                by = c->allocator;
            }
        }
    }
    if (!others || mallocs > others / 100)
        return Str8(0, 0);
    return Str8F(
        arena,
        "its memory is from another allocator (%.*s), and only what the C library's malloc gives out is read by type",
        Str8Expand(Alloc_Get(by)->name));
}

b32 Source_Of(Look const *look, Proc *p, Arena *arena, TypeSource *out) {
    MemZero(out, sizeof(*out));
    if (!look || !p)
        return b_false;
    out->p = p;
    u32 allocator = 0;
    Runtime const *rt = Look_TypesOf(look, &allocator);
    if (rt) {
        out->rt = rt;
        out->allocator = allocator;
        out->language = rt->language ? rt->language : "the runtime";
        out->moves = rt->moves;
        out->malloc_too = rt->also_malloc;
        out->values = rt->values != 0;
        out->value_at = rt->value_at != 0;
        out->held_by = rt->held_by != 0;
        out->places = rt->places != 0;
        out->values_made = rt->values_made != 0;
        out->value_whole = rt->value_whole != 0;
        out->chunks = chunks_of(look, allocator, rt->also_malloc, arena, &out->count, 0);
        return b_true;
    }
    if (!Dwarf_Has(p, look->maps))
        return b_false;
    out->language = "debug info";
    out->values = out->value_at = out->held_by = b_true;
    u32 *site = PushArrayNoZero(arena, u32, look->count + 1);
    out->chunks = chunks_of(look, 0, b_false, arena, &out->count, site);
    out->debug = (DwHeap){ .p = p,
                           .maps = look->maps,
                           .chunks = out->chunks,
                           .count = out->count,
                           .site = site,
                           .sites = look->sites,
                           .site_count = look->site_count,
                           .model = look->model };
    return b_true;
}

b32 Source_Has(Look const *look, Proc *p) {
    return look && p && (Look_TypesOf(look, 0) || Dwarf_Has(p, look->maps));
}

Runtime const *Source_Untyped(Look const *look) {
    return Runtime_Untyped(look->runtimes);
}

b32 Source_Debug(Proc *p, Mappings maps) {
    return Dwarf_Has(p, maps);
}

b32 Source_Types(TypeSource const *s, Arena *arena, HeapTypes *out, struct Spread **tight) {
    if (tight)
        *tight = 0;
    return s->rt ? s->rt->types(s->p, s->chunks, s->count, arena, out) : Dwarf_HeapTypes(&s->debug, arena, out, tight);
}

b32 Source_Anew(TypeSource const *s) {
    return !s->rt && Dwarf_HeapAnew(s->p);
}

u32 Source_Values(TypeSource const *s, Arena *arena, String8 key, u64 skip, u32 max, HeapObject *out) {
    if (!s->values)
        return 0;
    return s->rt ? s->rt->values(s->p, s->chunks, s->count, arena, key, skip, max, out)
                 : Dwarf_HeapValues(&s->debug, arena, key, skip, max, out);
}

u64 Source_Block(TypeSource const *s, HeapObject const *of) {
    b32 before = b_false;
    if (s->rt || !Dwarf_HeapBlock(&s->debug, of->addr, &before))
        return 0;
    return before ? SAME_BEFORE : of->mark | 2;
}

u32 Source_ValuesMade(TypeSource const *s, Arena *arena, String8 key, u64 place, u64 skip, u32 max, HeapObject *out) {
    return s->values_made ? s->rt->values_made(s->p, s->chunks, s->count, arena, key, place, skip, max, out) : 0;
}

b32 Source_ValueAt(TypeSource const *s, Arena *arena, String8 key, u64 addr, u64 mark, u64 when, HeapObject *out) {
    if (!s->value_at)
        return b_false;
    return s->rt ? s->rt->value_at(s->p, s->chunks, s->count, arena, key, addr, mark, when, out)
                 : Dwarf_HeapValueAt(&s->debug, arena, key, addr, mark, out);
}

u32 Source_HeldBy(TypeSource const *s, Arena *arena, u64 addr, u32 max, HeapObject *out, ObjectField *field_of) {
    if (!s->held_by)
        return 0;
    return s->rt ? s->rt->held_by(s->p, s->chunks, s->count, arena, addr, max, out, field_of)
                 : Dwarf_HeapHeldBy(&s->debug, arena, addr, max, out, field_of);
}

u32 Source_Chunks(TypeSource const *s, Look const *look, Arena *arena, String8 key, u32 **out) {
    if (s->rt)
        return 0;
    u32 count = Dwarf_HeapChunks(&s->debug, arena, key, out), kept = 0;
    for (u32 i = 0; i < count; i++) {
        i64 at = Look_ChunkAt(look->chunks, look->count, s->chunks[(*out)[i]].addr);
        if (at >= 0)
            (*out)[kept++] = (u32)at;
    }
    return kept;
}

String8 Source_KeyOf(TypeSource const *s, u64 chunk) {
    return s->rt ? Str8(0, 0) : Dwarf_HeapKeyOf(&s->debug, chunk);
}

u32 Source_Declared(TypeSource const *s, Arena *arena, TypeDeclared **out) {
    return s->rt ? 0 : Dwarf_HeapDeclared(&s->debug, arena, out);
}

u32 Source_Stacks(TypeSource const *s, Arena *arena, TypeStack **out) {
    *out = 0;
    return s->rt ? 0 : Dwarf_HeapStacks(&s->debug, arena, out);
}

b32 Source_ObjectAt(TypeSource const *s, Arena *arena, u64 addr, HeapObject *out) {
    return !s->rt && Dwarf_HeapObjectAt(&s->debug, arena, addr, out);
}

internal void nobodys(Object *out, Field *field_of, ObjectLife *life, u32 count) {
    MemZero(out, sizeof(*out) * count);
    MemZero(field_of, sizeof(*field_of) * count);
    MemZero(life, sizeof(*life) * count);
}

b32 Source_ObjectsAt(TypeSource const *s, Arena *arena, u64 const *addrs, u32 count, Object *out, Field *field_of,
                     ObjectLife *life) {
    nobodys(out, field_of, life, count);
    if (count > RUNTIME_ADDRS || (s->rt && !s->rt->objects_at))
        return b_false;
    if (s->rt) {
        b32 said = s->rt->objects_at(s->p, s->chunks, s->count, arena, addrs, count, out, field_of, life);
        if (!said) /* (it may have noticed half way: a collection ran) */
            nobodys(out, field_of, life, count);
        return said;
    }
    b32 any = b_false;
    for (u32 i = 0; i < count; i++) {
        if (Dwarf_HeapObjectAt(&s->debug, arena, addrs[i], &out[i]))
            any = b_true;
        else
            out[i] = (Object){ 0 };
    }
    return any || !count;
}

b32 Source_InUnion(TypeSource const *s, Arena *arena, u64 addr, String8 *around) {
    *around = Str8(0, 0);
    return !s->rt && Dwarf_HeapInUnion(&s->debug, arena, addr, around);
}

u32 Source_Places(TypeSource const *s, Arena *arena, String8 key, u32 max, HeapPlace *out, String8 *told) {
    *told = Str8(0, 0);
    return s->places ? s->rt->places(s->p, s->chunks, s->count, arena, key, max, out, told) : 0;
}

String8 Source_ValueWhole(TypeSource const *s, Arena *arena, HeapObject const *of, u32 field, u64 most, u64 *all) {
    *all = 0;
    return s->value_whole ? s->rt->value_whole(s->p, s->chunks, s->count, arena, of->key, of->addr, of->mark, of->when,
                                               field, most, all)
                          : Str8(0, 0);
}
