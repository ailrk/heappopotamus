#include "heap_spread.h"

#include <unistd.h>

internal SpreadUnits units_ask(void) {
    SpreadUnits u = { 64, 4096 };
    long page = sysconf(_SC_PAGESIZE), line = 0;
#ifdef _SC_LEVEL1_DCACHE_LINESIZE
    line = sysconf(_SC_LEVEL1_DCACHE_LINESIZE);
#endif
    if (line <= 0) { /* (arm64's C library often says 0) */
        ArenaTemp t = ScratchGet(0, 0);
        String8 said = OS_FileRead(t.arena, Str8Lit("/sys/devices/system/cpu/cpu0/cache/index0/coherency_line_size"));
        line = (long)Str8ToU64(Str8Trim(said), 10);
        ScratchRelease(t);
    }
    if (line >= 16 && line <= 4096 && !(line & (line - 1)))
        u.line = (u32)line;
    if (page >= 4096 && !(page & (page - 1)))
        u.page = (u32)page;
    return u;
}

SpreadUnits Spread_Units(void) {
    static SpreadUnits kept;
    if (!kept.line)
        kept = units_ask();
    return kept;
}

/* Going up, a chunk begins at the earliest on the last line counted; before that, the walk went back, and begins anew there */
void Spread_Add(SpreadCount *c, SpreadUnits units, u64 addr, u64 size) {
    u32 line = (u32)__builtin_ctz(units.line);
    c->is.count++;
    if (!size)
        return;
    u64 first = addr >> line, end = ((addr + size - 1) >> line) + 1;
    c->is.bytes += size;
    if (first + 1 < c->next_line)
        c->next_line = first;
    first = Max(first, c->next_line);
    if (end > first) {
        c->is.lines += end - first;
        c->next_line = end;
    }
}

Spread Spread_Told(SpreadCount const *c, SpreadUnits units) {
    Spread s = c->is;
    s.lines_least = (s.bytes + units.line - 1) / units.line;
    return s;
}

b32 Spread_Far(SpreadUnits units, u64 from, u64 to) {
    return (from ^ to) >= units.page;
}

u32 Spread_Loose(Spread const *s) {
    return s->lines_least ? (u32)Min(s->lines * 100 / s->lines_least, 0xffffffffull) : 0;
}

u32 Spread_Layer(Spread const *s) {
    return (u32)Min(((u64)Spread_Loose(s) + 5) / 10 * 10, 0xffffffffull);
}
