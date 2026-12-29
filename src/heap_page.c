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
#include "heap_halts.h"
#include "heap_map.h"
#include "heap_spread.h"
#include "heap_rt.h"

#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "heap_search.h"
#include "heap_whose.h"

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
        if (Look_Walked(site)) {
            /* no call site (found walking a runtime's heap): where it is, as its runtime names its regions */
            Runtime const *rt = c->allocator ? Look_RuntimeOf(b->look, c->allocator) : 0;
            site = Str8Lit("walked");
            if (rt && rt->region && c->cls)
                rt->region(c->cls, arena, &site);
        }
        if (Look_IsPage(b->look, to)) /* (which object, by type is not known without asking for all) */
            return Str8F(arena, "pointer to 0x%llx (%.*s)", (unsigned long long)v, Str8Expand(site));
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

/* Why what is there can't be changed from here; empty: it can, if its mapping lets it. A write is told by an address and
 * the bytes a page showed there, and that says which object it is in two cases only: a chunk whose birth is known,
 * malloc's, seen being given out and freed; and a variable, which has its place in a file and keeps it. In a heap whose
 * collector moves things (Runtime.moves) the old bytes still stand where an object was; and of what a runtime finds by
 * walking (Go's objects, PHP's, a stack's frames), or what lies in memory without chunks, nobody says when one went and
 * another, often with the same bytes, took its place. (Python's bigger objects: malloc's, where only Python's own
 * allocator is watched.) Writes went there, and into others' objects. chunk -1: in no chunk */
internal String8 not_to_change(Proc *p, Build const *b, i64 chunk, u64 addr) {
    String8 moves = Str8Lit("the collector moves what is in it"),
            again = Str8Lit("another may have taken its place, and that can't be told");
    if (chunk >= 0) {
        u32 allocator = b->look->chunks[chunk].allocator;
        Runtime const *rt = allocator ? Look_RuntimeOf(b->look, allocator) : 0;
        return rt && rt->moves ? moves : rt && rt->walk ? again : Str8(0, 0);
    }
    /* a variable, by the file's own word. (That a mapping lies right behind a file's says nothing: Python's pool did,
     * behind libffi, and the Java heap does, behind its archive) */
    Mapping *in = Maps_Find(b->look->maps, addr);
    String8 file = Str8(0, 0);
    b32 variable = Proc_InFile(p, b->look->maps, addr, &file);
    String8 name = Str8PathBase(variable ? file : in ? in->path : file);
    if (Str8HasPrefix(name, Str8Lit("memfd:heappopotamus")) || Str8HasPrefix(name, Str8Lit("libheappopotamus.so")))
        return Str8Lit("it is heappopotamus' own, by which it watches the program");
    for (u32 id = 1; id < Alloc_Count() && id < 64; id++) {
        Runtime const *rt = b->look->runtimes >> id & 1 ? Runtime_Of(id) : 0;
        if (rt && rt->moves && !variable)
            return moves;
    }
    return variable ? Str8(0, 0) : again;
}

/* may what is there be changed from here? */
internal b32 may_change(Proc *p, Build const *b, i64 chunk, u64 addr) {
    Mapping *in = Maps_Find(b->look->maps, addr);
    return in && in->writable && !not_to_change(p, b, chunk, addr).size;
}

/* the same for a page's first line; empty if it may */
internal String8 change_said(Arena *arena, Proc *p, Build const *b, i64 chunk, u64 addr) {
    String8 why = not_to_change(p, b, chunk, addr);
    return why.size ? Str8F(arena, "; not to be changed here: %.*s", Str8Expand(why)) : why;
}

