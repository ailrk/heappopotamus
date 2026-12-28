/*
 * What bytes are by their type: a field after another, each as a note for a page, or in parts for the editor's panel.
 * Numbers, enums, text, pointers (to what), structs within.
 */

#include "heap_dwarf.h"

/* the group that is open at the level the next field is in; NULL at the top */
internal OpenGroup *emit_in_group(Emit *e) {
    return e->level ? &e->open[e->level - 1] : 0;
}

void Dw_EmitAdd(Emit *e, u64 off, u32 len, String8 note) {
    if (e->typed)
        return; /* in parts, not as notes */
    Rt_FieldAdd(&e->f, e->arena, off, len, note, 0);
}

/* a field in parts; its caller fills in what else is known of it */
internal TypedField *emit_part_add(Emit *e, TypedField part) {
    if (e->part_count == e->part_cap) {
        u32 cap = e->part_cap ? e->part_cap * 2 : 64;
        TypedField *more = PushArrayNoZero(e->arena, TypedField, cap);
        if (e->part_count)
            MemCopy(more, e->parts, e->part_count * sizeof(TypedField));
        e->parts = more;
        e->part_cap = cap;
    }
    if (part.path.size && part.path.str[0] == '.')
        part.path = Str8Skip(part.path, 1); /* the struct itself has no name there */
    e->parts[e->part_count] = part;
    return &e->parts[e->part_count++];
}

/* a path's name in the group at a level: `city` of `.home.city`, `[0]` of `.accounts[0]` */
internal String8 name_in(Emit const *e, u32 level, String8 path) {
    String8 name = level ? Str8Skip(path, e->open[level - 1].names_from) : path;
    return name.size && name.str[0] == '.' ? Str8Skip(name, 1) : name;
}

internal TypedField *emit_part(Emit *e, ValueKind kind, u64 off, u32 len, String8 path, String8 value, String8 type) {
    for (u32 k = 0; k < e->level; k++) {
        OpenGroup *g = &e->open[k];
        if (g->part != NO_FIELD)
            continue;
        g->part = e->part_count;
        emit_part_add(e, (TypedField){ .off = g->off,
                                       .len = (u32)g->size,
                                       .kind = Value_Group,
                                       .path = g->path,
                                       .name = name_in(e, k, g->path),
                                       .level = k,
                                       .type = g->type,
                                       .other = e->other,
                                       .decl_line = e->decl_line });
    }
    b32 read = len && e->pg && Rt_PageHas(e->pg, off, len);
    return emit_part_add(e, (TypedField){ .off = off,
                                          .len = len,
                                          .kind = kind,
                                          .path = path,
                                          .name = name_in(e, e->level, path),
                                          .level = e->level,
                                          .value = value,
                                          .type = type,
                                          .other = e->other,
                                          .decl_line = e->decl_line,
                                          .bytes = read ? Rt_PageAt(e->pg, off) : 0 });
}

/* from here on the fields are in this struct, union or array; false: they are not to be (it is the object itself, or
 * a base class, which is of its struct) */
internal b32 emit_open(Emit *e, String8 path, String8 type, u64 off, u64 size) {
    OpenGroup *in = emit_in_group(e);
    if (!e->typed || e->alone || e->finding || !path.size || e->level == LEVELS_MAX ||
        (in && Str8Match(in->path, path)))
        return b_false;
    e->open[e->level++] = (OpenGroup){ path, type, off, size, NO_FIELD, e->seen < e->keep_from, path.size };
    return b_true;
}

/* it is gone through: said is what stands as its value; empty: its first values */
internal void emit_close(Emit *e, String8 said) {
    enum {
        FIRST = 3
    };
    OpenGroup *g = &e->open[--e->level];
    if (g->part == NO_FIELD)
        return; /* nothing of it was wanted */
    if (!said.size && !g->partly) {
        u32 count = 0;
        for (u32 i = g->part + 1; i < e->part_count && count <= FIRST; i++) {
            TypedField *f = &e->parts[i];
            if (f->kind == Value_Group || f->kind == Value_Pointer || f->other || !f->value.size)
                continue;
            said = Str8F(e->arena, "%.*s%s%.*s", Str8Expand(said), count ? ", " : "",
                         Str8Expand(count < FIRST ? f->value : Str8Lit("...")));
            count++;
        }
        if (said.size)
            said = Str8F(e->arena, "{ %.*s }", Str8Expand(said));
    }
    e->parts[g->part].value = said.size ? said : Str8Lit("{ ... }");
}

/* a field comes by, asked for in parts: is it to be passed over? */
internal b32 emit_skips(Emit *e, u64 off, u64 len) {
    if (!e->typed)
        return b_false;
    u32 number = e->seen++;
    if (e->finding && e->at >= off && e->at < off + len)
        e->under = number;
    return e->finding || number < e->keep_from || number >= e->keep_to;
}

/* none that comes after is wanted (one more than wanted has come by: so there are more, which is all that
 * is to be known of them) */
internal b32 emit_done(Emit *e) {
    if (!e->typed)
        return b_false;
    return e->finding ? e->under != NO_FIELD : e->seen > e->keep_to;
}

