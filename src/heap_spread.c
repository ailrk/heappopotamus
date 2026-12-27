#include "heap_spread.h"

#include <unistd.h>

SpreadUnits Spread_Units(void) {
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

/* of the units from `first` to before `end`, how many aren't counted yet */
internal u64 units_new(u64 *next, u64 first, u64 end) {
    first = Max(first, *next);
    if (end <= first)
        return 0;
    *next = end;
    return end - first;
}

void Spread_Add(SpreadCount *c, SpreadUnits units, u64 addr, u64 size) {
    u32 line = (u32)__builtin_ctz(units.line), page = (u32)__builtin_ctz(units.page);
    c->is.count++;
    if (!size)
        return;
    u64 last = addr + size - 1, first_line = addr >> line, end_line = (last >> line) + 1;
    c->is.bytes += size;
    c->is.lines += units_new(&c->next_line, first_line, end_line);
    c->is.pages += units_new(&c->next_page, addr >> page, (last >> page) + 1);
    c->is.split += end_line - first_line > ((size - 1) >> line) + 1;
}

Spread Spread_Told(SpreadCount const *c, SpreadUnits units) {
    Spread s = c->is;
    s.lines_least = (s.bytes + units.line - 1) / units.line;
    s.pages_least = (s.bytes + units.page - 1) / units.page;
    return s;
}

void Spread_Groups(SpreadUnits units, Chunk const *chunks, u32 count, u32 const *group, u32 groups, Spread *out) {
    ArenaTemp t = ScratchGet(0, 0);
    SpreadCount *c = PushArray(t.arena, SpreadCount, groups + 1);
    for (u32 i = 0; i < count; i++)
        if (group[i] < groups)
            Spread_Add(&c[group[i]], units, chunks[i].addr, chunks[i].size);
    for (u32 g = 0; g < groups; g++)
        out[g] = Spread_Told(&c[g], units);
    ScratchRelease(t);
}

SpreadStep Spread_StepOf(SpreadUnits units, u64 from, u64 to) {
    u64 differ = from ^ to;
    return differ < units.line ? Step_Line : differ < units.page ? Step_Page : Step_Far;
}

SpreadWalk Spread_WalkOf(SpreadUnits units, Chunk const *chunks, u32 count, u32 const *from, u32 const *via, u8 *step) {
    SpreadWalk w = { 0 };
    for (u32 i = 0; i < count; i++) {
        SpreadStep s = Step_COUNT;
        if (from[i] < count) {
            s = Spread_StepOf(units, chunks[from[i]].addr + (via ? via[i] : 0), chunks[i].addr);
            w.steps++;
            w.by[s]++;
        }
        if (step)
            step[i] = (u8)s;
    }
    return w;
}

u32 Spread_Loose(Spread const *s) {
    return s->lines_least ? (u32)Min(s->lines * 100 / s->lines_least, 0xffffffffull) : 0;
}
