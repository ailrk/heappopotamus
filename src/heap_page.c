/*
 * A chunk's pages (lopan's pager, through `files`: `ID K`): its bytes unfolded, 4 KB a page, in rows of 16, read now;
 * and what each byte is, field by field (a cell for lopan's cursor: its key, its note). What a field is
 * its runtime says (Runtime.fields: a Python object's, a Go struct's...), else its debug info
 * (heap_dwarf.c), else what anyone's bytes can be: a pointer to a chunk on the map, to code (its
 * function), into a mapping (a thread's stack, a library's variable).
 */

#define _GNU_SOURCE
#include "heap_map.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

/* what a word that may be a pointer points to, said short: a chunk on the map, code (its function), or
 * a mapping; empty if none of these */
internal String8 word_says(Map *map, Proc *p, Arena *arena, u64 v) {
    Build *b = &map->builds[map->cur];
    if (v < 4096)
        return Str8(0, 0);
    i64 to = b->look->count && v >= b->look->chunks[0].addr ? Look_ChunkAt(b->look->chunks, b->look->count, v) : -1;
    if (to >= 0) {
        Chunk *c = &b->look->chunks[to];
        String8 site = b->look->sites[b->look->site[to]].name;
        if (Str8Match(site, Str8Lit("(found)"))) {
            /* no call site (found walking a runtime's heap): where it is, as its runtime names its regions */
            Runtime const *rt = c->allocator ? Look_RuntimeOf(b->look, c->allocator) : 0;
            site = Str8Lit("walked");
            if (rt && rt->region && c->cls)
                rt->region(c->cls, arena, &site);
        }
        String8 at = v == c->addr ? Str8Lit("") : Str8F(arena, " +%llu", (unsigned long long)(v - c->addr));
        return Str8F(arena, "pointer to 0x%llx%.*s (%.*s, %.*s)", (unsigned long long)c->addr, Str8Expand(at),
                     Str8Expand(Map_SizeText(arena, c->size)), Str8Expand(site));
    }
    Mapping *m = Maps_Find(b->look->maps, v);
    if (!m)
        return Str8(0, 0);
    if (!m->executable)
        for (u32 i = 0; i < b->span_count; i++)
            if (v >= b->span_lo[i] && v < b->span_hi[i]) {
                String8 name = b->span_name[i];
                if (Str8HasPrefix(name, Str8Lit("[stack]")))
                    name = Str8Lit("the main thread's stack");
                /* a library's data: the variable it is in, if its symbols say */
                Symbol sym = Proc_DataSymbol(p, b->look->maps, v, arena);
                if (sym.name.size)
                    return Str8F(arena, "pointer to %.*s (in %.*s)", Str8Expand(Sym_Readable(arena, sym.name)),
                                 Str8Expand(name));
                return Str8F(arena, "pointer into %.*s (+0x%llx)", Str8Expand(name),
                             (unsigned long long)(v - b->span_lo[i]));
            }
    if (m->executable) {
        Symbol sym = Proc_Symbol(p, b->look->maps, v + 1, arena);
        if (sym.name.size)
            return Str8F(arena, "code: %.*s (%.*s)", Str8Expand(Sym_Readable(arena, sym.name)), Str8Expand(sym.module));
        return Str8F(arena, "code in %.*s", Str8Expand(m->path.size ? m->path : Str8Lit("an anonymous mapping")));
    }
    Symbol var = Proc_DataSymbol(p, b->look->maps, v, arena);
    if (var.name.size)
        return Str8F(arena, "pointer to %.*s (in %.*s)", Str8Expand(var.name), Str8Expand(var.module));
    usize slash = Str8FindByteRev(m->path, '/');
    String8 name = slash == STR8_NOT_FOUND ? m->path : Str8Skip(m->path, slash + 1);
    return Str8F(arena, "pointer into %.*s (+0x%llx)", Str8Expand(name.size ? name : Str8Lit("an anonymous mapping")),
                 (unsigned long long)(v - m->lo));
}

/* the fields of a page of chunk c, or (c 0) of the mapping [lo, hi): its runtime's, then each aligned
 * word that points somewhere the others leave */
