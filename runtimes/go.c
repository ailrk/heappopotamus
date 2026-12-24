#define _GNU_SOURCE
#include "heap_rt.h"

#include <stdio.h>

/* ================================================================== */
/* Go                                                                  */
/* ================================================================== */

/* Go reserves its heap arenas (64 MB each) from 0xc000000000 up, on amd64 and arm64 */
internal String8 go_mapping(Proc *p, Mapping const *m, Arena *arena) {
    Unused(arena);
    Unused(p);
    if (!m->path.size && m->lo >= 0xc000000000ull && m->lo < 0xc000000000ull + (1ull << 40))
        return Str8Lit("Go heap arena");
    return Str8(0, 0);
}

internal Runtime const Runtime_Go = {
    .name = "go",
    .language = "Go",
    .no_malloc = "it has no malloc to tap (it maps its memory itself). The map shows its mappings, named as Go "
                 "names them (its heap, its stacks, the collector's); its objects are not on it",
    .read_max = 1024,
    .mapping = go_mapping,
};

HEAP_RUNTIME_EXPORT(Runtime_Go);
