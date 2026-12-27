/*
 * A chunk's pages (lopan's pager, through `files`: `ID K`): its bytes unfolded, 4 KB a page, in rows of 16, read now;
 * and what each byte is, field by field (a cell for lopan's cursor: its key, its note). What a field is
 * its runtime says (Runtime.fields: a Python object's, a Go struct's...), else its debug info
 * (heap_dwarf.c), else what anyone's bytes can be: a pointer to a chunk on the map, to code (its
 * function), into a mapping (a thread's stack, a library's variable).
 *
 * A block or a region has pages, too: those of its chunks, one after another; and a tab of values, its chunks
 * as tables, a row each.
 *
 * The same pages are a tab of lopan's editor (`ID K bytes`), and beside them stands its panel: of the cell
 * under the cursor, the object it is in with all its fields, where that is declared and was allocated, and
 * what points to it.
 */

#define _GNU_SOURCE
#include "heap_map.h"
#include "heap_rt.h"

#include <errno.h>
#include <limits.h>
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

typedef struct {
    ChunkField *items;
    u32 count;
    u32 by_runtime; /* the first of them are a runtime's: how many */
    String8 type;   /* by its debug info; empty if not known */
} PageFields;

/* the fields of a page of chunk c, or (c 0) of the mapping [lo, hi): its runtime's, then each aligned
 * word that points somewhere the others leave */