internal ChunkField *page_fields(Map *map, Proc *p, Arena *arena, Chunk const *c, u64 site_pc, u64 lo, u64 hi, u64 off0,
                                 u8 const *bytes, u32 got, u32 *count, String8 *what) {
    Build *b = &map->builds[map->cur];
    ChunkField *rt_fields = 0;
    u32 n = 0;
    PageView asked = { bytes, got, off0, off0, off0 + got }; /* the page as it was read */
    if (!c && lo) {
        /* a mapping's page: a runtime's own heap, if one of the program's says it is */
        for (u32 id = 1; id < Alloc_Count() && id < 64 && !n; id++) {
            Runtime const *mr = b->look->runtimes >> id & 1 ? Runtime_Of(id) : 0;
            if (mr && mr->mapping_fields)
                n = mr->mapping_fields(p, lo, hi, &asked, arena, &rt_fields);
        }
    }
    Runtime const *rt = c && c->allocator ? Look_RuntimeOf(b->look, c->allocator) : c ? Look_RuntimeOf(b->look, 0) : 0;
    if (rt && rt->fields) {
        /* from the chunk's start, if the page is in what its runtime reads: a walk can start there */
        u8 const *from = bytes;
        u32 have = got;
        u64 base = off0;
        if (off0 && off0 + got <= rt->read_max) {
            u8 *whole = PushArrayNoZero(arena, u8, off0 + got + 8);
            u64 src = c->addr;
            u32 want = (u32)(off0 + got), had = 0;
            Proc_ReadMany(p, &src, &whole, &want, &had, 1);
            if (had == want) {
                from = whole;
                have = had;
                base = 0;
            }
        }
        PageView whole = { from, have, base, off0, off0 + got };
        n = rt->fields(p, c, &whole, arena, &rt_fields);
    }
    /* none: what its debug info says of it (C, C++, Rust...); a pointer's, what it points to after */
    if (c && !n) {
        n = Dwarf_ChunkFields(p, b->look->maps, c, site_pc, b->look->chunks, b->look->count, &asked, arena, &rt_fields,
                              what);
    }
    /* a field that is a pointer, its note ending in "->": what it points to after (a runtime's, debug info's) */
    {
        for (u32 f = 0; f < n; f++) {
            String8 note = rt_fields[f].note;
            u64 at = rt_fields[f].off;
            if (note.size > 2 && Str8Match(Str8Suffix(note, 2), Str8Lit("->")) && at >= off0 && at + 8 <= off0 + got) {
                u64 v = GetLE(bytes + (at - off0), 8);
                String8 says = v ? word_says(map, p, arena, v) : Str8Lit("NULL");
                rt_fields[f].note = Str8F(arena, "%.*s %.*s", Str8Expand(note),
                                          Str8Expand(says.size ? says : Str8F(arena, "0x%llx", (unsigned long long)v)));
            }
        }
    }
    ChunkField *out = PushArrayNoZero(arena, ChunkField, n + got / 8 + 1);
    MemCopy(out, rt_fields, n * sizeof(ChunkField));
    u32 k = n;
    for (u32 w = 0; w + 8 <= got; w += 8) {
        u64 at = off0 + w;
        b32 taken = b_false;
        for (u32 f = 0; f < n && !taken; f++)
            taken = at < out[f].off + out[f].len && out[f].off < at + 8;
        if (taken)
            continue;
        String8 says = word_says(map, p, arena, GetLE(bytes + w, 8));
        if (says.size)
            out[k++] = (ChunkField){ at, 8, says };
    }
    *count = k;
    return out;
}

/* ---- writing what a page shows ---- */

/* how what is typed for a field is to be read, by what the page says of it: its note ends in its value, and
 * that is one of its bytes' readings. `r`: a float or a double; `n`: a whole number; `f`: not known (then a
 * point in what is typed says it). Taken for a whole number as it had no point, 600 typed into a double was
 * 2.96e-321 in the program, and -3 no number at all */
