/*
 * The Python runtime as it is, that writes down all it says: with $PY_TOLD set, each count of the heap by type is
 * written there (tests/py_truth.py holds it against what Python says itself). $PY_ASK: `KEY FIELD` lines, the types
 * whose values are written, too, and who holds what that field leads to. With $PY_PLACES also whether what each line made can
 * be had object by object (tests/made_rt.h). With $PY_ROWS, of each type how many objects its pages have, what they are counted
 * with together (HeapObject.bytes) and how many are said to be counted with less than there is to read of them.
 */
#include "heap_rt.h"
#pragma push_macro("HEAP_RUNTIME_EXPORT")
#undef HEAP_RUNTIME_EXPORT
#define HEAP_RUNTIME_EXPORT(rt) struct NotThis /* (the one below is) */
#include "../runtimes/python.c"
#pragma pop_macro("HEAP_RUNTIME_EXPORT")

#include "made_rt.h"
#include <stdlib.h>
#include <string.h>

internal void told_object(FILE *f, char const *what, HeapObject const *o) {
    fprintf(f, "%s\t%.*s\t%llx\t%llx\t%.*s", what, Str8Expand(o->key), (unsigned long long)o->addr,
            (unsigned long long)o->mark, Str8Expand(o->says));
    for (u32 k = 0; k < o->field_count; k++)
        fprintf(f, "\t%.*s=%.*s", Str8Expand(o->fields[k].name), Str8Expand(o->fields[k].says));
    fprintf(f, "\n");
}

/* all objects of a type, in pieces as the map asks for them */
internal void told_rows(Proc *p, Chunk const *chunks, u32 n, Arena *arena, HeapType const *type, FILE *f) {
    enum {
        PIECE = 500
    };
    u64 count = 0, bytes = 0, less = 0;
    for (u32 some = PIECE; some == PIECE; count += some) {
        ArenaTemp one = ArenaTempBegin(arena);
        HeapObject *rows = PushArray(arena, HeapObject, PIECE), again;
        some = py_values(p, chunks, n, arena, type->key, count, PIECE, rows);
        for (u32 i = 0; i < some; i++) {
            bytes += rows[i].bytes;
            less += rows[i].bytes < rows[i].size;
        }
        /* asked for by itself, it is counted with the same */
        if (some && (!py_value_at(p, chunks, n, arena, type->key, rows[0].addr, rows[0].mark, 0, &again) ||
                     again.bytes != rows[0].bytes))
            less++;
        ArenaTempEnd(one);
    }
    fprintf(f, "R\t%.*s\t%llu\t%llu\t%llu\n", Str8Expand(type->key), (unsigned long long)count,
            (unsigned long long)bytes, (unsigned long long)less);
}

