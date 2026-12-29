/*
 * A runtime as it is, that writes down whose each word of its objects is by its own word (tests/at_rt.h): with $AT_TOLD set, into that
 * file, each time the heap is counted. -DRUNTIME_FILE='"../runtimes/go.c"' -DRUNTIME_IS=Runtime_Go
 */
#define _GNU_SOURCE
#include "heap_rt.h"
#pragma push_macro("HEAP_RUNTIME_EXPORT")
#undef HEAP_RUNTIME_EXPORT
#define HEAP_RUNTIME_EXPORT(rt) struct NotThis /* (the one below is) */
#include RUNTIME_FILE
#pragma pop_macro("HEAP_RUNTIME_EXPORT")

#include <stdlib.h>
#include <string.h>
#include "at_rt.h"

internal b32 told_types(Proc *p, Chunk const *chunks, u32 n, Arena *arena, HeapTypes *out) {
    b32 known = RUNTIME_IS.types(p, chunks, n, arena, out);
    char const *path = getenv("AT_TOLD");
    FILE *f = known && path ? fopen(path, "w") : 0;
    if (!f)
        return known;
    for (u32 i = 0; i < out->count; i++)
        fprintf(f, "T\t%.*s\t%llu\n", Str8Expand(out->types[i].key), (unsigned long long)out->types[i].count);
    at_told(&RUNTIME_IS, p, chunks, n, arena, out, f);
    fclose(f);
    return known;
}

internal Runtime Runtime_Told;
internal __attribute__((constructor)) void told_begin(void) {
    Runtime_Told = RUNTIME_IS;
    Runtime_Told.types = told_types;
}

HEAP_RUNTIME_EXPORT(Runtime_Told);