internal char edit_kind(String8 note, u8 const *bytes, u32 len) {
    usize space = Str8FindByteRev(note, ' ');
    String8 last = space == STR8_NOT_FOUND ? note : Str8Skip(note, space + 1);
    char buf[64], *end = 0;
    if (!last.size || last.size >= sizeof(buf))
        return 'f';
    MemCopy(buf, last.str, last.size);
    buf[last.size] = 0;
    b32 whole = b_true;
    for (usize i = buf[0] == '-'; i < last.size; i++)
        whole = whole && buf[i] >= '0' && buf[i] <= '9';
    u64 raw = GetLE(bytes, len);
    if (whole && last.size > (usize)(buf[0] == '-')) {
        u64 mask = len < 8 ? (1ull << (len * 8)) - 1 : ~0ull;
        u64 said = buf[0] == '-' ? (u64)strtoll(buf, 0, 10) : strtoull(buf, 0, 10);
        return (said & mask) == raw ? 'n' : 'f';
    }
    if (len != 4 && len != 8)
        return 'f';
    f64 said = strtod(buf, &end), is;
    if (end == buf || *end)
        return 'f';
    if (len == 4) {
        f32 f;
        u32 half = (u32)raw;
        MemCopy(&f, &half, 4);
        is = f;
        said = (f32)said;
    } else {
        MemCopy(&is, &raw, 8);
    }
    return said == is || (said != said && is != is) ? 'r' : 'f';
}

/* an id for a write: `b` (a byte) or a field's kind (edit_kind), where, its bytes as they are now, and
 * (`of`) the chunk they are in: where it begins and when it was born, and how many programs the process
 * has been (`~EXECS`). The bytes alone do not say whose
 * they are: a chunk freed and another allocated at its address, with the same bytes there (zeros, as a
 * rule), took a write or an undo meant for the first */
internal String8 edit_id(Arena *arena, char kind, u64 addr, u8 const *bytes, u32 len, String8 of) {
    char hex[17];
    for (u32 i = 0; i < len && i < 8; i++)
        snprintf(hex + i * 2, 3, "%02x", bytes[i]);
    return Str8F(arena, "%c%llx.%.*s%.*s", kind, (unsigned long long)addr, (int)(len * 2), hex, Str8Expand(of));
}

/* the chunk's part of an id: `@START:BORN` */
internal String8 edit_of(Arena *arena, Chunk const *c) {
    return c ? Str8F(arena, "@%llx:%llx", (unsigned long long)c->addr, (unsigned long long)c->born_ns) : Str8(0, 0);
}

internal b32 hex_bytes(String8 s, u8 *out, u32 *len, u32 max) {
    u32 n = 0, digits = 0, v = 0;
    for (usize i = 0; i < s.size; i++) {
        u8 c = s.str[i];
        if (c == ' ')
            continue;
        u32 d = c >= '0' && c <= '9'   ? c - '0'
                : c >= 'a' && c <= 'f' ? c - 'a' + 10
                : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                       : 16;
        if (d == 16 || n == max)
            return b_false;
        v = v * 16 + d;
        if (++digits == 2) {
            out[n++] = (u8)v;
            digits = v = 0;
        }
    }
    *len = n;
    return digits == 0 && n > 0;
}

