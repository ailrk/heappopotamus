/*
 * An output buffer: an arena used as one growing string (Out, heap.h). The map's index, its texts, the
 * protocol's answers and the runtimes' notes are all written through it.
 */

#define _GNU_SOURCE
#include "heap.h"

#include <stdarg.h>
#include <stdio.h>

Out OutMake(void) {
    Out o;
    o.arena = ArenaAlloc(GB(8));
    o.from = ArenaPos(o.arena);
    o.start = (u8 *)ArenaPushAligned(o.arena, 0, 1);
    return o;
}

void OutRelease(Out *o) {
    ArenaRelease(o->arena);
    o->arena = 0;
}

void OutStr(Out *o, String8 s) {
    if (!s.size)
        return; /* (an empty one may point nowhere, and nothing may not be copied from there) */
    u8 *p = (u8 *)ArenaPushAligned(o->arena, s.size, 1);
    MemCopy(p, s.str, s.size);
}

void OutF(Out *o, char const *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if ((usize)n < sizeof(buf)) {
        OutStr(o, Str8(buf, n));
        return;
    }
    u8 *p = (u8 *)ArenaPushAligned(o->arena, (usize)n + 1, 1);
    va_start(ap, fmt);
    vsnprintf((char *)p, (usize)n + 1, fmt, ap);
    va_end(ap);
    ArenaPopTo(o->arena, ArenaPos(o->arena) - 1); /* the NUL */
}

void OutField(Out *o, String8 s) {
    for (usize i = 0; i < s.size; i++) {
        u8 c = s.str[i];
        if (c == '\\')
            OutStr(o, Str8Lit("\\\\"));
        else if (c == '\t')
            OutStr(o, Str8Lit("\\t"));
        else if (c == '\n')
            OutStr(o, Str8Lit("\\n"));
        else if (c == '\r')
            OutStr(o, Str8Lit("\\r"));
        else
            OutStr(o, Str8(&s.str[i], 1));
    }
}

String8 OutString(Out *o) {
    return Str8(o->start, ArenaPos(o->arena) - o->from);
}