internal b32 emit_in(Emit *e, u64 off, u64 len) {
    enum {
        AT_ONCE = 16384
    };
    if (e->ranges && !Rt_PageHas(e->pg, off, len) && off + len <= e->own.to) {
        u32 n = (u32)Min(Max(len, (u64)AT_ONCE), e->own.to - off);
        u8 *bytes = len <= AT_ONCE ? Rt_ReadBytes(e->p, e->arena, e->own_addr + off, n) : 0;
        if (bytes) {
            e->own.bytes = bytes;
            e->own.base = off;
            e->own.got = n;
        }
    }
    return Rt_PageHas(e->pg, off, len);
}

String8 Dw_BaseSaid(Arena *arena, Die const *d, u8 const *b) {
    u64 size = d->size != ~0ull ? d->size : 0;
    switch (d->encoding) {
    case 0x02:
        return b[0] ? Str8Lit("true") : Str8Lit("false");
    case 0x04: {
        if (size == 4) {
            u32 raw = (u32)GetLE(b, 4);
            f32 v;
            MemCopy(&v, &raw, 4);
            return Rt_Real(arena, v, 4);
        }
        if (size == 8) {
            u64 raw = GetLE(b, 8);
            f64 v;
            MemCopy(&v, &raw, 8);
            return Rt_Real(arena, v, 8);
        }
        break;
    }
    case 0x05:
    case 0x0d: {
        i64 v = (i64)(GetLE(b, (u32)size) << (64 - size * 8)) >> (64 - size * 8);
        return Str8F(arena, "%lld", (long long)v);
    }
    case 0x06:
    case 0x08: {
        u8 c = b[0];
        int number = d->encoding == 0x06 ? (int)(i8)c : (int)c; /* 200 is -56 only if it has a sign */
        return c >= 32 && c < 127 ? Str8F(arena, "%d '%c'", number, (char)c) : Str8F(arena, "%d", number);
    }
    case 0x07:
    case 0x0e:
    case 0x10:
        return Str8F(arena, "%llu", (unsigned long long)GetLE(b, (u32)size));
    }
    return Str8F(arena, "0x%llx", (unsigned long long)GetLE(b, (u32)Min(size, 8ull)));
}

/* Go's strings and slices, as its debug info has them (a struct "string" of str and len, a struct "[]T"
 * of array, len and cap): a string's text, a slice's length and room, as Go's runtime types say them */
internal b32 emit_go(Emit *e, i64 core, u64 off, String8 path) {
    DwFile *df = e->df;
    Die *d = &df->dies[core];
    if (d->c || !d->name.size)
        return b_false;
    if (Str8Match(d->name, Str8Lit("string")) && d->size == 16 && Dw_Member(df, core, "str") >= 0 &&
        Dw_Member(df, core, "len") >= 0) {
        if (!emit_in(e, off, 16) || emit_skips(e, off, 16))
            return b_true;
        u8 const *b = Rt_PageAt(e->pg, off);
        u64 ptr = GetLE(b, 8), len = GetLE(b + 8, 8);
        u32 want = (u32)Min(len, 80ull);
        u8 *text = ptr && want ? Rt_ReadBytes(e->p, e->arena, ptr, want) : 0;
        if (e->typed)
            emit_part(e, Value_Other, off, 16, path,
                      Str8F(e->arena, "\"%.*s\"%s",
                            Str8Expand(text ? Rt_Text(e->arena, text, want, want) : Str8Lit("")),
                            len > want ? "..." : ""),
                      Str8F(e->arena, "string, %llu bytes", (unsigned long long)len));
        Dw_EmitAdd(e, off, 16,
                   Str8F(e->arena, "%.*s = \"%.*s\"%s (string, %llu bytes)", Str8Expand(path),
                         Str8Expand(text ? Rt_Text(e->arena, text, want, want) : Str8Lit("")), len > want ? "..." : "",
                         (unsigned long long)len));
        return b_true;
    }
    if (Str8HasPrefix(d->name, Str8Lit("[]")) && d->size == 24 && Dw_Member(df, core, "array") >= 0 &&
        Dw_Member(df, core, "len") >= 0 && Dw_Member(df, core, "cap") >= 0) {
        if (!emit_in(e, off, 24) || emit_skips(e, off, 24))
            return b_true;
        u8 const *b = Rt_PageAt(e->pg, off);
        u64 len = GetLE(b + 8, 8), cap = GetLE(b + 16, 8);
        if (e->typed)
            emit_part(e, Value_Pointer, off, 8, path, Str8(0, 0),
                      Str8F(e->arena, "%.*s, len %llu, cap %llu", Str8Expand(d->name), (unsigned long long)len,
                            (unsigned long long)cap));
        Dw_EmitAdd(e, off, 8,
                   Str8F(e->arena, "%.*s (%.*s, len %llu, cap %llu) ->", Str8Expand(path), Str8Expand(d->name),
                         (unsigned long long)len, (unsigned long long)cap));
        Dw_EmitAdd(e, off + 8, 8, Str8F(e->arena, "%.*s: len %llu", Str8Expand(path), (unsigned long long)len));
        Dw_EmitAdd(e, off + 16, 8, Str8F(e->arena, "%.*s: cap %llu", Str8Expand(path), (unsigned long long)cap));
        return b_true;
    }
    return b_false;
}

