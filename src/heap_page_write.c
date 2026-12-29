/*
 * A value written into the program: what may be changed, the id that says where and what stood there, what was typed
 * read as that kind of value, the write, and how it is taken back. And the type a reader picks for a chunk.
 */

#define _GNU_SOURCE
#include "heap_page.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

char Edit_Kind(String8 note, u8 const *bytes, u32 len) {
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

String8 Edit_Id(Arena *arena, char kind, u64 addr, u8 const *bytes, u32 len, String8 of) {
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

b32 Edit_May(Proc *p, Build const *b, i64 chunk, u64 addr) {
    Mapping *in = Maps_Find(b->look->maps, addr);
    return in && in->writable && !not_to_change(p, b, chunk, addr).size;
}

String8 Edit_Said(Arena *arena, Proc *p, Build const *b, i64 chunk, u64 addr) {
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
        String8 is = Edit_Id(arena, kind, addr, now, len, Str8(0, 0));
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
    *undo = Str8F(arena, "write\t%.*s\t\t%s%.*s", Str8Expand(Edit_Id(arena, back, addr, want, len, of)),
                  back == Write_Byte ? "" : "x:", Str8Expand(old_hex));
    return b_true;
}

String8 Field_Edit(Arena *arena, ValueKind kind, u64 addr, u8 const *bytes, u32 len, String8 of) {
    if (kind == Value_Text)
        return len > 1 && len <= WRITE_MAX ? Edit_Id(arena, Write_Text, addr, bytes, len, of) : Str8(0, 0);
    if (len != 1 && len != 2 && len != 4 && len != 8)
        return Str8(0, 0);
    return Edit_Id(arena, kind == Value_Real ? Write_Real : Write_Whole, addr, bytes, len, of);
}

String8 Edit_Whose(Build *b, Proc *p, Arena *arena, i64 chunk) {
    return Str8F(arena, "%.*s~%u", Str8Expand(edit_of(arena, chunk >= 0 ? &b->look->chunks[chunk] : 0)), Proc_Execs(p));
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