b32 Map_PageWrite(Map *map, Proc *p, Model *model, Arena *arena, String8 edit, String8 text, String8 *undo,
                  String8 *message) {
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
    /* (no page offers it; asked for all the same, by one from before the heap was known to be such a one) */
    Build const *b = &map->builds[map->cur];
    String8 why = Str8(0, 0);
    u64 ends[2] = { addr, addr + Max(len, 1u) - 1 }; /* (a long one may begin in a variable and end past the last) */
    for (u32 i = 0; i < 2 && !why.size && b->look; i++)
        why = not_to_change(p, b, Look_ChunkAt(b->look->chunks, b->look->count, ends[i]), ends[i]);
    if (why.size) {
        *message = Str8F(arena, "nothing was written: this is not to be changed from here: %.*s", Str8Expand(why));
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
    String8 at;   /* and the cell on it, by its key */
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
    *x = (Span){ .line = line, .col = col, .len = len, .cls = cls };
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
        u32 last = x->at.size     ? 8
                   : x->tab_page  ? 7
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
            else if (f == 8)
                OutField(&o, x->at);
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
    b32 parted;       /* a part has begun: before the next a line stays empty */
    String8 box;      /* a panel's: the box it stands beside, */
    u64 box_at;       /* and where in its bytes the chunk begins that it is about */
    TypeSource
        *from; /* who says the heap by type, once a link has asked (chunk_link): it has a list of all chunks with it */
    b32 from_asked;
} Pen;

/* how many places a text takes on its line */
internal u32 cells(String8 text) {
    u32 places = 0;
    for (usize i = 0; i < text.size; i++)
        if ((text.str[i] & 0xc0) != 0x80) /* where a letter begins */
            places += Utf8Cells(text.str + i, text.size - i);
    return places;
}

/* A text in one line: a line's end or a tab in a value of the program's would break the row in two, and put every span after
 * it on another line. As many bytes as before, so that nothing else has to know */
internal String8 one_line(Arena *arena, String8 text) {
    for (usize i = 0; i < text.size; i++)
        if (text.str[i] < 32 || text.str[i] == 127) {
            String8 clean = Str8Copy(arena, text);
            for (usize k = i; k < clean.size; k++)
                if (clean.str[k] < 32 || clean.str[k] == 127)
                    clean.str[k] = ' ';
            return clean;
        }
    return text;
}

internal Span *pen_put(Pen *pen, String8 text, u32 cls) {
    text = one_line(pen->arena, text);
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
    if (!b->bucket_of)
        return; /* by type: chunks have no boxes (chunk_link knows the way) */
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
        if (Look_Walked(where))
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
    /* of a runtime's object: each field's key and whether it leads anywhere, by its place in `said`, and the key of what is
     * no field (the object's own). It is only read */
    String8 const *keys;
    b32 const *leads;
    String8 rest_key;
} PageRows;

/* as many digits as the last offset in so many bytes has: the rows line up on every page */
internal int offset_digits(u64 size) {
    int digits = 4;
    while (digits < 16 && size && (size - 1) >> (4 * digits))
        digits++;
    return digits;
}

/* over the rows, which byte of the 16 stands where: `00 01 ... 0f`, and over the letters. A ruler, no title: as quiet as
 * the offsets beside it. Only the empty place over those is a heading, by which lopan keeps the line in sight */
internal void page_ruler(Pen *pen, int digits) {
    Out o = OutMake();
    for (u32 j = 0; j < 16; j++)
        OutF(&o, "%02x%s", j, j == 7 ? "  " : j == 15 ? "" : " ");
    pen_put(pen, Str8F(pen->arena, "%*s", 1 + digits + 2, ""), Paint_Heading);
    pen_put(pen, Str8F(pen->arena, "%.*s  0123456789abcdef", Str8Expand(OutString(&o))), Paint_Comment);
    pen_newline(pen);
    OutRelease(&o);
}

/* `many[300] ...`: does a part of a long array begin with this field, to which the panel leads? Its row is not folded away */
internal b32 begins_range(String8 note) {
    usize at = Str8FindByte(note, '[');
    if (at == STR8_NOT_FOUND || at + 1 >= note.size || note.str[at + 1] < '0' || note.str[at + 1] > '9')
        return b_false;
    u64 index = Str8ToU64(Str8Skip(note, at + 1), 10);
    return index % 100 == 0;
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
    b32 told = rows->keys != 0;
    b32 writable = !told && got == len && may_change(p, b, rows->of->chunk, addr + off0);
    String8 whose = told ? Str8(0, 0) : edit_whose(b, p, arena, rows->of->chunk);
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
    u32 cache_line = Spread_Units().line;
    /* rows of 16, the pointers to chunks on the map in their colour and named after the row */
    u32 same = 0; /* rows like the one before, folded into one line (as hexdump does) */
    for (u32 off = 0; off < got; off += 16) {
        char line[176];
        MemSet(line, ' ', sizeof(line));
        u32 row = Min(16u, got - off);
        b32 like = off >= 16 && row == 16 && MemMatch(bytes + off, bytes + off - 16, 16);
        for (u32 j = 0; j < row && like && !told; j++) {
            u32 fi = field_of[off + j];
            like = !(fi && fields[fi - 1].off == off0 + off + j && begins_range(fields[fi - 1].note));
        }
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
        /* (the row's sign stands out where in the row a cache line of the processor begins, by the address and not by the offset) */
        b32 begins = (0 - (addr + off0 + off)) % cache_line < 16;
        span_add(&pen->spans, arena, line_no, 1, 1, begins ? Paint_Keyword : Paint_Comment);
        span_add(&pen->spans, arena, line_no, 2, (u32)w0 - 1, Paint_Comment);
        String8 tail = Str8(0, 0);
        b32 leads[2] = { 0 };      /* and whether it leads anywhere known */
        String8 in_ptr[2] = { 0 }; /* what each word points to, if a chunk: said with each of its bytes */
        for (u32 w = 0; w + 8 <= row && !told; w += 8) {
            u64 v = GetLE(bytes + off + w, 8);
            i64 to = v >= b->look->chunks[0].addr ? Look_ChunkAt(b->look->chunks, b->look->count, v) : -1;
            leads[w / 8] = to >= 0 || (v >= 4096 && Maps_Find(b->look->maps, v));
            if (to < 0)
                continue;
            b32 in_page = Look_IsPage(b->look, to);
            in_ptr[w / 8] = in_page || v == b->look->chunks[to].addr
                                ? Str8F(arena, "  in a pointer to 0x%llx", (unsigned long long)v)
                                : Str8F(arena, "  in a pointer to 0x%llx (0x%llx +%llu)", (unsigned long long)v,
                                        (unsigned long long)b->look->chunks[to].addr,
                                        (unsigned long long)(v - b->look->chunks[to].addr));
            u64 base = b->look->chunks[to].addr;
            String8 named = Str8F(arena, "0x%llx", (unsigned long long)base);
            /* In the editor its bytes are bytes like others, in a colour of their own: the panel says where it leads,
             * and is the way there. Else a link over the whole of it, and over its chunk's name after the row */
            if (tab || in_page)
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
            b32 lead = told ? fi && rows->leads[fi - 1] : leads[j / 8];
            if (fi) {
                ChunkField *fd = &fields[fi - 1];
                key = told ? rows->keys[fi - 1]
                           : Str8F(arena, "f%llx%.*s", (unsigned long long)fd->off, Str8Expand(rows->key_tail));
                if (!noted[fi - 1]) {
                    note = Str8F(arena, "+0x%llx  %.*s", (unsigned long long)fd->off, Str8Expand(fd->note));
                    noted[fi - 1] = 1;
                }
            } else {
                key = told ? rows->rest_key
                           : Str8F(arena, "+%llx%.*s", (unsigned long long)at, Str8Expand(rows->key_tail));
                String8 ch = v >= 32 && v < 127 ? Str8F(arena, " '%c'", (char)v) : Str8Lit("");
                note = Str8F(arena, "+0x%llx = 0x%02x %u%.*s%.*s", (unsigned long long)at, v, v, Str8Expand(ch),
                             Str8Expand(in_ptr[j / 8]));
            }
            Span *hex = span_add(&pen->spans, arena, line_no, hex0 + j * 3 + (j >= 8) + 1, 2,
                                 tab && lead          ? Paint_Type
                                 : v && (fi || !told) ? 0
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
            span_add(&pen->spans, arena, line_no, asc0 + j + 1, 1, tab && lead ? Paint_Type : 0)->key = key;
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

internal void block_add(Block *out, Look const *look, u32 chunk) {
    out->apart = out->apart || (out->count && out->chunks[out->count - 1] + 1 != chunk);
    out->chunks[out->count] = chunk;
    out->starts[out->count++] = out->total;
    out->total += Max(look->chunks[chunk].size, 1ull);
}

internal b32 block_find(Build *b, Proc *p, Arena *arena, String8 id, Block *out) {
    MemZero(out, sizeof(*out));
    Look *look = b->look;
    if (look && Str8HasPrefix(id, Str8Lit("type/"))) { /* a type of debug info's */
        TypeSource from;
        u32 *its,
            count = Source_Of(look, p, arena, &from) ? Source_Chunks(&from, look, arena, Str8Skip(id, 5), &its) : 0;
        out->chunks = PushArrayNoZero(arena, u32, count + 1);
        out->starts = PushArrayNoZero(arena, u64, count + 1);
        for (u32 i = 0; i < count; i++)
            block_add(out, look, its[i]);
        return count > 0;
    }
    if (look && b->by_type && Str8HasPrefix(id, Str8Lit("site-"))) { /* C's, beside a runtime's lines */
        out->chunks = PushArrayNoZero(arena, u32, look->count + 1);
        out->starts = PushArrayNoZero(arena, u64, look->count + 1);
        for (u32 i = 0; i < look->count; i++)
            if (!look->chunks[i].allocator && Str8Match(look->sites[look->site[i]].name, Str8Skip(id, 5)))
                block_add(out, look, i);
        return out->count > 0;
    }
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
        block_add(out, look, i);
    }
    return out->count > 0;
}

internal int lit_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u32 x = *(u32 const *)a, y = *(u32 const *)b;
    return x < y ? -1 : x > y;
}

MapLit Map_Chosen(Map *map, Proc *p, Arena *arena, String8 id) {
    Build *b = &map->builds[map->cur];
    MapLit lit = { 0 };
    if (!b->look || !id.size || Str8Match(id, Str8Lit(".")))
        return lit;
    u32 *its = PushArrayNoZero(arena, u32, b->look->count + 1), count = 0;
    Block block;
    Paged one;
    if (paged_find(b, id, &one)) {
        if (one.chunk >= 0)
            its[count++] = (u32)one.chunk;
    } else if (block_find(b, p, arena, id, &block)) {
        MemCopy(its, block.chunks, block.count * sizeof(u32));
        count = block.count;
    } else if (b->by_type) { /* a box of types, or of call sites: what is in those */
        u8 *under = PushArray(arena, u8, b->tree_count + 1);
        for (u32 i = 1; i < b->tree_count; i++) { /* (a box stands before those in it) */
            under[i] = Str8Match(b->tree[i].id, id) || under[b->tree[i].parent];
            if (!under[i] || b->tree[i].kind != N_Type || !block_find(b, p, arena, b->tree[i].id, &block))
                continue;
            block.count = Min(block.count, b->look->count - count); /* (a chunk is of one type) */
            MemCopy(its + count, block.chunks, block.count * sizeof(u32));
            count += block.count;
        }
        Sort(its, count, sizeof(u32), lit_cmp, 0);
    }
    lit.addrs = PushArrayNoZero(arena, u64, count + 1);
    lit.borns = PushArrayNoZero(arena, u64, count + 1);
    lit.count = count;
    for (u32 i = 0; i < count; i++) {
        lit.addrs[i] = b->look->chunks[its[i]].addr;
        lit.borns[i] = b->look->chunks[its[i]].born_ns;
    }
    return lit;
}

/* the last of its chunks that begins at `at` of the row or before */
internal u32 block_at(Block const *block, u64 at) {
    u32 after = SortedAfterKeys(block->starts, block->count, at);
    return after ? after - 1 : 0;
}

/* `on 41 cache lines, 16 would do`: how tight the chunks of a box lie; empty for one alone */
internal String8 block_tight(Arena *arena, Block const *block, Look const *look) {
    if (block->count < 2)
        return Str8(0, 0);
    SpreadUnits units = Spread_Units();
    SpreadCount c = { 0 };
    for (u32 i = 0; i < block->count; i++)
        Spread_Add(&c, units, look->chunks[block->chunks[i]].addr, look->chunks[block->chunks[i]].size);
    Spread s = Spread_Told(&c, units);
    if (s.lines <= s.lines_least + s.lines_least / 20)
        return Str8F(arena, "; on %.*s cache lines, as tight as can be", Str8Expand(Types_Number(arena, s.lines)));
    return Str8F(arena, "; on %.*s cache lines, %.*s would do side by side", Str8Expand(Types_Number(arena, s.lines)),
                 Str8Expand(Types_Number(arena, s.lines_least)));
}

/* A page of a type's that has none of its chunks: the count is of a look before this one if counting takes longer than a look (a
 * slow machine), and a program that makes and frees all the time may have freed them all by then. b_false: no such page (a
 * runtime's types have none of chunks) */
internal b32 none_left(Map *map, Arena *arena, String8 id, u64 k, u64 page, b32 bytes, String8 *text, String8 *spans) {
    TypeAbout about;
    if (!k || !Str8HasPrefix(id, Str8Lit("type/")) || !Types_About(map, arena, id, &about) || !about.type.chunks ||
        (k - 1) >= ((bytes ? about.type.bytes : about.type.count) + page - 1) / page)
        return b_false;
    *text = Str8F(arena,
                  "None of these is found now, of %.*s counted: the program may have freed them since. "
                  "The next look may find others.\n",
                  Str8Expand(Types_Number(arena, about.type.count)));
    *spans = Str8(0, 0);
    return b_true;
}

internal b32 block_page(Map *map, Proc *p, b32 paused, Arena *arena, String8 id, u64 k, b32 tab, String8 *text,
                        String8 *spans) {
    enum {
        GAP_SAID = 64 /* more between two chunks than malloc's own header and what it rounds up to */
    };
    Build *b = &map->builds[map->cur];
    Look *look = b->look;
    Block block = { 0 };
    if (!k || !block_find(b, p, arena, id, &block) || (k - 1) >= (block.total + PAGE_BYTES - 1) / PAGE_BYTES)
        return !block.count && none_left(map, arena, id, k, PAGE_BYTES, b_true, text, spans);
    u64 from = (k - 1) * PAGE_BYTES, to = Min(from + PAGE_BYTES, block.total);
    u32 first = block_at(&block, from), last = block_at(&block, to - 1);

    Pen pen = { .arena = arena, .out = OutMake(), .line = 1, .col = 1 };
    pen_put(&pen,
            Str8F(arena, "%u chunk%s, by address%.*s%s%s%.*s", block.count, block.count == 1 ? "" : "s",
                  Str8Expand(block_tight(arena, &block, look)),
                  block.apart ? "; others lie between them in memory" : "",
                  paused ? "; read now, not at the pause" : "",
                  Str8Expand(change_said(arena, p, b, block.chunks[first], look->chunks[block.chunks[first]].addr))),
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
    Proc_ReadOwn(p, src, bytes, lens, got, shown);

    int digits = 4;
    for (u32 i = 0; i < shown; i++)
        digits = Max(digits, offset_digits(look->chunks[block.chunks[first + i]].size));
    if (tab)
        page_ruler(&pen, digits);
    for (u32 i = 0; i < shown; i++) {
        u32 at = block.chunks[first + i];
        Chunk const *c = &look->chunks[at];
        Site const *site = &look->sites[look->site[at]];
        String8 where = Look_Walked(site->name) ? Str8Lit("walked") : site->name;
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
        /* (what was read may be another's by now: then none of it is shown) */
        b32 gone = !Look_Lives(look, at);
        PageFields said = { 0 };
        if (got[i] && !gone)
            said = page_fields(map, p, arena, c, site->pc, c->addr, c->addr + c->size, offs[i], bytes[i], got[i]);

        /* Whose the rows under it are: a title, which lopan puts beside the first of them where there is room (the
         * tab's flag `aside`), and which doesn't take the place of the numbers it keeps in sight (page_ruler) */
        pen_put(&pen, said.type.size ? said.type : where, Paint_Heading);
        OutStr(&pen.out, Str8Lit("  "));
        pen.col += 2;
        Span *title = pen_put(&pen, Str8F(arena, "0x%llx", (unsigned long long)c->addr), Paint_Type);
        if (tab) /* (a click chooses: the panel has the way to its box) */
            title->key = Str8F(arena, "+%llx@%llx", (unsigned long long)offs[i], (unsigned long long)c->addr);
        else
            span_link(b, arena, title, at, c->addr);
        String8 more = Str8F(arena, "  %.*s%s%.*s", Str8Expand(Map_SizeText(arena, c->size)),
                             said.type.size ? ", " : "", Str8Expand(said.type.size ? where : Str8(0, 0)));
        if (offs[i])
            more = Str8F(arena, "%.*s, from +0x%llx on", Str8Expand(more), (unsigned long long)offs[i]);
        if (gone)
            more = Str8F(arena, "%.*s, gone: the program freed it since the last look", Str8Expand(more));
        pen_put(&pen, more, Paint_Comment);
        pen_newline(&pen);
        if (c->size && !gone) {
            Paged of = { at, c->addr, c->size, where };
            String8 key_tail = Str8F(arena, "@%llx", (unsigned long long)c->addr);
            page_rows(&pen, map, p,
                      &(PageRows){ .of = &of,
                                   .said = &said,
                                   .off0 = offs[i],
                                   .bytes = bytes[i],
                                   .got = got[i],
                                   .len = lens[i],
                                   .tab = tab,
                                   .key_tail = key_tail,
                                   .digits = digits });
        }
    }
    *text = Str8Copy(arena, OutString(&pen.out));
    *spans = spans_text(arena, &pen.spans);
    OutRelease(&pen.out);
    return b_true;
}

b32 Map_OfChunks(Map *map, Arena *arena, String8 id) {
    TypeAbout about;
    if (Str8HasPrefix(id, Str8Lit("line/")) || Str8HasPrefix(id, Str8Lit("made/")))
        return b_false; /* (by call site: what a runtime made) */
    if (Str8HasPrefix(id, Str8Lit("thousand/")))
        return b_false; /* (a part of a type's objects: as those of a runtime's, whoever says them) */
    return !Str8HasPrefix(id, Str8Lit("type/")) || (Types_About(map, arena, id, &about) && about.type.chunks);
}

b32 Map_PageMoves(Map *map, Arena *arena, String8 id) {
    Build *b = &map->builds[map->cur];
    Paged of;
    if (!b->look)
        return b_false;
    if (Str8HasPrefix(id, Str8Lit("0x")) && paged_find(b, id, &of) && of.chunk >= 0) {
        u32 allocator = b->look->chunks[of.chunk].allocator;
        Runtime const *rt = allocator ? Look_RuntimeOf(b->look, allocator) : 0;
        return rt && rt->moves;
    }
    if (Str8HasPrefix(id, Str8Lit("type/")) && Map_OfChunks(map, arena, id))
        return b_false; /* (by debug info: malloc's) */
    for (u32 i = 1; i < Alloc_Count() && i < 64; i++) {
        Runtime const *rt = b->look->runtimes >> i & 1 ? Runtime_Of(i) : 0;
        if (rt && rt->moves)
            return b_true;
    }
    return b_false;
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
    Proc_ReadOwn(p, &src, &bytes, &len, &got, 1);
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
        head = Str8F(arena, "%.*s%.*s", Str8Expand(head), Str8Expand(change_said(arena, p, b, ci, addr)));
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
    page_rows(&pen, map, p,
              &(PageRows){ .of = &of,
                           .said = &said,
                           .off0 = off0,
                           .bytes = bytes,
                           .got = got,
                           .len = len,
                           .tab = tab,
                           .digits = offset_digits(size) });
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

/* A part of the panel: its name, alone on a line. lopan shows the parts as tabs (the tab's flag `parts`), or, if it knows
 * nothing of that, one below the other */
internal void pen_part(Pen *pen, String8 name) {
    if (pen->parted)
        pen_newline(pen);
    pen->parted = b_true;
    pen_put(pen, name, Paint_Heading);
    pen_newline(pen);
}

/* the names of a table's columns: one heading from the line's beginning to its end, which is how lopan knows a table */
internal void pen_columns(Pen *pen, String8 names) {
    pen_put(pen, names, Paint_Heading);
    pen_newline(pen);
}

/* a text of the program's, with its own lines */
internal void pen_lines(Pen *pen, String8 text) {
    while (text.size) {
        usize end = Str8FindByte(text, '\n');
        String8 line = end == STR8_NOT_FOUND ? text : Str8Prefix(text, end);
        text = end == STR8_NOT_FOUND ? Str8(0, 0) : Str8Skip(text, end + 1);
        if (line.size)
            pen_put(pen, line, 0);
        pen_newline(pen);
    }
}

/* something in a part, and what is said of it on its line */
internal void pen_topic(Pen *pen, String8 topic, String8 says) {
    pen_put(pen, topic, Paint_Type);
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
                            "f f90 f95 f03 f08 java kt scala cs fs py pyi rb php erl hrl ex exs js ts ads adb pas pp "
                            "cr odin vala s S asm y l re ");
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

/* the way to a chunk; by type there are no boxes of chunks, and it leads to the object there, if its type is known */
internal void chunk_link(Pen *pen, Build *b, Proc *p, Span *span, i64 chunk, u64 at) {
    Arena *arena = pen->arena;
    if (b->bucket_of) {
        span_link(b, arena, span, chunk, at);
        return;
    }
    if (!pen->from_asked) {
        TypeSource *from = PushStruct(arena, TypeSource);
        pen->from = Source_Of(b->look, p, arena, from) ? from : 0;
        pen->from_asked = b_true;
    }
    HeapObject there;
    if (pen->from && Source_ObjectAt(pen->from, arena, at, &there))
        span->dst = Types_ObjectId(arena, there.addr, there.mark, there.when, there.place, there.key);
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
        chunk_link(pen, b, p, span, chunk, to);
    return span;
}

/* beside a page of several chunks: the way to the one it is about, which has a box of its own if there is room for it */
internal void panel_chunk_link(Pen *pen, Build *b, Proc *p, i64 chunk) {
    if (!pen->key_tail.size || chunk < 0 || (b->bucket_of && !b->buckets[b->bucket_of[chunk]].promoted))
        return;
    u64 addr = b->look->chunks[chunk].addr;
    pen_put(pen, Str8Lit("its own box: "), Paint_Comment);
    Span *link = pen_put(pen, Str8F(pen->arena, "0x%llx", (unsigned long long)addr), Paint_Type);
    chunk_link(pen, b, p, link, chunk, addr);
    pen_newline(pen);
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

#define PANEL_FIELDS 1000 /* shown of an object; if it has more, those around the cursor */

/* as many letters of a text as so many places have room for */
internal String8 first_of(String8 text, u32 places) {
    usize end = 0;
    for (u32 have = 0; end < text.size;) {
        usize next = end + 1;
        while (next < text.size && (text.str[next] & 0xc0) == 0x80)
            next++;
        have += cells(Str8Skip(Str8Prefix(text, next), end));
        if (have > places)
            break;
        end = next;
    }
    return Str8Prefix(text, end);
}

/* no more than so many places of a text, cut with dots */
internal String8 cut_to(Arena *arena, String8 text, u32 places) {
    return cells(text) <= places ? text : Str8F(arena, "%.*s...", Str8Expand(first_of(text, Max(places, 3u) - 3)));
}

/* a row of the fields: one of the object, or, a level deeper, of what a pointer of it leads to */
typedef struct {
    TypedField const *field;
    Paged of; /* the chunk it is in */
    u32 level;
    b32 writable;
    String8 key_tail, whose;
    /* of an object of a runtime's (told): its value is said in `field`, as text */
    b32 told;
    String8 key, dst, note, type_note;
    u32 paint;
} FieldRow;

/* a field's row: name, offset, size, type, value */
internal void field_row(Pen *pen, Map *map, Proc *p, FieldRow const *row, u32 const *cols) {
    Arena *arena = pen->arena;
    TypedField const *f = row->field;
    b32 group = f->kind == Value_Group;
    /* its name and its value have the key its bytes have on the page: which are which is seen by it. (A group's bytes
     * are its fields') */
    String8 key = row->told          ? row->key
                  : f->len && !group ? Str8F(arena, "f%llx%.*s", (unsigned long long)f->off, Str8Expand(row->key_tail))
                                     : Str8(0, 0);
    u32 in = 2 * (row->level + 1);
    OutF(&pen->out, "%*s", (int)in, "");
    pen->col += in;
    pen_put(pen, f->name.size ? f->name : Str8Lit("(it)"), 0)->key = key;
    pen_to(pen, cols[0]);
    if (f->len) {
        pen_put(pen, Str8F(arena, "0x%02llx", (unsigned long long)f->off), Paint_Comment);
        pen_to(pen, cols[1]);
        pen_put(pen, Str8F(arena, "%u", f->len), Paint_Comment);
    }
    if (cols[3] > cols[2]) { /* (else no type is known) */
        pen_to(pen, cols[2]);
        pen_put(pen, row->told ? cut_to(arena, f->type, cols[3] - cols[2] - 2) : f->type, Paint_Comment)->note =
            row->type_note;
    }
    pen_to(pen, cols[3]);
    if (group) {
        Span *value = pen_put(pen, f->value, f->range ? Paint_Type : Paint_Comment);
        if (f->range && pen->box.size) { /* to its first: then the place is in it, and it is gone into */
            value->dst = pen->box;
            value->tab_page = (pen->box_at + f->off) / PAGE_BYTES + 1;
            value->at = Str8F(arena, "f%llx%.*s", (unsigned long long)f->off, Str8Expand(row->key_tail));
        }
    } else if (row->told) {
        Span *value = pen_put(pen, f->value, row->paint);
        value->key = key;
        value->dst = row->dst;
        value->note = row->note;
    } else {
        pen_field(pen, map, p, &row->of, f, row->writable, row->whose, ~0u)->key = key;
        if (f->leads.size) {
            pen_to(pen, 0);
            pen_put(pen, f->leads, Paint_Comment);
        }
    }
    pen_newline(pen);
}

/* a table of fields, each column as wide as its widest. before, more: there are others, not shown */
internal void fields_table(Pen *pen, Map *map, Proc *p, FieldRow const *rows, u32 count, u32 before, b32 more) {
    enum {
        WIDEST_NAME = 34,
        WIDEST_TYPE = 30
    };
    Arena *arena = pen->arena;
    u32 name = 4, type = 4, sizes = 4, offs = 6;
    for (u32 i = 0; i < count; i++) {
        TypedField const *f = rows[i].field;
        name = Max(name, Min(2 * (rows[i].level + 1) + cells(f->name), (u32)WIDEST_NAME));
        type = Max(type, Min(cells(f->type), (u32)WIDEST_TYPE));
        offs = Max(offs, (u32)Str8F(arena, "0x%02llx", (unsigned long long)f->off).size);
        sizes = Max(sizes, (u32)Str8F(arena, "%u", f->len).size);
    }
    u32 cols[4] = { name + 3, 0, 0, 0 };
    cols[1] = cols[0] + offs + 2;
    cols[2] = cols[1] + sizes + 2;
    /* a runtime that knows no type of any field: no column of nothing */
    b32 types = !count;
    for (u32 i = 0; i < count && !types; i++)
        types = !rows[i].told || !Str8Match(rows[i].field->type, Str8Lit("-"));
    cols[3] = types ? cols[2] + type + 2 : cols[2];

    pen_columns(pen, Str8F(arena, "%-*s%-*s%-*s%-*s%s", (int)cols[0] - 1, "name", (int)(cols[1] - cols[0]), "offset",
                           (int)(cols[2] - cols[1]), "size", (int)(cols[3] - cols[2]), types ? "type" : "", "value"));
    if (before)
        pen_line(pen, Str8F(arena, "(%u fields before)", before), Paint_Comment);
    for (u32 i = 0; i < count; i++)
        field_row(pen, map, p, &rows[i], cols);
    if (more)
        pen_line(pen, Str8Lit("(more fields after)"), Paint_Comment);
}

/* the fields of the object the cursor is in, a table: what is in a struct of its own under that, a place further in,
 * and what a pointer leads to under the pointer, one step, for the first of them */
internal void panel_fields(Pen *pen, Map *map, Proc *p, Paged const *of, TypedObject const *object, u64 at,
                           b32 writable, String8 whose) {
    enum {
        FOLLOWED = 8,
        OF_EACH = 8
    };
    Build *b = &map->builds[map->cur];
    Look *look = b->look;
    Arena *arena = pen->arena;
    u32 cap = object->field_count + (FOLLOWED + 1) * OF_EACH, count = 0, followed = 0;
    FieldRow *rows = PushArray(arena, FieldRow, cap + 1);
    for (u32 i = 0; i < object->field_count; i++) {
        TypedField const *f = &object->fields[i];
        rows[count++] = (FieldRow){
            .field = f, .of = *of, .level = f->level, .writable = writable, .key_tail = pen->key_tail, .whose = whose
        };
        b32 here = at >= f->off && at < f->off + f->len;
        /* (a union may have many at the cursor's bytes: one more than the first few is all there is room for) */
        if (f->kind != Value_Pointer || !f->bytes || followed >= FOLLOWED + (here ? 1u : 0u))
            continue;
        u64 to = GetLE(f->bytes, 8);
        i64 chunk = to ? Look_ChunkAt(look->chunks, look->count, to) : -1;
        TypedObject *target = PushStruct(arena, TypedObject);
        if (chunk < 0 ||
            !Dwarf_Object(p, look->maps, &look->chunks[chunk], look->sites[look->site[chunk]].pc, look->chunks,
                          look->count, to - look->chunks[chunk].addr, OF_EACH, b_false, arena, target))
            continue;
        followed++;
        Chunk const *c = &look->chunks[chunk];
        Paged its = { chunk, c->addr, c->size, look->sites[look->site[chunk]].name };
        String8 tail = Str8F(arena, "@%llx", (unsigned long long)c->addr), its_whose = edit_whose(b, p, arena, chunk);
        for (u32 k = 0; k < target->field_count && k < OF_EACH && count < cap; k++) {
            TypedField const *t = &target->fields[k];
            if (!t->level) /* what is directly in it, and no deeper */
                rows[count++] = (FieldRow){ .field = t,
                                            .of = its,
                                            .level = f->level + 1,
                                            .writable = may_change(p, b, chunk, c->addr),
                                            .key_tail = tail,
                                            .whose = its_whose };
        }
    }

    pen_part(pen, Str8Lit("fields"));
    fields_table(pen, map, p, rows, count, object->before, object->more);
}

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
#define EDIT(kind, len) (writable ? field_edit(arena, kind, of->addr + off, bytes, len, whose) : Str8(0, 0))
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
        String8 there = word_says(map, p, arena, raw);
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

/* what the bytes at the cursor may be, the likelier first: from there on, and from the beginning of the 8 they are in,
 * as one points into the middle of a number as often as at its start. What they can't well be isn't said */
internal void panel_read_as(Pen *pen, Map *map, Proc *p, Paged const *of, u64 at, b32 writable, String8 whose) {
    Arena *arena = pen->arena;
    pen_part(pen, Str8Lit("read as"));
    Readings *all = PushStruct(arena, Readings);
    all->arena = arena;
    u64 of_eight = at & ~7ull;
    readings_at(all, map, p, of, at, b_true, writable, whose);
    if (of_eight != at)
        readings_at(all, map, p, of, of_eight, b_false, writable, whose);
    if (!all->count) {
        pen_line(pen, Str8Lit("(not readable)"), Paint_Comment);
        return;
    }
    Sort(all->items, all->count, sizeof(Reading), reading_cmp, 0);
    u32 value = 5, hex = 6;
    for (u32 i = 0; i < all->count; i++)
        value = Max(value, Min(all->items[i].leads ? 14u : cells(all->items[i].value), 46u));
    for (u32 i = 0; i < all->count; i++)
        hex = Max(hex, (u32)all->items[i].hex.size);
    u32 cols[3] = { 13, 13 + value + 2, 13 + value + 2 + hex + 2 };
    pen_columns(pen, Str8F(arena, "%-*s%-*s%-*s%s", 12, "type", (int)(cols[1] - cols[0]), "value",
                           (int)(cols[2] - cols[1]), "in hex", "from"));
    for (u32 i = 0; i < all->count; i++) {
        Reading *is = &all->items[i];
        pen_put(pen, is->type, 0);
        pen_to(pen, cols[0]);
        if (is->leads)
            panel_pointer(pen, map, p, is->leads, Str8(0, 0));
        else
            pen_put(pen, is->value, is->edit.size ? Paint_Number : 0)->edit = is->edit;
        pen_to(pen, cols[1]);
        /* (what a pointer leads to says more than its digits again) */
        pen_put(pen, is->leads || !is->hex.size ? Str8Lit("-") : is->hex, Paint_Comment);
        pen_to(pen, cols[2]);
        pen_put(
            pen,
            Str8F(arena, "+0x%llx%s%.*s", (unsigned long long)is->off, is->note.size ? "  " : "", Str8Expand(is->note)),
            Paint_Comment);
        pen_newline(pen);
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
    pen_part(pen, Str8Lit("fields"));
    pen_line(pen, Str8Lit("as its runtime has them"), Paint_Comment);
    if (first)
        pen_line(pen, Str8F(pen->arena, "(%u before, on this page)", first), Paint_Comment);
    for (u32 i = first; i < end; i++) {
        ChunkField *f = &said->items[i];
        b32 here = at >= f->off && at < f->off + f->len;
        pen_to(pen, 0);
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

void Map_HaltPage(Map *map, Proc *p, Arena *arena, HaltRow const *rows, u32 count, String8 why, Stack const *stack,
                  Stack const *before, String8 *text, String8 *spans) {
    enum {
        CALLS = 6
    };
    Look *look = map->builds[map->cur].look;
    Pen pen = { .arena = arena, .out = OutMake(), .line = 1, .col = 1 };
    if (why.size) {
        pen_topic(&pen, Str8Lit("the program stands still"), why);
        Stack const *both[] = { stack, before };
        for (u32 s = 0; s < 2; s++) {
            if (!both[s])
                continue;
            if (s)
                pen_line(&pen, Str8Lit("it was freed before in"), Paint_Heading);
            for (u32 i = 0; i < Min(both[s]->nframes, (u32)CALLS); i++) {
                String8 path;
                u32 line;
                String8 place = call_place(arena, p, look->maps, both[s]->frames[i], &path, &line);
                pen_to(&pen, 0);
                pen_put(&pen, place, 0)->note = path;
                pen_newline(&pen);
            }
        }
        pen_newline(&pen);
    }
    pen_columns(&pen, Str8Lit("halt the program when"));
    u32 wide = 0;
    for (u32 i = 0; i < count; i++)
        wide = Max(wide, cells(rows[i].says));
    for (u32 i = 0; i < count; i++) {
        pen_put(&pen, rows[i].says, 0);
        pen_to(&pen, wide + 3);
        Span *value =
            pen_put(&pen, rows[i].value, Str8Match(rows[i].value, Str8Lit("no")) ? Paint_Comment : Paint_Number);
        value->key = value->edit = rows[i].edit;
        value->note = Str8Lit("it is halted in that very call, and with Space it runs on");
        if (rows[i].beside.size) {
            pen_to(&pen, wide + 3 + 12);
            pen_put(&pen, rows[i].beside, Paint_Comment);
        }
        pen_newline(&pen);
    }
    *text = Str8Copy(arena, OutString(&pen.out));
    *spans = spans_text(arena, &pen.spans);
    OutRelease(&pen.out);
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
        String8 unnamed = Look_Unnamed(p, look->maps, arena, sym.module, stack.frames[i]);
        if (Str8Match(sym.name.size ? sym.name : unnamed, site))
            at = i;
    }
    if (at == stack.nframes) {
        /* (a stack's frame is a chunk on the map, and nobody allocated it) */
        Runtime const *rt = Look_RuntimeOf(look, look->chunks[chunk].allocator);
        if (!(rt && rt->regions_first))
            pen_topic(pen, heading, Str8Lit("where is not known: it was not seen being allocated"));
        return b_false;
    }

    String8 path, program = Str8(0, 0);
    u32 line;
    u64 unused;
    String8 place = call_place(arena, p, look->maps, stack.frames[at], &path, &line);
    pen_topic(pen, heading, Str8(0, 0));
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
        pen_topic(pen, Str8Lit("read as a type"), Str8Lit("no debug info with a type that fits (cc -g)"));
        return;
    }
    pen_topic(pen, Str8Lit("read as a type"), Str8Lit("only shown so, nothing is written"));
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
    pen_topic(pen, Str8Lit("pointed to by"), Str8Lit("only looked for among the chunks on screen"));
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
                    if (object.fields[f].off == at && object.fields[f].len && object.fields[f].kind != Value_Group)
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
    b32 gone;     /* the program freed it since the look */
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

/* a table's columns are values: no groups, and of a union the first member alone */
internal void values_only(TypedObject *object) {
    u32 kept = 0;
    for (u32 i = 0; i < object->field_count; i++)
        if (object->fields[i].kind != Value_Group && !object->fields[i].other)
            object->fields[kept++] = object->fields[i];
    object->field_count = kept;
}

/* the rows of one type from `first` on, as a table: a line of names, then a line each */
/* of_type: the type the page is of, empty if it isn't a type's */
internal void values_table(Pen *pen, Map *map, Proc *p, ValueRow *rows, u32 count, u32 first, u32 table,
                           String8 of_type) {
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
    b32 gone = b_true; /* (of those nothing is read: they are what the look said) */
    for (u32 i = first; i < count; i++)
        gone = gone && (rows[i].table != table || rows[i].gone);
    String8 what = typed ? shape->type : gone && of_type.size ? of_type : Str8Lit("type not known");
    pen_put(pen,
            Str8F(arena, "%.*s, %u row%s%s", Str8Expand(what), ways, ways == 1 ? "" : "s",
                  typed && shape->more ? "; its first fields: the panel has all" : ""),
            Paint_Comment);
    pen_newline(pen);
    pen_put(pen, Str8Lit("chunk"), Paint_Heading);
    u32 col = 1 + chunk_width + 2;
    for (u32 c = 0; c < columns; c++) {
        pen_to(pen, col);
        Span *head = pen_put(pen, shape->fields[c].path.size ? shape->fields[c].path : Str8Lit("(it)"), Paint_Heading);
        head->note = shape->fields[c].type;
        /* (a column is told by its first row's) */
        if (shape->fields[c].len)
            head->key = Str8F(arena, "h%llx@%llx", (unsigned long long)shape->fields[c].off,
                              (unsigned long long)look->chunks[rows[first].chunk].addr);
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
        String8 where = Look_Walked(site->name) ? Str8Lit("walked") : site->name;
        Paged of = { row->chunk, c->addr, c->size, where };
        String8 whose = edit_whose(b, p, arena, row->chunk);

        /* No cell is a link: a click chooses, and the panel beside has the ways on. The chunk's cell is the object's first
         * byte, as is all of the row that is no field */
        String8 row_key = Str8F(arena, "+%llx@%llx", (unsigned long long)row->object.off, (unsigned long long)c->addr);
        Span *name = pen_put(pen, Str8F(arena, "0x%llx", (unsigned long long)c->addr), Paint_Type);
        name->key = row_key;
        name->note = Str8F(arena, "%.*s, %.*s", Str8Expand(Map_SizeText(arena, c->size)), Str8Expand(where));
        if (typed && row->object.count > 1)
            pen_put(pen, Str8F(arena, "[%llu]", (unsigned long long)row->object.index), Paint_Comment)->key = row_key;
        col = 1 + chunk_width + 2;
        for (u32 k = 0; k < columns; k++) {
            TypedField *f = &row->object.fields[k];
            pen_to(pen, col);
            Span *cell = pen_field(pen, map, p, &of, f, may_change(p, b, row->chunk, c->addr), whose, WIDEST);
            cell->dst = Str8(0, 0);
            cell->page = cell->tab_page = 0;
            cell->key =
                f->len ? Str8F(arena, "f%llx@%llx", (unsigned long long)f->off, (unsigned long long)c->addr) : row_key;
            String8 more = f->leads.size ? f->leads : cell->note.size ? cell->note : f->value;
            cell->note = Str8F(arena, "%.*s = %.*s (%.*s)", Str8Expand(f->path), Str8Expand(more), Str8Expand(f->type));
            col += widths[k] + 2;
        }
        if (!typed) {
            pen_to(pen, col);
            pen_put(pen, Map_SizeText(arena, c->size), Paint_Number)->key = row_key;
            pen_to(pen, col + 10);
            pen_put(pen, where.size > 24 ? Str8F(arena, "%.*s...", Str8Expand(Str8PrefixUtf8(where, 21))) : where, 0)
                ->key = row_key;
            pen_to(pen, col + 10 + 26);
            pen_put(pen, row->says, Paint_Comment)->key = row_key;
        }
        pen_newline(pen);
        if (row->left) {
            pen_put(pen, Str8F(arena, "(%u more in this chunk: open it for them)", row->left), Paint_Comment)->key =
                row_key;
            pen_newline(pen);
        }
    }
}

/* where the pointers of these bytes lead, those to chunks: the first of them */
internal void panel_leads_to(Pen *pen, Map *map, Proc *p, TypedObject const *object, u64 off0, u8 const *bytes,
                             u32 got) {
    enum {
        SHOWN = 16
    };
    Look *look = map->builds[map->cur].look;
    Arena *arena = pen->arena;
    pen_topic(pen, Str8Lit("points to"), Str8(0, 0));
    u32 found = 0;
    for (u32 w = 0; w + 8 <= got; w += 8) {
        u64 to = GetLE(bytes + w, 8), off = off0 + w;
        i64 chunk = to ? Look_ChunkAt(look->chunks, look->count, to) : -1;
        if (chunk < 0 || ++found > SHOWN)
            continue;
        String8 from = Str8F(arena, "+0x%llx", (unsigned long long)off);
        for (u32 f = 0; f < object->field_count; f++)
            if (object->fields[f].off == off && object->fields[f].kind == Value_Pointer)
                from = object->fields[f].path;
        pen_to(pen, 0);
        panel_pointer(pen, map, p, to, Str8(0, 0));
        pen_to(pen, 19);
        pen_put(pen, from, 0);
        pen_to(pen, 0);
        pen_put(pen, look->sites[look->site[chunk]].name, Paint_Comment);
        pen_newline(pen);
    }
    if (found > SHOWN)
        pen_line(pen, Str8F(arena, "and %u more on this page", found - SHOWN), Paint_Comment);
    if (!found)
        pen_line(pen, Str8Lit("no chunk, as far as this page goes"), Paint_Comment);
}

b32 Map_Values(Map *map, Proc *p, b32 paused, Arena *arena, String8 id, u64 k, String8 *text, String8 *spans) {
    enum {
        ELEMENTS = 16 /* of an array, in one chunk */
    };
    Build *b = &map->builds[map->cur];
    Look *look = b->look;
    Block block = { 0 };
    if (!k || !block_find(b, p, arena, id, &block) || (k - 1) * VALUES_ROWS >= block.count)
        return !block.count && none_left(map, arena, id, k, VALUES_ROWS, b_false, text, spans);
    u32 first = (u32)(k - 1) * VALUES_ROWS, end = Min(block.count, first + VALUES_ROWS);

    TypeAbout about;
    String8 of =
        Str8HasPrefix(id, Str8Lit("type/")) && Types_About(map, arena, id, &about) ? about.type.name : Str8(0, 0);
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
            if (!Look_Lives(look, at))
                rows[count - 1].says = Str8Lit("gone: the program freed it since the last look"),
                             rows[count - 1].gone = b_true;
            continue;
        }
        u32 shown = (u32)Min(object.count, (u64)ELEMENTS), begun = count;
        for (u32 e = 0; e < shown; e++) {
            if (e && !Dwarf_Object(p, look->maps, c, site->pc, look->chunks, look->count, e * object.size,
                                   VALUES_COLUMNS, b_true, arena, &object))
                break;
            values_only(&object);
            rows[count++] = (ValueRow){ .chunk = at, .typed = b_true, .object = object };
        }
        if (!Look_Lives(look, at)) { /* (another's values, maybe) */
            count = begun;
            rows[count++] = (ValueRow){ .chunk = at,
                                        .says = Str8Lit("gone: the program freed it since the last look"),
                                        .gone = b_true };
            continue;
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
            values_table(&pen, map, p, rows, count, i, ++tables, of);
    *text = Str8Copy(arena, OutString(&pen.out));
    *spans = spans_text(arena, &pen.spans);
    OutRelease(&pen.out);
    return b_true;
}

internal b32 held_by(Pen *pen, Map *map, TypeSource const *from, HeapObject const *it);

/* The parts of a chunk's long arrays that the reader opened stay open while the panel is about that chunk: else the rows of the
 * one that is left would go, and all below it would jump */
internal OpenParts const *parts_open(Map *map, Chunk const *c) {
    if (map->parts_of != c->addr || map->parts_born != c->born_ns) {
        MemZero(&map->parts, sizeof(map->parts));
        map->parts_of = c->addr;
        map->parts_born = c->born_ns;
    }
    return &map->parts;
}

internal void part_opened(Map *map, TypedObject const *object) {
    OpenParts *open = &map->parts;
    for (u32 i = 0; i < open->count; i++)
        if (open->at[i] >= object->part && open->at[i] < object->part + object->part_size)
            return;
    if (open->count == ArrayCount(open->at)) /* the oldest goes */
        MemMove(open->at, open->at + 1, --open->count * sizeof(u64));
    open->at[open->count++] = object->part;
}

internal b32 panel_of(Map *map, Proc *p, Model *model, Arena *arena, String8 id, b32 values, u64 k, String8 key,
                      String8 box, u64 box_at, String8 *text, String8 *spans) {
    Build *b = &map->builds[map->cur];
    Paged of;
    if (!paged_find(b, id, &of)) {
        /* a box of several chunks: the cell's key ends in whose it is (`f18@ADDR`); no key: the page's first */
        Block block;
        if (!k || !block_find(b, p, arena, id, &block))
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
        u64 begins = 0;
        for (u32 i = first; i < block.count && !begins; i++)
            if (b->look->chunks[block.chunks[i]].addr == chunk)
                begins = block.starts[i] + 1;
        return panel_of(map, p, model, arena, Str8F(arena, "0x%llx", (unsigned long long)chunk), b_false,
                        off / PAGE_BYTES + 1,
                        Str8F(arena, "%c%llx@%llx", key.size && key.str[0] == 'h' ? 'h' : '+', (unsigned long long)off,
                              (unsigned long long)chunk),
                        id, begins ? begins - 1 : 0, text, spans);
    }
    if (!of.size || !k || (k - 1) * PAGE_BYTES >= of.size)
        return b_false;
    /* the cell: a field's (`f18`) or a byte's (`+18`), from the chunk's start; none: where the page begins */
    u64 page_at = (k - 1) * PAGE_BYTES;
    u64 at = key.size > 1 ? Str8ToU64(Str8Skip(key, 1), 16) : page_at;
    if (at >= of.size)
        return b_false;

    Look *look = b->look;
    b32 writable = may_change(p, b, of.chunk, of.addr + at);
    String8 whose = edit_whose(b, p, arena, of.chunk);
    b32 column = key.size && key.str[0] == 'h'; /* the head of one, in the table of values */
    Chunk const *c = of.chunk >= 0 ? &look->chunks[of.chunk] : 0;
    u64 site_pc = c ? look->sites[look->site[of.chunk]].pc : 0;
    usize tail_at = Str8FindByte(key, '@');
    Pen pen = { .arena = arena,
                .out = OutMake(),
                .line = 1,
                .col = 1,
                .key_tail = tail_at == STR8_NOT_FOUND ? Str8(0, 0) : Str8Skip(key, tail_at),
                .box = box,
                .box_at = box_at };

    /* what it is: by its runtime, else its debug info, else by the bytes alone */
    u32 page_len = (u32)Min((u64)PAGE_BYTES, of.size - page_at), got = 0;
    u8 *bytes = PushArray(arena, u8, page_len + 8);
    u64 from = of.addr + page_at;
    Proc_ReadOwn(p, &from, &bytes, &page_len, &got, 1);
    /* (the program runs on: what was read may be another's by now, at the same address) */
    if (c && !Look_Lives(look, (u32)of.chunk)) {
        pen_line(&pen, Str8Lit("this one is gone: the program freed it since the last look"), Paint_Comment);
        goto done;
    }
    PageFields said = page_fields(map, p, arena, c, site_pc, of.addr, of.addr + of.size, page_at, bytes, got);
    TypedObject object = { 0 };
    b32 typed = c && !said.by_runtime &&
                Dwarf_ObjectWhole(p, look->maps, c, site_pc, look->chunks, look->count, at, PANEL_FIELDS,
                                  parts_open(map, c), arena, &object);
    /* (and so its fields, which were read after that) */
    if (typed && !Look_Lives(look, (u32)of.chunk)) {
        pen_line(&pen, Str8Lit("this one is gone: the program freed it since the last look"), Paint_Comment);
        goto done;
    }
    if (typed && object.part_size)
        part_opened(map, &object);
    /* What says most about a cell comes first: that part is what opens. Before the parts, what it is, which is seen
     * with each */
    if (typed && column) {
        for (u32 i = 0; i < object.field_count; i++) {
            TypedField const *f = &object.fields[i];
            if (f->off != at || f->kind == Value_Group || f->other)
                continue;
            pen_topic(&pen, f->path.size ? f->path : Str8Lit("(it)"),
                      Str8F(arena, "a field of %.*s: %.*s, %u byte%s at 0x%02llx", Str8Expand(object.type),
                            Str8Expand(f->type), f->len, f->len == 1 ? "" : "s",
                            (unsigned long long)(f->off - object.off)));
            break;
        }
    } else if (typed) {
        String8 which = object.count > 1 ? Str8F(arena, "%llu of %llu in this chunk",
                                                 (unsigned long long)object.index + 1, (unsigned long long)object.count)
                                         : Str8(0, 0);
        if (object.chosen)
            which = Str8F(arena, "%.*s%sread so as you chose", Str8Expand(which), which.size ? "; " : "");
        pen_topic(&pen, object.type, which);
        panel_chunk_link(&pen, b, p, of.chunk);
        panel_fields(&pen, map, p, &of, &object, at, writable, whose);
    } else if (said.by_runtime) {
        panel_runtime(&pen, &said, at);
    } else if (c) {
        pen_topic(&pen, of.where, Str8Lit("of what type is not known"));
        panel_chunk_link(&pen, b, p, of.chunk);
    }
    if (!column)
        panel_read_as(&pen, map, p, &of, at, writable, whose);
    if (!c)
        goto done; /* a mapping: nobody allocated it as a chunk, and nothing is known to point into it */
    if (!said.by_runtime && !column) {
        pen_newline(&pen);
        panel_types(&pen, map, p, of.chunk);
    }

    pen_part(&pen, Str8Lit("source"));
    /* (letters, numbers and pointers by themselves are declared nowhere) */
    b32 plain = typed && object.field_count == 1 && !object.fields[0].path.size;
    if (typed && !plain) {
        String8 program = Str8(0, 0);
        u64 unused;
        Proc_FileAddress(p, look->maps, site_pc, &program, &unused);
        String8 place = object.decl_path.size
                            ? Str8F(arena, "%.*s:%u", Str8Expand(path_name(object.decl_path)), object.decl_line)
                            : Str8Lit("where is not said by its debug info");
        pen_topic(&pen, Str8Lit("declared"), place);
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
        pen_newline(&pen);
    }
    if (column)
        goto done;
    b32 has_line = panel_allocated(&pen, map, p, model, of.chunk);
    if (!typed && !said.by_runtime && has_line)
        pen_line(&pen, Str8Lit("its type is not known: its debug info doesn't settle it"), Paint_Comment);

    TypeSource source;
    HeapObject itself;
    if (!b->bucket_of && Source_Of(look, p, arena, &source)) {
        if (!Source_ObjectAt(&source, arena, of.addr + at, &itself))
            itself = (HeapObject){ .addr = of.addr, .size = (u32)Min(of.size, (u64)~0u) }; /* of no known type */
        /* by type it is known of all chunks who holds this one, and not only of those on screen */
        pen_part(&pen, Str8Lit("held by"));
        held_by(&pen, map, &source, &itself);
        goto done;
    }
    pen_part(&pen, Str8Lit("pointers"));
    panel_held_by(&pen, map, p, &of);
    pen_newline(&pen);
    panel_leads_to(&pen, map, p, &object, page_at, bytes, got);
done:
    *text = Str8Copy(arena, OutString(&pen.out));
    *spans = spans_text(arena, &pen.spans);
    OutRelease(&pen.out);
    return b_true;
}

/* ---- a type's page (the map by type) ---- */

/* its module before it, as the language writes it. by_file: that is a file, and no part of the name */
internal String8 type_whole(Arena *arena, HeapType const *t, b32 by_file) {
    String8 name = t->kind == Type_Thunk && t->made.size ? t->made : t->name.size ? t->name : t->key;
    if (by_file || !t->module.size)
        return name;
    return Str8F(arena, "%.*s.%.*s", Str8Expand(t->module), Str8Expand(name));
}

internal void type_ends(Pen *pen, String8 topic, String8 none, TypeEnd const *ends, u32 count, b32 by_file) {
    enum {
        SHOWN = 200,
        WIDEST = 60
    };
    Arena *arena = pen->arena;
    pen_newline(pen);
    pen_topic(pen, topic, count ? Str8(0, 0) : none);
    if (!count)
        return;
    u32 shown = Min(count, (u32)SHOWN), wide = 4;
    for (u32 i = 0; i < shown; i++)
        wide = Max(wide, Min(cells(type_whole(arena, &ends[i].type, by_file)), (u32)WIDEST));
    u32 cols[3] = { wide + 3, wide + 3 + 14, wide + 3 + 28 };
    pen_columns(pen, Str8F(arena, "%-*s%-14s%-14s%s", (int)wide + 2, "type", "pointers", "of these", "bytes"));
    for (u32 i = 0; i < shown; i++) {
        HeapType const *t = &ends[i].type;
        pen_put(pen, type_whole(arena, t, by_file), Paint_Type)->dst = ends[i].id;
        pen_to(pen, cols[0]);
        pen_put(pen, Types_Number(arena, ends[i].count), Paint_Number);
        pen_to(pen, cols[1]);
        pen_put(pen, Types_Number(arena, t->count + t->young_count), 0);
        pen_to(pen, cols[2]);
        pen_put(pen, Types_Size(arena, t->bytes + t->young_bytes), 0);
        pen_newline(pen);
    }
    if (count > shown)
        pen_line(pen, Str8F(arena, "and %u types more", count - shown), Paint_Comment);
}

internal void made_places(Pen *pen, Map *map, TypeSource const *from, String8 key, u32 most, b32 panel, u32 *part);

b32 Map_TypePage(Map *map, Proc *p, Arena *arena, String8 id, u64 k, String8 *text, String8 *spans) {
    TypeAbout about = { 0 };
    if (k != 1 || !Types_About(map, arena, id, &about))
        return b_false;
    HeapType const *t = &about.type;
    Pen pen = { .arena = arena, .out = OutMake(), .line = 1, .col = 1 };
    char const *whose = t->whose_unsaid             ? "whose isn't known: the program's own or a library's"
                        : t->whose == Whose_Own     ? "the program's own"
                        : t->whose == Whose_Library ? "a library's"
                                                    : "the runtime's own";
    char const *kind = t->kind == Type_Thunk      ? "not computed yet"
                       : t->kind == Type_Function ? "a function"
                       : t->kind == Type_Array    ? "an array"
                       : t->kind == Type_Unknown  ? "what it made, and nothing says for sure of what type"
                                                  : "a type";
    b32 unknown = t->kind == Type_Unknown;
    b32 in_file = about.by_file && t->module.size && !unknown && t->kind != Type_Array && t->kind != Type_Bytes;
    pen_topic(&pen, type_whole(arena, t, about.by_file),
              Str8F(arena, "%s%s%s%s%.*s", kind, unknown ? "" : ", ", unknown ? "" : whose,
                    in_file ? ", declared in " : "", Str8Expand(in_file ? t->module : Str8(0, 0))));
    pen_put(&pen, Types_Number(arena, t->count), Paint_Number);
    pen_put(&pen,
            Str8F(arena, "%s, %.*s", about.counted ? " of them" : " outlived a collection",
                  Str8Expand(Types_Size(arena, t->bytes))),
            0);
    if (t->count)
        pen_put(&pen, Str8F(arena, ", %.*s each", Str8Expand(Types_Size(arena, t->bytes / t->count))), 0);
    pen_newline(&pen);
    if (t->young_count) {
        pen_put(&pen, Types_Number(arena, t->young_count), Paint_Number);
        pen_put(&pen,
                Str8F(arena, " just made, %.*s: some of them nobody uses any more, which the next collection finds",
                      Str8Expand(Types_Size(arena, t->young_bytes))),
                0);
        pen_newline(&pen);
    }
    if (t->count && !about.counted) {
        pen_put(&pen, Str8Lit("those that nobody uses any more are among them until all of the heap is collected"),
                Paint_Comment);
        pen_newline(&pen);
    }
    if (about.holds) {
        pen_put(&pen,
                Str8F(arena, "%s%.*s of the libraries' types are held through these", about.holds_known ? "" : "about ",
                      Str8Expand(Types_Size(arena, about.holds))),
                0);
        pen_newline(&pen);
    }
    if (t->made.size) {
        pen_put(&pen, Str8F(arena, "made by %.*s", Str8Expand(t->made)), 0);
        pen_newline(&pen);
    }
    TypeSource from;
    if (Source_Of(map->builds[map->cur].look, p, arena, &from))
        made_places(&pen, map, &from, t->key, 30, b_false, 0);
    if (!unknown) {
        type_ends(&pen, Str8Lit("pointed to by"), Str8Lit("no type: a variable or a stack may hold them"), about.from,
                  about.from_count, about.by_file);
        type_ends(&pen, Str8Lit("points to"), Str8Lit("no type"), about.to, about.to_count, about.by_file);
    }
    *text = Str8Copy(arena, OutString(&pen.out));
    *spans = spans_text(arena, &pen.spans);
    OutRelease(&pen.out);
    return b_true;
}

/* ---- a type's objects: a table, a row each; and one of them, whole ---- */

#define OBJECT_COLUMNS 24
#define HELD_ON        6   /* so many holders of holders are looked for, */
#define HELD_ON_MS     400 /* as long as it takes no longer */
#define OBJECT_WIDEST  34  /* of a value in the table; whole beside it */

/* a value in one line, whose line ends and tabs are to be seen: `one\ntwo` */
internal String8 ends_shown(Arena *arena, String8 text) {
    u32 more = 0;
    for (usize i = 0; i < text.size; i++)
        more += text.str[i] == '\n' || text.str[i] == '\t' || text.str[i] == '\r';
    if (!more)
        return one_line(arena, text);
    u8 *out = PushArrayNoZero(arena, u8, text.size + more);
    usize at = 0;
    for (usize i = 0; i < text.size; i++) {
        u8 c = text.str[i];
        if (c == '\n' || c == '\t' || c == '\r') {
            out[at++] = '\\';
            c = c == '\n' ? 'n' : c == '\t' ? 't' : 'r';
        }
        out[at++] = c;
    }
    return one_line(arena, Str8(out, at));
}

internal b32 ends_in(String8 text, String8 end) {
    return text.size >= end.size && Str8Match(Str8Skip(text, text.size - end.size), end);
}

/* is it only the beginning of a value, by what its runtime says of it? */
internal b32 says_part(String8 says, u64 full) {
    return full || ends_in(says, Str8Lit("...")) || ends_in(says, Str8Lit("...\""));
}

/* a value in so many places. If it is cut, by us or by its runtime, how long it is stands after it: `"Mozilla/5.0..." 1,024` */
internal String8 value_short(Arena *arena, String8 says, u64 full, u32 places) {
    b32 part = says_part(says, full);
    if (!part && cells(says) <= places)
        return says;
    b32 quoted = says.size > 1 && says.str[0] == '"';
    /* (`4 of them`: said in other words, and not the beginning of it) */
    if (!quoted && cells(says) <= places && !ends_in(says, Str8Lit("...")))
        return says;
    String8 body = quoted ? Str8Skip(says, 1) : says;
    if (quoted && ends_in(body, Str8Lit("\"")))
        body = Str8Prefix(body, body.size - 1);
    if (ends_in(body, Str8Lit("...")))
        body = Str8Prefix(body, body.size - 3);
    u64 all = full;
    for (usize i = 0; !part && i < body.size; i++)
        all += (body.str[i] & 0xc0) != 0x80;
    String8 tail = all ? Str8F(arena, " %.*s", Str8Expand(Types_Number(arena, all))) : Str8(0, 0);
    u32 taken = (u32)tail.size + 3 + (quoted ? 2 : 0), room = places > taken + 4 ? places - taken : 4;
    body = first_of(body, room);
    char const *quote = quoted ? "\"" : "";
    return Str8F(arena, "%s%.*s...%s%.*s", quote, Str8Expand(body), quote, Str8Expand(tail));
}

/* a type's name from its key's, for a pointer to an object of it: without what stands before the last module */
internal String8 key_name(Map *map, Arena *arena, String8 key) {
    HeapType is;
    if (Types_Known(map, key, &is)) {
        if (is.kind == Type_Thunk && is.made.size)
            return one_line(arena, is.made);
        if (is.name.size)
            return one_line(arena, is.name);
    }
    /* (a type without a box: a constant's, or one of which none is counted. Its package says little) */
    usize colon = Str8FindByte(key, ':');
    if (colon != STR8_NOT_FOUND && colon + 1 < key.size)
        key = Str8Skip(key, colon + 1);
    /* nor do its modules: `GHC.Internal.Maybe.Nothing` */
    for (usize i = 0; i + 1 < key.size; i++) {
        u8 c = key.str[i];
        if (c == '.' && i) {
            key = Str8Skip(key, i + 1);
            i = ~(usize)0;
        } else if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
                     c == '\'')) {
            break;
        }
    }
    return one_line(arena, key);
}

internal String8 field_says(Map *map, Arena *arena, ObjectField const *f) {
    if (f->kind == Type_Thunk)
        return Str8Lit("not computed yet");
    if (f->says.size)
        return ends_shown(arena, f->says);
    return f->to_key.size ? key_name(map, arena, f->to_key) : Str8Lit("-");
}

internal u32 value_paint(ObjectField const *f, String8 says) {
    if (f->kind == Type_Thunk || !says.size || Str8Match(says, Str8Lit("-")))
        return Paint_Comment;
    if (says.str[0] == '"' || says.str[0] == '\'')
        return Paint_String;
    if ((says.str[0] >= '0' && says.str[0] <= '9') || says.str[0] == '-')
        return Paint_Number;
    return f->to ? Paint_Type : 0;
}

/* a place in the object that is no field of the program's: a runtime calls it so in brackets, `(free)` */
internal b32 field_aside(ObjectField const *f) {
    return Str8HasPrefix(f->name, Str8Lit("("));
}

/* the name of an object's field; by number where it has none, 1 the first */
internal String8 field_name(Arena *arena, HeapObject const *of, u32 at) {
    if (of->fields[at].name.size)
        return one_line(arena, of->fields[at].name);
    u32 number = at + 1;
    for (u32 i = 0; i < at; i++)
        number -= (u32)field_aside(&of->fields[i]);
    return Str8F(arena, "%u", number);
}

/* a page of a type's objects: what its tabs are written from */
typedef struct {
    TypeAbout about;
    TypeSource from;
    u64 first;    /* the how manyeth of all the first is, from 0 */
    b32 of_place; /* of a line's box, or of the one without a line (TypePage) */
    HeapObject *rows;
    ObjectRow *kept;
    String8
        *tails; /* what each one's keys end in: its mark, and which of those that say the same it is. So a cell has the
                     * same key when its object has moved */
    u32 count;
} ObjectsPage;

/* the first of the objects a page is of, at most so many */
internal u32 page_values(TypeSource const *from, Arena *arena, TypePage const *page, u32 most, HeapObject *rows) {
    String8 key = page->about.type.key;
    if (page->of_place) /* (what was made since they were counted comes behind them, and is on no page) */
        most = (u32)Min((u64)most, page->about.type.count - page->first);
    return page->of_place ? Source_ValuesMade(from, arena, key, page->place, page->first, most, rows)
                          : Source_Values(from, arena, key, page->first, most, rows);
}

/* false: no such page */
internal b32 objects_read(Map *map, Proc *p, Arena *arena, String8 id, u64 k, ObjectsPage *out) {
    MemZero(out, sizeof(*out));
    TypePage page;
    if (!Types_PageOf(map, arena, id, k, &page) || !Source_Of(map->builds[map->cur].look, p, arena, &out->from) ||
        !out->from.values)
        return b_false;
    out->about = page.about;
    out->of_place = page.of_place;
    out->first = page.first;
    out->rows = PushArray(arena, HeapObject, OBJECTS_ROWS);
    out->count = page_values(&out->from, arena, &page, OBJECTS_ROWS, out->rows);
    out->kept = PushArray(arena, ObjectRow, out->count + 1);
    out->tails = PushArray(arena, String8, out->count + 1);
    for (u32 i = 0; i < out->count; i++) {
        HeapObject const *row = &out->rows[i];
        out->kept[i] = (ObjectRow){ row->addr, row->mark, row->when, 0 };
        for (u32 q = 0; q < i; q++)
            out->kept[i].twin += out->rows[q].mark == row->mark;
        out->tails[i] = Str8F(arena, "@%llx.%u", (unsigned long long)row->mark, out->kept[i].twin);
    }
    return b_true;
}

/* what is said above them on both tabs; false: there are none to show */
internal b32 objects_head(Pen *pen, ObjectsPage const *page, b32 paused) {
    Arena *arena = pen->arena;
    if (!page->count) {
        pen_put(pen,
                page->from.rt
                    ? Str8Lit("none could be read just now: the heap changed while it was read, they are gone, or "
                              "the heap is too big to show single ones. It is tried again at the next look.")
                    : Str8Lit("none could be read just now: the program has freed them, or changed them while "
                              "they were read. It is tried again at the next look."),
                Paint_Comment);
        pen_newline(pen);
        return b_false;
    }
    b32 unnamed = b_false;
    for (u32 f = 0; f < page->rows[0].field_count; f++)
        unnamed = unnamed || !page->rows[0].fields[f].name.size;
    if (page->of_place) { /* (its box is called by the line, and may be of several types) */
        pen_put(pen, type_whole(arena, &page->about.type, b_false), Paint_Heading);
        pen_newline(pen);
    }
    pen_put(pen,
            Str8F(arena, "%.*s to %.*s of %.*s, %sas they lie in memory at this moment, only to look at%s%s",
                  Str8Expand(Types_Number(arena, page->first + 1)),
                  Str8Expand(Types_Number(arena, page->first + page->count)),
                  Str8Expand(Types_Number(arena, page->about.type.count + page->about.type.young_count)),
                  paused ? "read now, not at the pause; " : "",
                  page->about.counted ? "" : ". A collection puts them in another order",
                  unnamed ? ". 1, 2, 3: fields as they lie in memory, which may not be the source's order" : ""),
            Paint_Comment);
    pen_newline(pen);
    b32 certain = b_true;
    for (u32 i = 0; i < page->count; i++)
        for (u32 f = 0; f < page->rows[i].field_count; f++)
            certain = certain && (page->rows[i].fields[f].certain || field_aside(&page->rows[i].fields[f]));
    if (page->about.values_told.size && !certain) {
        pen_put(pen, page->about.values_told, Paint_Comment);
        pen_newline(pen);
    }
    return b_true;
}

/* how many bytes at an object's beginning are the runtime's: before its first field. 0: not known */
internal u32 object_header(TypeSource const *from, HeapObject const *of) {
    if (!from->rt)
        return 0; /* (what no field is at there is room, or a part of one) */
    u32 first = ~0u;
    for (u32 i = 0; i < of->field_count; i++)
        if (of->fields[i].len)
            first = Min(first, of->fields[i].off);
    return first == ~0u ? 0 : Min(first, of->size);
}

/* an object's bytes, as they were read, or the beginning of them */
typedef struct {
    u8 const *bytes, *data;
    u32 got, len, data_got, data_len; /* so many of so many that were asked for */
} ObjectBytes;

/* the bytes of some objects, at most so many of each, and what is their content where that lies elsewhere */
internal ObjectBytes *objects_bytes(Proc *p, Arena *arena, HeapObject const *rows, u32 count, u32 most) {
    u64 *src = PushArray(arena, u64, 2 * count + 1);
    u8 **to = PushArray(arena, u8 *, 2 * count + 1);
    u32 *lens = PushArray(arena, u32, 2 * count + 1), *got = PushArray(arena, u32, 2 * count + 1);
    ObjectBytes *out = PushArray(arena, ObjectBytes, count + 1);
    for (u32 i = 0; i < count; i++) {
        HeapObject const *of = &rows[i];
        b32 apart = of->data_len && !(of->data >= of->addr && of->data < of->addr + of->size);
        src[2 * i] = of->addr;
        lens[2 * i] = Min(of->size, most);
        src[2 * i + 1] = of->data;
        lens[2 * i + 1] = apart ? (u32)Min(of->data_len, (u64)most) : 0;
        for (u32 k = 0; k < 2; k++)
            to[2 * i + k] = PushArray(arena, u8, lens[2 * i + k] + 8);
    }
    Proc_ReadMany(p, src, to, lens, got, 2 * count);
    for (u32 i = 0; i < count; i++)
        out[i] = (ObjectBytes){ to[2 * i], to[2 * i + 1], got[2 * i], lens[2 * i], got[2 * i + 1], lens[2 * i + 1] };
    return out;
}

/* An object's bytes in rows, as C's are: its header and its fields with the keys they have in the table and in the panel; then
 * its content, if that lies elsewhere, and only that (alone) of one that is nothing but its bytes */
internal void object_rows(Pen *pen, Map *map, TypeSource const *from, HeapObject const *of, ObjectBytes const *read,
                          String8 tail, int digits, b32 alone) {
    Proc *p = from->p;
    Arena *arena = pen->arena;
    String8 rest = Str8F(arena, "o%.*s", Str8Expand(tail));
    String8 *keys = PushArray(arena, String8, of->field_count + 2);
    b32 *leads = PushArray(arena, b32, of->field_count + 2);
    PageFields said = { .items = PushArray(arena, ChunkField, of->field_count + 2) };
    Paged in = { -1, of->addr, of->size, Str8(0, 0) };
    if (!(alone && read->data_len)) {
        u32 header = object_header(from, of);
        if (header) {
            keys[said.count] = Str8F(arena, "fh%.*s", Str8Expand(tail));
            said.items[said.count++] = (ChunkField){ .off = 0, .len = header, .note = Str8Lit("header") };
        }
        for (u32 i = 0; i < of->field_count; i++) {
            ObjectField const *f = &of->fields[i];
            if (!f->len)
                continue;
            keys[said.count] = Str8F(arena, "f%u%.*s", i, Str8Expand(tail));
            leads[said.count] = f->to && f->to_key.size;
            said.items[said.count++] =
                (ChunkField){ .off = f->off,
                              .len = f->len,
                              .note = Str8F(arena, "%.*s = %.*s", Str8Expand(field_name(arena, of, i)),
                                            Str8Expand(field_says(map, arena, f))) };
        }
        if (of->data_len && !read->data_len) { /* its content is in it */
            keys[said.count] = rest;
            said.items[said.count++] = (ChunkField){ .off = of->data - of->addr,
                                                     .len = (u32)Min(of->data_len, (u64)of->size),
                                                     .note = Str8Lit("content") };
        }
        page_rows(pen, map, p,
                  &(PageRows){ .of = &in,
                               .said = &said,
                               .bytes = read->bytes,
                               .got = read->got,
                               .len = read->len,
                               .tab = b_true,
                               .digits = digits,
                               .keys = keys,
                               .leads = leads,
                               .rest_key = rest });
        if (of->size > read->len) {
            pen_put(pen, Str8F(arena, "and %.*s more", Str8Expand(Types_Size(arena, of->size - read->len))),
                    Paint_Comment);
            pen_newline(pen);
        }
        if (!read->data_len)
            return;
        pen_put(pen, Str8F(arena, "content, %.*s", Str8Expand(Types_Size(arena, of->data_len))), Paint_Comment)->key =
            rest;
        pen_newline(pen);
    }
    in = (Paged){ -1, of->data, of->data_len, Str8(0, 0) };
    keys[0] = rest;
    leads[0] = b_false;
    said.count = 1;
    said.items[0] = (ChunkField){ .off = 0, .len = read->data_len, .note = Str8Lit("content") };
    page_rows(pen, map, p,
              &(PageRows){ .of = &in,
                           .said = &said,
                           .bytes = read->data,
                           .got = read->data_got,
                           .len = read->data_len,
                           .tab = b_true,
                           .digits = digits,
                           .keys = keys,
                           .leads = leads,
                           .rest_key = rest });
    if (of->data_len > read->data_len) {
        pen_put(pen, Str8F(arena, "and %.*s more", Str8Expand(Types_Size(arena, of->data_len - read->data_len))),
                Paint_Comment);
        pen_newline(pen);
    }
}

b32 Map_ObjectsBytes(Map *map, Proc *p, b32 paused, Arena *arena, String8 id, u64 k, String8 *text, String8 *spans) {
    enum {
        EACH = 512,        /* of an object, */
        EACH_OF_BIG = 128, /* and if they are together more than */
        ALL = 32 << 10,
        TRIES = 3
    };
    ObjectsPage page;
    ObjectBytes *read = 0;
    /* what was read is theirs only if they are still where they were after it */
    b32 same = b_false;
    for (u32 try = 0; try < TRIES && !same; try++) {
        if (!objects_read(map, p, arena, id, k, &page))
            return b_false;
        if (!page.count)
            break;
        u64 all = 0;
        for (u32 i = 0; i < page.count; i++)
            all += Min(page.rows[i].size, (u32)EACH) + Min(page.rows[i].data_len, (u64)EACH);
        read = objects_bytes(p, arena, page.rows, page.count, all > ALL ? EACH_OF_BIG : EACH);
        HeapObject const *it = &page.rows[0];
        HeapObject still = { 0 };
        same =
            !page.from.value_at || (Source_ValueAt(&page.from, arena, it->key, it->addr, it->mark, it->when, &still) &&
                                    still.addr == it->addr && still.when == it->when);
    }
    if (!same)
        page.count = 0;
    Pen pen = { .arena = arena, .out = OutMake(), .line = 1, .col = 1 };
    if (objects_head(&pen, &page, paused)) {
        int digits = 4;
        for (u32 i = 0; i < page.count; i++)
            digits = Max(digits, offset_digits(Max(page.rows[i].size, page.rows[i].data_len)));
        page_ruler(&pen, digits);
        String8 name = key_name(map, arena, page.about.type.key);
        for (u32 i = 0; i < page.count; i++) {
            HeapObject const *of = &page.rows[i];
            String8 row_key = Str8F(arena, "o%.*s", Str8Expand(page.tails[i]));
            /* Whose the rows under it are, a title as over C's (block_page): its name, and what it says of itself besides, as
             * the words of it are mostly pointers */
            String8 says = ends_shown(arena, of->says);
            if (Str8HasPrefix(says, name) && (says.size == name.size || says.str[name.size] == ' '))
                says = Str8Skip(says, Min(name.size + 1, says.size));
            pen_put(&pen, name, Paint_Heading);
            pen_to(&pen, 0);
            pen_put(&pen, Str8F(arena, "0x%llx", (unsigned long long)of->addr), Paint_Type)->key = row_key;
            pen_to(&pen, 0);
            u64 size = page.about.type.kind == Type_Bytes && of->data_len ? of->data_len : of->size;
            pen_put(&pen, Types_Size(arena, size), Paint_Comment);
            if (says.size) {
                pen_to(&pen, 0);
                pen_put(&pen, value_short(arena, says, of->full, OBJECT_WIDEST), says.str[0] == '"' ? Paint_String : 0);
            }
            pen_newline(&pen);
            object_rows(&pen, map, &page.from, of, &read[i], page.tails[i], digits, page.about.type.kind == Type_Bytes);
        }
        Types_PageKeep(map, id, k, page.kept, page.count);
    }
    *text = Str8Copy(arena, OutString(&pen.out));
    *spans = spans_text(arena, &pen.spans);
    OutRelease(&pen.out);
    return b_true;
}

/* what its type counts for it, which may be more than there is to read at its address */
internal u64 object_bytes(HeapObject const *of) {
    return Max(of->bytes, (u64)of->size);
}

/* The columns of a page of objects: a field's name each. Two objects of one class may have different ones (Python), so what
 * stands under a name is what has it, wherever in its object that is */
typedef struct {
    u32 count;
    String8 names[OBJECT_COLUMNS];
    u32 *at;    /* row * OBJECT_COLUMNS + column: which of the row's fields; ~0: it has none of that name */
    b32 others; /* there are more than have room */
} ObjectColumns;

internal ObjectColumns object_columns(Arena *arena, HeapObject const *rows, u32 count) {
    ObjectColumns out = { .at = PushArrayNoZero(arena, u32, (usize)(count + 1) * OBJECT_COLUMNS) };
    MemSet(out.at, 0xff, (usize)(count + 1) * OBJECT_COLUMNS * sizeof(u32));
    for (u32 i = 0; i < count; i++) {
        u32 *at = out.at + (usize)i * OBJECT_COLUMNS;
        u32 next = 0; /* most often the one after the last */
        for (u32 f = 0; f < rows[i].field_count; f++) {
            if (field_aside(&rows[i].fields[f]))
                continue; /* (beside the row it is told) */
            String8 name = field_name(arena, &rows[i], f);
            u32 c = next < out.count && at[next] == ~0u && Str8Match(out.names[next], name) ? next : 0;
            while (c < out.count && !(at[c] == ~0u && Str8Match(out.names[c], name)))
                c++;
            if (c == OBJECT_COLUMNS) {
                out.others = b_true;
                continue;
            }
            if (c == out.count)
                out.names[out.count++] = name;
            at[c] = f;
            next = c + 1;
        }
    }
    return out;
}

b32 Map_Objects(Map *map, Proc *p, b32 paused, Arena *arena, String8 id, u64 k, String8 *text, String8 *spans) {
    ObjectsPage page;
    if (!objects_read(map, p, arena, id, k, &page))
        return b_false;
    HeapObject const *rows = page.rows;
    u32 count = page.count;
    u64 first = page.first;
    Pen pen = { .arena = arena, .out = OutMake(), .line = 1, .col = 1 };
    if (objects_head(&pen, &page, paused)) {
        pen_newline(&pen);
        ObjectColumns cols = object_columns(arena, rows, count);
        u32 widths[OBJECT_COLUMNS] = { 0 };
        for (u32 i = 0; i < count; i++)
            for (u32 c = 0; c < cols.count; c++) {
                u32 f = cols.at[i * OBJECT_COLUMNS + c];
                if (f == ~0u)
                    continue;
                ObjectField const *field = &rows[i].fields[f];
                widths[c] = Max(widths[c],
                                cells(value_short(arena, field_says(map, arena, field), field->full, OBJECT_WIDEST)));
            }
        u32 number = (u32)Types_Number(arena, first + count).size;
        /* a column's name is a cell, too: the panel says what the column is */
        pen_put(&pen, Str8Lit("#"), Paint_Heading)->key = Str8Lit("c#");
        u32 at = number + 3;
        for (u32 c = 0; c < cols.count; c++) {
            widths[c] = Max(widths[c], cells(cols.names[c]));
            pen_to(&pen, at);
            pen_put(&pen, cols.names[c], Paint_Heading)->key = Str8F(arena, "c%u", c);
            at += widths[c] + 2;
        }
        pen_to(&pen, at);
        pen_put(&pen, Str8Lit("bytes"), Paint_Heading)->key = Str8Lit("cbytes");
        pen_newline(&pen);
        for (u32 i = 0; i < count; i++) {
            HeapObject const *row = &rows[i];
            String8 whose = page.tails[i];
            /* No cell is a link: a click chooses, and the panel beside has the ways on */
            String8 row_key = Str8F(arena, "o%.*s", Str8Expand(whose));
            Span *itself = pen_put(&pen, Types_Number(arena, first + i + 1), Paint_Comment);
            itself->key = row_key;
            itself->note = row->says;
            u32 col = number + 3;
            for (u32 c = 0; c < cols.count; c++) {
                u32 f = cols.at[i * OBJECT_COLUMNS + c];
                if (f == ~0u) {
                    col += widths[c] + 2;
                    continue;
                }
                ObjectField const *field = &row->fields[f];
                pen_to(&pen, col);
                String8 says = field_says(map, arena, field);
                Span *cell =
                    pen_put(&pen, value_short(arena, says, field->full, OBJECT_WIDEST), value_paint(field, says));
                cell->key = Str8F(arena, "f%u%.*s", f, Str8Expand(whose));
                cell->note = Str8F(arena, "%.*s = %.*s%s%.*s", Str8Expand(field_name(arena, &rows[i], f)),
                                   Str8Expand(says), field->made.size ? ", made by " : "", Str8Expand(field->made));
                col += widths[c] + 2;
            }
            pen_to(&pen, col);
            pen_put(&pen, Str8F(arena, "%llu", (unsigned long long)object_bytes(row)), Paint_Comment)->key = row_key;
            pen_newline(&pen);
        }
        if (cols.others) {
            pen_newline(&pen);
            pen_line(&pen, Str8Lit("(they have more fields: all of one are seen beside its row)"), Paint_Comment);
        }
        Types_PageKeep(map, id, k, page.kept, count);
    }
    *text = Str8Copy(arena, OutString(&pen.out));
    *spans = spans_text(arena, &pen.spans);
    OutRelease(&pen.out);
    return b_true;
}

/* a part of an object's panel, or of its own page */
internal void object_part(Pen *pen, b32 panel, char const *name) {
    if (panel) {
        pen_part(pen, Str8C(name));
    } else {
        pen_newline(pen);
        pen_topic(pen, Str8C(name), Str8(0, 0));
    }
}

/* beside the head of a column: what it is, by the rows of this page. False: there are none */
internal b32 panel_column(Pen *pen, Map *map, HeapObject const *rows, u32 count, String8 which) {
    enum {
        TYPES = 8
    };
    Arena *arena = pen->arena;
    if (!count)
        return b_false;
    if (Str8Match(which, Str8Lit("#"))) {
        pen_topic(pen, which, Str8Lit("which one of them it is, counted as they lie in memory. No field of theirs"));
        return b_true;
    }
    if (Str8Match(which, Str8Lit("bytes"))) {
        u64 all = 0;
        for (u32 i = 0; i < count; i++)
            all += object_bytes(&rows[i]);
        pen_topic(pen, which,
                  Str8F(arena,
                        "what each takes, with what belongs to it alone (a list's table), without what else it points "
                        "to. On this page %.*s",
                        Str8Expand(Types_Size(arena, all))));
        return b_true;
    }
    ObjectColumns cols = object_columns(arena, rows, count);
    u32 c = (u32)Str8ToU64(which, 10), have = 0, different = 0, waiting = 0, types = 0;
    String8 name = Str8(0, 0), keys[TYPES], *said = PushArray(arena, String8, count);
    u32 of_type[TYPES] = { 0 };
    if (c >= cols.count)
        return b_false;
    for (u32 i = 0; i < count; i++) {
        u32 f = cols.at[i * OBJECT_COLUMNS + c];
        if (f == ~0u)
            continue;
        ObjectField const *field = &rows[i].fields[f];
        name = cols.names[c];
        have++;
        if (field->kind == Type_Thunk) {
            waiting++;
            continue;
        }
        String8 says = field_says(map, arena, field);
        b32 seen = b_false;
        for (u32 q = 0; q < different && !seen; q++)
            seen = Str8Match(said[q], says);
        if (!seen)
            said[different++] = says;
        u32 t = 0;
        while (t < types && !Str8Match(keys[t], field->to_key))
            t++;
        if (field->to_key.size && t < TYPES) {
            if (t == types) {
                keys[t] = field->to_key;
                types++;
            }
            of_type[t]++;
        }
    }
    if (!have)
        return b_false;
    pen_topic(pen, name,
              different ? Str8F(arena, "a field; on this page %u of them, %u different", have, different)
                        : Str8F(arena, "a field; on this page %u of them", have));
    if (waiting)
        pen_line(pen, Str8F(arena, "%u not computed yet", waiting), 0);
    for (u32 t = 0; t < types; t++) {
        pen_to(pen, 0);
        pen_put(pen, key_name(map, arena, keys[t]), Paint_Type)->dst = Str8F(arena, "type/%.*s", Str8Expand(keys[t]));
        pen_to(pen, 0);
        pen_put(pen, Str8F(arena, "%u", of_type[t]), Paint_Comment);
        pen_newline(pen);
    }
    return b_true;
}

/* The places in the source where objects of a type are made: how many each made, and its line, if the file is here. *part: whether the
 * part `source` has begun; it does here, if there is something to say (0: it is no part) */
internal void made_places(Pen *pen, Map *map, TypeSource const *from, String8 key, u32 most, b32 panel, u32 *part) {
    enum {
        WIDEST = 50
    };
    Arena *arena = pen->arena;
    HeapPlace const *places;
    String8 told;
    u32 all = Types_Places(map, from, key, &places, &told), count = Min(all, most), wide = 5;
    if (!count && !told.size)
        return;
    if (part && !(*part)++)
        object_part(pen, panel, "source");
    else if (part || count)
        pen_newline(pen);
    String8 *where = PushArray(arena, String8, count + 1);
    b32 counted = b_false;
    for (u32 i = 0; i < count; i++) {
        HeapPlace const *at = &places[i];
        String8 in = at->in.size ? at->in : at->module;
        where[i] = at->line ? Str8F(arena, "%.*s%s%.*s:%u", Str8Expand(in), in.size ? ", " : "",
                                    Str8Expand(path_name(at->file)), at->line)
                            : Str8F(arena, "%.*s", Str8Expand(in.size ? in : path_name(at->file)));
        where[i] = cut_to(arena, one_line(arena, where[i]), WIDEST);
        wide = Max(wide, cells(where[i]));
        counted = counted || at->count;
    }
    if (count)
        pen_columns(pen, Str8F(arena, "%-*s  %-9s  %-8s  the line", (int)wide, counted ? "made at" : "may be made at",
                               "of them", "bytes"));
    for (u32 i = 0; i < count; i++) {
        HeapPlace const *at = &places[i];
        pen_put(pen, where[i], at->whose == Whose_Own ? 0 : Paint_Comment)->note = at->file;
        pen_to(pen, wide + 3);
        pen_put(pen, at->count ? Types_Number(arena, at->count) : Str8Lit("-"),
                at->count ? Paint_Number : Paint_Comment);
        pen_to(pen, wide + 3 + 11);
        pen_put(pen, at->bytes ? Types_Size(arena, at->bytes) : Str8Lit("-"), Paint_Comment);
        pen_to(pen, wide + 3 + 11 + 10);
        String8 path = at->file;
        if (at->line && path.size &&
            path.str[0] != '/') /* (as its compiler was told it: from where it is run, often) */
            path = Str8F(arena, "/proc/%d/cwd/%.*s", map->builds[map->cur].look->pid, Str8Expand(path));
        Source source = at->line ? source_read(arena, path, Str8(0, 0)) : (Source){ 0 };
        String8 line =
            source.text.size ? source_shown(arena, Str8Trim(source_line(source.text, at->line))) : Str8(0, 0);
        pen_put(pen, line.size ? cut_to(arena, line, 80) : Str8Lit("-"), line.size ? Paint_String : Paint_Comment);
        pen_newline(pen);
    }
    if (all > count)
        pen_line(pen, Str8F(arena, "and %.*s places more", Str8Expand(Types_Number(arena, all - count))),
                 Paint_Comment);
    if (told.size) {
        if (count)
            pen_newline(pen);
        pen_line(pen, told, Paint_Comment);
    }
}

b32 Map_LinePage(Map *map, Arena *arena, String8 id, u64 k, String8 *text, String8 *spans) {
    enum {
        AROUND = 6, /* lines of the source above and below */
        WIDEST = 60
    };
    TypeLine line;
    if (k != 1 || !Types_Line(map, arena, id, &line))
        return b_false;
    HeapPlace const *at = &line.made[0];
    Pen pen = { .arena = arena, .out = OutMake(), .line = 1, .col = 1 };
    String8 in = at->in.size ? at->in : at->module;
    pen_topic(&pen, Str8F(arena, "%.*s:%u", Str8Expand(path_name(at->file)), at->line),
              Str8F(arena, "%.*s%s%s", Str8Expand(in), in.size ? ", " : "",
                    at->whose == Whose_Own ? "the program's own" : "a library's"));
    pen_newline(&pen);
    u32 wide = 4;
    for (u32 i = 0; i < line.count; i++)
        wide = Max(wide, Min(cells(type_whole(arena, &line.types[i], b_false)), (u32)WIDEST));
    pen_columns(&pen, Str8F(arena, "%-*s  %-12s  bytes", (int)wide, "what it made", "how many"));
    for (u32 i = 0; i < line.count; i++) {
        pen_put(&pen, cut_to(arena, type_whole(arena, &line.types[i], b_false), WIDEST), Paint_Type);
        pen_to(&pen, wide + 3);
        pen_put(&pen, Types_Number(arena, line.made[i].count), Paint_Number);
        pen_to(&pen, wide + 3 + 14);
        pen_put(&pen, Types_Size(arena, line.made[i].bytes), 0);
        pen_newline(&pen);
    }
    if (!line.counted)
        pen_line(&pen, Str8Lit("those that nobody uses any more are among them until all of the heap is collected"),
                 Paint_Comment);

    pen_newline(&pen);
    pen_topic(&pen, Str8Lit("source"), at->file);
    String8 path = at->file;
    if (path.size && path.str[0] != '/') /* (as its compiler was told it: from where it is run, often) */
        path = Str8F(arena, "/proc/%d/cwd/%.*s", map->builds[map->cur].look->pid, Str8Expand(path));
    /* (a compiled one's is as old as the program; an interpreter is older than all it runs) */
    Source source = source_read(
        arena, path, line.counted ? Str8(0, 0) : Str8F(arena, "/proc/%d/exe", map->builds[map->cur].look->pid));
    u32 lines = 0;
    for (usize i = 0; i < source.text.size; i++)
        lines += source.text.str[i] == '\n';
    if (source.trouble.size)
        pen_line(&pen,
                 source.text.size || (at->file.size && at->file.str[0] == '/')
                     ? source.trouble
                     : Str8Lit("the file is not found from the folder the program runs in"),
                 Paint_Comment);
    if (source.text.size && at->line > lines + 1)
        pen_line(&pen, Str8Lit("it has no such line: it is another by now"), Paint_Comment);
    else
        for (u32 n = at->line > AROUND ? at->line - AROUND : 1;
             source.text.size && n <= Min(at->line + AROUND, Max(lines, 1u)); n++) {
            pen_put(&pen, Str8F(arena, "%5u  ", n), n == at->line ? Paint_Number : Paint_Comment);
            pen_put(&pen, source_shown(arena, source_line(source.text, n)), n == at->line ? Paint_String : 0);
            pen_newline(&pen);
        }
    pen_newline(&pen);
    pen_line(&pen, line.told, Paint_Comment);
    *text = Str8Copy(arena, OutString(&pen.out));
    *spans = spans_text(arena, &pen.spans);
    OutRelease(&pen.out);
    return b_true;
}

/* who holds an object: by which field, and on up to the first of the program's own. False: it was gone, or moved, as it was
 * asked */
internal b32 held_by(Pen *pen, Map *map, TypeSource const *from, HeapObject const *it) {
    enum {
        HOLDERS = 60
    };
    Arena *arena = pen->arena;
    HeapObject *holders = PushArray(arena, HeapObject, HOLDERS);
    ObjectField *by = PushArray(arena, ObjectField, HOLDERS);
    u32 holding = Source_HeldBy(from, arena, it->addr, HOLDERS, holders, by);
    /* (a collection in the meantime, and these are of what is at that address now) */
    HeapObject still = { 0 };
    b32 same = !it->key.size || (Source_ValueAt(from, arena, it->key, it->addr, it->mark, it->when, &still) &&
                                 still.addr == it->addr && still.when == it->when);
    b32 of_malloc = !from->allocator;
    if (!same)
        pen_line(pen,
                 of_malloc ? Str8Lit("it is gone by now: the program freed it")
                           : Str8Lit("the heap was collected as it was read: it is read again at the next look"),
                 Paint_Comment);
    else if (!holding)
        pen_line(pen,
                 of_malloc
                     ? Str8Lit("nothing was found that holds it: it may be lost, and nobody can free it any more; or "
                               "it is held from where nobody looked")
                     : Str8Lit("nothing was found that holds it: an old one that nobody uses any more, which goes "
                               "with the next collection; or it is held from where nobody looked"),
                 Paint_Comment);
    else {
        u32 type_wide = 4;
        for (u32 i = 0; i < Min(holding, (u32)HOLDERS); i++)
            if (holders[i].key.size)
                type_wide = Max(type_wide, Min(cells(key_name(map, arena, holders[i].key)), 44u));
        pen_columns(pen, Str8F(arena, "%-*s  %-12s  itself", (int)type_wide, "type", "by its field"));
        for (u32 i = 0; i < Min(holding, (u32)HOLDERS); i++) {
            HeapObject const *h = &holders[i];
            if (!h->key.size) { /* no object: a stack, a constant */
                pen_put(pen, h->says, 0);
                pen_newline(pen);
                continue;
            }
            pen_put(pen, cut_to(arena, key_name(map, arena, h->key), 44), Paint_Type)->dst =
                Types_ObjectId(arena, h->addr, h->mark, h->when, h->place, h->key);
            pen_to(pen, type_wide + 3);
            pen_put(pen, by[i].name.size ? cut_to(arena, by[i].name, 12) : Str8F(arena, "+0x%x", by[i].off),
                    Paint_Comment);
            pen_to(pen, type_wide + 3 + 14);
            pen_put(pen, h->says.size ? cut_to(arena, h->says, 60) : Str8Lit("-"), 0);
            pen_newline(pen);
        }
        if (holding > HOLDERS)
            pen_line(pen, Str8F(arena, "and %u more", holding - HOLDERS), Paint_Comment);
        /* one that is held by a single thing of the libraries' (a `Just`, a list's cell): who that is held by is what
         * one wants to know, and so on, up to one of the program's */
        HeapObject up = holders[0];
        u64 begun = Map_Clock();
        for (u32 step = 0; holding == 1 && up.key.size && step < HELD_ON && Map_Clock() - begun < HELD_ON_MS; step++) {
            HeapType is;
            if (Types_Known(map, up.key, &is) && is.whose == Whose_Own)
                break;
            HeapObject next = { 0 };
            ObjectField through = { 0 };
            holding = Source_HeldBy(from, arena, up.addr, 1, &next, &through);
            HeapObject there = { 0 };
            if (!holding || !Source_ValueAt(from, arena, up.key, up.addr, up.mark, up.when, &there) ||
                there.when != up.when || there.addr != up.addr)
                break;
            if (!step)
                pen_newline(pen);
            pen_put(pen, Str8Lit("which is held by"), Paint_Comment);
            pen_to(pen, 19);
            if (next.key.size)
                pen_put(pen, cut_to(arena, key_name(map, arena, next.key), 44), Paint_Type)->dst =
                    Types_ObjectId(arena, next.addr, next.mark, next.when, next.place, next.key);
            else
                pen_put(pen, next.says, 0);
            if (next.says.size && next.key.size) {
                pen_to(pen, 0);
                pen_put(pen, cut_to(arena, next.says, 60), 0);
            }
            if (holding > 1) {
                pen_to(pen, 0);
                pen_put(pen, Str8F(arena, "and %u others", holding - 1), Paint_Comment);
            }
            pen_newline(pen);
            up = next;
        }
    }
    return same;
}

/* a value of an object's whole, as far as one reads: its text with its lines, or the first of its items. part: `says`, what
 * its runtime says of it at once, is not all of it */
internal void panel_whole(Pen *pen, TypeSource const *from, HeapObject const *of, u32 field, String8 says, b32 part,
                          b32 panel) {
    enum {
        MOST = 20000
    };
    Arena *arena = pen->arena;
    u64 all = 0, letters = 0;
    String8 whole = Str8(0, 0);
    if (part && from->value_whole)
        whole = Source_ValueWhole(from, arena, of, field, MOST, &all);
    else if (!part)
        whole = says;
    if (!whole.size)
        return; /* (it can't: the short one is all there is) */
    object_part(pen, panel, "value");
    for (usize i = 0; i < whole.size; i++)
        letters += (whole.str[i] & 0xc0) != 0x80;
    pen_lines(pen, whole);
    if (all > letters)
        pen_line(pen, Str8F(arena, "and %.*s more", Str8Expand(Types_Number(arena, all - letters))), Paint_Comment);
}

#define FIELD_WIDEST  60  /* of a value in the panel's table */
#define UNFOLDED_ROWS 150 /* of the records in a record, all together */
#define UNFOLDED_DEEP 3   /* levels of them */
#define UNFOLDED_MS   100 /* as long as finding them takes no longer */

/* the rows of an object's fields, as they are made */
typedef struct {
    Map *map;
    TypeSource const *from;
    FieldRow *rows;
    u32 count, cap;
    u64 begun;
    u64 way[UNFOLDED_DEEP +
            1]; /* the objects one is in, by address: one that leads back to itself isn't gone into again */
} Unfolding;

/* The object a field leads to, if its fields say more than the field does: a text or a number says itself; and so does a list,
 * whose cells have no names for what is in them */
internal b32 field_inside(Unfolding *u, Arena *arena, HeapObject const *of, ObjectField const *f, u32 level,
                          HeapObject *out) {
    if (level >= UNFOLDED_DEEP || !f->to || !f->to_key.size || f->kind == Type_Thunk || f->kind == Type_Function ||
        Map_Clock() - u->begun > UNFOLDED_MS)
        return b_false;
    u8 first = f->says.size ? f->says.str[0] : 0;
    if (first == '"' || first == '\'' || first == '-' || (first >= '0' && first <= '9'))
        return b_false;
    for (u32 i = 0; i <= level; i++)
        if (u->way[i] == f->to)
            return b_false;
    /* (of the same moment: what a collection moved since is not looked for) */
    if (!Source_ValueAt(u->from, arena, f->to_key, f->to, f->to_mark, of->when, out) || out->addr != f->to ||
        out->when != of->when || out->data_len)
        return b_false;
    b32 any = b_false;
    for (u32 i = 0; i < out->field_count; i++) {
        if (field_aside(&out->fields[i]))
            continue;
        if ((first == '[' || first == '{') && !out->fields[i].name.size)
            return b_false;
        any = b_true;
    }
    return any;
}

/* how much of a field's name is the record it was unpacked from, from the `at`th letter on, with its dot (`from.` of `from.px`),
 * if the next field is of that one, too; 0: none */
internal usize name_group(String8 name, String8 next, usize at) {
    usize dot = Str8FindByte(Str8Skip(name, at), '.');
    if (dot == STR8_NOT_FOUND || !dot || at + dot + 1 >= name.size)
        return 0;
    return Str8HasPrefix(next, Str8Prefix(name, at + dot + 1)) ? dot + 1 : 0;
}

/* the type of the record that is the `at`th, from outside, of those a field was unpacked from; `-`: it isn't known */
internal String8 record_type(ObjectField const *f, u32 at) {
    String8 rest = f->within, type = Str8(0, 0);
    for (u32 i = 0; i <= at; i++)
        type = Str8Eat(&rest, '.');
    return type.size ? type : Str8Lit("-");
}

/* its fields, each a row; and under one that is a record itself that one's, a level further in, which the window folds
 * away. before: the fields that led here, in a key: `0/2/`; in: how far in the rows stand */
internal void object_fields(Unfolding *u, Arena *arena, HeapObject const *of, String8 before, String8 tail, u32 level,
                            u32 in) {
    enum {
        OF_EACH = 40,
        SHORT = 24 /* a record that is to be unfolded says no more of itself than so much, else its name alone */
    };
    u->way[level] = of->addr;
    String8 group = Str8(0, 0); /* the records unpacked into this one that one is in: `first.from.` */
    u32 groups = 0;
    for (u32 i = 0; i < of->field_count && u->count < u->cap; i++) {
        ObjectField const *f = &of->fields[i];
        String8 says = field_says(u->map, arena, f), called = field_name(arena, of, i);
        /* out of those it isn't in, and into those it is, a row for each */
        while (group.size && !Str8HasPrefix(called, group)) {
            usize dot = Str8FindByteRev(Str8Prefix(group, group.size - 1), '.');
            group = dot == STR8_NOT_FOUND ? Str8(0, 0) : Str8Prefix(group, dot + 1);
            groups--;
        }
        String8 next = i + 1 < of->field_count ? field_name(arena, of, i + 1) : Str8(0, 0);
        for (usize more; f->name.size && u->count + 1 < u->cap && (more = name_group(called, next, group.size)) != 0;) {
            TypedField *record = PushStruct(arena, TypedField);
            *record =
                (TypedField){ .kind = Value_Other, .type = record_type(f, groups), .value = Str8Lit("unpacked here") };
            record->name = Str8Prefix(Str8Skip(called, group.size), more - 1);
            u->rows[u->count++] =
                (FieldRow){ .field = record, .level = in + groups, .told = b_true, .paint = Paint_Comment };
            group = Str8Prefix(called, group.size + more);
            groups++;
        }
        TypedField *shown = PushStruct(arena, TypedField);
        *shown = (TypedField){ .off = f->off, .len = f->len, .kind = Value_Other, .path = called };
        shown->name = Str8Skip(called, group.size);
        FieldRow *row = &u->rows[u->count++];
        *row = (FieldRow){ .field = shown, .level = in + groups, .told = b_true };
        row->key = Str8F(arena, "f%.*s%u%.*s", Str8Expand(before), i, Str8Expand(tail));
        if (level && i == OF_EACH) {
            shown->name = Str8F(arena, "and %u more", of->field_count - i);
            shown->len = 0;
            shown->type = shown->value = Str8Lit("-");
            row->paint = Paint_Comment;
            return;
        }
        shown->type = f->type.size ? f->type : f->to_key.size ? key_name(u->map, arena, f->to_key) : Str8Lit("-");
        HeapObject inside = { 0 };
        b32 opens = field_inside(u, arena, of, f, level, &inside);
        if (opens && cells(says) > SHORT) /* (its constructor, where the type is called otherwise) */
            says = key_name(u->map, arena, f->to_key);
        shown->value = value_short(arena, says, opens ? 0 : f->full, FIELD_WIDEST);
        row->paint = value_paint(f, says);
        /* (where a type is called by what made the value, as GHC's are, it says nothing that the value doesn't) */
        if (Str8HasPrefix(says, shown->type) && (says.size == shown->type.size || says.str[shown->type.size] == ' '))
            shown->type = Str8Lit("-");
        row->type_note = f->to_key;
        if (f->to && f->to_key.size)
            row->dst = Types_ObjectId(arena, f->to, f->to_mark, of->when, f->to_place, f->to_key);
        if (f->made.size)
            row->note = Str8F(arena, "made by %.*s", Str8Expand(f->made));
        if (opens)
            object_fields(u, arena, &inside, Str8F(arena, "%.*s%u/", Str8Expand(before), i), tail, level + 1,
                          in + groups + 1);
    }
}

#define BOX_GONE                                                                                                       \
    "this one is gone, or it can't be told any more which one it is: nothing in it tells it from others for sure"

b32 Map_Object(Map *map, Proc *p, b32 paused, Arena *arena, String8 id, u64 k, String8 key, String8 *text,
               String8 *spans) {
    enum {
        BYTES = 4096 /* of itself, and of its content, on its own page */
    };
    /* which: the node's own id; or, beside its type's table, a cell's key (`f2@MARK.TWIN`), of the page as it was written */
    ObjectId of;
    b32 gone = b_false, closed = b_false, boxed = Types_BoxOf(map, id, &of, &gone, &closed);
    if (gone || closed) {
        Pen pen = { .arena = arena, .out = OutMake(), .line = 1, .col = 1 };
        pen_line(&pen,
                 closed ? Str8Lit("its type doesn't show its objects now: move near it, and choose one again")
                        : Str8Lit(BOX_GONE),
                 Paint_Comment);
        *text = Str8Copy(arena, OutString(&pen.out));
        *spans = spans_text(arena, &pen.spans);
        OutRelease(&pen.out);
        return b_true;
    }
    b32 panel = !boxed && !Types_ObjectOf(id, &of);
    u32 field = ~0u;
    TypeSource from;
    if (!Source_Of(map->builds[map->cur].look, p, arena, &from) || !from.value_at)
        return b_false;
    Pen pen = { .arena = arena, .out = OutMake(), .line = 1, .col = 1 };
    if (panel && Str8FindByte(key, '@') == STR8_NOT_FOUND) {
        /* no cell of a row's: a column's head, or none, and then it is about the first of the page */
        TypePage page;
        if (!from.values || !Types_PageOf(map, arena, id, k, &page))
            return b_false;
        b32 column = key.size > 1 && key.str[0] == 'c';
        HeapObject *rows = PushArray(arena, HeapObject, OBJECTS_ROWS);
        u32 count = page_values(&from, arena, &page, column ? OBJECTS_ROWS : 1, rows);
        if (!count || column) {
            if (!column || !panel_column(&pen, map, rows, count, Str8Skip(key, 1)))
                pen_line(&pen, Str8Lit("none could be read just now"), Paint_Comment);
            goto done;
        }
        of = (ObjectId){ .addr = rows->addr, .mark = rows->mark, .when = rows->when, .key = page.about.type.key };
        key = Str8F(arena, "o@%llx.0", (unsigned long long)rows->mark);
    } else if (panel) {
        usize at = Str8FindByte(key, '@'), dot = Str8FindByte(key, '.');
        TypePage page;
        b32 of_type = Str8HasPrefix(id, Str8Lit("type/"));
        if (at == STR8_NOT_FOUND || dot == STR8_NOT_FOUND || dot < at ||
            (!of_type && !Types_PageOf(map, arena, id, k, &page)))
            return b_false;
        of.mark = Str8ToU64(Str8Skip(Str8Prefix(key, dot), at + 1), 16);
        of.key = of_type ? Str8Skip(id, 5) : page.about.type.key;
        ObjectRow const *row = Types_PageRow(map, id, k, of.mark, (u32)Str8ToU64(Str8Skip(key, dot + 1), 10));
        /* (another page was written since: then by its mark, if one alone has it) */
        of.addr = row ? row->addr : 0;
        of.when = row ? row->when : ~0ull;
        if (key.str[0] == 'f' && !Str8HasPrefix(key, Str8Lit("fh")))
            field = (u32)Str8ToU64(Str8Skip(Str8Prefix(key, at), 1), 10);
    }
    /* its fields have the key of their cells in the table: which are which is seen by it */
    String8 tail = panel ? Str8Skip(key, Str8FindByte(key, '@')) : Str8(0, 0);
    HeapObject it = { 0 };
    String8 name = key_name(map, arena, of.key);
    b32 there = Source_ValueAt(&from, arena, of.key, of.addr, of.mark, of.when, &it);
    SameHow still = there && boxed ? Types_BoxStill(map, id, &from, &it) : Same_Known;
    b32 other = still != Same_Known && still != Same_Perhaps;
    if (!there || other) {
        pen_topic(&pen, name,
                  other ? Str8Lit(BOX_GONE)
                  : of.mark
                      ? Str8Lit("this one is gone, can't be read just now, or there are now several that say the same")
                  : !map->builds[map->cur].look->alive
                      ? Str8Lit("the program has ended, and this one wasn't read before")
                      : Str8Lit("where this one is now can't be told: the heap was collected since, and nothing in it "
                                "tells it from others"));
    } else {
        String8 besides = object_bytes(&it) > it.size ? Str8F(arena, ", %.*s with what belongs to it alone",
                                                              Str8Expand(Types_Number(arena, object_bytes(&it))))
                                                      : Str8(0, 0);
        String8 where = Str8F(arena, "%u bytes%.*s%s%s", it.size, Str8Expand(besides),
                              from.moves ? ", only to look at: the collector moves it" : "",
                              paused ? ", read now and not at the pause" : "");
        pen_topic(&pen, it.says.size ? value_short(arena, ends_shown(arena, it.says), it.full, 60) : name, where);
        if (panel) {
            pen_put(&pen, Str8Lit("its own box: "), Paint_Comment);
            pen_put(&pen, name, Paint_Type)->dst = Types_ObjectId(arena, it.addr, it.mark, it.when, it.place, of.key);
            pen_newline(&pen);
        } else {
            Types_ObjectSays(map, id, it.says.size ? it.says : name);
        }

        if (still == Same_Perhaps)
            pen_line(
                &pen,
                Str8Lit(
                    "this is what stands there now: whether it is still the same one can't be told, as nearly all of "
                    "them change"),
                Paint_Comment);
        object_part(&pen, panel, "fields");
        u32 wide = 5, count = 0, header = object_header(&from, &it);
        FieldRow *fields = PushArray(arena, FieldRow, it.field_count + 2 + UNFOLDED_ROWS);
        if (header) {
            TypedField *shown = PushStruct(arena, TypedField);
            *shown =
                (TypedField){ .len = header, .kind = Value_Other, .name = Str8Lit("header"), .type = Str8Lit("-") };
            shown->value = name;
            fields[count++] = (FieldRow){ .field = shown, .told = b_true, .paint = Paint_Comment };
            fields[0].key = Str8F(arena, "fh%.*s", Str8Expand(tail));
        }
        Unfolding rows = { map, &from, fields, count, it.field_count + 2 + UNFOLDED_ROWS, Map_Clock(), { 0 } };
        object_fields(&rows, arena, &it, Str8(0, 0), tail, 0, 0);
        count = rows.count;
        for (u32 i = 0; i < it.field_count; i++)
            wide = Max(wide, Min(cells(field_name(arena, &it, i)), 30u));
        if (it.field_count)
            fields_table(&pen, map, p, fields, count, 0, b_false);
        else
            pen_line(&pen, Str8Lit("it has none"), Paint_Comment);

        /* the value one stands on, if it was cut: it, whole */
        ObjectField const *on = field < it.field_count ? &it.fields[field] : 0;
        if (!on || on->says.size) {
            String8 says = on ? on->says : it.says;
            u64 full = on ? on->full : it.full;
            if (says_part(says, full) || cells(says) > FIELD_WIDEST)
                panel_whole(&pen, &from, &it, on ? field : ~0u, says, says_part(says, full), panel);
        }

        object_part(&pen, panel, "held by");
        ObjectBytes const *read = panel ? 0 : objects_bytes(p, arena, &it, 1, BYTES);
        b32 same = held_by(&pen, map, &from, &it);

        /* where what isn't computed yet was made: of the field one is on first, else of all */
        u32 made = 0;
        HeapType itself;
        if (Types_Known(map, of.key, &itself) && itself.made.size) {
            made++;
            object_part(&pen, panel, "source");
            pen_put(&pen, Str8F(arena, "it was made by %.*s", Str8Expand(itself.made)), 0);
            pen_newline(&pen);
        }
        if (it.made.size) {
            if (!made++)
                object_part(&pen, panel, "source");
            pen_put(&pen, Str8F(arena, "it was made by %.*s", Str8Expand(it.made)), 0);
            pen_newline(&pen);
        }
        for (u32 i = 0; i < it.field_count; i++) {
            ObjectField const *f = &it.fields[i];
            if (!f->made.size || (field < it.field_count && it.fields[field].made.size && i != field))
                continue;
            if (!made++)
                object_part(&pen, panel, "source");
            pen_put(&pen, field_name(arena, &it, i), 0);
            pen_to(&pen, wide + 3);
            pen_put(&pen, f->made, 0);
            pen_newline(&pen);
        }
        made_places(&pen, map, &from, of.key, 8, panel, &made);

        /* (beside its type's bytes and values it has none of its own) */
        if (!panel) {
            object_part(&pen, panel, "bytes");
            if (same && read->got) {
                int digits = offset_digits(Max(it.size, it.data_len));
                page_ruler(&pen, digits);
                object_rows(&pen, map, &from, &it, read, tail, digits, b_false);
            } else {
                pen_line(&pen, Str8Lit("(moved as it was read)"), Paint_Comment);
            }
        }
    }
done:
    *text = Str8Copy(arena, OutString(&pen.out));
    *spans = spans_text(arena, &pen.spans);
    OutRelease(&pen.out);
    return b_true;
}

b32 Map_Panel(Map *map, Proc *p, Model *model, Arena *arena, String8 id, b32 values, u64 k, String8 key, String8 *text,
              String8 *spans) {
    return panel_of(map, p, model, arena, id, values, k, key, id, 0, text, spans);
}

/* ---- what changes while a page is made ---- */

void Map_ChangesMark(Arena *arena, String8 was, b32 beyond, String8 *text, String8 *spans) {
    String8 const mark = Str8Lit("changes while it is read");
    Out lines = OutMake(), paint = OutMake();
    String8 now = *text, its = *spans;
    u32 line = 1, count = 0, before = 0;
    for (usize i = 0; i < was.size; i++)
        before += was.str[i] == '\n';
    for (usize i = 0; i < now.size; i++)
        count += now.str[i] == '\n';
    String8 all = was;
    for (; now.size; line++) {
        String8 l = Str8Eat(&now, '\n'), old = Str8Eat(&was, '\n');
        /* (lines came or went: then those that are nowhere in the other) */
        b32 same = before == count ? Str8Match(l, old) : !l.size || Str8FindSubstr(all, l) != STR8_NOT_FOUND;
        OutStr(&lines, l);
        while (its.size && Str8ToU64(its, 10) == line) {
            OutStr(&paint, Str8Eat(&its, '\n'));
            OutStr(&paint, Str8Lit("\n"));
        }
        if (!same) {
            OutF(&lines, "  %.*s", Str8Expand(mark));
            OutF(&paint, "%u\t%llu\t%llu\t%u\n", line, (unsigned long long)l.size + 3, (unsigned long long)mark.size,
                 (u32)Paint_Comment);
        }
        OutStr(&lines, Str8Lit("\n"));
    }
    if (beyond) {
        String8 say = Str8Lit("Where this leads to changed each time it was read: it is not all of one moment.");
        OutF(&paint, "%u\t1\t%llu\t%u\n", line, (unsigned long long)say.size, (u32)Paint_Comment);
        OutF(&lines, "%.*s\n", Str8Expand(say));
    }
    *text = Str8Copy(arena, OutString(&lines));
    *spans = Str8Copy(arena, OutString(&paint));
    OutRelease(&lines);
    OutRelease(&paint);
}

/* ---- all texts of the program ---- */

/* how far a search is, in a few words; empty: at its end */
internal String8 search_far(Arena *arena, SearchState const *is) {
    if (is->ended)
        return Str8(0, 0);
    return Str8F(arena, "still reading, %llu %% so far", (unsigned long long)(is->all ? is->done * 100 / is->all : 0));
}

/* what of a program attached to wasn't read, and why: a line, or empty */
internal String8 search_unread(Arena *arena, SearchState const *is) {
    if (is->unseen)
        return Str8F(
            arena,
            "%snot read: the system tells only root which of its pages are there, and reading the others would "
            "change the program",
            is->read ? "some of it was " : "");
    if (is->swapped)
        return Str8F(arena, "%.*s of it is in swap and wasn't read: that would bring it back into the program's memory",
                     Str8Expand(Types_Size(arena, is->swapped)));
    return Str8(0, 0);
}

/* `parse_row`, or `parse_row, others`: in so many places at most */
internal String8 whose_short(Whose *whose, Arena *arena, u32 who, b32 others, u32 places) {
    String8 more = others ? Str8Lit(", others") : Str8(0, 0);
    return Str8F(arena, "%.*s%.*s", Str8Expand(cut_to(arena, Whose_Name(whose, who), places - (u32)more.size)),
                 Str8Expand(more));
}

/* whose the places of a search are, the most first: `parse_row 290   main 20   freed 2`. At most `shown` of them by name */
internal void pen_whose(Pen *pen, Whose *whose, HeapSearch *const *of, u32 searches, u32 shown) {
    enum {
        AT_ONCE = 4096,
        COUNTED = 1 << 22 /* so many are looked at each time the page is shown */
    };
    ArenaTemp t = ScratchGet(&pen->arena, 1);
    u64 *counts = Whose_Counts(t.arena), rest = 0;
    SearchHit *hits = PushArrayNoZero(t.arena, SearchHit, AT_ONCE);
    for (u32 s = 0; s < searches; s++) {
        if (!of[s])
            continue;
        u64 at = 0;
        for (u32 n; at < COUNTED && (n = Search_Hits(of[s], at, AT_ONCE, hits)); at += n)
            for (u32 i = 0; i < n; i++)
                counts[Whose_At(whose, hits[i].addr)]++;
        rest += Search_Now(of[s]).hits - at;
    }
    u32 n;
    WhoseCount *each = Whose_Counted(whose, t.arena, counts, &n);
    u64 others = 0;
    char const *between = "";
    for (u32 i = 0; i < n; i++) {
        b32 last = each[i].whose <= WHOSE_FREED; /* (those are always told) */
        others += i >= shown && !last ? each[i].count : 0;
        if (others && (last || i + 1 == n)) {
            pen_put(pen, Str8F(pen->arena, "%sothers ", between), 0);
            pen_put(pen, Types_Number(pen->arena, others), Paint_Number);
            others = 0;
        }
        if (i >= shown && !last)
            continue;
        String8 name = cut_to(pen->arena, Whose_Name(whose, each[i].whose), 32);
        pen_put(pen, Str8F(pen->arena, "%s%.*s ", between, Str8Expand(name)), last ? Paint_Comment : 0);
        pen_put(pen, Types_Number(pen->arena, each[i].count), Paint_Number);
        between = "   ";
    }
    if (rest)
        pen_put(pen, Str8F(pen->arena, "   not looked at %.*s", Str8Expand(Types_Number(pen->arena, rest))),
                Paint_Comment);
    pen_newline(pen);
    ScratchRelease(t);
}

b32 Map_Texts(Map *map, HeapSearch *texts, Whose *whose, Arena *arena, u64 k, String8 *text, String8 *spans) {
    enum {
        FROM = 31, /* the columns of whose it is, and of the text */
        TEXT = 57,
        WIDEST = 100
    };
    if (!k || k > Max(map->texts_pages, 1u))
        return b_false;
    SearchState is = Search_Now(texts);
    SearchText *rows = PushArray(arena, SearchText, TEXTS_ROWS);
    u64 first = (k - 1) * TEXTS_ROWS;
    u32 count = Search_Texts(texts, arena, first, TEXTS_ROWS, rows);
    Pen pen = { .arena = arena, .out = OutMake(), .line = 1, .col = 1 };
    String8 far = search_far(arena, &is);
    String8 unread = search_unread(arena, &is);
    if (is.ended && !is.read && (is.failed || is.unseen)) {
        pen_put(&pen, unread.size ? unread : Str8Lit("its memory can't be read"), Paint_Comment);
        pen_newline(&pen);
        goto done;
    }
    pen_put(&pen,
            Str8F(arena,
                  "the texts of 8 letters or more in %.*s of its memory%s%.*s, those first whose copies take the most",
                  Str8Expand(Types_Size(arena, is.read)), far.size ? ", " : "", Str8Expand(far)),
            Paint_Comment);
    pen_newline(&pen);
    if (is.gone) {
        pen_put(&pen, Str8Lit("the program ended while it was read: this is not all of it"), Paint_Comment);
        pen_newline(&pen);
    }
    pen_put(&pen,
            is.cut ? Str8Lit("there are more than could be counted: the counts may be too low")
                   : Str8Lit("also of what nobody uses any more, as long as nothing is written over it"),
            Paint_Comment);
    pen_newline(&pen);
    if (unread.size) {
        pen_put(&pen, unread, Paint_Comment);
        pen_newline(&pen);
    }
    pen_newline(&pen);
    pen_put(&pen, Str8Lit("times  copies take  each      from                      text"), Paint_Heading);
    pen_newline(&pen);
    for (u32 i = 0; i < count; i++) {
        SearchText const *t = &rows[i];
        String8 key = Str8F(arena, "t%llx.%u", (unsigned long long)t->hash, (u32)t->as);
        pen_put(&pen, Types_Number(arena, t->count), Paint_Number)->key = key;
        pen_to(&pen, 8);
        pen_put(&pen, t->cost ? Types_Size(arena, t->cost) : Str8Lit("-"), t->cost ? 0 : Paint_Comment)->key = key;
        pen_to(&pen, 21);
        pen_put(&pen, Types_Size(arena, t->bytes), Paint_Comment)->key = key;
        pen_to(&pen, FROM);
        pen_put(&pen, whose_short(whose, arena, t->whose, t->others, TEXT - FROM - 2),
                t->whose <= WHOSE_FREED ? Paint_Comment : 0)
            ->key = key;
        pen_to(&pen, TEXT);
        String8 says = Str8F(arena, "\"%.*s\"", Str8Expand(ends_shown(arena, t->says)));
        pen_put(&pen, value_short(arena, says, t->whole ? 0 : t->letters, WIDEST), Paint_String)->key = key;
        pen_newline(&pen);
    }
    if (!count) {
        pen_put(&pen, is.ended ? Str8Lit("none") : Str8Lit("none yet"), Paint_Comment);
        pen_newline(&pen);
    }
done:
    *text = Str8Copy(arena, OutString(&pen.out));
    *spans = spans_text(arena, &pen.spans);
    OutRelease(&pen.out);
    return b_true;
}

b32 Map_TextOf(HeapSearch *texts, Arena *arena, u64 k, String8 key, SearchText *of) {
    enum {
        AT_ONCE = 1024
    };
    SearchText *rows = PushArray(arena, SearchText, AT_ONCE);
    if (!key.size) /* the page's first */
        return k && Search_Texts(texts, arena, (k - 1) * TEXTS_ROWS, 1, of) == 1;
    usize dot = Str8FindByte(key, '.');
    if (key.str[0] != 't' || dot == STR8_NOT_FOUND)
        return b_false;
    u64 hash = Str8ToU64(Str8Skip(Str8Prefix(key, dot), 1), 16);
    u32 as = (u32)Str8ToU64(Str8Skip(key, dot + 1), 10);
    /* on its page mostly; elsewhere if the search has gone on since */
    u64 near = k ? (k - 1) * TEXTS_ROWS : 0;
    for (u32 way = 0; way < 2; way++)
        for (u64 at = way ? 0 : near; at < SEARCH_LISTED; at += AT_ONCE) {
            u32 n = Search_Texts(texts, arena, at, way ? AT_ONCE : TEXTS_ROWS, rows);
            for (u32 i = 0; i < n; i++)
                if (rows[i].hash == hash && (u32)rows[i].as == as) {
                    *of = rows[i];
                    return b_true;
                }
            if (!way || n < AT_ONCE)
                break;
        }
    return b_false;
}

/* UTF-16 as UTF-8; what is no letter: a dot */
internal String8 from_utf16(Arena *arena, u8 const *bytes, u64 size) {
    u8 *out = PushArrayNoZero(arena, u8, size * 2 + 4);
    usize at = 0;
    for (u64 i = 0; i + 2 <= size; i += 2) {
        u32 c = (u32)GetLE(bytes + i, 2);
        if (c >= 0xd800 && c < 0xdc00 && i + 4 <= size && (GetLE(bytes + i + 2, 2) & 0xfc00) == 0xdc00) {
            c = 0x10000 + ((c - 0xd800) << 10) + ((u32)GetLE(bytes + i + 2, 2) - 0xdc00);
            i += 2;
        } else if (c >= 0xd800 && c < 0xe000) {
            c = '.';
        }
        if (c < 0x80) {
            out[at++] = (u8)c;
        } else if (c < 0x800) {
            out[at++] = (u8)(0xc0 | c >> 6);
            out[at++] = (u8)(0x80 | (c & 63));
        } else if (c < 0x10000) {
            out[at++] = (u8)(0xe0 | c >> 12);
            out[at++] = (u8)(0x80 | (c >> 6 & 63));
            out[at++] = (u8)(0x80 | (c & 63));
        } else {
            out[at++] = (u8)(0xf0 | c >> 18);
            out[at++] = (u8)(0x80 | (c >> 12 & 63));
            out[at++] = (u8)(0x80 | (c >> 6 & 63));
            out[at++] = (u8)(0x80 | (c & 63));
        }
    }
    return Str8(out, at);
}

#define PLACE_IN 48 /* letters for the thing a place is in */

/* what is asked about the places of one page */
typedef struct {
    Map *map;
    Proc *p;
    Whose *whose;
    TypeSource from; /* by type: who says which thing an address is in */
    b32 things;
    /* a runtime is asked once for all of them (places_ask) */
    u64 *asked;
    Object *in;
    Field *field_of;
    ObjectLife *life;
    u32 count;
} Places;

internal Places places_of(Map *map, Proc *p, Whose *whose, Arena *arena) {
    Build *b = &map->builds[map->cur];
    Places of = { .map = map, .p = p, .whose = whose };
    of.things = !b->bucket_of && Source_Of(b->look, p, arena, &of.from) && (!of.from.rt || of.from.rt->objects_at);
    return of;
}

/* Whose these are, by a runtime's word: each question may cost it a reading of its heap, so it is one for all, in the moment the page
 * is made in, as what stands there is. What the search found may be gone by now: then it is nobody's, or what is there now */
internal void places_ask(Places *of, Arena *arena, SearchHit const *hits, u32 count) {
    if (!of->things || !of->from.rt || !count)
        return;
    of->asked = PushArray(arena, u64, count);
    of->in = PushArray(arena, Object, count);
    of->field_of = PushArray(arena, Field, count);
    of->life = PushArray(arena, ObjectLife, count);
    of->count = count;
    for (u32 i = 0; i < count; i++)
        of->asked[i] = hits[i].addr;
    for (u32 at = 0; at < count; at += RUNTIME_ADDRS)
        (void)Source_ObjectsAt(&of->from, arena, of->asked + at, Min(count - at, (u32)RUNTIME_ADDRS), of->in + at,
                               of->field_of + at, of->life + at);
}

/* the object of a runtime a place is in, as places_ask was told; ~0: in none */
internal u32 object_asked(Places const *of, u64 addr) {
    for (u32 i = 0; i < of->count; i++)
        if (of->asked[i] == addr)
            return of->in[i].key.size ? i : ~0u;
    return ~0u;
}

/* A field as its writer knows it: `name`, not `name.(anonymous)._M_local_buf`. What has no name is passed over, and at a name that
 * is kept for the compiler and its library (_M_impl, __r_) it ends */
internal String8 field_told(Arena *arena, String8 field) {
    String8 told = Str8(0, 0);
    while (field.size) {
        usize dot = Str8FindByte(field, '.');
        String8 part = dot == STR8_NOT_FOUND ? field : Str8Prefix(field, dot);
        field = Str8Skip(field, dot == STR8_NOT_FOUND ? field.size : dot + 1);
        u8 second = part.size > 1 && part.str[0] == '_' ? part.str[1] : 0;
        if ((second >= 'A' && second <= 'Z') || second == '_')
            break;
        if (!Str8Match(part, Str8Lit("(anonymous)")))
            told = told.size ? Str8F(arena, "%.*s.%.*s", Str8Expand(told), Str8Expand(part)) : part;
    }
    return told;
}

/* `Box<std::__cxx11::basic_string<char, ...> >` -> `Box<...>`: what it is made of goes before its field would */
internal String8 without_arguments(Arena *arena, String8 type) {
    usize from = Str8FindByte(type, '<'), to = Str8FindByteRev(type, '>');
    if (from == STR8_NOT_FOUND || !from || to == STR8_NOT_FOUND || to < from)
        return type;
    return Str8F(arena, "%.*s<...%.*s", Str8Expand(Str8Prefix(type, from)), Str8Expand(Str8Skip(type, to)));
}

/* The thing a place is in, by debug info: `Order.who`, or `Order` if it is in no field that is known. Empty: not said. *it: the
 * thing itself. room: where it is longer, what a type is made of is left out */
internal String8 thing_at(Places const *of, Arena *arena, u64 addr, usize room, HeapObject *it) {
    HeapObject there;
    if (of->things && of->from.rt) {
        u32 at = object_asked(of, addr);
        if (at == ~0u)
            return Str8(0, 0);
        *it = of->in[at];
        String8 type = key_name(of->map, arena, it->key), field = of->field_of[at].name;
        b32 item = field.size && field.str[0] == '[';
        if (!field.size || (item && field.str[field.size - 1] == ']'))
            return type; /* (one of a row: which one, how far in it is says) */
        return Str8F(arena, "%.*s%s%.*s", Str8Expand(type), item ? "" : ".", Str8Expand(field));
    }
    if (!of->things || !Source_ObjectAt(&of->from, arena, addr, &there) || !there.key.size ||
        !Source_ValueAt(&of->from, arena, there.key, there.addr, there.mark, there.when, it))
        return Str8(0, 0);
    String8 name = key_name(of->map, arena, there.key), field = Str8(0, 0);
    /* (one in another comes after it: the last one with the place in it is the innermost) */
    for (u32 i = 0; i < it->field_count; i++)
        if (it->fields[i].len && addr - there.addr - it->fields[i].off < it->fields[i].len)
            field = it->fields[i].name;
    if (field.size && field.str[0] == '[' && field.str[field.size - 1] == ']')
        return name; /* (one of a row, `u8[]`: which one, how far in it is says) */
    /* (of a union the fields have the first member only: another may be there) */
    String8 around;
    if (Source_InUnion(&of->from, arena, addr, &around))
        field = around;
    field = field_told(arena, field);
    if (name.size + field.size >= room)
        name = without_arguments(arena, name);
    return field.size ? Str8F(arena, "%.*s.%.*s", Str8Expand(name), Str8Expand(field)) : name;
}

/* What the runtime says a chunk of its own is: `Person`, `stock <0.93.0>`. Empty: nothing, or it is a block of many things, told by
 * what most of them are (`gen 1: Main.Person x40`): the place may be in another */
internal String8 chunk_kind(Places const *of, Arena *arena, Chunk const *c) {
    Runtime const *rt = c->allocator ? Look_RuntimeOf(of->map->builds[of->map->cur].look, c->allocator) : 0;
    u32 got = rt && rt->describe ? (u32)Min(c->size, (u64)rt->read_max) : 0;
    u8 *bytes = got ? Rt_ReadBytes(of->p, arena, c->addr, got) : 0;
    if (!bytes)
        return Str8(0, 0);
    Described is = { 0 };
    rt->describe(of->p, c, (u8 *const *)&bytes, &got, 1, arena, &is);
    usize digits = is.kind.size;
    while (digits && is.kind.str[digits - 1] >= '0' && is.kind.str[digits - 1] <= '9')
        digits--;
    b32 many = digits < is.kind.size && digits >= 2 && is.kind.str[digits - 1] == 'x' && is.kind.str[digits - 2] == ' ';
    return many ? Str8(0, 0) : is.kind;
}

/* what a place is in, in a few words: `parse_row, 96 B, +8`; by type the thing it is in, if that is known, and of a row of
 * letters, whose type says nothing, who made it, too; a variable by its name; else whose it is. In at most `room` places: of a long
 * name the end goes, and not how big it is and how far in it one is. 0: as long as it is */
internal String8 place_in(Places const *of, Arena *arena, u64 addr, u32 room) {
    Look const *look = of->map->builds[of->map->cur].look;
    String8 name = Whose_Name(of->whose, Whose_At(of->whose, addr)), behind = Str8(0, 0);
    i64 at = Look_ChunkAt(look->chunks, look->count, addr);
    HeapObject own;
    String8 object = of->from.rt ? thing_at(of, arena, addr, PLACE_IN, &own) : Str8(0, 0);
    if (object.size) {
        /* (how big the object is, not the block it shares with others) */
        String8 far = addr < own.addr               ? Str8Lit("in front of it")
                      : addr - own.addr >= own.size ? Str8Lit("in what it keeps apart")
                                                    : Str8F(arena, "+%llu", (unsigned long long)(addr - own.addr));
        b32 dead = of->life[object_asked(of, addr)] == Life_Dead;
        behind = Str8F(arena, ", %.*s, %.*s%s", Str8Expand(Map_SizeText(arena, own.size)), Str8Expand(far),
                       dead ? ", not used any more" : "");
        name = cut_to(arena, one_line(arena, object),
                      room > behind.size + 8 ? room - (u32)behind.size
                      : room                 ? 8
                                             : PLACE_IN);
        return Str8Cat2(arena, name, behind);
    }
    if (Look_IsPage(look, at)) /* (which object of it, is not known without asking for all) */
        return room ? cut_to(arena, name, room) : name;
    if (at >= 0 && !Str8HasPrefix(look->sites[look->site[at]].name, Str8Lit(SITE_STACKS))) {
        Chunk const *c = &look->chunks[at];
        behind = Str8F(arena, ", %.*s, +%llu", Str8Expand(Map_SizeText(arena, c->size)),
                       (unsigned long long)(addr - c->addr));
        usize most = room ? room - Min((usize)room, behind.size) : PLACE_IN;
        HeapObject it;
        String8 thing = c->allocator ? chunk_kind(of, arena, c) : thing_at(of, arena, addr, most, &it);
        if (thing.size && Str8Match(Str8Suffix(thing, 2), Str8Lit("[]")))
            name = Str8F(arena, "%.*s of %.*s", Str8Expand(thing), Str8Expand(name));
        else if (thing.size)
            name = cut_to(arena, one_line(arena, thing), PLACE_IN);
    } else {
        String8 variable = Whose_Variable(of->whose, arena, addr);
        if (variable.size)
            name = Str8F(arena, "%.*s, in %.*s", Str8Expand(variable), Str8Expand(name));
    }
    if (room)
        name = cut_to(arena, name, room > behind.size + 8 ? room - (u32)behind.size : 8);
    return Str8F(arena, "%.*s%.*s", Str8Expand(name), Str8Expand(behind));
}

b32 Map_TextPanel(Map *map, Proc *p, SearchText const *of, HeapSearch *places, Whose *whose, Arena *arena,
                  String8 *text, String8 *spans) {
    enum {
        BYTES = 60000,
        PLACES = 60
    };
    Pen pen = { .arena = arena, .out = OutMake(), .line = 1, .col = 1 };
    pen_topic(&pen, Str8F(arena, "%.*s time%s", Str8Expand(Types_Number(arena, of->count)), of->count == 1 ? "" : "s"),
              Str8F(arena, "%.*s letters in %.*s%s", Str8Expand(Types_Number(arena, of->letters)),
                    Str8Expand(Types_Size(arena, of->bytes)),
                    of->as == As_Utf16 ? ", two bytes a letter (UTF-16)" : ""));
    pen_part(&pen, Str8Lit("value"));
    u32 size = (u32)Min(of->bytes, (u64)BYTES);
    u8 const *bytes = Rt_ReadBytes(p, arena, of->addr, size);
    String8 whole = !bytes ? Str8(0, 0) : of->as == As_Utf16 ? from_utf16(arena, bytes, size) : Str8((u8 *)bytes, size);
    /* (the program ran on: another thing may be there now) */
    if (!whole.size || !Str8HasPrefix(whole, of->whole ? of->says : Str8Prefix(of->says, Min(of->says.size, 8ull)))) {
        pen_put(&pen, of->says, 0);
        pen_newline(&pen);
        pen_line(&pen, Str8Lit("(as it was found: it isn't there any more)"), Paint_Comment);
    } else {
        while (whole.size && of->bytes > size && (whole.str[whole.size - 1] & 0xc0) == 0x80)
            whole.size--; /* (cut in the middle of a letter) */
        pen_lines(&pen, whole);
        if (of->bytes > size)
            pen_line(&pen, Str8F(arena, "and %.*s more", Str8Expand(Types_Size(arena, of->bytes - size))),
                     Paint_Comment);
    }
    if (places && Search_Now(places).hits) {
        pen_part(&pen, Str8Lit("from"));
        pen_to(&pen, 0);
        pen_whose(&pen, whose, &places, 1, 12);
    }
    pen_part(&pen, Str8Lit("places"));
    if (places) {
        SearchState is = Search_Now(places);
        SearchHit *hits = PushArray(arena, SearchHit, PLACES);
        u32 n = Search_Hits(places, 0, PLACES, hits);
        Places in = places_of(map, p, whose, arena);
        places_ask(&in, arena, hits, n);
        for (u32 i = 0; i < n; i++) {
            pen_to(&pen, 0);
            panel_pointer(&pen, map, p, hits[i].addr, Str8(0, 0));
            pen_to(&pen, 0);
            pen_put(&pen, place_in(&in, arena, hits[i].addr, 0), Paint_Comment);
            pen_newline(&pen);
        }
        String8 far = search_far(arena, &is);
        if (is.hits > n)
            pen_line(&pen, Str8F(arena, "and %.*s more", Str8Expand(Types_Number(arena, is.hits - n))), Paint_Comment);
        String8 unread = search_unread(arena, &is);
        if (unread.size)
            pen_line(&pen, unread, Paint_Comment);
        if (far.size)
            pen_line(&pen, far, Paint_Comment);
        else if (!n)
            pen_line(&pen, Str8Lit("none any more: it was written over since, or the program has ended"),
                     Paint_Comment);
    } else {
        pen_line(&pen, Str8Lit("they can't be looked for"), Paint_Comment);
    }
    *text = Str8Copy(arena, OutString(&pen.out));
    *spans = spans_text(arena, &pen.spans);
    OutRelease(&pen.out);
    return b_true;
}

/* ---- what was looked for ---- */

/* so many places of the one search and the other can be told: the numbers first, if it is one */
internal u64 found_kept(FoundPart part) {
    return part.search ? Search_Now(part.search).kept : 0;
}

void Map_FoundOrder(FoundPart *part, Whose *whose) {
    enum {
        AT_ONCE = 4096,
        ORDERED = 1 << 22
    };
    u32 n = (u32)Min(found_kept(*part), (u64)ORDERED), next[3] = { 0 }, count[3] = { 0 };
    u8 *rank = malloc(n + 1);
    u32 *order = malloc((n + 1) * sizeof(u32));
    if (!rank || !order) { /* (then they stand by address, as before) */
        free(rank);
        free(order);
        return;
    }
    ArenaTemp t = ScratchGet(0, 0);
    SearchHit *hits = PushArrayNoZero(t.arena, SearchHit, AT_ONCE);
    for (u32 at = 0, got; at < n && (got = Search_Hits(part->search, at, Min((u32)AT_ONCE, n - at), hits)); at += got)
        for (u32 i = 0; i < got; i++) {
            u32 who = Whose_At(whose, hits[i].addr);
            count[rank[at + i] = who == WHOSE_FREED ? 2 : who == WHOSE_UNKNOWN ? 1 : 0]++;
        }
    next[1] = count[0];
    next[2] = count[0] + count[1];
    for (u32 i = 0; i < n; i++)
        order[next[rank[i]]++] = i;
    ScratchRelease(t);
    free(rank);
    part->order = order;
    part->ordered = n;
}

u32 Map_FoundCount(FoundWord const *of) {
    u64 rows = 0;
    for (u32 i = 0; i < FOUND_PARTS; i++)
        rows += found_kept(of->parts[i]);
    return (u32)Clamp(1ull, (rows + FOUND_ROWS - 1) / FOUND_ROWS, 10000ull);
}

internal String8 as_word(SearchAs as) {
    static char const *const words[] = {
        [As_Bytes] = "bytes",         [As_Utf8] = "text",           [As_Utf16] = "text, UTF-16",
        [As_I64] = "number, 8 bytes", [As_U64] = "number, 8 bytes", [As_F64] = "double",
        [As_I32] = "number, 4 bytes", [As_U32] = "number, 4 bytes", [As_F32] = "float",
        [As_I16] = "number, 2 bytes", [As_U16] = "number, 2 bytes", [As_I8] = "number, 1 byte",
        [As_U8] = "number, 1 byte",
    };
    return Str8C(words[as]);
}

/* how long the letter in UTF-8 at p is; 0: none is, or not all of it */
internal u32 letter_at(u8 const *p, usize left) {
    u32 n = p[0] < 0x80                   ? 1
            : p[0] >= 0xc2 && p[0] < 0xe0 ? 2
            : (p[0] & 0xf0) == 0xe0       ? 3
            : p[0] >= 0xf0 && p[0] < 0xf5 ? 4
                                          : 0;
    if (!n || n > left || p[0] < 32 || p[0] == 127)
        return 0;
    for (u32 i = 1; i < n; i++)
        if ((p[i] & 0xc0) != 0x80)
            return 0;
    if ((p[0] == 0xe0 && p[1] < 0xa0) || (p[0] == 0xed && p[1] >= 0xa0) || (p[0] == 0xf0 && p[1] < 0x90) ||
        (p[0] == 0xf4 && p[1] >= 0x90))
        return 0; /* (longer than it need be, or no letter's number) */
    return n;
}

/* the text a place is in: what of it stands before it, and it with what comes after. Up to `most` bytes to each side; false: it
 * isn't there any more */
internal b32 found_around(Proc *p, Arena *arena, SearchHit const *hit, u32 most, String8 *before, String8 *after) {
    u32 wide = hit->as == As_Utf16 ? 2 : 1;
    u64 back = Min(hit->addr, (u64)most / wide * wide);
    u32 len = hit->len + most / wide * wide;
    /* (each side by itself; the memory may begin or end there: then as far as its page goes) */
    enum {
        PAGE = 4096
    };
    u8 const *behind = back ? Rt_ReadBytes(p, arena, hit->addr - back, (u32)back) : 0;
    if (!behind) {
        back = Min(back, hit->addr % PAGE);
        behind = back ? Rt_ReadBytes(p, arena, hit->addr - back, (u32)back) : 0;
        back = behind ? back : 0;
    }
    u8 const *here = Rt_ReadBytes(p, arena, hit->addr, len);
    if (!here) {
        len = Max(hit->len, (u32)Min((u64)len, PAGE - hit->addr % PAGE));
        here = Rt_ReadBytes(p, arena, hit->addr, len);
    }
    if (!here)
        return b_false;
    behind = back ? behind : here;
    u32 from = (u32)back, to = hit->len;
    for (u32 n = 1; wide == 1 && n;) {
        u32 at = from;
        while (at && from - at < 4 && (at == from || (behind[at] & 0xc0) == 0x80))
            at--;
        n = from && letter_at(behind + at, from - at) == from - at ? from - at : 0;
        from -= n;
    }
    for (u32 n; wide == 1 && to < len && (n = letter_at(here + to, len - to));)
        to += n;
    while (wide == 2 && from >= 2 && GetLE(behind + from - 2, 2) >= 32 && GetLE(behind + from - 2, 2) != 127)
        from -= 2;
    while (wide == 2 && to + 2 <= len && GetLE(here + to, 2) >= 32 && GetLE(here + to, 2) != 127)
        to += 2;
    *before = Str8Copy(arena, Str8((u8 *)behind + from, back - from));
    *after = Str8Copy(arena, Str8((u8 *)here, to));
    if (wide == 2) {
        *before = from_utf16(arena, before->str, before->size);
        *after = from_utf16(arena, after->str, after->size);
    }
    return b_true;
}

/* a number as it stands there now, or bytes, and those after them; empty: it can't be read */
internal String8 found_number(Proc *p, Arena *arena, SearchHit const *hit, b32 address) {
    enum {
        BYTES = 16
    };
    u8 const *b = Rt_ReadBytes(p, arena, hit->addr, hit->len);
    if (!b)
        return Str8(0, 0);
    if (hit->as == As_Bytes) {
        u8 const *more = hit->len < BYTES ? Rt_ReadBytes(p, arena, hit->addr, BYTES) : 0;
        u32 n = more ? BYTES : Min(hit->len, (u32)BYTES);
        String8 says = Str8(0, 0);
        for (u32 i = 0; i < n; i++)
            says = Str8F(arena, "%.*s%s%02x", Str8Expand(says),
                         i == hit->len ? "  "
                         : i           ? " "
                                       : "",
                         (more ? more : b)[i]);
        return hit->len > n ? Str8Cat2(arena, says, Str8Lit(" ...")) : says;
    }
    if (address && hit->len == 8)
        return Str8F(arena, "0x%llx", (unsigned long long)GetLE(b, 8));
    u64 v = GetLE(b, hit->len);
    if (hit->as == As_F64 || hit->as == As_F32) {
        f64 d;
        f32 f;
        MemCopy(&d, &v, sizeof(d));
        MemCopy(&f, &v, sizeof(f));
        return hit->as == As_F64 ? Str8F(arena, "%.17g", d) : Str8F(arena, "%.9g", (f64)f);
    }
    if (hit->as == As_U64 || hit->as == As_U32 || hit->as == As_U16 || hit->as == As_U8)
        return Str8F(arena, "%llu", (unsigned long long)v);
    u32 unused = 64 - 8 * hit->len;
    return Str8F(arena, "%lld", (long long)((i64)(v << unused) >> unused));
}

internal b32 found_as_text(SearchHit const *hit) {
    return hit->as == As_Utf8 || hit->as == As_Utf16;
}

internal u32 part_rows(FoundPart part, u64 first, u32 max, SearchHit *out) {
    u32 n = 0;
    for (; n < max && first + n < part.ordered; n++)
        if (!Search_Hits(part.search, part.order[first + n], 1, &out[n]))
            break;
    return n < max && part.search ? n + Search_Hits(part.search, first + n, max - n, out + n) : n;
}

internal u32 found_rows(FoundWord const *of, u64 first, u32 max, SearchHit *out) {
    u32 n = 0;
    for (u32 i = 0; i < FOUND_PARTS && n < max; i++) {
        u64 kept = found_kept(of->parts[i]);
        if (first < kept)
            n += part_rows(of->parts[i], first, max - n, out + n);
        first -= Min(first, kept);
    }
    return n;
}

b32 Map_Found(Map *map, Proc *p, FoundWord const *of, Arena *arena, u64 k, String8 *text, String8 *spans) {
    enum {
        BEFORE = 12, /* letters of the text around, */
        THERE = 48,  /* and of all that is shown of it */
        IN = 32      /* of whose it is, which stands before that: one looks for it first, and a window may be narrow */
    };
    if (!k || k > Max(map->found_pages, 1u))
        return b_false;
    Pen pen = { .arena = arena, .out = OutMake(), .line = 1, .col = 1 };
    HeapSearch *searches[FOUND_PARTS];
    SearchState is[FOUND_PARTS];
    u64 all = 0, kept = 0, begins[FOUND_PARTS + 1] = { 0 }; /* each part's first row */
    String8 says = Str8(0, 0), far = says, unread = says;
    b32 gone = b_false, none_read = b_false;
    u32 some = 0;
    for (u32 i = 0; i < FOUND_PARTS; i++) {
        searches[i] = of->parts[i].search;
        is[i] = searches[i] ? Search_Now(searches[i]) : (SearchState){ .ended = b_true };
        all += is[i].hits;
        kept += is[i].kept;
        begins[i + 1] = kept;
        some += is[i].kept != 0;
        gone = gone || is[i].gone;
        if (!far.size)
            far = search_far(arena, &is[i]);
        if (!unread.size)
            unread = search_unread(arena, &is[i]);
        none_read = none_read || (is[i].unseen && !is[i].read);
        if (!searches[i] || (of->held && i != Found_Number && !is[i].hits))
            continue;
        String8 times = Types_Number(arena, is[i].hits);
        char const *s = is[i].hits == 1 ? "" : "s", *comma = says.size ? ", " : "";
        says = i == Found_Number && of->held
                   ? Str8F(arena, "held at %.*s place%s", Str8Expand(times), s)
                   : Str8F(arena, "%.*s%s%.*s time%s as %s", Str8Expand(says), comma, Str8Expand(times), s,
                           i == Found_Number  ? "a number"
                           : i == Found_Bytes ? "bytes"
                           : of->any_case     ? "text, in capitals or not"
                                              : "text");
    }
    pen_topic(&pen, value_short(arena, Str8F(arena, "\"%.*s\"", Str8Expand(ends_shown(arena, of->word))), 0, 60),
              none_read ? Str8Lit("not looked for")
                        : Str8F(arena, "%.*s%s%.*s", Str8Expand(says), far.size ? "; " : "", Str8Expand(far)));
    pen_line(&pen,
             none_read  ? unread
             : gone     ? Str8Lit("the program ended while it was read: this is not all of it")
             : of->held ? Str8Lit("only this very value: what points into the middle of something isn't found by it")
                        : Str8Lit("also in what nobody uses any more, as long as nothing is written over it"),
             Paint_Comment);
    if (unread.size && !none_read)
        pen_line(&pen, unread, Paint_Comment);
    if (all) {
        pen_put(&pen, Str8Lit("in  "), Paint_Heading);
        pen_whose(&pen, of->whose, searches, FOUND_PARTS, 6);
    }
    pen_newline(&pen);

    SearchHit *rows = PushArray(arena, SearchHit, FOUND_ROWS);
    Places in = places_of(map, p, of->whose, arena);
    u32 count = found_rows(of, (k - 1) * FOUND_ROWS, FOUND_ROWS, rows);
    places_ask(&in, arena, rows, count);
    if (count)
        pen_columns(&pen, Str8F(arena, "%-16s%-*s%-*s%s", "at", IN + 2, "in", THERE + 2, "what stands there", "as"));
    for (u32 i = 0; i < count; i++) {
        SearchHit const *hit = &rows[i];
        String8 key = Str8F(arena, "h%llx.%u", (unsigned long long)hit->addr, (u32)hit->as);
        u64 row = (k - 1) * FOUND_ROWS + i;
        for (u32 part = 0; part < FOUND_PARTS && some > 1; part++)
            if (is[part].kept && (row == begins[part] || (!i && row > begins[part] && row < begins[part + 1])))
                pen_part(&pen, part == Found_Text    ? Str8Lit("as text")
                               : part == Found_Bytes ? Str8Lit("as bytes")
                               : of->held            ? Str8Lit("who holds it")
                                                     : Str8Lit("as a number"));
        pen_put(&pen, Str8F(arena, "0x%llx", (unsigned long long)hit->addr), Paint_Type)->key = key;
        pen_to(&pen, 17);
        u32 who = Whose_At(of->whose, hit->addr);
        pen_put(&pen, place_in(&in, arena, hit->addr, IN), who <= WHOSE_FREED ? Paint_Comment : 0)->key = key;
        pen_to(&pen, 17 + IN + 2);
        String8 before, after;
        if (!found_as_text(hit)) {
            String8 now = found_number(p, arena, hit, of->held);
            pen_put(&pen, now.size ? now : Str8Lit("(can't be read any more)"), now.size ? Paint_Number : Paint_Comment)
                ->key = key;
        } else if (found_around(p, arena, hit, 4 * THERE, &before, &after)) {
            before = ends_shown(arena, before);
            usize from = before.size > BEFORE ? before.size - BEFORE : 0;
            while (from < before.size && (before.str[from] & 0xc0) == 0x80)
                from++;
            before = Str8F(arena, "%s%.*s", from ? "..." : "", Str8Expand(Str8Skip(before, from)));
            if (before.size)
                pen_put(&pen, before, Paint_Comment)->key = key;
            pen_put(&pen, cut_to(arena, ends_shown(arena, after), THERE - cells(before)), Paint_String)->key = key;
        } else {
            pen_put(&pen, Str8Lit("(can't be read any more)"), Paint_Comment)->key = key;
        }
        pen_to(&pen, 17 + IN + 2 + THERE + 2);
        pen_put(&pen, as_word(hit->as), Paint_Comment)->key = key;
        pen_newline(&pen);
    }
    if (!count && !none_read)
        pen_line(&pen, far.size ? Str8Lit("none yet") : Str8Lit("none"), Paint_Comment);
    if (all > kept && k == Map_FoundCount(of))
        pen_line(&pen, Str8F(arena, "and %.*s more, which aren't kept", Str8Expand(Types_Number(arena, all - kept))),
                 Paint_Comment);
    *text = Str8Copy(arena, OutString(&pen.out));
    *spans = spans_text(arena, &pen.spans);
    OutRelease(&pen.out);
    return b_true;
}

b32 Map_FoundPanel(Map *map, Proc *p, FoundWord const *of, Arena *arena, u64 k, String8 key, String8 *text,
                   String8 *spans) {
    enum {
        AROUND = 4000
    };
    SearchHit *rows = PushArray(arena, SearchHit, FOUND_ROWS), hit = { 0 };
    u32 count = k ? found_rows(of, (k - 1) * FOUND_ROWS, FOUND_ROWS, rows) : 0;
    usize dot = Str8FindByte(key, '.');
    if (key.size && (key.str[0] != 'h' || dot == STR8_NOT_FOUND))
        return b_false;
    u64 addr = key.size ? Str8ToU64(Str8Skip(Str8Prefix(key, dot), 1), 16) : 0;
    /* (the page may have others by now, as the search goes on: only what it found is read for it) */
    for (u64 at = 0; !hit.len;) {
        for (u32 i = 0; i < count && !hit.len; i++)
            if (!key.size || (rows[i].addr == addr && (u32)rows[i].as == (u32)Str8ToU64(Str8Skip(key, dot + 1), 10)))
                hit = rows[i];
        if (hit.len || !key.size)
            break;
        count = found_rows(of, at, FOUND_ROWS, rows);
        at += FOUND_ROWS;
        if (!count)
            break;
    }
    if (!hit.len)
        return b_false;
    Pen pen = { .arena = arena, .out = OutMake(), .line = 1, .col = 1 };
    pen_topic(&pen, as_word(hit.as), Str8F(arena, "%u byte%s", hit.len, hit.len == 1 ? "" : "s"));
    pen_part(&pen, Str8Lit("value"));
    String8 before, after;
    if (!found_as_text(&hit)) {
        String8 now = found_number(p, arena, &hit, of->held);
        pen_line(&pen, now.size ? now : Str8Lit("(it can't be read any more)"),
                 now.size ? Paint_Number : Paint_Comment);
    } else if (found_around(p, arena, &hit, AROUND, &before, &after)) {
        pen_lines(&pen, Str8Cat2(arena, before, after));
    } else {
        pen_line(&pen, Str8Lit("(it can't be read any more)"), Paint_Comment);
    }
    Places in = places_of(map, p, of->whose, arena);
    places_ask(&in, arena, &hit, 1);
    pen_part(&pen, Str8Lit("place"));
    pen_to(&pen, 0);
    panel_pointer(&pen, map, p, hit.addr, Str8(0, 0));
    pen_to(&pen, 0);
    pen_put(&pen, place_in(&in, arena, hit.addr, 0), Paint_Comment);
    pen_newline(&pen);
    HeapObject it;
    if (thing_at(&in, arena, hit.addr, PLACE_IN, &it).size) {
        pen_part(&pen, Str8Lit("held by"));
        held_by(&pen, map, &in.from, &it);
    }
    *text = Str8Copy(arena, OutString(&pen.out));
    *spans = spans_text(arena, &pen.spans);
    OutRelease(&pen.out);
    return b_true;
}
