/*
 * The Haskell runtime as it is, that writes down who made what: with $HS_TOLD set, the places of each type of $HS_PLACES
 * (a key a line; an empty one: of all) are written there, and where three of its objects were made (tests/hs_made.py). And
 * whether what each line made can be had object by object (tests/made_rt.h).
 */
#define _GNU_SOURCE
#include "heap_rt.h"
#pragma push_macro("HEAP_RUNTIME_EXPORT")
#undef HEAP_RUNTIME_EXPORT
#define HEAP_RUNTIME_EXPORT(rt) struct NotThis /* (the one below is) */
#include "../runtimes/ghc.c"
#pragma pop_macro("HEAP_RUNTIME_EXPORT")

#include "made_rt.h"
#include <stdlib.h>
#include <string.h>
#include "at_rt.h"

internal b32 told_types(Proc *p, Chunk const *chunks, u32 n, Arena *arena, HeapTypes *out) {
    enum {
        PLACES = 4000
    };
    b32 known = ghc_types(p, chunks, n, arena, out);
    char const *path = getenv("HS_TOLD"), *keys = getenv("HS_PLACES");
    FILE *f = known && path ? fopen(path, "w") : 0;
    if (!f)
        return known;
    for (u32 i = 0; i < out->count; i++)
        fprintf(f, "T\t%.*s\t%.*s\t%llu\t%llu\n", Str8Expand(out->types[i].key), Str8Expand(out->types[i].module),
                (unsigned long long)out->types[i].count, (unsigned long long)out->types[i].bytes);
    String8 rest = Str8C(keys ? keys : "");
    while (rest.size) {
        String8 key = Str8Eat(&rest, '\n'), said;
        HeapPlace *places = PushArray(arena, HeapPlace, PLACES);
        u32 count = ghc_places(p, chunks, n, arena, key, PLACES, places, &said);
        fprintf(f, "S\t%.*s\t%u\t%.*s\n", Str8Expand(key), count, Str8Expand(said));
        for (u32 i = 0; i < count && i < PLACES; i++)
            fprintf(f, "P\t%.*s\t%.*s\t%.*s\t%.*s\t%.*s\t%u\t%u\t%llu\t%llu\n", Str8Expand(key),
                    Str8Expand(places[i].key), Str8Expand(places[i].module), Str8Expand(places[i].in),
                    Str8Expand(places[i].file), places[i].line, places[i].whose, (unsigned long long)places[i].count,
                    (unsigned long long)places[i].bytes);
        HeapObject *made = PushArray(arena, HeapObject, 3);
        u32 some = key.size ? ghc_values(p, chunks, n, arena, key, 0, 3, made) : 0;
        for (u32 i = 0; i < some; i++)
            fprintf(f, "M\t%.*s\t%.*s\n", Str8Expand(key), Str8Expand(made[i].made));
    }
    if (getenv("HS_AT"))
        at_told(&Runtime_Ghc, p, chunks, n, arena, out, f);
    else
        made_told(&Runtime_Ghc, p, chunks, n, arena, out, f);
    fclose(f);
    return known;
}

internal Runtime Runtime_Told;
internal __attribute__((constructor)) void told_begin(void) {
    Runtime_Told = Runtime_Ghc;
    Runtime_Told.types = told_types;
}

HEAP_RUNTIME_EXPORT(Runtime_Told);