b32 Map_PageWrite(Proc *p, Model *model, Arena *arena, String8 edit, String8 text, String8 *undo, String8 *message) {
    *undo = *message = Str8(0, 0);
    /* the id: KIND ADDR . BYTES-AS-THEY-WERE [@ CHUNK : BORN] ~ EXECS */
    usize tilde = Str8FindByte(edit, '~');
    String8 epoch = tilde != STR8_NOT_FOUND ? Str8Skip(edit, tilde) : Str8(0, 0);
    if (tilde != STR8_NOT_FOUND)
        edit = Str8Prefix(edit, tilde);
    usize dot = Str8FindByte(edit, '.'), at_sign = Str8FindByte(edit, '@');
    String8 of = at_sign != STR8_NOT_FOUND ? Str8Skip(edit, at_sign) : Str8(0, 0);
    if (at_sign != STR8_NOT_FOUND)
        edit = Str8Prefix(edit, at_sign);
    u8 was[8], now[8], want[8];
    u32 len = 0;
    char kind = edit.size ? (char)edit.str[0] : 0;
    if ((kind != 'b' && kind != 'f' && kind != 'r' && kind != 'n') || dot == STR8_NOT_FOUND ||
        !hex_bytes(Str8Skip(edit, dot + 1), was, &len, 8)) {
        *message = Str8Lit("not something a page gave to write");
        return b_false;
    }
    u64 addr = Str8ToU64(Str8Prefix(Str8Skip(edit, 1), dot - 1), 16);
    /* what to write: a byte's hex digits; a field's number (as wide as the field), or x: and its bytes */
    text = Str8Trim(text);
    u32 wlen = 0;
    b32 read = b_false;
    if (kind == 'b') {
        read = text.size <= 2 &&
               hex_bytes(text.size == 1 ? Str8F(arena, "0%.*s", Str8Expand(text)) : text, want, &wlen, 1);
        if (!read)
            *message = Str8Lit("a byte is two hex digits (3e)");
    } else if (Str8HasPrefix(text, Str8Lit("x:"))) {
        read = hex_bytes(Str8Skip(text, 2), want, &wlen, 8) && wlen == len;
        if (!read)
            *message = Str8F(arena, "after x:, %u bytes in hex", len);
    } else if (text.size > 63) {
        *message = Str8Lit("too long to be a number"); /* (cut at 63 characters, it would be another one) */
    } else if (text.size) {
        char buf[64], *end = 0;
        snprintf(buf, sizeof(buf), "%.*s", (int)text.size, text.str);
        b32 pointed = Str8FindByte(text, '.') != STR8_NOT_FOUND ||
                      (!Str8HasPrefix(text, Str8Lit("0x")) && Str8FindByte(text, 'e') != STR8_NOT_FOUND);
        b32 real = kind == 'r' || (kind != 'n' && pointed);
        u64 bits = 0;
        if (real && (len == 4 || len == 8)) {
            f64 d = strtod(buf, &end);
            f32 f = (f32)d;
            if (len == 8)
                MemCopy(&bits, &d, 8);
            else
                MemCopy(&bits, &f, 4);
            if (len == 4 && isinf(f) && !isinf(d))
                end = 0; /* (too big for it) */
        } else if (!real) {
            errno = 0;
            b32 minus = buf[0] == '-';
            bits = minus ? (u64)strtoll(buf, &end, 0) : strtoull(buf, &end, 0);
            /* It must fit the field: as an unsigned number, or as a negative one (down to the least a
             * signed field of that width holds). Not by its high bits alone: -3000000000 has an int's
             * high bits set and is no int, and was written as 1294967296 */
            i64 least = len < 8 ? -(i64)(1ull << (len * 8 - 1)) : INT64_MIN;
            u64 most = len < 8 ? (1ull << (len * 8)) - 1 : ~0ull;
            if (errno == ERANGE || (minus ? (i64)bits < least : bits > most))
                end = 0;
        }
        read = end && !*end;
        for (u32 i = 0; i < len; i++)
            want[i] = (u8)(bits >> (i * 8));
        wlen = len;
        if (!read)
            *message =
                kind == 'r' ? Str8Lit("a number (600, -1.5, 2e9) that fits it, or x: and its bytes in hex")
                : kind == 'n'
                    ? Str8F(arena, "a whole number that fits %u byte%s (12, -3, 0x1f), or x: and its bytes in hex", len,
                            len == 1 ? "" : "s")
                    : Str8F(arena, "a number that fits %u byte%s (12, -3, 0x1f%s), or x: and its bytes in hex", len,
                            len == 1 ? "" : "s", len == 4 || len == 8 ? ", 1.5" : "");
    } else {
        *message = Str8Lit("nothing to write");
    }
    if (!read)
        return b_false;
    /* of the program that is there now: one that started another in its place since the page was read
     * (exec) has that one's memory at the same addresses, and often the same bytes */
    if (epoch.size < 2 || Str8ToU64(Str8Skip(epoch, 1), 10) != Proc_Execs(p)) {
        *message = Str8Lit("the program has started another in its place since the page was read (exec): nothing "
                           "was written. Read the page again");
        return b_false;
    }
    /* still what the page showed, in a mapping that may be written */
    Mappings maps = Proc_Maps(p, arena);
    Mapping *m = Maps_Find(maps, addr);
    u8 *dst = now;
    u32 got = 0;
    Proc_ReadMany(p, &addr, &dst, &len, &got, 1);
    if (!m || !m->writable || got != len) {
        *message = Str8Lit("its memory is not there to write (read-only, unmapped, or the program is gone)");
        return b_false;
    }
    if (!MemMatch(now, was, len)) {
        String8 is = edit_id(arena, kind, addr, now, len, Str8(0, 0));
        *message = Str8F(arena, "it has changed since the page was read (it is %.*s now): read the page again",
                         Str8Expand(Str8Skip(is, Str8FindByte(is, '.') + 1)));
        return b_false;
    }
    /* and still the chunk the page was of: one that begins there, born when it was. (Asked with the
     * program stopped and its events all taken, by whoever calls.) A chunk the events never knew
     * (found: born before they began) cannot be asked for; it is gone only if another is there now */
    if (of.size > 1) {
        String8 rest = Str8Skip(of, 1), start = Str8Eat(&rest, ':');
        u64 begins = Str8ToU64(start, 16), born = Str8ToU64(rest, 16);
        Chunk is = Model_At(model, begins);
        if (is.size ? is.born_ns != born : born != BORN_BEFORE) {
            *message = Str8Lit("the chunk it was in is gone (freed; another may be at its address now): nothing "
                               "was written. Read the page again");
            return b_false;
        }
    }
    if (!Proc_Write(p, addr, want, len)) {
        *message = Str8Lit("the write was refused (the program's memory could not be written)");
        return b_false;
    }
    /* what puts it back: the same place, as it is now, its old bytes */
    String8 old_hex = Str8Skip(edit, dot + 1);
    of = Str8F(arena, "%.*s%.*s", Str8Expand(of), Str8Expand(epoch));
    *undo = Str8F(arena, "write\t%.*s\t\t%s%.*s", Str8Expand(edit_id(arena, kind, addr, want, len, of)),
                  kind != 'b' ? "x:" : "", Str8Expand(old_hex));
    return b_true;
}