/* a field of a base type, in parts */
internal void emit_base_part(Emit *e, Die *d, u64 off, u64 size, String8 path, String8 type) {
    u8 const *b = Rt_PageAt(e->pg, off);
    b32 real = d->encoding == 0x04 && (size == 4 || size == 8);
    b32 yes_no = d->encoding == 0x02;
    b32 letter = (d->encoding == 0x06 || d->encoding == 0x08) && size == 1;
    if (real) {
        emit_part(e, Value_Real, off, (u32)size, path, Dw_BaseSaid(e->arena, d, b), type);
    } else if (yes_no) {
        TypedField *part = emit_part(e, Value_Bool, off, (u32)size, path, Dw_BaseSaid(e->arena, d, b), type);
        part->names = Str8Lit("false:0,true:1");
    } else if (letter) {
        String8 shown = b[0] >= 32 && b[0] < 127 ? Str8F(e->arena, "%.*s '%c'", Str8Expand(type), b[0]) : type;
        String8 value = Str8F(e->arena, "%d", d->encoding == 0x06 ? (int)(i8)b[0] : (int)b[0]);
        emit_part(e, Value_Number, off, 1, path, value, shown);
    } else {
        emit_part(e, Value_Number, off, (u32)size, path, Dw_BaseSaid(e->arena, d, b), type);
    }
}

/* bytes that are letters, all of them (UTF-8, none of them a control's) */
internal b32 is_text(u8 const *b, u64 n) {
    for (u64 i = 0; i < n;) {
        u8 c = b[i], next = i + 1 < n ? b[i + 1] : 0;
        u32 len = c < 0x80 ? 1 : c >= 0xc2 && c < 0xe0 ? 2 : (c & 0xf0) == 0xe0 ? 3 : c >= 0xf0 && c < 0xf5 ? 4 : 0;
        b32 control = c < 32 || c == 127 || (c == 0xc2 && next < 0xa0);
        /* written longer than it has to be, a surrogate, past the last there is */
        b32 wrong = (c == 0xe0 && next < 0xa0) || (c == 0xed && next >= 0xa0) || (c == 0xf0 && next < 0x90) ||
                    (c == 0xf4 && next >= 0x90);
        if (!len || i + len > n || control || wrong)
            return b_false;
        for (u32 k = 1; k < len; k++)
            if ((b[i + k] & 0xc0) != 0x80)
                return b_false;
        i += len;
    }
    return b_true;
}

/* n bytes for a reader: as they are if they are text, else with dots for what isn't */
String8 Dw_TextShown(Arena *arena, u8 const *b, u64 n) {
    return is_text(b, n) ? Str8Copy(arena, Str8((u8 *)b, n)) : Rt_Text(arena, b, n, n);
}

void Dw_EmitLetters(Emit *e, u8 const *b, u64 off, u64 n, u64 len, String8 path) {
    enum {
        TEXT_SHOWN = 80
    };
    u64 text = 0;
    while (text < len && b[text])
        text++;
    b32 whole = len == n && text <= TEXT_SHOWN && is_text(b, text);
    for (u64 i = 0; i < text && whole; i++)
        whole = b[i] != '"';
    u64 shown = Min(text, (u64)TEXT_SHOWN);
    while (shown < text && shown && (b[shown] & 0xc0) == 0x80)
        shown--; /* not through the middle of a letter */
    emit_part(e, whole ? Value_Text : Value_Other, off, (u32)len, path,
              Str8F(e->arena, "\"%.*s\"%s", Str8Expand(Dw_TextShown(e->arena, b, shown)), shown < text ? "..." : ""),
              Str8F(e->arena, "char[%llu]", (unsigned long long)n));
}

/* `path` and the element's indexes, `[1][2]`: number i of an array of so many dimensions */
internal String8 index_path(Arena *arena, String8 path, u64 const *dims, u32 count, u64 i) {
    for (u32 d = 0; d < count; d++) {
        u64 under = 1; /* elements in one step of this dimension */
        for (u32 k = d + 1; k < count; k++)
            under *= dims[k];
        path = Str8F(arena, "%.*s[%llu]", Str8Expand(path), (unsigned long long)(i / under % dims[d]));
    }
    return path;
}

/* what a pointer leads to, said short: text, a number, or a struct's first values; empty if not known.
 * Only into a live chunk that has room for it: elsewhere a pointer may be an old one */
internal String8 pointer_leads(Emit *e, i64 pointee, u64 to) {
    enum {
        FIRST = 3,
        TEXT_MAX = 48,
        READ_MAX = 1024,
        LOOKED_AT = 64 /* fields: the first may all be pointers */
    };
    i64 core = Dw_Strip(e->df, pointee), in = Dw_ChunkHolding(e->chunks, e->chunk_count, to);
    u64 size = Dw_Size(e->df, pointee);
    if (core < 0 || in < 0 || !size)
        return Str8(0, 0);
    Die *d = &e->df->dies[core];
    u64 room = e->chunks[in].addr + e->chunks[in].size - to;
    b32 letters = d->tag == T_base && size == 1 && (d->encoding == 0x06 || d->encoding == 0x08);
    if (size > room)
        return Str8(0, 0);
    u32 want = (u32)Min(letters ? Min(room, (u64)TEXT_MAX) : size, (u64)READ_MAX);
    u8 *bytes = Rt_ReadBytes(e->p, e->arena, to, want);
    if (!bytes)
        return Str8(0, 0);
    if (letters) {
        u64 len = 0;
        while (len < want && bytes[len])
            len++;
        b32 cut = len == want;
        while (cut && len > 1 && (bytes[len - 1] & 0xc0) == 0x80)
            len--;
        if (cut && len && bytes[len - 1] >= 0xc0)
            len--; /* (its last letter may be cut through) */
        return Str8F(e->arena, "\"%.*s\"%s", Str8Expand(Dw_TextShown(e->arena, bytes, len)), cut ? "..." : "");
    }
    PageView view = { bytes, want, 0, 0, want };
    Emit there = {
        .p = e->p, .df = e->df, .arena = e->arena, .pg = &view, .typed = b_true, .alone = b_true, .keep_to = LOOKED_AT
    };
    Dw_EmitType(&there, pointee, 0, Str8(0, 0), 0);
    String8 says = Str8(0, 0);
    u32 said = 0, left = 0;
    for (u32 i = 0; i < there.part_count; i++) {
        TypedField *part = &there.parts[i];
        if (part->kind == Value_Pointer || part->kind == Value_Group || part->other || !part->value.size)
            continue;
        if (said == FIRST) {
            left++;
            continue;
        }
        says = Str8F(e->arena, "%.*s%s%.*s", Str8Expand(says), said ? ", " : "", Str8Expand(part->value));
        said++;
    }
    return said && (left || size > want || there.seen > LOOKED_AT) ? Str8F(e->arena, "%.*s, ...", Str8Expand(says))
                                                                   : says;
}

