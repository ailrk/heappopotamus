/*
 * What each line of a program made, object by object (Runtime.values_made), against all objects of the type (`values`) and
 * against what `places` counts; for tests/ghc_rt.c and tests/python_rt.c. Written into f: `X` and what is wrong, and at the
 * end `K`, how many types, how many lines with a count, and how many objects were compared. The young ones of a program that
 * runs are others at each call: of them only that they come after those that are counted.
 */
#pragma once
#include "heap_rt.h"
#include <stdio.h>

/* all of a type, or (made) of it what one place made, asked for in pieces as the map does; 0: more than room */
internal u32 made_all(Runtime const *rt, Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, b32 made,
                      u64 place, HeapObject *out, u32 room) {
    enum {
        PIECE = 3000
    };
    u32 count = 0, some = PIECE;
    while (some == PIECE) {
        if (count + PIECE > room)
            return 0;
        some = made ? rt->values_made(p, chunks, n, arena, key, place, count, PIECE, out + count)
                    : rt->values(p, chunks, n, arena, key, count, PIECE, out + count);
        count += some;
    }
    return count;
}

typedef struct {
    u32 types, lines, objects, links;
} MadeSeen;

/* one type; false: a collection came between two answers, they can't be compared */
internal b32 made_type(Runtime const *rt, Proc *p, Chunk const *chunks, u32 n, Arena *arena, HeapType const *type,
                       FILE *f, MadeSeen *seen) {
    enum {
        ROOM = 60000,
        PLACES = 4000,
        FOLLOWED = 1
    };
    String8 key = type->key, said;
    HeapObject *all = PushArray(arena, HeapObject, ROOM), *its = PushArray(arena, HeapObject, ROOM);
    HeapPlace *places = PushArray(arena, HeapPlace, PLACES);
    u32 place_count = Min(rt->places(p, chunks, n, arena, key, PLACES, places, &said), (u32)PLACES);
    u32 count = made_all(rt, p, chunks, n, arena, key, b_false, 0, all, ROOM), lines = 0;
    u64 placed = 0;
    for (u32 i = 0; i < place_count; i++)
        placed += places[i].id ? places[i].count : 0;
#define WRONG(what, got, want)                                                                                         \
    fprintf(f, "X\t%.*s, %.*s:%u: %s: %llu, not %llu\n", Str8Expand(key), Str8Expand(of.file), of.line, (what),        \
            (unsigned long long)(got), (unsigned long long)(want))
    /* each place once, then what has none */
    for (u32 i = 0; i <= place_count; i++) {
        HeapPlace of = i < place_count ? places[i] : (HeapPlace){ 0 };
        b32 again = i < place_count && !of.id;
        u64 told = of.id ? 0 : type->count - placed;
        for (u32 k = 0; k < place_count; k++) {
            again = again || (k < i && i < place_count && places[k].id == of.id);
            told += of.id && places[k].id == of.id ? places[k].count : 0;
        }
        if (again)
            continue;
        u32 got = made_all(rt, p, chunks, n, arena, key, b_true, of.id, its, ROOM), at = 0;
        if (got < told || (!rt->moves && got != told))
            WRONG("as many as are counted there", got, told);
        for (u32 k = 0; k < got; k++) {
            if (its[k].when != all[0].when)
                return b_false;
            if (its[k].place != of.id)
                WRONG("it says another place", its[k].place, of.id);
            /* in the order all of them have, so none twice */
            while (at < type->count && at < count && all[at].addr != its[k].addr)
                at++;
            b32 is_old = at < type->count && at < count;
            if (is_old && all[at].place != of.id)
                WRONG("among all it says another place", all[at].place, of.id);
            if (is_old != (k < told)) {
                WRONG("the counted ones first, in the order of all, so many", k, told);
                break;
            }
            at += is_old;
        }
        lines += of.id && told;
        /* what a field leads to says the same place there, and so does who holds it */
        for (u32 k = 0; k < got && k < FOLLOWED; k++)
            for (u32 j = 0; j < its[k].field_count && j < 8; j++) {
                ObjectField const *field = &its[k].fields[j];
                HeapObject there, by[8];
                ObjectField field_of[8];
                if (!field->to || !field->to_key.size ||
                    !rt->value_at(p, chunks, n, arena, field->to_key, field->to, 0, its[k].when, &there))
                    continue;
                if (there.when != its[k].when)
                    return b_false;
                if (there.place != field->to_place)
                    WRONG("a field's end says another place", field->to_place, there.place);
                u32 holders = Min(rt->held_by(p, chunks, n, arena, field->to, 8, by, field_of), 8u);
                for (u32 h = 0; h < holders; h++) {
                    if (field_of[h].to_place != there.place)
                        WRONG("what is held says another place", field_of[h].to_place, there.place);
                    if (by[h].addr == its[k].addr && by[h].place != its[k].place)
                        WRONG("its holder says another place", by[h].place, its[k].place);
                }
                seen->links++;
            }
    }
    HeapPlace of = { 0 };
    if (count < type->count || placed > type->count)
        WRONG("all of them", count, type->count);
#undef WRONG
    seen->types++;
    seen->lines += lines;
    seen->objects += count;
    return b_true;
}

internal void made_told(Runtime const *rt, Proc *p, Chunk const *chunks, u32 n, Arena *arena, HeapTypes const *types,
                        FILE *f) {
    enum {
        MOST = 50000,
        TYPES = 16
    };
    MadeSeen seen = { 0 };
    u32 moved = 0;
    for (u32 i = 0; i < types->count && seen.types + moved < TYPES; i++) {
        HeapType const *t = &types->types[i];
        ArenaTemp one = ArenaTempBegin(arena);
        if (t->count && t->count + t->young_count < MOST)
            moved += !made_type(rt, p, chunks, n, arena, t, f, &seen);
        ArenaTempEnd(one);
    }
    fprintf(f, "K\t%u\t%u\t%u\t%u\t%u\n", seen.types, seen.lines, seen.objects, seen.links, moved);
}