/* ---- a page's spans: what is said of each piece of its text (lopan's protocol 3) ---- */

/* a piece of the text (a line, columns from 1) and what is said of it: its colour, the key the cursor
 * takes it by (pieces of one key light together), its note, where it leads (a node, and a page of it) */
typedef struct {
    u32 line, col, len;
    u32 cls; /* a colour (Paint_*); 0 none */
    String8 key, note, dst;
    String8 edit; /* an id for Map_PageWrite, if its bytes may be written */
    u64 page;
} Span;

typedef struct {
    Span *items;
    u32 count, cap;
} Spans;

internal Span *span_add(Spans *sp, Arena *arena, u32 line, u32 col, u32 len, u32 cls) {
    if (sp->count == sp->cap) {
        u32 cap = sp->cap ? sp->cap * 2 : 1024;
        Span *more = PushArrayNoZero(arena, Span, cap);
        MemCopy(more, sp->items, (usize)sp->count * sizeof(Span));
        sp->items = more;
        sp->cap = cap;
    }
    Span *x = &sp->items[sp->count++];
    *x = (Span){ line, col, len, cls, { 0 }, { 0 }, { 0 }, { 0 }, 0 };
    return x;
}

/* by line, then column, a wider one before the narrower ones it covers */
internal int span_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    Span const *x = a, *y = b;
    if (x->line != y->line)
        return x->line < y->line ? -1 : 1;
    if (x->col != y->col)
        return x->col < y->col ? -1 : 1;
    return x->len > y->len ? -1 : x->len < y->len;
}

/* LINE COL LEN CLASS [KEY [NOTE [DST [EDIT [PAGE]]]]], a line each: each field escaped as a field, the
 * fields after CLASS left out from the end when empty */
internal String8 spans_text(Arena *arena, Spans *sp) {
    Sort(sp->items, sp->count, sizeof(Span), span_cmp, 0);
    Out o = OutMake();
    for (u32 i = 0; i < sp->count; i++) {
        Span *x = &sp->items[i];
        OutF(&o, "%u\t%u\t%u\t", x->line, x->col, x->len);
        if (x->cls)
            OutF(&o, "%u", x->cls);
        u32 last = x->page ? 5 : x->edit.size ? 4 : x->dst.size ? 3 : x->note.size ? 2 : x->key.size ? 1 : 0;
        String8 more[4] = { x->key, x->note, x->dst, x->edit };
        for (u32 f = 1; f <= last; f++) {
            OutStr(&o, Str8Lit("\t"));
            if (f <= 4)
                OutField(&o, more[f - 1]);
            else
                OutF(&o, "%llu", (unsigned long long)x->page);
        }
        OutStr(&o, Str8Lit("\n"));
    }
    String8 text = Str8Copy(arena, OutString(&o));
    OutRelease(&o);
    return text;
}