/* an enum's names and their values, "CHECKING:0,SAVINGS:1": for one to be written by name. Empty if they
 * are too many to be carried along */
internal String8 enum_names(Arena *arena, DwFile *df, i64 core) {
    enum {
        NAMES_MAX = 900 /* the whole id has to be shorter than 1,024 bytes, for lopan */
    };
    String8 names = Str8(0, 0);
    for (u32 k = (u32)core + 1; k < df->count && df->dies[k].depth > df->dies[core].depth; k++) {
        if (df->dies[k].tag != T_enumerator)
            continue;
        names = Str8F(arena, "%.*s%s%.*s:%lld", Str8Expand(names), names.size ? "," : "", Str8Expand(df->dies[k].name),
                      (long long)df->dies[k].value);
        if (names.size > NAMES_MAX)
            return Str8(0, 0);
    }
    return names;
}

/* the name of an enum's value; empty if it has none */
internal String8 enumerator(DwFile const *df, i64 core, u64 v, u64 size) {
    u64 bits = size < 8 ? (1ull << (size * 8)) - 1 : ~0ull; /* -1 is as wide as the field, and no wider */
    for (u32 k = (u32)core + 1; k < df->count && df->dies[k].depth > df->dies[core].depth; k++)
        if (df->dies[k].tag == T_enumerator && (((u64)df->dies[k].value ^ v) & bits) == 0)
            return df->dies[k].name;
    return Str8(0, 0);
}

String8 Dw_EnumSaid(Arena *arena, DwFile const *df, i64 core, u64 v) {
    String8 named = enumerator(df, core, v, df->dies[core].size);
    return named.size ? named : Str8F(arena, "%lld", (long long)v);
}

/* a text in a row of so many letters */
internal void emit_text(Emit *e, u64 at, u64 each, String8 name) {
    if (!(emit_in(e, at, Min(each, 4096ull)) || emit_in(e, at, 1)) || emit_skips(e, at, each))
        return;
    u8 const *b = Rt_PageAt(e->pg, at);
    u64 len = Min(each, e->pg->base + e->pg->got - at), text = 0;
    while (text < len && b[text])
        text++; /* to its end, or its 0 */
    if (e->typed)
        Dw_EmitLetters(e, b, at, each, len, name);
    Dw_EmitAdd(e, at, (u32)len,
               Str8F(e->arena, "%.*s = \"%.*s\" (char[%llu])", Str8Expand(name),
                     Str8Expand(Rt_Text(e->arena, b, text, 80)), (unsigned long long)each));
}

/* the elements [lo, hi) of a long array: in at most a hundred parts, of which that one is gone into which the place is in */
typedef struct {
    i64 element;
    u64 size, off; /* an element's; where the array begins */
    String8 path, type;
    u64 const *dims;
    u32 dim_count;
    b32 records; /* an element has fields of its own */
    b32 texts;   /* an element is so many letters */
} LongArray;

#define RANGE     100
#define RANGE_ALL 200 /* so many are few enough to be all gone into */

internal void emit_closed(Emit *e, LongArray const *a, u64 lo, u64 hi, String8 path) {
    TypedField *part = emit_part(
        e, Value_Group, a->off + lo * a->size, (u32)Min((hi - lo) * a->size, (u64)~0u), path,
        hi - lo > 1 ? Str8F(e->arena, "%llu of them", (unsigned long long)(hi - lo)) : Str8Lit("{ ... }"), a->type);
    part->range = b_true;
}

/* is the place in these elements? or one of those before: *before */
internal b32 place_in(Emit const *e, u64 from, u64 to, b32 *before) {
    *before = b_false;
    for (u32 i = 0; i < e->also_count && !*before; i++)
        *before = e->also[i] >= from && e->also[i] < to;
    return e->at >= from && e->at < to;
}