internal PageFields page_fields(Map *map, Proc *p, Arena *arena, Chunk const *c, u64 site_pc, u64 lo, u64 hi, u64 off0,
                                u8 const *bytes, u32 got) {
    PageFields all = { 0 };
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
    all.by_runtime = n;
    if (c && !n) {
        n = Dwarf_ChunkFields(p, b->look->maps, c, site_pc, b->look->chunks, b->look->count, &asked, arena, &rt_fields,
                              &all.type);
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
    all.items = out;
    all.count = k;
    return all;
}

/* ---- writing what a page shows ---- */

/* the most bytes one write may be of (a text) */
#define WRITE_MAX 256

/* what a write is of, the first letter of its id: what is typed is read by it */
enum {
    Write_Byte = 'b',  /* its two hex digits */
    Write_Whole = 'n', /* a whole number */
    Write_Real = 'r',  /* a float or a double */
    Write_Field = 'f', /* a number of a kind not known: a point in what is typed says it */
    Write_Enum = 'e',  /* one of the names at the id's end (`=NAME:VALUE,...`), or a number */
    Write_Bool = 'y',  /* one of the names, or its number: no other */
    Write_Text = 't',  /* letters; a 0 after them, and the rest stays */
    Write_Raw = 'x',   /* bytes in hex after `x:` (how a text is put back) */
};

/* how what is typed for a field is to be read, by what the page says of it: its note ends in its value, and
 * that is one of its bytes' readings. Taken for a whole number as it had no point, 600 typed into a double was
 * 2.96e-321 in the program, and -3 no number at all */
internal char edit_kind(String8 note, u8 const *bytes, u32 len) {
    usize space = Str8FindByteRev(note, ' ');
    String8 last = space == STR8_NOT_FOUND ? note : Str8Skip(note, space + 1);
    char buf[64], *end = 0;
    if (!last.size || last.size >= sizeof(buf))
        return Write_Field;
    MemCopy(buf, last.str, last.size);
    buf[last.size] = 0;
    b32 whole = b_true;
    for (usize i = buf[0] == '-'; i < last.size; i++)
        whole = whole && buf[i] >= '0' && buf[i] <= '9';
    u64 raw = GetLE(bytes, len);
    if (whole && last.size > (usize)(buf[0] == '-')) {
        u64 mask = len < 8 ? (1ull << (len * 8)) - 1 : ~0ull;
        u64 said = buf[0] == '-' ? (u64)strtoll(buf, 0, 10) : strtoull(buf, 0, 10);
        return (said & mask) == raw ? Write_Whole : Write_Field;
    }
    if (len != 4 && len != 8)
        return Write_Field;
    f64 said = strtod(buf, &end), is;
    if (end == buf || *end)
        return Write_Field;
    if (len == 4) {
        f32 f;
        u32 half = (u32)raw;
        MemCopy(&f, &half, 4);
        is = f;
        said = (f32)said;
    } else {
        MemCopy(&is, &raw, 8);
    }
    return said == is || (said != said && is != is) ? Write_Real : Write_Field;
}

/* an id for a write: its kind (Write_*), where, its bytes as they are now, and
 * (`of`) the chunk they are in: where it begins and when it was born, and how many programs the process
 * has been (`~EXECS`). The bytes alone do not say whose
 * they are: a chunk freed and another allocated at its address, with the same bytes there (zeros, as a
 * rule), took a write or an undo meant for the first */
internal String8 edit_id(Arena *arena, char kind, u64 addr, u8 const *bytes, u32 len, String8 of) {
    char hex[WRITE_MAX * 2 + 1] = "";
    len = Min(len, (u32)WRITE_MAX);
    for (u32 i = 0; i < len; i++)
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
    /* the id: KIND ADDR . BYTES-AS-THEY-WERE [@ CHUNK : BORN] ~ EXECS [= NAME : VALUE , ...] */
    usize equals = Str8FindByte(edit, '=');
    String8 names = equals != STR8_NOT_FOUND ? Str8Skip(edit, equals + 1) : Str8(0, 0);
    if (equals != STR8_NOT_FOUND)
        edit = Str8Prefix(edit, equals);
    usize tilde = Str8FindByte(edit, '~');
    String8 epoch = tilde != STR8_NOT_FOUND ? Str8Skip(edit, tilde) : Str8(0, 0);
    if (tilde != STR8_NOT_FOUND)
        edit = Str8Prefix(edit, tilde);
    usize dot = Str8FindByte(edit, '.'), at_sign = Str8FindByte(edit, '@');
    String8 of = at_sign != STR8_NOT_FOUND ? Str8Skip(edit, at_sign) : Str8(0, 0);
    if (at_sign != STR8_NOT_FOUND)
        edit = Str8Prefix(edit, at_sign);
    u8 was[WRITE_MAX], now[WRITE_MAX], want[WRITE_MAX];
    u32 len = 0;
    char kind = edit.size ? (char)edit.str[0] : 0;
    b32 wide = kind == Write_Text || kind == Write_Raw;
    b32 number =
        kind == Write_Whole || kind == Write_Real || kind == Write_Field || kind == Write_Enum || kind == Write_Bool;
    if ((!wide && !number && kind != Write_Byte) || dot == STR8_NOT_FOUND ||
        !hex_bytes(Str8Skip(edit, dot + 1), was, &len, wide ? WRITE_MAX : 8)) {
        *message = Str8Lit("not something a page gave to write");
        return b_false;
    }
    u64 addr = Str8ToU64(Str8Prefix(Str8Skip(edit, 1), dot - 1), 16);
    /* what to write: a byte's hex digits; a field's number (as wide as the field), or x: and its bytes */
    if (kind != Write_Text)
        text = Str8Trim(text);
    if (kind == Write_Enum || kind == Write_Bool) {
        /* a name's value, then as any number */
        String8 choices = Str8(0, 0);
        b32 found = b_false;
        for (String8 rest = names; rest.size;) {
            /* (at the last `:`, as a language may write a name with its scope, `Kind::Red`) */
            String8 choice = Str8Eat(&rest, ',');
            usize colon = Str8FindByteRev(choice, ':');
            if (colon == STR8_NOT_FOUND)
                continue;
            String8 name = Str8Prefix(choice, colon), value = Str8Skip(choice, colon + 1);
            choices = Str8F(arena, "%.*s%.*s, ", Str8Expand(choices), Str8Expand(name));
            if (Str8Match(name, text) || (kind == Write_Bool && Str8Match(value, text))) {
                text = value;
                found = b_true;
                break;
            }
        }
        u8 first = text.size ? text.str[0] : 0;
        b32 number_typed = (first >= '0' && first <= '9') || first == '-';
        if (!found && (kind == Write_Bool || !number_typed)) {
            *message = kind == Write_Bool ? Str8Lit("false or true")
                       : names.size       ? Str8F(arena, "one of %.*sor a number", Str8Expand(choices))
                                          : Str8Lit("a number: its names are too many to be read here");
            return b_false;
        }
    }
    u32 wlen = 0;
    b32 read = b_false;
    if (kind == Write_Text) {
        /* as it is shown, in quotes, or without; a 0 stays at its end */
        if (text.size >= 2 && text.str[0] == '"' && text.str[text.size - 1] == '"')
            text = Str8Prefix(Str8Skip(text, 1), text.size - 2);
        read = text.size < len;
        if (read) {
            /* what is after its 0 is not shown, so it is not written over: it may be another text */
            MemCopy(want, was, len);
            MemCopy(want, text.str, text.size);
            want[text.size] = 0;
            wlen = len;
        } else {
            *message = Str8F(arena, "too long: %u letters fit, and a 0 after them", len - 1);
        }
    } else if (kind == Write_Raw) {
        read =
            Str8HasPrefix(text, Str8Lit("x:")) && hex_bytes(Str8Skip(text, 2), want, &wlen, WRITE_MAX) && wlen == len;
        if (!read)
            *message = Str8F(arena, "x: and %u bytes in hex", len);
    } else if (kind == Write_Byte) {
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
        b32 real = kind == Write_Real || (kind == Write_Field && pointed);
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
                kind == Write_Real ? Str8Lit("a number (600, -1.5, 2e9) that fits it, or x: and its bytes in hex")
                : kind == Write_Whole || kind == Write_Enum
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
    char back = kind == Write_Text ? Write_Raw : kind == Write_Enum || kind == Write_Bool ? Write_Whole : kind;
    *undo = Str8F(arena, "write\t%.*s\t\t%s%.*s", Str8Expand(edit_id(arena, back, addr, want, len, of)),
                  back == Write_Byte ? "" : "x:", Str8Expand(old_hex));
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
    u64 tab_page; /* that page as one of the editor's tab of bytes (the node has it); 0: it says none */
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
    *x = (Span){ line, col, len, cls, { 0 }, { 0 }, { 0 }, { 0 }, 0, 0 };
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

/* LINE COL LEN CLASS [KEY [NOTE [DST [EDIT [PAGE [TAB [K]]]]]]], a line each: each field escaped as a field, the
 * fields after CLASS left out from the end when empty */
internal String8 spans_text(Arena *arena, Spans *sp) {
    Sort(sp->items, sp->count, sizeof(Span), span_cmp, 0);
    Out o = OutMake();
    for (u32 i = 0; i < sp->count; i++) {
        Span *x = &sp->items[i];
        OutF(&o, "%u\t%u\t%u\t", x->line, x->col, x->len);
        if (x->cls)
            OutF(&o, "%u", x->cls);
        u32 last = x->tab_page    ? 7
                   : x->page      ? 5
                   : x->edit.size ? 4
                   : x->dst.size  ? 3
                   : x->note.size ? 2
                   : x->key.size  ? 1
                                  : 0;
        String8 more[4] = { x->key, x->note, x->dst, x->edit };
        for (u32 f = 1; f <= last; f++) {
            OutStr(&o, Str8Lit("\t"));
            if (f <= 4)
                OutField(&o, more[f - 1]);
            else if (f == 5 && x->page)
                OutF(&o, "%llu", (unsigned long long)x->page);
            else if (f == 6)
                OutStr(&o, Str8Lit(TAB_BYTES));
            else if (f == 7)
                OutF(&o, "%llu", (unsigned long long)x->tab_page);
        }
        OutStr(&o, Str8Lit("\n"));
    }
    String8 text = Str8Copy(arena, OutString(&o));
    OutRelease(&o);
    return text;
}

/* a text being written, with what is said of its pieces */
typedef struct {
    Arena *arena;
    Out out;
    Spans spans;
    u32 line, col;    /* where the next piece goes, from 1 */
    u32 wider;        /* so many more bytes than places are on this line (é is two bytes in one place) */
    String8 key_tail; /* a panel's: whose its fields' keys are, where the page beside it has several chunks */
} Pen;

/* how many places a text takes on its line */
internal u32 cells(String8 text) {
    u32 places = 0;
    for (usize i = 0; i < text.size; i++)
        if ((text.str[i] & 0xc0) != 0x80) /* where a letter begins */
            places += Utf8Cells(text.str + i, text.size - i);
    return places;
}

internal Span *pen_put(Pen *pen, String8 text, u32 cls) {
    Span *span = span_add(&pen->spans, pen->arena, pen->line, pen->col, (u32)text.size, cls);
    OutStr(&pen->out, text);
    pen->col += (u32)text.size;
    pen->wider += (u32)text.size - cells(text);
    return span;
}

internal void pen_newline(Pen *pen) {
    OutStr(&pen->out, Str8Lit("\n"));
    pen->line++;
    pen->col = 1;
    pen->wider = 0;
}

/* a link to the chunk at index `to` of the look: to it (the page of it that v is in, if it is a big one), or
 * to its bucket while that shows a summary */
internal void span_link(Build *b, Arena *arena, Span *span, i64 to, u64 v) {
    Chunk const *c = &b->look->chunks[to];
    BuiltBucket *bucket = &b->buckets[b->bucket_of[to]];
    if (!bucket->promoted) {
        span->dst = bucket->id;
        return;
    }
    span->dst = Str8F(arena, "0x%llx", (unsigned long long)c->addr);
    span->tab_page = (v - c->addr) / PAGE_BYTES + 1;
    span->page = c->size > PAGE_BYTES ? span->tab_page : 0;
}

/* what a node with pages is: a chunk (its index in the look), or a mapping without chunks (chunk -1) */
typedef struct {
    i64 chunk;
    u64 addr, size;
    String8 where; /* who allocated it */
} Paged;

internal b32 paged_find(Build *b, String8 id, Paged *out) {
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
    *out = (Paged){ ci, addr, size, where };
    return b_true;
}

/* glibc's header, the word before the chunk: its size with the header, and its flags; empty if not its */
internal String8 malloc_header(Build *b, Proc *p, Arena *arena, Paged const *of) {
    if (of->chunk < 0 || b->look->chunks[of->chunk].allocator || of->addr < 8)
        return Str8(0, 0);
    b32 ok;
    u64 h = Rt_ReadWord(p, of->addr - 8, &ok);
    if (!ok || !(h & ~7ull))
        return Str8(0, 0);
    return Str8F(arena, "malloc: %llu B with its header%s%s%s", (unsigned long long)(h & ~7ull),
                 h & 2 ? ", mapped alone" : "", h & 4 ? ", not the main arena" : "",
                 h & 1 ? "" : ", the chunk before it free");
}

/* what a field of a known kind is written by (its bytes: `len` of them); empty if it is of no size that can be */
internal String8 field_edit(Arena *arena, ValueKind kind, u64 addr, u8 const *bytes, u32 len, String8 of) {
    if (kind == Value_Text)
        return len > 1 && len <= WRITE_MAX ? edit_id(arena, Write_Text, addr, bytes, len, of) : Str8(0, 0);
    if (len != 1 && len != 2 && len != 4 && len != 8)
        return Str8(0, 0);
    return edit_id(arena, kind == Value_Real ? Write_Real : Write_Whole, addr, bytes, len, of);
}

/* the part of an id that says whose its bytes are: the chunk, and the program */
internal String8 edit_whose(Build *b, Proc *p, Arena *arena, i64 chunk) {
    return Str8F(arena, "%.*s~%u", Str8Expand(edit_of(arena, chunk >= 0 ? &b->look->chunks[chunk] : 0)), Proc_Execs(p));
}

/* some bytes of a chunk (or a mapping), to be written as rows */
typedef struct {
    Paged const *of;
    PageFields const *said; /* what they are */
    u64 off0;               /* from where in it */
    u8 const *bytes;
    u32 got, len; /* how many could be read, of how many */
    b32 tab;
    String8 key_tail; /* after each cell's key: whose it is, where a page has several */
    int digits;       /* an offset's, on all of the page: the rows stand under the numbers at its top (page_ruler) */
} PageRows;

/* as many digits as the last offset in so many bytes has: the rows line up on every page */
internal int offset_digits(u64 size) {
    int digits = 4;
    while (digits < 16 && size && (size - 1) >> (4 * digits))
        digits++;
    return digits;
}

/* over the rows, which byte of the 16 stands where: `00 01 ... 0f`, and over the letters. A heading from the line's
 * beginning, so that lopan keeps it in sight */
internal void page_ruler(Pen *pen, int digits) {
    Out o = OutMake();
    OutF(&o, "%*s", 1 + digits + 2, "");
    for (u32 j = 0; j < 16; j++)
        OutF(&o, "%02x%s", j, j == 7 ? "  " : j == 15 ? "" : " ");
    pen_put(pen, OutString(&o), Paint_Heading);
    /* (no part of the heading: one of three columns would be a table's, and its rows striped) */
    OutStr(&pen->out, Str8Lit("  "));
    pen->col += 2;
    pen_put(pen, Str8Lit("0123456789abcdef"), Paint_Comment);
    pen_newline(pen);
    OutRelease(&o);
}

/* the bytes in rows of 16, a cell for each byte or field */
internal void page_rows(Pen *pen, Map *map, Proc *p, PageRows const *rows) {
    Build *b = &map->builds[map->cur];
    Arena *arena = pen->arena;
    PageFields const *said = rows->said;
    u8 const *bytes = rows->bytes;
    u64 addr = rows->of->addr, off0 = rows->off0;
    u32 got = rows->got, len = rows->len;
    b32 tab = rows->tab;
    Mapping *in = Maps_Find(b->look->maps, addr + off0);
    b32 writable = in && in->writable && got == len;
    String8 whose = edit_whose(b, p, arena, rows->of->chunk);
    ChunkField *fields = said->items;
    u32 nfield = said->count;
    u32 *field_of = PushArray(arena, u32, got + 1); /* each byte's field + 1; 0: none */
    u8 *noted = PushArray(arena, u8, nfield + 1);   /* a field's note sent (on its first cell) */
    for (u32 f = 0; f < nfield; f++)
        for (u64 j = Max(fields[f].off, off0); j < fields[f].off + fields[f].len && j < off0 + got; j++)
            if (!field_of[j - off0])
                field_of[j - off0] = f + 1;

    if (!got) {
        pen_put(pen, Str8Lit("(not readable)"), Paint_Comment);
        pen_newline(pen);
    }
    int digits = rows->digits;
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
            pen_put(pen, fold, Paint_Comment);
            pen_newline(pen);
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
        u32 line_no = pen->line;
        span_add(&pen->spans, arena, line_no, 1, (u32)w0, Paint_Comment);
        String8 tail = Str8(0, 0);
        b32 leads[2] = { 0 };      /* and whether it leads anywhere known */
        String8 in_ptr[2] = { 0 }; /* what each word points to, if a chunk: said with each of its bytes */
        for (u32 w = 0; w + 8 <= row; w += 8) {
            u64 v = GetLE(bytes + off + w, 8);
            i64 to = v >= b->look->chunks[0].addr ? Look_ChunkAt(b->look->chunks, b->look->count, v) : -1;
            leads[w / 8] = to >= 0 || (v >= 4096 && Maps_Find(b->look->maps, v));
            if (to < 0)
                continue;
            in_ptr[w / 8] = v == b->look->chunks[to].addr
                                ? Str8F(arena, "  in a pointer to 0x%llx", (unsigned long long)v)
                                : Str8F(arena, "  in a pointer to 0x%llx (0x%llx +%llu)", (unsigned long long)v,
                                        (unsigned long long)b->look->chunks[to].addr,
                                        (unsigned long long)(v - b->look->chunks[to].addr));
            u64 base = b->look->chunks[to].addr;
            String8 named = Str8F(arena, "0x%llx", (unsigned long long)base);
            /* In the editor its bytes are bytes like others, in a colour of their own: the panel says where it leads,
             * and is the way there. Else a link over the whole of it, and over its chunk's name after the row */
            if (tab)
                continue;
            span_link(b, arena, span_add(&pen->spans, arena, line_no, hex0 + w * 3 + (w >= 8) + 1, 23, Paint_Type), to,
                      v);
            span_link(b, arena, span_add(&pen->spans, arena, line_no, n + (u32)tail.size + 6, (u32)named.size, 0), to,
                      v);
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
                key = Str8F(arena, "f%llx%.*s", (unsigned long long)fd->off, Str8Expand(rows->key_tail));
                if (!noted[fi - 1]) {
                    note = Str8F(arena, "+0x%llx  %.*s", (unsigned long long)fd->off, Str8Expand(fd->note));
                    noted[fi - 1] = 1;
                }
            } else {
                key = Str8F(arena, "+%llx%.*s", (unsigned long long)at, Str8Expand(rows->key_tail));
                String8 ch = v >= 32 && v < 127 ? Str8F(arena, " '%c'", (char)v) : Str8Lit("");
                note = Str8F(arena, "+0x%llx = 0x%02x %u%.*s%.*s", (unsigned long long)at, v, v, Str8Expand(ch),
                             Str8Expand(in_ptr[j / 8]));
            }
            Span *hex = span_add(&pen->spans, arena, line_no, hex0 + j * 3 + (j >= 8) + 1, 2,
                                 tab && leads[j / 8] ? Paint_Type
                                 : v                 ? 0
                                                     : Paint_Comment);
            hex->key = key;
            hex->note = note;
            /* what may be written (its mapping lets it): a field of 1, 2, 4 or 8 bytes whole, as a number;
             * any other byte alone. The id says where, and what is there now: a write is refused if it is
             * not any more */
            if (writable) {
                ChunkField *fd = fi ? &fields[fi - 1] : 0;
                b32 whole = fd && fd->off >= off0 && fd->off + fd->len <= off0 + got;
                if (whole && (fd->len == 1 || fd->len == 2 || fd->len == 4 || fd->len == 8)) {
                    u8 const *of_field = bytes + (fd->off - off0);
                    hex->edit = edit_id(arena, edit_kind(fd->note, of_field, fd->len), addr + fd->off, of_field,
                                        fd->len, whose);
                } else {
                    hex->edit = edit_id(arena, Write_Byte, addr + at, &bytes[off + j], 1, whose);
                }
            }
            span_add(&pen->spans, arena, line_no, asc0 + j + 1, 1, tab && leads[j / 8] ? Paint_Type : 0)->key = key;
        }
        span_add(&pen->spans, arena, line_no, asc0 + 1, row, Paint_String);
        OutStr(&pen->out, Str8(line, n));
        if (tail.size) {
            span_add(&pen->spans, arena, line_no, n + 1, (u32)tail.size, Paint_Comment);
            OutStr(&pen->out, tail);
        }
        pen_newline(pen);
    }
    if (got && got < len) {
        String8 more = Str8F(arena, "(the rest, %u bytes, not readable)", len - got);
        pen_put(pen, more, Paint_Comment);
        pen_newline(pen);
    }
}

/* the chunks under a box that is no chunk (a block's, a region's, a call site's), by address, as one long
 * row of bytes: each begins where the one before ends, whatever lies between them in memory */
typedef struct {
    u32 *chunks; /* their indexes in the look */
    u64 *starts; /* where each begins in that row */
    u32 count;
    u64 total; /* how long it is (a chunk of no bytes takes one, to have a place) */
    b32 apart; /* chunks of other boxes lie between them */
} Block;

internal b32 block_find(Build *b, Arena *arena, String8 id, Block *out) {
    MemZero(out, sizeof(*out));
    Look *look = b->look;
    if (!look || !b->bucket_of || !look->count)
        return b_false;
    /* a bucket's id is its group's, `/`, and where it is */
    u8 *under = PushArray(arena, u8, b->bucket_count + 1);
    b32 any = b_false;
    for (u32 i = 0; i < b->bucket_count; i++) {
        String8 in = b->buckets[i].id;
        under[i] = Str8Match(in, id) || (in.size > id.size && Str8HasPrefix(in, id) && in.str[id.size] == '/');
        any = any || under[i];
    }
    if (!any)
        return b_false;
    out->chunks = PushArrayNoZero(arena, u32, look->count);
    out->starts = PushArrayNoZero(arena, u64, look->count);
    for (u32 i = 0; i < look->count; i++) {
        if (!under[b->bucket_of[i]])
            continue;
        out->apart = out->apart || (out->count && out->chunks[out->count - 1] + 1 != i);
        out->chunks[out->count] = i;
        out->starts[out->count++] = out->total;
        out->total += Max(look->chunks[i].size, 1ull);
    }
    return out->count > 0;
}

/* the last of its chunks that begins at `at` of the row or before */
internal u32 block_at(Block const *block, u64 at) {
    u32 after = SortedAfterKeys(block->starts, block->count, at);
    return after ? after - 1 : 0;
}

internal b32 block_page(Map *map, Proc *p, b32 paused, Arena *arena, String8 id, u64 k, b32 tab, String8 *text,
                        String8 *spans) {
    enum {
        GAP_SAID = 64 /* more between two chunks than malloc's own header and what it rounds up to */
    };
    Build *b = &map->builds[map->cur];
    Look *look = b->look;
    Block block;
    if (!k || !block_find(b, arena, id, &block) || (k - 1) >= (block.total + PAGE_BYTES - 1) / PAGE_BYTES)
        return b_false;
    u64 from = (k - 1) * PAGE_BYTES, to = Min(from + PAGE_BYTES, block.total);
    u32 first = block_at(&block, from), last = block_at(&block, to - 1);

    Pen pen = { .arena = arena, .out = OutMake(), .line = 1, .col = 1 };
    pen_put(&pen,
            Str8F(arena, "%u chunk%s, by address%s%s", block.count, block.count == 1 ? "" : "s",
                  block.apart ? "; others lie between them in memory" : "",
                  paused ? "; read now, not at the pause" : ""),
            Paint_Comment);
    pen_newline(&pen);

    /* the bytes of all of them, read at once */
    u32 shown = last - first + 1;
    u64 *src = PushArrayNoZero(arena, u64, shown), *offs = PushArrayNoZero(arena, u64, shown);
    u8 **bytes = PushArrayNoZero(arena, u8 *, shown);
    u32 *lens = PushArrayNoZero(arena, u32, shown), *got = PushArray(arena, u32, shown);
    for (u32 i = 0; i < shown; i++) {
        Chunk const *c = &look->chunks[block.chunks[first + i]];
        u64 start = block.starts[first + i];
        offs[i] = from > start ? from - start : 0;
        lens[i] = (u32)(Min(c->size, to - start) - Min(offs[i], c->size));
        src[i] = c->addr + offs[i];
        bytes[i] = PushArray(arena, u8, lens[i] + 8);
    }
    Proc_ReadMany(p, src, bytes, lens, got, shown);

    int digits = 4;
    for (u32 i = 0; i < shown; i++)
        digits = Max(digits, offset_digits(look->chunks[block.chunks[first + i]].size));
    if (tab)
        page_ruler(&pen, digits);
    for (u32 i = 0; i < shown; i++) {
        u32 at = block.chunks[first + i];
        Chunk const *c = &look->chunks[at];
        Site const *site = &look->sites[look->site[at]];
        String8 where = Str8Match(site->name, Str8Lit("(found)")) ? Str8Lit("walked") : site->name;
        if (first + i && block.chunks[first + i - 1] + 1 == at && !offs[i]) {
            Chunk const *before = &look->chunks[at - 1];
            u64 gap = c->addr - Min(before->addr + before->size, c->addr);
            Mapping *in = Maps_Find(look->maps, c->addr);
            if (gap > GAP_SAID && in && in->lo <= before->addr) {
                pen_put(&pen, Str8F(arena, "%.*s with no chunk in it", Str8Expand(Map_SizeText(arena, gap))),
                        Paint_Comment);
                pen_newline(&pen);
            }
        }
        PageFields said = { 0 };
        if (got[i])
            said = page_fields(map, p, arena, c, site->pc, c->addr, c->addr + c->size, offs[i], bytes[i], got[i]);

        /* Whose the rows under it are. A place in from the line's beginning: what stays in sight above is the numbers
         * of the bytes (page_ruler), and lopan keeps the last heading that begins a line */
        OutStr(&pen.out, Str8Lit(" "));
        pen.col++;
        pen_put(&pen, said.type.size ? said.type : where, Paint_Heading);
        OutStr(&pen.out, Str8Lit("  "));
        pen.col += 2;
        span_link(b, arena, pen_put(&pen, Str8F(arena, "0x%llx", (unsigned long long)c->addr), Paint_Type), at,
                  c->addr);
        String8 more = Str8F(arena, "  %.*s%s%.*s", Str8Expand(Map_SizeText(arena, c->size)),
                             said.type.size ? ", " : "", Str8Expand(said.type.size ? where : Str8(0, 0)));
        if (offs[i])
            more = Str8F(arena, "%.*s, from +0x%llx on", Str8Expand(more), (unsigned long long)offs[i]);
        pen_put(&pen, more, Paint_Comment);
        pen_newline(&pen);
        if (c->size) {
            Paged of = { at, c->addr, c->size, where };
            String8 key_tail = Str8F(arena, "@%llx", (unsigned long long)c->addr);
            page_rows(&pen, map, p,
                      &(PageRows){ &of, &said, offs[i], bytes[i], got[i], lens[i], tab, key_tail, digits });
        }
    }
    *text = Str8Copy(arena, OutString(&pen.out));
    *spans = spans_text(arena, &pen.spans);
    OutRelease(&pen.out);
    return b_true;
}

b32 Map_Page(Map *map, Proc *p, b32 paused, Arena *arena, String8 id, u64 k, b32 tab, String8 *text, String8 *spans) {
    Build *b = &map->builds[map->cur];
    Paged of;
    if (!paged_find(b, id, &of))
        return block_page(map, p, paused, arena, id, k, tab, text, spans);
    i64 ci = of.chunk;
    u64 addr = of.addr, size = of.size;
    String8 where = of.where;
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
    PageFields said =
        page_fields(map, p, arena, ci >= 0 ? &b->look->chunks[ci] : 0,
                    ci >= 0 ? b->look->sites[b->look->site[ci]].pc : 0, addr, addr + size, off0, bytes, got);

    Pen pen = { .arena = arena, .out = OutMake(), .line = 1, .col = 1 };
    String8 header = malloc_header(b, p, arena, &of);
    String8 malloc_head = header.size ? Str8F(arena, "  (%.*s)", Str8Expand(header)) : Str8(0, 0);
    if (said.type.size)
        malloc_head =
            Str8F(arena, "  %.*s%s%.*s", Str8Expand(said.type),
                  Str8FindSubstr(said.type, Str8Lit("as you chose")) == STR8_NOT_FOUND ? " (its debug info)" : "",
                  Str8Expand(malloc_head));
    /* its first line: which page, where, of what; read now (a pause holds the map, not this) */
    String8 head = Str8F(arena, "page %llu of %llu  +%llx..+%llx  of 0x%llx  %.*s  %.*s%.*s%s", (unsigned long long)k,
                         (unsigned long long)pages, (unsigned long long)off0, (unsigned long long)(off0 + len),
                         (unsigned long long)addr, Str8Expand(where), Str8Expand(Map_SizeText(arena, size)),
                         Str8Expand(malloc_head), paused ? "  (read now, not at the pause)" : "");
    u32 head_len = (u32)Str8F(arena, "page %llu of %llu", (unsigned long long)k, (unsigned long long)pages).size;
    if (tab) {
        /* the window says which page itself, and the panel the rest */
        String8 what = said.type.size ? said.type : ci >= 0 ? where : Str8Lit("a mapping");
        head = Str8F(arena, "%.*s, %.*s at 0x%llx%s%.*s%s", Str8Expand(what), Str8Expand(Map_SizeText(arena, size)),
                     (unsigned long long)addr, header.size ? "; " : "", Str8Expand(header),
                     paused ? "; read now, not at the pause" : "");
        head_len = (u32)head.size;
    }
    pen_put(&pen, Str8Prefix(head, head_len), tab ? Paint_Comment : Paint_Keyword);
    OutStr(&pen.out, Str8Skip(head, head_len));
    pen_newline(&pen);
    /* A chunk's links to it are those found in the chunks that are shown: a pointer is known by reading
     * the chunk it is in, and only chunks in sight are read. So none shown is not none: said here, or a
     * chunk that is held reads as one that is lost */
    if (ci >= 0 && k == 1 && !tab) {
        /* (what is not looked for is said, where silence would read as "nothing does") */
        String8 note = Str8Lit("What points to it: only looked for among the chunks on screen. A variable or a "
                               "thread's stack may hold it too: which one is not looked for.");
        pen_put(&pen, note, Paint_Comment);
        pen_newline(&pen);
    }
    if (tab && got)
        page_ruler(&pen, offset_digits(size));
    page_rows(&pen, map, p, &(PageRows){ &of, &said, off0, bytes, got, len, tab, { 0 }, offset_digits(size) });
    *text = Str8Copy(arena, OutString(&pen.out));
    *spans = spans_text(arena, &pen.spans);
    OutRelease(&pen.out);
    return b_true;
}

/* ---- the editor's panel ---- */

/* on to a column (from 1), two spaces from what is before it at least */
internal void pen_to(Pen *pen, u32 col) {
    u32 place = pen->col - pen->wider;
    u32 spaces = col > place + 1 ? col - place : 2;
    OutF(&pen->out, "%*s", (int)spaces, "");
    pen->col += spaces;
}

/* the beginning of a row: two places, and in them a triangle if it is the one the cursor is on */
internal void pen_mark(Pen *pen, b32 here) {
    if (here)
        pen_put(pen, Str8Lit("\xe2\x96\xb8"), Paint_Keyword); /* U+25B8 */
    u32 left = here ? 1 : 2;
    OutF(&pen->out, "%*s", (int)left, "");
    pen->col += left;
}

/* a heading, and what is said after it on its line */
internal void pen_heading(Pen *pen, String8 heading, String8 says) {
    if (pen->line > 1)
        pen_newline(pen);
    pen_put(pen, heading, Paint_Heading);
    if (says.size) {
        pen_to(pen, 0);
        pen_put(pen, says, Paint_Comment);
    }
    pen_newline(pen);
}

/* a line, a little in */
internal void pen_line(Pen *pen, String8 text, u32 cls) {
    pen_to(pen, 0);
    pen_put(pen, text, cls);
    pen_newline(pen);
}

internal String8 path_name(String8 path) {
    usize slash = Str8FindByteRev(path, '/');
    return slash == STR8_NOT_FOUND ? path : Str8Skip(path, slash + 1);
}

/* a source file as it is on this machine now. The path is what the program's debug info says, so it is only
 * read if it is a plain file of a source's size */
typedef struct {
    String8 text;
    String8 trouble; /* why there is none, or why it may not be the one that was compiled */
} Source;

/* does a file's name end as a source's does? A program says itself what its sources are called: it could name
 * any file of the user's, and have a piece of it shown to who looks at the screen */
internal b32 source_name(String8 path) {
    String8 name = path_name(path);
    usize dot = Str8FindByteRev(name, '.');
    String8 ending = dot == STR8_NOT_FOUND ? Str8(0, 0) : Str8Skip(name, dot + 1);
    String8 known = Str8Lit("c h cc cpp cxx c++ hh hpp hxx h++ inc inl ipp tcc m mm rs go ml mli hs zig nim d di swift "
                            "f f90 f95 f03 f08 ads adb pas pp cr odin vala s S asm y l re ");
    while (known.size) {
        if (Str8Match(Str8Eat(&known, ' '), ending))
            return ending.size > 0;
    }
    return b_false;
}

internal Source source_read(Arena *arena, String8 path, String8 program) {
    enum {
        SOURCE_MAX = 8 << 20
    };
    Source source = { 0 };
    char real[PATH_MAX];
    if (!path.size || path.str[0] != '/' || !realpath((char const *)Str8Copy(arena, path).str, real)) {
        source.trouble = Str8Lit("the file is not on this machine");
        return source;
    }
    OS_Stat stat = OS_StatPath(Str8C(real));
    if (stat.kind != OS_Kind_File || stat.size > SOURCE_MAX || !source_name(Str8C(real))) {
        source.trouble = Str8Lit("not a source file that can be read");
        return source;
    }
    source.text = OS_FileRead(arena, Str8Copy(arena, Str8C(real)));
    if (!source.text.size)
        source.trouble = Str8Lit("the file can't be read");
    else if (program.size && stat.mtime > OS_StatPath(program).mtime)
        source.trouble = Str8Lit("the file is newer than the program: its lines may have moved");
    return source;
}

/* a text's line, from 1; empty if it has none such */
internal String8 source_line(String8 text, u32 line) {
    for (u32 i = 1; i < line && text.size; i++)
        Str8Eat(&text, '\n');
    return Str8Eat(&text, '\n');
}

/* a line of a source file, for a panel: its tabs as spaces, what can't be shown as dots */
internal String8 source_shown(Arena *arena, String8 line) {
    enum {
        LINE_MAX_SHOWN = 160
    };
    Out o = OutMake();
    for (usize i = 0; i < line.size && i < LINE_MAX_SHOWN; i++) {
        u8 c = line.str[i];
        if (c == '\t')
            OutStr(&o, Str8Lit("    "));
        else if (c >= 32 && c != 127)
            OutStr(&o, Str8(&line.str[i], 1));
        else if (c != '\r')
            OutStr(&o, Str8Lit("."));
    }
    String8 shown = Str8Copy(arena, OutString(&o));
    OutRelease(&o);
    return shown;
}

/* a struct's declaration from its first line to the one its last brace is on; the member at `marked` marked */
internal void panel_declaration(Pen *pen, String8 text, u32 first, u32 marked) {
    enum {
        DECL_LINES = 40
    };
    i32 depth = 0;
    b32 opened = b_false;
    for (u32 i = 0; i < DECL_LINES; i++) {
        String8 line = source_line(text, first + i);
        OutStr(&pen->out, Str8Lit("  "));
        pen->col += 2;
        pen_put(pen, source_shown(pen->arena, line), marked == first + i ? Paint_Keyword : 0);
        pen_newline(pen);
        for (usize j = 0; j < line.size; j++) {
            depth += line.str[j] == '{' ? 1 : line.str[j] == '}' ? -1 : 0;
            opened = opened || line.str[j] == '{';
        }
        if ((opened && depth <= 0) || (!opened && i == 2))
            return;
    }
    pen_line(pen, Str8Lit("..."), Paint_Comment);
}

/* what an address is: a link to the chunk it is in, with where in it; else what else is known of it */
internal Span *panel_pointer(Pen *pen, Map *map, Proc *p, u64 to, String8 edit) {
    Build *b = &map->builds[map->cur];
    i64 chunk = to ? Look_ChunkAt(b->look->chunks, b->look->count, to) : -1;
    String8 shown = to ? Str8F(pen->arena, "0x%llx", (unsigned long long)to) : Str8Lit("NULL");
    Span *span = pen_put(pen, shown, chunk >= 0 ? Paint_Type : Paint_Number);
    span->edit = edit;
    if (to)
        span->note = word_says(map, p, pen->arena, to);
    if (chunk >= 0)
        span_link(b, pen->arena, span, chunk, to);
    return span;
}

/* a field's value, to be changed there if it can be; at most `width` letters of it */
internal Span *pen_field(Pen *pen, Map *map, Proc *p, Paged const *of, TypedField const *f, b32 writable, String8 whose,
                         u32 width) {
    Arena *arena = pen->arena;
    /* an id has the bytes the value was made from, not what is there by now: it is what is shown that may be
     * written over. A value cut short has none, as what is typed is meant for all of it: the panel has it whole */
    u8 const *bytes = f->bytes;
    b32 cut = f->kind != Value_Pointer && f->value.size > width;
    String8 edit = Str8(0, 0);
    if (cut || f->len > WRITE_MAX)
        writable = b_false;
    if (bytes && writable && (f->kind == Value_Enum || f->kind == Value_Bool))
        edit = Str8F(arena, "%.*s=%.*s",
                     Str8Expand(edit_id(arena, f->kind == Value_Bool ? Write_Bool : Write_Enum, of->addr + f->off,
                                        bytes, f->len, whose)),
                     Str8Expand(f->names));
    else if (bytes && writable && f->kind != Value_Other)
        edit = field_edit(arena, f->kind, of->addr + f->off, bytes, f->len, whose);
    if (f->kind == Value_Pointer && bytes)
        return panel_pointer(pen, map, p, GetLE(bytes, 8), edit);
    String8 value = f->value;
    if (cut) {
        u32 kept = width - 3;
        while (kept && (value.str[kept] & 0xc0) == 0x80)
            kept--; /* not through the middle of a letter */
        value = Str8F(arena, "%.*s...", (int)kept, value.str);
    }
    u32 cls = f->kind == Value_Text ? Paint_String : f->kind == Value_Other ? 0 : Paint_Number;
    Span *span = pen_put(pen, value, cls);
    span->edit = edit;
    return span;
}

#define PANEL_FIELDS 120 /* shown of an object, around the cursor */

/* the fields of the object the cursor is in, a line each: name, value, type */
internal void panel_fields(Pen *pen, Map *map, Proc *p, Paged const *of, TypedObject const *object, u64 at,
                           b32 writable, String8 whose) {
    enum {
        WIDEST_NAME = 34,
        WIDEST_VALUE = 34
    };
    Arena *arena = pen->arena;
    String8 which = object->count > 1 ? Str8F(arena, "%llu of %llu in this chunk",
                                              (unsigned long long)object->index + 1, (unsigned long long)object->count)
                                      : Str8(0, 0);
    if (object->chosen)
        which = Str8F(arena, "%.*s%sread so as you chose", Str8Expand(which), which.size ? "; " : "");
    pen_heading(pen, object->type, which);

    /* the cursor's (they are PANEL_FIELDS at most, around it) */
    u32 under = object->field_count, name_width = 0, value_width = 14;
    for (u32 i = 0; i < object->field_count; i++) {
        TypedField *f = &object->fields[i];
        if (at >= f->off && at < f->off + f->len)
            under = i;
    }
    for (u32 i = 0; i < object->field_count; i++) {
        name_width = Max(name_width, (u32)Min(object->fields[i].path.size, (usize)WIDEST_NAME));
        value_width = Max(value_width, Min(cells(object->fields[i].value), (u32)WIDEST_VALUE));
    }
    u32 value_col = 3 + name_width + 2, type_col = value_col + value_width + 2;

    if (object->before)
        pen_line(pen, Str8F(arena, "(%u fields before)", object->before), Paint_Comment);
    for (u32 i = 0; i < object->field_count; i++) {
        TypedField *f = &object->fields[i];
        pen_mark(pen, i == under);
        /* its name and its value have the key its bytes have on the page: which are which is seen by it */
        String8 key =
            f->len ? Str8F(arena, "f%llx%.*s", (unsigned long long)f->off, Str8Expand(pen->key_tail)) : Str8(0, 0);
        pen_put(pen, f->path.size ? f->path : Str8Lit("(it)"), i == under ? Paint_Keyword : 0)->key = key;
        pen_to(pen, value_col);

        pen_field(pen, map, p, of, f, writable, whose, ~0u)->key = key;
        pen_to(pen, type_col);
        pen_put(pen, f->type, Paint_Comment);
        pen_newline(pen);
        if (f->leads.size) {
            pen_to(pen, value_col);
            pen_put(pen, f->leads, Paint_Comment);
            pen_newline(pen);
        }
    }
    if (object->more)
        pen_line(pen, Str8Lit("(more fields after)"), Paint_Comment);
}

/* bytes of no known type, from `at` on: read as each kind of number, each to be written as that */
internal void panel_read_as(Pen *pen, Map *map, Proc *p, Paged const *of, u64 at, b32 writable, String8 whose) {
    Arena *arena = pen->arena;
    u32 have = (u32)Min(of->size - at, 8ull);
    u8 *bytes = Rt_ReadBytes(p, arena, of->addr + at, have);
    pen_heading(pen, Str8Lit("read as"), Str8F(arena, "the bytes from +0x%llx on", (unsigned long long)at));
    if (!bytes) {
        pen_line(pen, Str8Lit("(not readable)"), Paint_Comment);
        return;
    }
    enum {
        VALUE_COL = 13,
        HEX_COL = 36
    };
    for (u32 len = 1; len <= have; len *= 2) {
        u64 raw = GetLE(bytes, len);
        u32 unused = 64 - len * 8;
        i64 number = (i64)(raw << unused) >> unused;
        String8 edit = writable ? field_edit(arena, Value_Number, of->addr + at, bytes, len, whose) : Str8(0, 0);
        pen_to(pen, 0);
        pen_put(pen, Str8F(arena, "%u bits", len * 8), 0);
        pen_to(pen, VALUE_COL);
        pen_put(pen, Str8F(arena, "%lld", (long long)number), Paint_Number)->edit = edit;
        pen_to(pen, HEX_COL);
        pen_put(pen, Str8F(arena, "0x%0*llx", (int)len * 2, (unsigned long long)raw), Paint_Number)->edit = edit;
        pen_newline(pen);
    }
    for (u32 len = 4; len <= have; len *= 2) {
        f32 single;
        f64 number;
        MemCopy(&single, bytes, 4);
        if (len == 4)
            number = single;
        else
            MemCopy(&number, bytes, 8);
        pen_to(pen, 0);
        pen_put(pen, len == 4 ? Str8Lit("float") : Str8Lit("double"), 0);
        pen_to(pen, VALUE_COL);
        Span *span = pen_put(pen, Rt_Real(arena, number, len), Paint_Number);
        if (writable)
            span->edit = field_edit(arena, Value_Real, of->addr + at, bytes, len, whose);
        pen_newline(pen);
    }
    if (have == 8) {
        u64 to = GetLE(bytes, 8);
        String8 says = word_says(map, p, arena, to);
        pen_to(pen, 0);
        pen_put(pen, Str8Lit("pointer"), 0);
        pen_to(pen, VALUE_COL);
        if (says.size)
            panel_pointer(pen, map, p, to, Str8(0, 0));
        else
            pen_put(pen, Str8Lit("no: nothing is there"), Paint_Comment);
        pen_newline(pen);
        if (says.size) {
            pen_to(pen, VALUE_COL);
            pen_put(pen, says, Paint_Comment);
            pen_newline(pen);
        }
    }
}

/* what a runtime says of the bytes around the cursor, a line each */
internal void panel_runtime(Pen *pen, PageFields const *said, u64 at) {
    enum {
        SHOWN = 40
    };
    u32 under = 0;
    for (u32 i = 0; i < said->by_runtime; i++)
        if (at >= said->items[i].off && at < said->items[i].off + said->items[i].len)
            under = i;
    u32 first = under > SHOWN / 2 ? under - SHOWN / 2 : 0;
    u32 end = Min(said->by_runtime, first + SHOWN);
    pen_heading(pen, Str8Lit("what its runtime says"), Str8(0, 0));
    if (first)
        pen_line(pen, Str8F(pen->arena, "(%u before, on this page)", first), Paint_Comment);
    for (u32 i = first; i < end; i++) {
        ChunkField *f = &said->items[i];
        b32 here = at >= f->off && at < f->off + f->len;
        pen_mark(pen, here);
        pen_put(pen, Str8F(pen->arena, "+0x%llx", (unsigned long long)f->off), Paint_Comment);
        pen_to(pen, 0);
        pen_put(pen, f->note, here ? Paint_Keyword : 0)->key =
            Str8F(pen->arena, "f%llx%.*s", (unsigned long long)f->off, Str8Expand(pen->key_tail));
        pen_newline(pen);
    }
    if (end < said->by_runtime)
        pen_line(pen, Str8F(pen->arena, "(%u after, on this page)", said->by_runtime - end), Paint_Comment);
}

/* where a call was made: the file and line, or the function and how far in it */
internal String8 call_place(Arena *arena, Proc *p, Mappings maps, u64 pc, String8 *path, u32 *line) {
    Symbol in = Proc_Symbol(p, maps, pc - 1, arena);
    String8 function = in.name.size ? in.name : in.module.size ? in.module : Str8Lit("?");
    *line = 0;
    *path = Str8(0, 0);
    if (Dwarf_Line(p, maps, pc - 1, arena, path, line))
        return Str8F(arena, "%.*s:%u, in %.*s", Str8Expand(path_name(*path)), *line, Str8Expand(function));
    return Str8F(arena, "in %.*s", Str8Expand(function));
}

/* the line that allocated the chunk, and the calls that led there. false: it has no line there */
internal b32 panel_allocated(Pen *pen, Map *map, Proc *p, Model *model, i64 chunk) {
    enum {
        CALLERS = 3
    };
    Look *look = map->builds[map->cur].look;
    Arena *arena = pen->arena;
    String8 heading = Str8Lit("allocated"), site = look->sites[look->site[chunk]].name;
    Stack stack = Model_Stack(model, look->chunks[chunk].stack);

    /* its own call site: of the calls that led to it, the one its box is named after */
    u32 at = stack.nframes;
    for (u32 i = 0; i < stack.nframes && at == stack.nframes; i++) {
        Symbol sym = Proc_Symbol(p, look->maps, stack.frames[i], arena);
        String8 unnamed = Str8F(arena, "%.*s+%llx", Str8Expand(sym.module), (unsigned long long)stack.frames[i]);
        if (Str8Match(sym.name.size ? sym.name : unnamed, site))
            at = i;
    }
    if (at == stack.nframes) {
        /* (a stack's frame is a chunk on the map, and nobody allocated it) */
        Runtime const *rt = Look_RuntimeOf(look, look->chunks[chunk].allocator);
        if (!(rt && rt->regions_first))
            pen_heading(pen, heading, Str8Lit("where is not known: it was not seen being allocated"));
        return b_false;
    }

    String8 path, program = Str8(0, 0);
    u32 line;
    u64 unused;
    String8 place = call_place(arena, p, look->maps, stack.frames[at], &path, &line);
    pen_heading(pen, heading, Str8(0, 0));
    pen_to(pen, 0);
    pen_put(pen, place, 0)->note = path;
    pen_newline(pen);
    if (line) {
        Proc_FileAddress(p, look->maps, stack.frames[at] - 1, &program, &unused);
        Source source = source_read(arena, path, program);
        if (source.text.size)
            pen_line(pen, source_shown(arena, Str8Trim(source_line(source.text, line))), Paint_String);
        if (source.trouble.size)
            pen_line(pen, source.trouble, Paint_Comment);
    } else {
        pen_line(pen, Str8Lit("its line is not known: no debug info there (cc -g)"), Paint_Comment);
    }
    for (u32 i = at + 1; i < stack.nframes && i <= at + CALLERS; i++) {
        String8 caller_path;
        u32 caller_line;
        Symbol sym = Proc_Symbol(p, look->maps, stack.frames[i] - 1, arena);
        if (!sym.name.size)
            break;
        String8 caller = call_place(arena, p, look->maps, stack.frames[i], &caller_path, &caller_line);
        String8 in = Str8Lit("in ");
        if (Str8HasPrefix(caller, in))
            caller = Str8Skip(caller, in.size); /* no line: the function alone */
        pen_line(pen, Str8F(arena, "called from %.*s", Str8Expand(caller)), Paint_Comment);
        if (Str8Match(sym.name, Str8Lit("main")))
            break;
    }
    return line != 0;
}

/* ---- a type the reader picks ---- */

#define PICK_ID "as:" /* begins an id that is no write: `as:SCOPE:ADDR:BORN:SIZE:PC~EXECS`, SCOPE c or s (Map_Choose) */

/* "read these bytes as Account": what this chunk is read as, and all of its call site's, each a cell to type a type
 * into; and the types that fit, by their numbers */
internal void panel_types(Pen *pen, Map *map, Proc *p, i64 chunk) {
    enum {
        SHOWN = 10
    };
    Look *look = map->builds[map->cur].look;
    Arena *arena = pen->arena;
    Chunk const *c = &look->chunks[chunk];
    Site const *site = &look->sites[look->site[chunk]];
    TypeName *types;
    u32 count = Dwarf_Types(p, look->maps, site->pc, c->size, arena, &types);
    if (!count) {
        pen_heading(pen, Str8Lit("read as a type"), Str8Lit("no debug info with a type that fits (cc -g)"));
        return;
    }
    pen_heading(pen, Str8Lit("read as a type"), Str8Lit("only shown so, nothing is written"));
    b32 of_site;
    String8 chosen = Dwarf_Chosen(p, c, site->pc, &of_site, arena);
    for (u32 all = 0; all < (site->pc ? 2u : 1u); all++) {
        b32 here = chosen.size && of_site == (all == 1);
        pen_to(pen, 0);
        pen_put(pen, all ? Str8Lit("all of this call site") : Str8Lit("this chunk"), 0);
        pen_to(pen, 26);
        pen_put(pen, here ? chosen : Str8Lit("as found"), here ? Paint_Type : Paint_Comment)->edit = Str8F(
            arena, PICK_ID "%c:%llx:%llx:%llx:%llx~%u", all ? 's' : 'c', (unsigned long long)c->addr,
            (unsigned long long)c->born_ns, (unsigned long long)c->size, (unsigned long long)site->pc, Proc_Execs(p));
        pen_newline(pen);
    }
    for (u32 i = 0; i < count && i < SHOWN; i++) {
        u64 fits = c->size % types[i].size ? 1 : c->size / types[i].size, left = c->size - fits * types[i].size;
        pen_to(pen, 0);
        pen_put(pen, Str8F(arena, "%2u", i + 1), Paint_Number);
        pen_to(pen, 0);
        pen_put(pen, types[i].name, 0);
        pen_to(pen, 26);
        pen_put(pen,
                left       ? Str8F(arena, "%.*s, the rest as bytes", Str8Expand(Map_SizeText(arena, types[i].size)))
                : fits > 1 ? Str8F(arena, "%llu of them", (unsigned long long)fits)
                           : Str8Lit("fits"),
                Paint_Comment);
        pen_newline(pen);
    }
    if (count > SHOWN)
        pen_line(pen, Str8F(arena, "and %u more, by their names", count - SHOWN), Paint_Comment);
    pen_line(pen, Str8Lit("e on the line above them, then a name, its beginning or a number; - takes it back"),
             Paint_Comment);
}

b32 Map_IsChoice(String8 edit) {
    return Str8HasPrefix(edit, Str8Lit(PICK_ID));
}

b32 Map_Choose(Map *map, Proc *p, Arena *arena, String8 edit, String8 text, String8 *undo, String8 *message) {
    *undo = *message = Str8(0, 0);
    Look *look = map->builds[map->cur].look;
    String8 rest = Str8Skip(edit, sizeof(PICK_ID) - 1), epoch = rest;
    String8 numbers = Str8Eat(&epoch, '~'), scope = Str8Eat(&numbers, ':');
    u64 of[4]; /* where, born, size, call site */
    for (u32 i = 0; i < ArrayCount(of); i++)
        of[i] = Str8ToU64(Str8Eat(&numbers, ':'), 16);
    if (!look || Str8ToU64(epoch, 10) != Proc_Execs(p)) {
        *message =
            Str8Lit("the program has started another in its place since the page was read (exec). Read it again");
        return b_false;
    }
    i64 at = Look_ChunkAt(look->chunks, look->count, of[0]);
    Chunk const c = at >= 0 ? look->chunks[at] : (Chunk){ 0 };
    if (at < 0 || c.addr != of[0] || c.born_ns != of[1] || c.size != of[2]) {
        *message = Str8Lit("that chunk is not there any more");
        return b_false;
    }
    String8 before;
    if (!Dwarf_Choose(p, look->maps, &c, of[3], Str8Match(scope, Str8Lit("s")), text, arena, &before, message))
        return b_false;
    *undo = Str8F(arena, "write\t%.*s\t\t%.*s", Str8Expand(edit), Str8Expand(before));
    return b_true;
}

/* the chunks on screen that hold a pointer into this one, from what the last build read of them */
internal void panel_held_by(Pen *pen, Map *map, Proc *p, Paged const *of) {
    enum {
        SHOWN = 12
    };
    Build *b = &map->builds[map->cur];
    Look *look = b->look;
    Arena *arena = pen->arena;
    pen_heading(pen, Str8Lit("pointed to by"), Str8Lit("only looked for among the chunks on screen"));
    u32 found = 0;
    for (u32 i = 0; i < b->read_count; i++) {
        i64 holder = Look_ChunkAt(look->chunks, look->count, b->read_addr[i]);
        if (holder < 0)
            continue;
        for (u32 off = 0; off + 8 <= b->read_got[i]; off += 8) {
            u64 to = GetLE(b->read_bytes[i] + off, 8);
            if (to < of->addr || to >= of->addr + of->size)
                continue;
            if (++found > SHOWN)
                continue;
            Chunk const *c = &look->chunks[holder];
            Site const *site = &look->sites[look->site[holder]];
            u64 at = b->read_addr[i] + off - c->addr;
            String8 says = Str8F(arena, "%.*s +0x%llx", Str8Expand(site->name), (unsigned long long)at);
            Runtime const *rt = Look_RuntimeOf(look, c->allocator);
            TypedObject object;
            if (!(rt && rt->fields) &&
                Dwarf_Object(p, look->maps, c, site->pc, look->chunks, look->count, at, 1, b_false, arena, &object))
                for (u32 f = 0; f < object.field_count; f++)
                    if (object.fields[f].off == at && object.fields[f].len)
                        says = Str8F(arena, "%.*s.%.*s", Str8Expand(object.type), Str8Expand(object.fields[f].path));
            pen_to(pen, 0);
            panel_pointer(pen, map, p, c->addr, Str8(0, 0));
            pen_to(pen, 0);
            pen_put(pen, says, 0);
            pen_newline(pen);
        }
    }
    if (found > SHOWN)
        pen_line(pen, Str8F(arena, "and %u more", found - SHOWN), Paint_Comment);
    if (!found)
        pen_line(pen, Str8Lit("none found there; a variable or a stack may hold it"), Paint_Comment);
}

/* ---- the editor's tab of values: a box's chunks as tables ---- */

#define VALUES_COLUMNS 24 /* the first fields; the panel has the others */

/* a row: an object in a chunk (one of several, if the chunk is an array), or a chunk of no known type */
typedef struct {
    u32 chunk; /* its index in the look */
    b32 typed;
    TypedObject object;
    String8 says; /* of no known type: what else is known */
    u32 left;     /* the array goes on: so many are not shown */
    u32 table;    /* which of the page's tables it is in, from 1; 0: none yet */
} ValueRow;

/* where a chunk of no known type can be told from another: what its runtime says of its first fields, else the
 * letters in its first bytes */
internal String8 value_says(Map *map, Proc *p, Arena *arena, Chunk const *c, Site const *site) {
    enum {
        READ = 256,
        NOTES = 3,
        LETTERS = 32
    };
    u32 len = (u32)Min(c->size, (u64)READ);
    u8 *bytes = len ? Rt_ReadBytes(p, arena, c->addr, len) : 0;
    if (!bytes)
        return len ? Str8Lit("(not readable)") : Str8(0, 0);
    PageFields said = page_fields(map, p, arena, c, site->pc, c->addr, c->addr + c->size, 0, bytes, len);
    String8 says = Str8(0, 0);
    for (u32 i = 0; i < said.by_runtime && i < NOTES; i++)
        says = Str8F(arena, "%.*s%s%.*s", Str8Expand(says), i ? "; " : "", Str8Expand(said.items[i].note));
    return says.size ? says : Rt_Text(arena, bytes, Min(len, (u32)LETTERS), LETTERS);
}

/* a type may go by two names (`Customer`, and `struct Customer` in itself): the same if declared at one place */
internal b32 same_type(TypedObject const *a, TypedObject const *b) {
    if (a->size != b->size || a->field_count != b->field_count)
        return b_false;
    b32 one_place = a->decl_line && a->decl_line == b->decl_line && Str8Match(a->decl_path, b->decl_path);
    return one_place || Str8Match(a->type, b->type);
}

/* the rows of one type from `first` on, as a table: a line of names, then a line each */
internal void values_table(Pen *pen, Map *map, Proc *p, ValueRow *rows, u32 count, u32 first, u32 table) {
    enum {
        WIDEST = 24
    };
    Arena *arena = pen->arena;
    Build *b = &map->builds[map->cur];
    Look *look = b->look;
    TypedObject const *shape = &rows[first].object;
    b32 typed = rows[first].typed;
    u32 columns = typed ? Min(shape->field_count, (u32)VALUES_COLUMNS) : 0;
    u32 widths[VALUES_COLUMNS], ways = 0, chunk_width = 5;

    /* which rows, and how wide each column is */
    for (u32 c = 0; c < columns; c++)
        widths[c] = Max((u32)shape->fields[c].path.size, 4u);
    for (u32 i = first; i < count; i++) {
        ValueRow *row = &rows[i];
        b32 same = row->typed == typed && !row->table && (!typed || same_type(&row->object, shape));
        if (!same)
            continue;
        ways++;
        row->table = table;
        String8 name = Str8F(arena, "0x%llx", (unsigned long long)look->chunks[row->chunk].addr);
        chunk_width = Max(chunk_width, (u32)name.size + (typed && row->object.count > 1 ? 6 : 0));
        for (u32 c = 0; c < columns; c++) {
            TypedField *f = &row->object.fields[c];
            u32 width = f->kind == Value_Pointer ? 14 : Min(cells(f->value), (u32)WIDEST);
            widths[c] = Max(widths[c], width);
        }
    }

    if (pen->line > 1)
        pen_newline(pen);
    String8 what = typed ? shape->type : Str8Lit("type not known");
    pen_put(pen,
            Str8F(arena, "%.*s, %u row%s%s", Str8Expand(what), ways, ways == 1 ? "" : "s",
                  typed && shape->more ? "; its first fields: the panel has all" : ""),
            Paint_Comment);
    pen_newline(pen);
    pen_put(pen, Str8Lit("chunk"), Paint_Heading);
    u32 col = 1 + chunk_width + 2;
    for (u32 c = 0; c < columns; c++) {
        pen_to(pen, col);
        pen_put(pen, shape->fields[c].path.size ? shape->fields[c].path : Str8Lit("(it)"), Paint_Heading)->note =
            shape->fields[c].type;
        col += widths[c] + 2;
    }
    if (!typed) {
        pen_to(pen, col);
        pen_put(pen, Str8Lit("size"), Paint_Heading);
        pen_to(pen, col + 10);
        pen_put(pen, Str8Lit("allocated by"), Paint_Heading);
        pen_to(pen, col + 10 + 26);
        pen_put(pen, Str8Lit("begins with"), Paint_Heading);
    }
    pen_newline(pen);

    for (u32 i = first; i < count; i++) {
        ValueRow *row = &rows[i];
        if (row->table != table)
            continue;
        Chunk const *c = &look->chunks[row->chunk];
        Site const *site = &look->sites[look->site[row->chunk]];
        String8 where = Str8Match(site->name, Str8Lit("(found)")) ? Str8Lit("walked") : site->name;
        Paged of = { row->chunk, c->addr, c->size, where };
        String8 whose = edit_whose(b, p, arena, row->chunk);
        Mapping *in = Maps_Find(look->maps, c->addr);

        /* the chunk is a link; as a cell it is the object's first byte, and has its panel */
        Span *name = pen_put(pen, Str8F(arena, "0x%llx", (unsigned long long)c->addr), Paint_Type);
        span_link(b, arena, name, row->chunk, c->addr);
        name->key = Str8F(arena, "+%llx@%llx", (unsigned long long)row->object.off, (unsigned long long)c->addr);
        name->note = Str8F(arena, "%.*s, %.*s", Str8Expand(Map_SizeText(arena, c->size)), Str8Expand(where));
        if (typed && row->object.count > 1)
            pen_put(pen, Str8F(arena, "[%llu]", (unsigned long long)row->object.index), Paint_Comment);
        col = 1 + chunk_width + 2;
        for (u32 k = 0; k < columns; k++) {
            TypedField *f = &row->object.fields[k];
            pen_to(pen, col);
            Span *cell = pen_field(pen, map, p, &of, f, in && in->writable, whose, WIDEST);
            if (f->len)
                cell->key = Str8F(arena, "f%llx@%llx", (unsigned long long)f->off, (unsigned long long)c->addr);
            String8 more = f->leads.size ? f->leads : cell->note.size ? cell->note : f->value;
            cell->note = Str8F(arena, "%.*s = %.*s (%.*s)", Str8Expand(f->path), Str8Expand(more), Str8Expand(f->type));
            col += widths[k] + 2;
        }
        if (!typed) {
            pen_to(pen, col);
            pen_put(pen, Map_SizeText(arena, c->size), Paint_Number);
            pen_to(pen, col + 10);
            pen_put(pen, where.size > 24 ? Str8F(arena, "%.*s...", 21, where.str) : where, 0);
            pen_to(pen, col + 10 + 26);
            pen_put(pen, row->says, Paint_Comment);
        }
        pen_newline(pen);
        if (row->left) {
            pen_put(pen, Str8F(arena, "(%u more in this chunk: open it for them)", row->left), Paint_Comment);
            pen_newline(pen);
        }
    }
}

b32 Map_Values(Map *map, Proc *p, b32 paused, Arena *arena, String8 id, u64 k, String8 *text, String8 *spans) {
    enum {
        ELEMENTS = 16 /* of an array, in one chunk */
    };
    Build *b = &map->builds[map->cur];
    Look *look = b->look;
    Block block;
    if (!k || !block_find(b, arena, id, &block) || (k - 1) * VALUES_ROWS >= block.count)
        return b_false;
    u32 first = (u32)(k - 1) * VALUES_ROWS, end = Min(block.count, first + VALUES_ROWS);

    ValueRow *rows = PushArray(arena, ValueRow, (usize)(end - first) * ELEMENTS);
    u32 count = 0;
    for (u32 i = first; i < end; i++) {
        u32 at = block.chunks[i];
        Chunk const *c = &look->chunks[at];
        Site const *site = &look->sites[look->site[at]];
        Runtime const *rt = Look_RuntimeOf(look, c->allocator);
        TypedObject object;
        b32 typed = !(rt && rt->fields) &&
                    Dwarf_Object(p, look->maps, c, site->pc, look->chunks, look->count, 0, VALUES_COLUMNS, b_true,
                                 arena, &object) &&
                    object.field_count;
        if (!typed) {
            rows[count++] = (ValueRow){ .chunk = at, .says = value_says(map, p, arena, c, site) };
            continue;
        }
        u32 shown = (u32)Min(object.count, (u64)ELEMENTS);
        for (u32 e = 0; e < shown; e++) {
            if (e && !Dwarf_Object(p, look->maps, c, site->pc, look->chunks, look->count, e * object.size,
                                   VALUES_COLUMNS, b_true, arena, &object))
                break;
            rows[count++] = (ValueRow){ .chunk = at, .typed = b_true, .object = object };
        }
        rows[count - 1].left = (u32)Min(object.count - shown, (u64)~0u);
    }

    Pen pen = { .arena = arena, .out = OutMake(), .line = 1, .col = 1 };
    if (paused) {
        pen_put(&pen, Str8Lit("read now, not at the pause"), Paint_Comment);
        pen_newline(&pen);
    }
    u32 tables = 0;
    for (u32 i = 0; i < count; i++)
        if (!rows[i].table)
            values_table(&pen, map, p, rows, count, i, ++tables);
    *text = Str8Copy(arena, OutString(&pen.out));
    *spans = spans_text(arena, &pen.spans);
    OutRelease(&pen.out);
    return b_true;
}

b32 Map_Panel(Map *map, Proc *p, Model *model, Arena *arena, String8 id, b32 values, u64 k, String8 key, String8 *text,
              String8 *spans) {
    Build *b = &map->builds[map->cur];
    Paged of;
    if (!paged_find(b, id, &of)) {
        /* a box of several chunks: the cell's key ends in whose it is (`f18@ADDR`); no key: the page's first */
        Block block;
        if (!k || !block_find(b, arena, id, &block))
            return b_false;
        /* each tab has its own number of pages: of small chunks there are more of values than of bytes */
        u64 pages =
            values ? (block.count + VALUES_ROWS - 1) / VALUES_ROWS : (block.total + PAGE_BYTES - 1) / PAGE_BYTES;
        if (k > pages)
            return b_false;
        usize whose_at = Str8FindByte(key, '@');
        u32 first = values ? (u32)(k - 1) * VALUES_ROWS : block_at(&block, (k - 1) * PAGE_BYTES);
        u64 chunk = b->look->chunks[block.chunks[first]].addr;
        u64 off = values ? 0 : (k - 1) * PAGE_BYTES - block.starts[first];
        if (whose_at != STR8_NOT_FOUND && whose_at) {
            chunk = Str8ToU64(Str8Skip(key, whose_at + 1), 16);
            off = Str8ToU64(Str8Skip(Str8Prefix(key, whose_at), 1), 16);
        } else if (key.size) {
            return b_false;
        }
        return Map_Panel(map, p, model, arena, Str8F(arena, "0x%llx", (unsigned long long)chunk), b_false,
                         off / PAGE_BYTES + 1,
                         Str8F(arena, "+%llx@%llx", (unsigned long long)off, (unsigned long long)chunk), text, spans);
    }
    if (!of.size || !k || (k - 1) * PAGE_BYTES >= of.size)
        return b_false;
    /* the cell: a field's (`f18`) or a byte's (`+18`), from the chunk's start; none: where the page begins */
    u64 page_at = (k - 1) * PAGE_BYTES;
    u64 at = key.size > 1 ? Str8ToU64(Str8Skip(key, 1), 16) : page_at;
    if (at >= of.size)
        return b_false;

    Look *look = b->look;
    Mapping *in = Maps_Find(look->maps, of.addr + at);
    b32 writable = in && in->writable;
    String8 whose = edit_whose(b, p, arena, of.chunk);
    Chunk const *c = of.chunk >= 0 ? &look->chunks[of.chunk] : 0;
    u64 site_pc = c ? look->sites[look->site[of.chunk]].pc : 0;
    usize tail_at = Str8FindByte(key, '@');
    Pen pen = { .arena = arena,
                .out = OutMake(),
                .line = 1,
                .col = 1,
                .key_tail = tail_at == STR8_NOT_FOUND ? Str8(0, 0) : Str8Skip(key, tail_at) };

    /* what it is: by its runtime, else its debug info, else by the bytes alone */
    u32 page_len = (u32)Min((u64)PAGE_BYTES, of.size - page_at), got = 0;
    u8 *bytes = PushArray(arena, u8, page_len + 8);
    u64 from = of.addr + page_at;
    Proc_ReadMany(p, &from, &bytes, &page_len, &got, 1);
    PageFields said = page_fields(map, p, arena, c, site_pc, of.addr, of.addr + of.size, page_at, bytes, got);
    TypedObject object = { 0 };
    b32 typed =
        c && !said.by_runtime &&
        Dwarf_Object(p, look->maps, c, site_pc, look->chunks, look->count, at, PANEL_FIELDS, b_true, arena, &object);
    if (typed) {
        panel_fields(&pen, map, p, &of, &object, at, writable, whose);
    } else {
        if (said.by_runtime)
            panel_runtime(&pen, &said, at);
        panel_read_as(&pen, map, p, &of, at, writable, whose);
    }

    /* (letters, numbers and pointers by themselves are declared nowhere) */
    b32 plain = typed && object.field_count == 1 && !object.fields[0].path.size;
    if (typed && !plain) {
        String8 program = Str8(0, 0);
        u64 unused;
        Proc_FileAddress(p, look->maps, site_pc, &program, &unused);
        String8 place = object.decl_path.size
                            ? Str8F(arena, "%.*s:%u", Str8Expand(path_name(object.decl_path)), object.decl_line)
                            : Str8Lit("where is not said by its debug info");
        pen_heading(&pen, Str8Lit("declared"), place);
        if (object.decl_path.size) {
            u32 marked = 0;
            for (u32 i = 0; i < object.field_count; i++)
                if (at >= object.fields[i].off && at < object.fields[i].off + object.fields[i].len)
                    marked = object.fields[i].decl_line;
            Source source = source_read(arena, object.decl_path, program);
            if (source.trouble.size)
                pen_line(&pen, source.trouble, Paint_Comment);
            if (source.text.size)
                panel_declaration(&pen, source.text, object.decl_line, marked);
        }
    }
    if (c && !said.by_runtime)
        panel_types(&pen, map, p, of.chunk);
    if (c) {
        b32 has_line = panel_allocated(&pen, map, p, model, of.chunk);
        if (!typed && !said.by_runtime && has_line)
            pen_line(&pen, Str8Lit("its type is not known: its debug info doesn't settle it"), Paint_Comment);
        panel_held_by(&pen, map, p, &of);
    }
    *text = Str8Copy(arena, OutString(&pen.out));
    *spans = spans_text(arena, &pen.spans);
    OutRelease(&pen.out);
    return b_true;
}