internal b32 told_types(Proc *p, Chunk const *chunks, u32 n, Arena *arena, HeapTypes *out) {
    b32 known = py_types(p, chunks, n, arena, out);
    char const *path = getenv("PY_TOLD"), *ask = getenv("PY_ASK");
    FILE *f = known && path ? fopen(path, "w") : 0;
    if (!f)
        return known;
    for (u32 i = 0; i < out->count; i++) {
        HeapType const *t = &out->types[i];
        fprintf(f, "T\t%.*s\t%llu\t%llu\t%u\t%llu\n", Str8Expand(t->key), (unsigned long long)t->count,
                (unsigned long long)t->bytes, t->whose, (unsigned long long)t->holds);
    }
    for (u32 i = 0; i < out->link_count; i++) {
        HeapTypeLink const *l = &out->links[i];
        fprintf(f, "L\t%.*s\t%.*s\t%llu\n", Str8Expand(out->types[l->from].key), Str8Expand(out->types[l->to].key),
                (unsigned long long)l->count);
    }
    String8 rest = Str8C(getenv("PY_PLACES") ? getenv("PY_PLACES") : "");
    while (rest.size) {
        String8 key = Str8Eat(&rest, '\n'), said;
        HeapPlace *places = PushArray(arena, HeapPlace, 100);
        u32 count = py_places(p, chunks, n, arena, key, 100, places, &said);
        fprintf(f, "S\t%.*s\t%u\t%.*s\n", Str8Expand(key), count, Str8Expand(said));
        for (u32 i = 0; i < count && i < 100; i++)
            fprintf(f, "P\t%.*s\t%.*s\t%.*s\t%.*s\t%u\t%u\t%llu\t%llu\n", Str8Expand(places[i].key),
                    Str8Expand(places[i].module), Str8Expand(places[i].in), Str8Expand(places[i].file), places[i].line,
                    places[i].whose, (unsigned long long)places[i].count, (unsigned long long)places[i].bytes);
        HeapObject *made = PushArray(arena, HeapObject, 3);
        u32 some = key.size ? py_values(p, chunks, n, arena, key, 0, 3, made) : 0;
        for (u32 i = 0; i < some; i++)
            fprintf(f, "M\t%.*s\t%.*s\n", Str8Expand(key), Str8Expand(made[i].made));
    }
    rest = Str8C(ask ? ask : "");
    while (rest.size) {
        String8 line = Str8Eat(&rest, '\n'), key = Str8Eat(&line, ' ');
        HeapObject *objects = PushArray(arena, HeapObject, 100), again, by[8];
        ObjectField field_of[8];
        u32 count = py_values(p, chunks, n, arena, key, 0, 100, objects);
        for (u32 i = 0; i < count; i++) {
            told_object(f, "V", &objects[i]);
            for (u32 k = 0; i < 2 && k < objects[i].field_count && k < 8; k++) {
                u64 all = 0;
                String8 whole =
                    py_value_whole(p, chunks, n, arena, key, objects[i].addr, objects[i].mark, 0, k, 5000, &all);
                ObjectField const *of = &objects[i].fields[k];
                fprintf(f, "B\t%.*s\t%.*s\t%llu\t%llu\t", Str8Expand(key), Str8Expand(of->name),
                        (unsigned long long)of->full, (unsigned long long)all);
                for (usize b = 0; b < whole.size; b++)
                    fprintf(f, "%02x", whole.str[b]);
                fprintf(f, "\n");
            }
            if (i >= 3)
                continue; /* (each asks for the whole heap again) */
            b32 there = py_value_at(p, chunks, n, arena, key, objects[i].addr, objects[i].mark, 0, &again);
            b32 other = py_value_at(p, chunks, n, arena, Str8Lit("no such type"), objects[i].addr, 0, 0, &again);
            if (!there || other)
                fprintf(f, "W\tnot found again where it was: %.*s\n", Str8Expand(key));
            for (u32 k = 0; k < objects[i].field_count; k++) {
                if (!Str8Match(objects[i].fields[k].name, line) || !objects[i].fields[k].to)
                    continue;
                u32 all = py_held_by(p, chunks, n, arena, objects[i].fields[k].to, 8, by, field_of);
                for (u32 h = 0; h < all && h < 8; h++)
                    fprintf(f, "H\t%.*s\t%.*s\t%s\n", Str8Expand(by[h].key), Str8Expand(field_of[h].name),
                            by[h].addr == objects[i].addr ? "it" : "another");
            }
        }
    }
    for (u32 i = 0; getenv("PY_ROWS") && i < out->count; i++)
        if (!Str8Match(out->types[i].key, Str8Lit("no object")))
            told_rows(p, chunks, n, arena, &out->types[i], f);
    if (getenv("PY_PLACES"))
        made_told(&Runtime_Python, p, chunks, n, arena, out, f);
    fclose(f);
    return known;
}

internal Runtime const Runtime_Told = {
    .name = "python",
    .language = "Python",
    .read_max = 1024,
    .describe = py_describe,
    .also_malloc = b_true,
    .fields = py_fields,
    .types = told_types,
};

HEAP_RUNTIME_EXPORT(Runtime_Told);