internal void emit_ranges(Emit *e, LongArray const *a, u64 lo, u64 hi, b32 all, u32 depth) {
    u64 step = 1;
    while ((hi - lo + step - 1) / step > RANGE)
        step *= RANGE;
    for (u64 from = lo; from < hi && !emit_done(e); from += step) {
        u64 to = Min(from + step, hi);
        b32 before, here = place_in(e, a->off + from * a->size, a->off + to * a->size, &before);
        if (here && step > 1) {
            e->part = a->off + from * a->size;
            e->part_size = (to - from) * a->size;
        }
        here = here || before;
        if (step == 1) {
            String8 path = index_path(e->arena, a->path, a->dims, a->dim_count, from);
            if (a->texts)
                emit_text(e, a->off + from * a->size, a->size, path);
            else if (a->records && !here && !all)
                emit_closed(e, a, from, to, path);
            else
                Dw_EmitType(e, a->element, a->off + from * a->size, path, depth + 1);
            continue;
        }
        String8 path = Str8F(e->arena, "%.*s[%llu to %llu]", Str8Expand(a->path), (unsigned long long)from,
                             (unsigned long long)to - 1);
        if (!here && !all) {
            emit_closed(e, a, from, to, path);
            continue;
        }
        b32 opened = emit_open(e, path, a->type, a->off + from * a->size, (to - from) * a->size);
        if (opened)
            e->open[e->level - 1].names_from = a->path.size;
        emit_ranges(e, a, from, to, all, depth);
        if (opened)
            emit_close(e, Str8F(e->arena, "%llu of them", (unsigned long long)(to - from)));
    }
}

/* ---- a value in one line (heap_dwarf_short.c) ---- */

internal ShortIn short_in(Emit const *e) {
    return (ShortIn){
        .p = e->p, .df = e->df, .arena = e->arena, .chunks = e->chunks, .chunk_count = e->chunk_count, .maps = e->maps
    };
}

/* `Some(...)` around a part's value */
internal void part_wrap(Emit *e, TypedField *part, String8 name) {
    String8 *says = part->kind == Value_Pointer ? &part->leads : &part->value;
    *says = Str8F(e->arena, "%.*s(%.*s)", Str8Expand(name), Str8Expand(*says));
    part->said = b_true;
    if (part->kind != Value_Pointer)
        part->kind = Value_Other;
}

/* An enum of Rust's: the fields of the variant that it is, and, if it isn't the object itself, before them which one that is.
 * False: it is another struct */
internal b32 emit_variant(Emit *e, i64 t, i64 core, u64 off, String8 path, u32 depth) {
    DwFile *df = e->df;
    u64 size = Dw_Size(df, t), which;
    u32 which_len, fields;
    if (!size || !emit_in(e, off, size))
        return Rust_VariantOf(df, core, 0, 0, &which, &which_len) != Rust_NoEnum;
    u8 const *b = Rt_PageAt(e->pg, off);
    i64 v = Rust_VariantOf(df, core, b, size, &which, &which_len);
    if (v == Rust_NoEnum)
        return b_false;
    Die const *m = v >= 0 ? &df->dies[v] : 0;
    i64 its = m && m->type ? Dw_At(df, m->type) : -1;
    b32 tuple = its >= 0 && Rust_IsTuple(df, its, &fields), field_alone = path.size && e->typed && e->alone;
    if (its < 0)
        fields = 0;
    u32 first = e->part_count;
    if (field_alone && !(tuple && fields == 1)) {
        ShortIn in = short_in(e);
        Short s;
        if (!emit_skips(e, off + which, which_len) && Dw_Short(&in, t, b, size, 0, &s))
            emit_part(e, Value_Other, off + which, which_len, path, s.says, Dw_Name(e->arena, df, t))->said = b_true;
    }
    b32 opened = !field_alone && emit_open(e, path, Dw_Name(e->arena, df, t), off, size);
    if (m && !e->typed)
        Dw_EmitAdd(e, off + which, which_len, Str8F(e->arena, "%.*s: %.*s", Str8Expand(path), Str8Expand(m->name)));
    if (fields)
        Dw_EmitType(e, its, off + (u64)Max(m->value, (i64)0), path, depth + 1);
    usize const bare = path.size && path.str[0] == '.' ? path.size - 1 : path.size;
    if (field_alone && tuple && fields == 1 && e->part_count > first) {
        TypedField *part = &e->parts[first];
        usize more = part->path.size - bare;
        if (e->part_count == first + 1 && (!more || more == 2)) { /* (`nick.0` is `nick`) */
            part->path = Str8Prefix(part->path, bare);
            part->name = Str8Prefix(part->name, part->name.size - more);
            part_wrap(e, part, m->name);
        } else {
            /* which one it is, before its fields */
            ShortIn in = short_in(e);
            Short s;
            if (Dw_Short(&in, t, b, size, 0, &s)) {
                emit_part(e, Value_Other, off + which, which_len, path, s.says, Dw_Name(e->arena, df, t))->said =
                    b_true;
                TypedField last = e->parts[e->part_count - 1];
                for (u32 i = e->part_count - 1; i > first; i--)
                    e->parts[i] = e->parts[i - 1];
                e->parts[first] = last;
            }
        }
    }
    if (opened) {
        ShortIn in = short_in(e);
        Short s;
        emit_close(e, Dw_Short(&in, t, b, size, 0, &s) ? s.says : Str8(0, 0));
    }
    return b_true;
}

/* a path without the names that C++'s library has for its own members: `nick._M_payload` is `nick`; `value` if nothing else is
 * left */
internal String8 without_own(String8 path) {
    for (;;) {
        usize dot = Str8FindByteRev(path, '.');
        String8 last = dot == STR8_NOT_FOUND ? path : Str8Skip(path, dot + 1);
        if (!path.size)
            return Str8Lit("value");
        if (!Str8HasPrefix(last, Str8Lit("_M_")) && !Str8HasPrefix(last, Str8Lit("__")) &&
            !Str8Match(last, Str8Lit("(anonymous)")))
            return path;
        path = dot == STR8_NOT_FOUND ? Str8(0, 0) : Str8Prefix(path, dot);
    }
}