b32 Map_Page(Map *map, Proc *p, b32 paused, Arena *arena, String8 id, u64 k, String8 *text, String8 *spans) {
    Build *b = &map->builds[map->cur];
    if (!b->look)
        return b_false; /* nothing built (or what was is forgotten: Map_Forget) */
    u64 addr = 0, size = 0;
    String8 where = Str8(0, 0);
    i64 ci = -1;
    if (id.size > 2 && Str8Match(Str8Prefix(id, 2), Str8Lit("0x")) && b->look->count) {
        addr = Str8ToU64(Str8Skip(id, 2), 16);
        ci = Look_ChunkAt(b->look->chunks, b->look->count, addr);
        if (ci < 0 || b->look->chunks[ci].addr != addr)
            return b_false;
        size = b->look->chunks[ci].size;
        where = b->look->sites[b->look->site[ci]].name;
        if (Str8Match(where, Str8Lit("(found)")))
            where = Str8Lit("walked"); /* no call site: found walking a runtime's heap */
    } else if (Str8HasPrefix(id, Str8Lit("map-"))) {
        /* a mapping without chunks (a library, a stack, Go's heap): its bytes as they are */
        addr = Str8ToU64(Str8Skip(id, 4), 16);
        for (u32 i = 0; i < b->span_count && !size; i++)
            if (b->span_lo[i] == addr)
                size = b->span_hi[i] - addr;
        if (!size)
            return b_false;
        where = Str8Lit("mapping");
    } else {
        return b_false;
    }
    u64 pages = (size + PAGE_BYTES - 1) / PAGE_BYTES;
    if (!k || k > pages)
        return b_false;
    u64 off0 = (k - 1) * PAGE_BYTES;
    u32 len = (u32)Min((u64)PAGE_BYTES, size - off0);
    u8 *bytes = PushArray(arena, u8, len + 8);
    u64 src = addr + off0;
    u32 got = 0;
    Proc_ReadMany(p, &src, &bytes, &len, &got, 1);
    /* what its bytes are, field by field: its runtime's say, then pointers and code anyone's are */
    u32 nfield = 0;
    String8 typed = Str8(0, 0);
    ChunkField *fields = page_fields(map, p, arena, ci >= 0 ? &b->look->chunks[ci] : 0,
                                     ci >= 0 ? b->look->sites[b->look->site[ci]].pc : 0, addr, addr + size, off0, bytes,
                                     got, &nfield, &typed);
    u32 *field_of = PushArray(arena, u32, got + 1); /* each byte's field + 1; 0: none */
    u8 *noted = PushArray(arena, u8, nfield + 1);   /* a field's note sent (on its first cell) */
    for (u32 f = 0; f < nfield; f++)
        for (u64 j = Max(fields[f].off, off0); j < fields[f].off + fields[f].len && j < off0 + got; j++)
            if (!field_of[j - off0])
                field_of[j - off0] = f + 1;

    Out out = OutMake();
    Spans sp = { 0 };
    u32 line_no = 0;
    Mapping *in = Maps_Find(b->look->maps, addr + off0);
    b32 writable = in && in->writable && got == len;
    /* glibc's header, the word before the chunk: its size with the header, and its flags */
    String8 malloc_head = Str8(0, 0);
    if (ci >= 0 && !b->look->chunks[ci].allocator && addr >= 8) {
        u8 word[8], *dst = word;
        u64 at = addr - 8;
        u32 want = 8, had = 0;
        Proc_ReadMany(p, &at, &dst, &want, &had, 1);
        u64 h = had == 8 ? GetLE(word, 8) : 0;
        if (h & ~7ull)
            malloc_head = Str8F(arena, "  (malloc: %llu B with its header%s%s%s)", (unsigned long long)(h & ~7ull),
                                h & 2 ? ", mapped alone" : "", h & 4 ? ", not the main arena" : "",
                                h & 1 ? "" : ", the chunk before it free");
    }
    if (typed.size)
        malloc_head = Str8F(arena, "  %.*s (its debug info)%.*s", Str8Expand(typed), Str8Expand(malloc_head));
    /* its first line: which page, where, of what; read now (a pause holds the map, not this) */
    String8 head = Str8F(arena, "page %llu of %llu  +%llx..+%llx  of 0x%llx  %.*s  %.*s%.*s%s", (unsigned long long)k,
                         (unsigned long long)pages, (unsigned long long)off0, (unsigned long long)(off0 + len),
                         (unsigned long long)addr, Str8Expand(where), Str8Expand(Map_SizeText(arena, size)),
                         Str8Expand(malloc_head), paused ? "  (read now, not at the pause)" : "");
    line_no++;
    OutStr(&out, head);
    OutStr(&out, Str8Lit("\n"));
    span_add(&sp, arena, line_no, 1,
             (u32)Str8F(arena, "page %llu of %llu", (unsigned long long)k, (unsigned long long)pages).size,
             Paint_Keyword);
    /* A chunk's links to it are those found in the chunks that are shown: a pointer is known by reading
     * the chunk it is in, and only chunks in sight are read. So none shown is not none: said here, or a
     * chunk that is held reads as one that is lost */
    if (ci >= 0 && k == 1) {
        /* (what is not looked for is said, where silence would read as "nothing does") */
        String8 note = Str8Lit("What points to it: only looked for among the chunks on screen. A variable or a "
                               "thread's stack may hold it too: which one is not looked for.");
        line_no++;
        OutStr(&out, note);
        OutStr(&out, Str8Lit("\n"));
        span_add(&sp, arena, line_no, 1, (u32)note.size, Paint_Comment);
    }
    if (!got) {
        line_no++;
        OutStr(&out, Str8Lit("(not readable)\n"));
        span_add(&sp, arena, line_no, 1, 14, Paint_Comment);
    }
    int digits = 4; /* the offsets as wide as the chunk's last, so the rows line up on every page */
    while (digits < 16 && (size - 1) >> (4 * digits))
        digits++;
    /* rows of 16, the pointers to chunks on the map in their colour and named after the row */
    u32 same = 0; /* rows like the one before, folded into one line (as hexdump does) */
    for (u32 off = 0; off < got; off += 16) {
        char line[176];
        MemSet(line, ' ', sizeof(line));
        u32 row = Min(16u, got - off);
        b32 like = off >= 16 && row == 16 && MemMatch(bytes + off, bytes + off - 16, 16);
        if (like && off + 16 < got) {
            same++;
            continue;
        }
        if (same) {
            String8 fold = Str8F(arena, "*  %u rows as the one above", same + (like ? 1 : 0));
            line_no++;
            OutStr(&out, fold);
            OutStr(&out, Str8Lit("\n"));
            span_add(&sp, arena, line_no, 1, (u32)fold.size, Paint_Comment);
            same = 0;
            if (like)
                continue;
        }
        int w0 = snprintf(line, 24, "+%0*llx", digits, (unsigned long long)(off0 + off));
        line[w0] = ' ';
        u32 hex0 = (u32)w0 + 2, asc0 = hex0 + 50;
        for (u32 j = 0; j < row; j++) {
            char hex[3];
            snprintf(hex, 3, "%02x", bytes[off + j]);
            u32 col = hex0 + j * 3 + (j >= 8);
            line[col] = hex[0];
            line[col + 1] = hex[1];
            line[asc0 + j] = (bytes[off + j] >= 32 && bytes[off + j] < 127) ? (char)bytes[off + j] : '.';
        }
        u32 n = asc0 + row;
        line_no++;
        span_add(&sp, arena, line_no, 1, (u32)w0, Paint_Comment);
        String8 tail = Str8(0, 0);
        String8 in_ptr[2] = { 0 }; /* what each word points to, if a chunk: said with each of its bytes */
        for (u32 w = 0; w + 8 <= row; w += 8) {
            u64 v = GetLE(bytes + off + w, 8);
            i64 to = v >= b->look->chunks[0].addr ? Look_ChunkAt(b->look->chunks, b->look->count, v) : -1;
            if (to < 0)
                continue;
            in_ptr[w / 8] = v == b->look->chunks[to].addr
                                ? Str8F(arena, "  in a pointer to 0x%llx", (unsigned long long)v)
                                : Str8F(arena, "  in a pointer to 0x%llx (0x%llx +%llu)", (unsigned long long)v,
                                        (unsigned long long)b->look->chunks[to].addr,
                                        (unsigned long long)(v - b->look->chunks[to].addr));
            u64 base = b->look->chunks[to].addr;
            String8 named = Str8F(arena, "0x%llx", (unsigned long long)base);
            /* a link over the whole pointer, and over its chunk's name after the row: to the chunk (the page
             * of it the pointer is in, if it is a big one), or to its bucket while that shows a summary */
            BuiltBucket *bk = &b->buckets[b->bucket_of[to]];
            String8 dst = bk->promoted ? named : bk->id;
            u64 page = bk->promoted && b->look->chunks[to].size > PAGE_BYTES ? (v - base) / PAGE_BYTES + 1 : 0;
            Span *over = span_add(&sp, arena, line_no, hex0 + w * 3 + (w >= 8) + 1, 23, Paint_Type);
            over->dst = dst;
            over->page = page;
            Span *name = span_add(&sp, arena, line_no, n + (u32)tail.size + 6, (u32)named.size, 0);
            name->dst = dst;
            name->page = page;
            tail = Str8F(arena, "%.*s  -> %.*s%s", Str8Expand(tail), Str8Expand(named), v == base ? "" : " (inside)");
        }
        /* a cell for each byte: its hex digits and its character, one key (its offset), so lopan's cursor
         * lights both. A byte in a field has the field's key, so all of its bytes light together. The
         * note goes once, on a key's first cell: lopan takes it for the others. A zero byte is greyed;
         * the rest take the colour of what is over them (a pointer's, the characters') */
        for (u32 j = 0; j < row; j++) {
            u64 at = off0 + off + j;
            u8 v = bytes[off + j];
            u32 fi = field_of[off + j];
            String8 key, note = Str8(0, 0);
            if (fi) {
                ChunkField *fd = &fields[fi - 1];
                key = Str8F(arena, "f%llx", (unsigned long long)fd->off);
                if (!noted[fi - 1]) {
                    note = Str8F(arena, "+0x%llx  %.*s", (unsigned long long)fd->off, Str8Expand(fd->note));
                    noted[fi - 1] = 1;
                }
            } else {
                key = Str8F(arena, "+%llx", (unsigned long long)at);
                String8 ch = v >= 32 && v < 127 ? Str8F(arena, " '%c'", (char)v) : Str8Lit("");
                note = Str8F(arena, "+0x%llx = 0x%02x %u%.*s%.*s", (unsigned long long)at, v, v, Str8Expand(ch),
                             Str8Expand(in_ptr[j / 8]));
            }
            Span *hex = span_add(&sp, arena, line_no, hex0 + j * 3 + (j >= 8) + 1, 2, v ? 0 : Paint_Comment);
            hex->key = key;
            hex->note = note;
            /* what may be written (its mapping lets it): a field of 1, 2, 4 or 8 bytes whole, as a number;
             * any other byte alone. The id says where, and what is there now: a write is refused if it is
             * not any more */
            if (writable) {
                ChunkField *fd = fi ? &fields[fi - 1] : 0;
                b32 scalar = fd && (fd->len == 1 || fd->len == 2 || fd->len == 4 || fd->len == 8) && fd->off >= off0 &&
                             fd->off + fd->len <= off0 + got;
                String8 of = Str8F(arena, "%.*s~%u", Str8Expand(edit_of(arena, ci >= 0 ? &b->look->chunks[ci] : 0)),
                                   Proc_Execs(p));
                hex->edit = scalar ? edit_id(arena, edit_kind(fd->note, bytes + (fd->off - off0), fd->len),
                                             addr + fd->off, bytes + (fd->off - off0), fd->len, of)
                                   : edit_id(arena, 'b', addr + at, &bytes[off + j], 1, of);
            }
            span_add(&sp, arena, line_no, asc0 + j + 1, 1, 0)->key = key;
        }
        span_add(&sp, arena, line_no, asc0 + 1, row, Paint_String);
        OutStr(&out, Str8(line, n));
        if (tail.size) {
            span_add(&sp, arena, line_no, n + 1, (u32)tail.size, Paint_Comment);
            OutStr(&out, tail);
        }
        OutStr(&out, Str8Lit("\n"));
    }
    if (got && got < len) {
        String8 more = Str8F(arena, "(the rest, %u bytes, not readable)", len - got);
        line_no++;
        OutStr(&out, more);
        OutStr(&out, Str8Lit("\n"));
        span_add(&sp, arena, line_no, 1, (u32)more.size, Paint_Comment);
    }
    *text = Str8Copy(arena, OutString(&out));
    *spans = spans_text(arena, &sp);
    OutRelease(&out);
    return b_true;
}
