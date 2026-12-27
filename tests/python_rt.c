/*
 * The Python runtime as it is, that writes down all it says: with $PY_TOLD set, each count of the heap by type is
 * written there (tests/py_truth.py holds it against what Python says itself). $PY_ASK: `KEY FIELD` lines, the types
 * whose values are written, too, and who holds what that field leads to.
 */
#include "heap_rt.h"
#pragma push_macro("HEAP_RUNTIME_EXPORT")
#undef HEAP_RUNTIME_EXPORT
#define HEAP_RUNTIME_EXPORT(rt) struct NotThis /* (the one below is) */
#include "../runtimes/python.c"
#pragma pop_macro("HEAP_RUNTIME_EXPORT")

#include <stdlib.h>
#include <string.h>

internal void told_object(FILE *f, char const *what, HeapObject const *o) {
    fprintf(f, "%s\t%.*s\t%llx\t%llx\t%.*s", what, Str8Expand(o->key), (unsigned long long)o->addr,
            (unsigned long long)o->mark, Str8Expand(o->says));
    for (u32 k = 0; k < o->field_count; k++)
        fprintf(f, "\t%.*s=%.*s", Str8Expand(o->fields[k].name), Str8Expand(o->fields[k].says));
    fprintf(f, "\n");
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
    String8 rest = Str8C(ask ? ask : "");
    while (rest.size) {
        String8 line = Str8Eat(&rest, '\n'), key = Str8Eat(&line, ' ');
        HeapObject *objects = PushArray(arena, HeapObject, 100), again, by[8];
        ObjectField field_of[8];
        u32 count = py_values(p, chunks, n, arena, key, 0, 100, objects);
        for (u32 i = 0; i < count; i++) {
            told_object(f, "V", &objects[i]);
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