/* A value of a language's own library as one part, in one line: a text, a list, a map. Only where an object is told by its type:
 * the editor shows what they are made of, too. False: it is no such, or can't be said */
internal b32 emit_whole(Emit *e, i64 t, i64 core, u64 off, String8 path, u32 depth) {
    u64 size = Dw_Size(e->df, t);
    b32 cpp = !e->df->dies[core].rust && Cpp_IsWhole(e->df, core);
    if (!e->typed || !e->alone || !(cpp || e->df->dies[core].rust) || !size || !emit_in(e, off, size))
        return b_false;
    path = cpp ? without_own(path) : path;
    u64 at;
    i64 in_it = cpp ? -1 : Rust_Around(e->df, core, &at);
    if (in_it >= 0) {
        Dw_EmitType(e, in_it, off + at, path, depth + 1);
        return b_true;
    }
    path = path.size ? path : Str8Lit("value");
    ShortIn in = short_in(e);
    Short s = { .ptr = -1 };
    u8 const *b = Rt_PageAt(e->pg, off);
    if (!(cpp ? Cpp_Short(&in, core, b, size, 0, &s) : e->df->dies[core].rust && Rust_Short(&in, core, b, size, 0, &s)))
        return b_false;
    if (emit_skips(e, off, size))
        return b_true;
    String8 type = Dw_Name(e->arena, e->df, t);
    type = cpp ? Cpp_ShortName(e->arena, type) : type;
    TypedField *part;
    if (s.ptr >= 0) {
        part = emit_part(e, Value_Pointer, off + (u64)s.ptr, 8, path, Str8(0, 0), type);
        part->leads = s.says;
    } else {
        part = emit_part(e, Value_Other, off, (u32)size, path, s.says, type);
    }
    part->said = b_true;
    part->one = s.one;
    part->full = s.full;
    return b_true;
}

/* what a struct of C++'s library reads as, in one line; empty: it is none */
internal String8 library_said(Emit *e, i64 core, u64 off, u64 size) {
    if (e->finding || e->df->dies[core].c || e->df->dies[core].rust || !Cpp_IsWhole(e->df, core) ||
        !emit_in(e, off, size))
        return Str8(0, 0);
    ShortIn in = short_in(e);
    Short s = { .ptr = -1 };
    return Cpp_Short(&in, core, Rt_PageAt(e->pg, off), size, 0, &s) ? s.says : Str8(0, 0);
}

/* what lies in room that has no name of its own: `_M_storage.first` is `first`. False: its type isn't known */
internal b32 emit_room(Emit *e, i64 type, u64 off, String8 path, u32 depth) {
    DwFile *df = e->df;
    i64 is = Dw_Strip(df, type);
    if (is < 0)
        return b_false;
    b32 members = (df->dies[is].tag == T_struct || df->dies[is].tag == T_class) && !Cpp_IsWhole(df, is);
    path = without_own(path);
    Dw_EmitType(e, type, off, members && Str8Match(path, Str8Lit("value")) ? Str8(0, 0) : path, depth + 1);
    return b_true;
}

/* one of several, and which is there a number beside it says: that one, under the name of the whole; false: it is no such struct */
internal b32 emit_one_of(Emit *e, i64 core, u64 off, String8 path, u32 depth) {
    OneOf of;
    if (!Dw_OneOf(e->df, core, &of))
        return b_false;
    u64 size = Dw_Size(e->df, core);
    path = e->alone ? without_own(path) : path;
    u64 which = emit_in(e, off + of.at, of.at_size) ? GetLE(Rt_PageAt(e->pg, off + of.at), of.at_size) : ~0ull;
    if (which >= of.first && which - of.first < of.count) {
        i64 type = of.type[which - of.first], is = Dw_Strip(e->df, type);
        b32 members =
            is >= 0 && (e->df->dies[is].tag == T_struct || e->df->dies[is].tag == T_class) && !Cpp_IsWhole(e->df, is);
        Dw_EmitType(e, type, off + of.off, members && Str8Match(path, Str8Lit("value")) ? Str8(0, 0) : path, depth + 1);
        return b_true;
    }
    if (emit_skips(e, off, size))
        return b_true;
    String8 const none = Str8Lit("none");
    if (e->typed)
        emit_part(e, Value_Other, off, (u32)size, path, none, Dw_Name(e->arena, e->df, core));
    Dw_EmitAdd(e, off, (u32)size, Str8F(e->arena, "%.*s: %.*s", Str8Expand(path), Str8Expand(none)));
    return b_true;
}

/* how many members a union has that take room, if they are several: which of them is there nobody says */
internal u32 one_of_members(DwFile *df, i64 core) {
    u32 count = 0;
    for (u32 k = (u32)core + 1; k < df->count && df->dies[k].depth > df->dies[core].depth; k++)
        count += df->dies[k].tag == T_member && df->dies[k].depth == df->dies[core].depth + 1 && df->dies[k].type &&
                 Dw_Size(df, Dw_At(df, df->dies[k].type)) > 0;
    return count > 1 ? count : 0;
}

