/*
 * Bytes nobody knows the type of, read as each thing they may be, the likeliest first: the panel's part `read as`.
 */

#define _GNU_SOURCE
#include "heap_page.h"

#include <errno.h>
#include <time.h>

/* ---- bytes read as what they may be ---- */

typedef struct {
    u32 likely; /* the more the sooner it is said */
    u64 off;    /* from where in the chunk */
    String8 type, value, hex, edit, note;
    u64 leads; /* a pointer's: where to */
} Reading;

typedef struct {
    Arena *arena;
    Reading items[32];
    u32 count;
} Readings;

internal Reading *reading_add(Readings *all, u32 likely, u64 off, String8 type, String8 value, String8 hex) {
    if (all->count == ArrayCount(all->items))
        return &all->items[all->count - 1];
    all->items[all->count] = (Reading){ .likely = likely, .off = off, .type = type, .value = value, .hex = hex };
    return &all->items[all->count++];
}

internal int reading_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    Reading const *x = a, *y = b;
    return x->likely != y->likely ? (x->likely > y->likely ? -1 : 1) : 0;
}

/* A number somebody would write: neither so small nor so big that it is hardly a value, but another thing's bytes. 0: it
 * isn't one; else how likely it is, by how few digits it needs */
internal u32 real_likely(Arena *arena, f64 v, u32 size) {
    f64 much = v < 0 ? -v : v;
    if (!(much >= 1e-6 && much <= (size == 4 ? 1e9 : 1e15)))
        return 0;
    String8 text = Rt_Real(arena, v, size);
    return text.size <= 8 ? 80 : 30;
}

/* a time, if this many of its unit since 1970 is one of our days; empty if not */
internal String8 time_text(Arena *arena, u64 v, u64 in_a_second, char const *unit) {
    u64 seconds = v / in_a_second;
    if (seconds < 978307200ull || seconds >= 2208988800ull) /* 2001 to 2039 */
        return Str8(0, 0);
    time_t t = (time_t)seconds;
    struct tm utc;
    char text[40];
    gmtime_r(&t, &utc);
    strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S", &utc);
    return Str8F(arena, "%s (%s)", text, unit);
}

/* the readings of the bytes that begin at off; whole: also as what fills eight bytes */
internal void readings_at(Readings *all, Map *map, Proc *p, Paged const *of, u64 off, b32 small, b32 writable,
                          String8 whose) {
    enum {
        TEXT_MAX = 40,
        TEXT_LEAST = 4
    };
    Arena *arena = all->arena;
    u32 have = (u32)Min(of->size - off, (u64)TEXT_MAX);
    u8 *bytes = Rt_ReadBytes(p, arena, of->addr + off, have);
    if (!bytes)
        return;
#define EDIT(kind, len) (writable ? Field_Edit(arena, kind, of->addr + off, bytes, len, whose) : Str8(0, 0))
#define HEX(len)        Str8F(arena, "0x%0*llx", (int)(len) * 2, (unsigned long long)GetLE(bytes, len))
    u32 letters = 0;
    while (letters < have && bytes[letters] >= 32 && bytes[letters] < 127)
        letters++;
    /* a text's letters are a number, too, and may be a time in 2030; but nobody meant that */
    b32 is_letters = letters >= TEXT_LEAST && (letters >= 8 || letters == have || !bytes[letters]);
    if (have >= 8 && off % 8 == 0) { /* (askew, they are the ends of two things) */
        u64 raw = GetLE(bytes, 8);
        f64 number;
        MemCopy(&number, bytes, 8);
        u32 likely = is_letters ? 0 : real_likely(arena, number, 8);
        if (likely)
            reading_add(all, likely, off, Str8Lit("double"), Rt_Real(arena, number, 8), HEX(8))->edit =
                EDIT(Value_Real, 8);
        String8 there = Page_WordSays(map, p, arena, raw);
        if (there.size) {
            Reading *pointer = reading_add(all, 100, off, Str8Lit("pointer"), Str8(0, 0), HEX(8));
            pointer->leads = raw;
            pointer->note = there;
        }
        struct {
            u64 in_a_second;
            char const *unit;
        } units[] = { { 1, "s" }, { 1000, "ms" }, { 1000000, "us" }, { 1000000000, "ns" } };
        for (u32 u = 0; u < ArrayCount(units) && !is_letters; u++) {
            String8 when = time_text(arena, raw, units[u].in_a_second, units[u].unit);
            if (when.size)
                reading_add(all, 50, off, Str8Lit("time"), when, HEX(8))->note = Str8Lit("since 1970, in UTC");
        }
        i64 whole = (i64)raw;
        reading_add(all, whole > -1000000 && whole < 1000000 && whole ? 60 : 24, off, Str8Lit("int64"),
                    Str8F(arena, "%lld", (long long)whole), HEX(8))
            ->edit = EDIT(Value_Number, 8);
        if (whole < 0)
            reading_add(all, 23, off, Str8Lit("uint64"), Str8F(arena, "%llu", (unsigned long long)raw), HEX(8))->edit =
                EDIT(Value_Number, 8);
    }
    if (letters >= TEXT_LEAST)
        reading_add(
            all, 90, off, Str8Lit("text"),
            Str8F(arena, "\"%.*s\"%s", (int)letters, bytes, letters == have && off + have < of->size ? "..." : ""),
            Str8(0, 0));
    if (small && have >= 4) {
        f32 number;
        MemCopy(&number, bytes, 4);
        u32 likely = is_letters ? 0 : real_likely(arena, number, 4);
        if (likely)
            reading_add(all, likely - 5, off, Str8Lit("float"), Rt_Real(arena, number, 4), HEX(4))->edit =
                EDIT(Value_Real, 4);
    }
    for (u32 len = 4; small && len; len /= 2) {
        if (len > have)
            continue;
        u64 raw = GetLE(bytes, len);
        u32 unused = 64 - len * 8;
        i64 number = (i64)(raw << unused) >> unused;
        b32 likely = len == 4 && number > -1000000 && number < 1000000 && number;
        reading_add(all, likely ? 70 : 10 + len, off, Str8F(arena, "int%u", len * 8),
                    Str8F(arena, "%lld", (long long)number), HEX(len))
            ->edit = EDIT(Value_Number, len);
        if (number < 0)
            reading_add(all, 9 + len, off, Str8F(arena, "uint%u", len * 8),
                        Str8F(arena, "%llu", (unsigned long long)raw), HEX(len))
                ->edit = EDIT(Value_Number, len);
    }
    if (small && letters)
        reading_add(all, 5, off, Str8Lit("letter"), Str8F(arena, "'%c'", bytes[0]), HEX(1));
    /* the other way round, as a network or a file has it: a line, and only where it is another number */
    if (small && have >= 4 && GetLE(bytes, 4)) {
        u64 turned = (u64)bytes[0] << 24 | (u64)bytes[1] << 16 | (u64)bytes[2] << 8 | bytes[3];
        reading_add(all, 1, off, Str8Lit("big endian"), Str8F(arena, "%llu", (unsigned long long)turned),
                    Str8F(arena, "0x%08llx", (unsigned long long)turned));
    }
#undef EDIT
#undef HEX
}