void Dw_EmitType(Emit *e, i64 t, u64 off, String8 path, u32 depth) {
    DwFile *df = e->df;
    i64 core = Dw_Strip(df, t);
    u64 size = Dw_Size(df, t);
    if (emit_done(e) || core < 0 || depth > 12 || off >= e->pg->to || (size && off + size <= e->pg->from))
        return;
    Die *d = &df->dies[core];
    switch (d->tag) {
    case T_struct:
    case T_class:
    case T_union:
        if (d->tag == T_struct &&
            (d->rust ? emit_variant(e, t, core, off, path, depth) || emit_whole(e, t, core, off, path, depth)
                     : emit_go(e, core, off, path)))
            break;
        i64 room_for = Dw_RoomFor(df, core);
        if (room_for >= 0 && emit_room(e, room_for, off, path, depth))
            break;
        if (emit_one_of(e, core, off, path, depth))
            break;
        u32 variants = d->tag == T_union && (!e->typed || e->alone) ? Dw_VariantsOf(df, core, 0, 0) : 0;
        if (!variants && e->typed && e->alone && !d->c && d->tag == T_union)
            variants = one_of_members(df, core);
        if (variants) { /* (its first is all that would be shown, whatever is there) */
            if (emit_skips(e, off, size))
                break;
            String8 said = Str8F(e->arena, "one of %u, not read", variants);
            if (e->typed)
                emit_part(e, Value_Other, off, (u32)size, path, said, Str8Lit("std::variant"));
            Dw_EmitAdd(e, off, (u32)size, Str8F(e->arena, "%.*s: %.*s", Str8Expand(path), Str8Expand(said)));
            break;
        }
        if (!d->c && !d->rust && d->tag != T_union && emit_whole(e, t, core, off, path, depth))
            break;
        b32 opened = emit_open(e, path, Dw_Name(e->arena, df, t), off, size), other = e->other;
        u32 union_members = 0;
        u64 counts = 0;
        b32 dropped = e->typed && e->alone && d->rust && emit_in(e, off, size) &&
                      Rust_IsDropped(df, core, Rt_PageAt(e->pg, off), size, &counts);
        for (u32 k = (u32)core + 1; k < df->count && df->dies[k].depth > d->depth; k++) {
            Die *m = &df->dies[k];
            if ((m->tag != T_member && m->tag != T_inheritance) || m->depth != d->depth + 1 || !m->type)
                continue;
            if (depth == 0)
                e->decl_line = m->decl_line;
            if (m->value == -2 && e->typed && !emit_skips(e, off, 0))
                emit_part(e, Value_Other, off, 0, Str8F(e->arena, "%.*s.%.*s", Str8Expand(path), Str8Expand(m->name)),
                          Str8Lit("(bit field)"), Dw_Name(e->arena, df, Dw_At(df, m->type)));
            i64 place = d->tag == T_union && m->value == -1 && !m->decl
                            ? 0
                            : m->value; /* (GCC says none of a union's; a declared one is C++'s static) */
            if (place < 0)
                continue; /* a bit field, or a static member */
            if (m->tag == T_inheritance) {
                /* a base class: its members as this one's */
                Dw_EmitType(e, Dw_At(df, m->type), off + (u64)place, path, depth + 1);
                continue;
            }
            String8 name = m->name.size ? m->name : Str8Lit("(anonymous)");
            if (d->rust && Str8HasPrefix(name, Str8Lit("__")) && name.size > 2 && name.str[2] >= '0' &&
                name.str[2] <= '9')
                name = Str8Skip(name, 2); /* (a tuple's: `x.0` in Rust) */
            e->other = other || (d->tag == T_union && union_members++ > 0);
            i64 of_member = Libcxx_MemberType(df, core, m);
            String8 its_path = Str8F(e->arena, "%.*s.%.*s", Str8Expand(path), Str8Expand(name));
            if (dropped && (u64)place >= counts) {
                u64 its = Dw_Size(df, Dw_At(df, m->type));
                if (its && !emit_skips(e, off + (u64)place, its))
                    emit_part(e, Value_Other, off + (u64)place, (u32)its, its_path, Str8Lit("dropped"),
                              Dw_Name(e->arena, df, Dw_At(df, m->type)))
                        ->said = b_true;
                continue;
            }
            if (of_member >= 0) {
                emit_room(e, of_member, off + (u64)place, its_path, depth);
                continue;
            }
            Dw_EmitType(e, Dw_At(df, m->type), off + (u64)place, its_path, depth + 1);
            if (d->tag == T_union && !e->typed)
                break; /* its first member only: which one it holds is not known */
        }
        e->other = other;
        if (opened)
            emit_close(e, d->tag == T_union ? Str8Lit("one of these") : library_said(e, core, off, size));
        break;
    case T_array: {
        i64 el = d->type ? Dw_At(df, d->type) : -1;
        i64 ec = el >= 0 ? Dw_Strip(df, el) : -1;
        u64 es = el >= 0 ? Dw_Size(df, el) : 0, n = Dw_Count(df, core);
        if (!es || !n)
            break;
        /* its dimensions: `char names[3][6]` is three texts, and not one of 18 letters */
        u64 dims[8];
        u32 dim_count = 0;
        for (u32 k = (u32)core + 1; k < df->count && df->dies[k].depth > d->depth && dim_count < 8; k++)
            if (df->dies[k].tag == T_subrange && df->dies[k].depth == d->depth + 1)
                dims[dim_count++] = (u64)df->dies[k].value;
        b32 letters = ec >= 0 && df->dies[ec].tag == T_base && es == 1 &&
                      (df->dies[ec].encoding == 0x06 || df->dies[ec].encoding == 0x08);
        b32 grouped = (!letters || dim_count > 1) && emit_open(e, path, Dw_Name(e->arena, df, t), off, size);
        String8 count_said = grouped ? Str8F(e->arena, "%llu of them", (unsigned long long)n) : Str8(0, 0);
        if (letters) {
            u64 each = dims[dim_count - 1];
            if (grouped)
                count_said = Str8F(e->arena, "%llu of them", (unsigned long long)(n / each));
            if (e->ranges && n / each > RANGE) {
                LongArray it = {
                    el,   each,          off,     path,  Str8F(e->arena, "char[%llu]", (unsigned long long)each),
                    dims, dim_count - 1, b_false, b_true
                };
                emit_ranges(e, &it, 0, n / each, n / each <= RANGE_ALL, depth);
                if (grouped)
                    emit_close(e, count_said);
                break;
            }
            u64 first = off < e->pg->from ? (e->pg->from - off) / each : 0;
            for (u64 i = first; i < n / each && off + i * each < e->pg->to && !emit_done(e); i++) {
                emit_text(e, off + i * each, each, index_path(e->arena, path, dims, dim_count - 1, i));
            }
            if (grouped)
                emit_close(e, count_said);
            break;
        }
        if (e->ranges && n > RANGE) {
            u32 tag = ec >= 0 ? df->dies[ec].tag : 0;
            LongArray it = { el, es, off, path, Dw_Name(e->arena, df, el), dims, dim_count, b_false, b_false };
            it.records = tag == T_struct || tag == T_class || tag == T_union || tag == T_array;
            emit_ranges(e, &it, 0, n, n <= RANGE_ALL && !it.records, depth);
            if (grouped)
                emit_close(e, count_said);
            break;
        }
        u64 first = off < e->pg->from ? (e->pg->from - off) / es : 0;
        for (u64 i = first; i < n && off + i * es < e->pg->to && i < first + 4096 && !emit_done(e); i++)
            Dw_EmitType(e, el, off + i * es, index_path(e->arena, path, dims, dim_count, i), depth + 1);
        if (grouped)
            emit_close(e, count_said);
        break;
    }
    case T_pointer:
    case T_reference:
    case T_rvalue_ref:
        if (emit_in(e, off, 8) && !emit_skips(e, off, 8)) {
            String8 type = Dw_Name(e->arena, df, t);
            if (e->typed) {
                u64 to = GetLE(Rt_PageAt(e->pg, off), 8);
                TypedField *part = emit_part(e, Value_Pointer, off, 8, path, Str8(0, 0), type);
                part->one = e->alone && !d->c && !d->rust;
                if (d->type && e->chunk_count && (d->rust || part->one)) {
                    ShortIn in = short_in(e);
                    part->leads = to ? Short_Leads(&in, Dw_At(df, d->type), to, 0) : Str8Lit("null");
                    part->said = b_true;
                } else if (to && d->type && e->chunk_count) {
                    part->leads = pointer_leads(e, Dw_At(df, d->type), to);
                }
            }
            Dw_EmitAdd(e, off, 8,
                       Str8Match(type, path) ? Str8F(e->arena, "%.*s ->", Str8Expand(path))
                                             : Str8F(e->arena, "%.*s (%.*s) ->", Str8Expand(path), Str8Expand(type)));
        }
        break;
    case T_enum: {
        if (!emit_in(e, off, size) || !size || size > 8 || emit_skips(e, off, size))
            break;
        i64 v = (i64)GetLE(Rt_PageAt(e->pg, off), (u32)size);
        String8 named = enumerator(df, core, (u64)v, size);
        if (e->typed) {
            TypedField *part =
                emit_part(e, Value_Enum, off, (u32)size, path,
                          named.size ? named : Str8F(e->arena, "%lld", (long long)v), Dw_Name(e->arena, df, t));
            part->names = enum_names(e->arena, df, core);
        }
        Dw_EmitAdd(e, off, (u32)size,
                   named.size ? Str8F(e->arena, "%.*s = %.*s (%lld)", Str8Expand(path), Str8Expand(named), (long long)v)
                              : Str8F(e->arena, "%.*s = %lld", Str8Expand(path), (long long)v));
        break;
    }
    case T_base:
        if (size > 8 && e->typed && emit_in(e, off, size) && !emit_skips(e, off, size))
            emit_part(e, Value_Other, off, (u32)size, path,
                      Str8F(e->arena, "not read: %llu bytes wide", (unsigned long long)size), Dw_Name(e->arena, df, t));
        if (!size || size > 8 || !emit_in(e, off, size) || emit_skips(e, off, size))
            break;
        if (e->typed && e->alone && d->rust && d->encoding == 0x10) {
            ShortIn in = short_in(e);
            Short s;
            (void)Dw_Short(&in, t, Rt_PageAt(e->pg, off), size, 0, &s);
            emit_part(e, Value_Other, off, (u32)size, path, s.says, Dw_Name(e->arena, df, t));
        } else if (e->typed) {
            emit_base_part(e, d, off, size, path, Dw_Name(e->arena, df, t));
        }
        Dw_EmitAdd(e, off, (u32)size,
                   Str8F(e->arena, "%.*s = %.*s", Str8Expand(path),
                         Str8Expand(Dw_BaseSaid(e->arena, d, Rt_PageAt(e->pg, off)))));
        break;
    }
}