void Panel_ReadAs(Pen *pen, Map *map, Proc *p, Paged const *of, u64 at, b32 writable, String8 whose) {
    Arena *arena = pen->arena;
    Pen_Part(pen, Str8Lit("read as"));
    Readings *all = PushStruct(arena, Readings);
    all->arena = arena;
    u64 of_eight = at & ~7ull;
    readings_at(all, map, p, of, at, b_true, writable, whose);
    if (of_eight != at)
        readings_at(all, map, p, of, of_eight, b_false, writable, whose);
    if (!all->count) {
        Pen_Line(pen, Str8Lit("(not readable)"), Paint_Comment);
        return;
    }
    Sort(all->items, all->count, sizeof(Reading), reading_cmp, 0);
    u32 value = 5, hex = 6;
    for (u32 i = 0; i < all->count; i++)
        value = Max(value, Min(all->items[i].leads ? 14u : Pen_Cells(all->items[i].value), 46u));
    for (u32 i = 0; i < all->count; i++)
        hex = Max(hex, (u32)all->items[i].hex.size);
    u32 cols[3] = { 13, 13 + value + 2, 13 + value + 2 + hex + 2 };
    Pen_Columns(pen, Str8F(arena, "%-*s%-*s%-*s%s", 12, "type", (int)(cols[1] - cols[0]), "value",
                           (int)(cols[2] - cols[1]), "in hex", "from"));
    for (u32 i = 0; i < all->count; i++) {
        Reading *is = &all->items[i];
        Pen_Put(pen, is->type, 0);
        Pen_To(pen, cols[0]);
        if (is->leads)
            Panel_Pointer(pen, map, p, is->leads, Str8(0, 0));
        else
            Pen_Put(pen, is->value, is->edit.size ? Paint_Number : 0)->edit = is->edit;
        Pen_To(pen, cols[1]);
        /* (what a pointer leads to says more than its digits again) */
        Pen_Put(pen, is->leads || !is->hex.size ? Str8Lit("-") : is->hex, Paint_Comment);
        Pen_To(pen, cols[2]);
        Pen_Put(
            pen,
            Str8F(arena, "+0x%llx%s%.*s", (unsigned long long)is->off, is->note.size ? "  " : "", Str8Expand(is->note)),
            Paint_Comment);
        Pen_Newline(pen);
    }
}
