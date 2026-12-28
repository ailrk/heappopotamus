/*
 * Values of Rust's own types in one line, as one writes them in Rust: an enum as the variant it is, `Some("nick-4")`; a text, a
 * list, a map by their first items; what only wraps another as that. Rust's library changes its fields between versions: they
 * are looked for by name and kind, and what isn't found is left to be told by its members.
 */

#include "heap_dwarf.h"

/* a struct's member by name, or (name 0) the first that has a size: its type, and *off more by where it is; -1: none */
internal i64 member(DwFile *df, i64 t, char const *name, u64 *off) {
    i64 core = t >= 0 ? Dw_Strip(df, t) : -1;
    for (u32 k = (u32)core + 1; core >= 0 && k < df->count && df->dies[k].depth > df->dies[core].depth; k++) {
        Die const *m = &df->dies[k];
        if (m->tag != T_member || m->depth != df->dies[core].depth + 1 || !m->type || m->value < 0)
            continue;
        i64 is = Dw_At(df, m->type);
        if (name ? !Str8Match(m->name, Str8C(name)) : !Dw_Size(df, is))
            continue;
        *off += (u64)m->value;
        return is;
    }
    return -1;
}

/* how many members with a size it has */
internal u32 member_count(DwFile *df, i64 core) {
    u32 count = 0;
    for (u32 k = (u32)core + 1; k < df->count && df->dies[k].depth > df->dies[core].depth; k++)
        count += df->dies[k].tag == T_member && df->dies[k].depth == df->dies[core].depth + 1 && df->dies[k].type &&
                 Dw_Size(df, Dw_At(df, df->dies[k].type)) > 0;
    return count;
}

/* in a struct, or in one in it: the first pointer (name 0), or the first struct whose name begins so. Its entry; -1: none */
internal i64 inner(DwFile *df, i64 t, char const *name, u64 *off, u32 deep) {
    i64 core = t >= 0 ? Dw_Strip(df, t) : -1;
    if (core < 0 || deep > 8)
        return -1;
    Die const *d = &df->dies[core];
    if (name ? d->tag == T_struct && Str8HasPrefix(d->name, Str8C(name)) : d->tag == T_pointer)
        return core;
    for (u32 k = (u32)core + 1; d->tag == T_struct && k < df->count && df->dies[k].depth > d->depth; k++) {
        Die const *m = &df->dies[k];
        if (m->tag != T_member || m->depth != d->depth + 1 || !m->type || m->value < 0)
            continue;
        u64 at = *off + (u64)m->value;
        i64 found = inner(df, Dw_At(df, m->type), name, &at, deep + 1);
        if (found >= 0) {
            *off = at;
            return found;
        }
    }
    return -1;
}

/* a member of that name, in it or in what is in it */
internal i64 named(DwFile *df, i64 t, char const *name, u64 *off, u32 deep) {
    u64 at = *off;
    i64 found = member(df, t, name, &at);
    if (found < 0 && deep < 4) {
        at = *off;
        i64 in = member(df, t, 0, &at);
        found = in >= 0 ? named(df, in, name, &at, deep + 1) : -1;
    }
    if (found >= 0)
        *off = at;
    return found;
}

b32 Rust_CapAt(DwFile *df, i64 core, u64 *off) {
    *off = 0;
    i64 raw = member(df, core, "buf", off), cap = raw >= 0 ? named(df, raw, "cap", off, 0) : -1;
    return cap >= 0 && Dw_Size(df, cap) == 8;
}

/* a number of 8 bytes that a member is, itself or wrapped */
internal b32 number(DwFile *df, i64 t, char const *name, u8 const *b, u64 size, u64 *out) {
    u64 off = 0;
    i64 is = member(df, t, name, &off);
    if (is < 0 || Dw_Size(df, is) != 8 || off + 8 > size)
        return b_false;
    *out = GetLE(b + off, 8);
    return b_true;
}

b32 Rust_IsDropped(DwFile *df, i64 core, u8 const *b, u64 size, u64 *off) {
    u64 strong, weak;
    *off = 16;
    return df->dies[core].rust && df->dies[core].tag == T_struct && number(df, core, "strong", b, size, &strong) &&
           number(df, core, "weak", b, size, &weak) && !strong && Rust_IsLibrary(df, core);
}

i64 Rust_VariantOf(DwFile *df, i64 core, u8 const *b, u64 size, u64 *off, u32 *len) {
    Die const *d = &df->dies[core];
    i64 part = -1;
    *off = *len = 0;
    for (u32 k = (u32)core + 1; k < df->count && df->dies[k].depth > d->depth && part < 0; k++)
        if (df->dies[k].tag == T_variant_part && df->dies[k].depth == d->depth + 1)
            part = k;
    if (part < 0)
        return Rust_NoEnum;
    i64 which = df->dies[part].origin ? Dw_At(df, df->dies[part].origin) : -1;
    u64 value = 0, bits = ~0ull;
    if (which >= 0) {
        i64 place = df->dies[which].value;
        u64 wide = df->dies[which].type ? Dw_Size(df, Dw_At(df, df->dies[which].type)) : 0;
        if (place < 0 || !wide || wide > 8 || (u64)place + wide > size)
            return Rust_NotSaid;
        bits = wide < 8 ? (1ull << (wide * 8)) - 1 : ~0ull;
        value = GetLE(b + place, (u32)wide);
        *off = (u64)place;
        *len = (u32)wide;
    }
    /* the one of that number; else the one that has none, if it is one */
    i64 other = -1;
    u32 others = 0;
    for (u32 k = (u32)part + 1; k + 1 < df->count && df->dies[k].depth > df->dies[part].depth; k++) {
        Die const *v = &df->dies[k];
        if (v->tag != T_variant || v->depth != df->dies[part].depth + 1 || df->dies[k + 1].tag != T_member ||
            df->dies[k + 1].depth != v->depth + 1)
            continue;
        if (v->decl && which >= 0 && ((Dw_VariantValue(df, which, k) ^ value) & bits) == 0)
            return k + 1;
        if (!v->decl) {
            other = k + 1;
            others++;
        }
    }
    return others == 1 ? other : Rust_NotSaid;
}

b32 Rust_IsTuple(DwFile *df, i64 t, u32 *count) {
    i64 core = Dw_Strip(df, t);
    u64 off = 0;
    *count = core >= 0 ? member_count(df, core) : 0;
    return core >= 0 && member(df, core, "__0", &off) >= 0;
}

/* a text of so many bytes; empty: it can't be had */
internal String8 text(ShortIn const *in, u64 at, u64 len, b32 anywhere, u32 deep, u64 *full) {
    u64 want = Min(len, (u64)(deep ? SHORT_TEXT_IN : SHORT_TEXT));
    u8 *bytes = len ? Short_Read(in, at, len, want) : 0;
    if (!bytes && len && anywhere) /* (one that is written in the program lies in its file) */
        bytes = Rt_ReadBytes(in->p, in->arena, at, (u32)want);
    if (len && !bytes)
        return Str8(0, 0);
    while (want < len && want && (bytes[want - 1] & 0xc0) == 0x80)
        want--;
    if (want < len && want && bytes[want - 1] >= 0xc0)
        want--; /* (its last letter may be cut through) */
    *full = want < len ? len : 0;
    return Str8F(in->arena, "\"%.*s\"%s", Str8Expand(Dw_TextShown(in->arena, bytes, want)),
                 want < len && deep ? "..." : "");
}

/* a table's first items: `{"a": 1, ...}`. A mark for each place says whether it is filled, and the items lie before the marks,
 * the first next to them */
internal b32 map(ShortIn const *in, i64 table, u8 const *b, u64 size, u32 deep, Short *out) {
    enum {
        MARKS = 1024
    };
    DwFile *df = in->df;
    u64 at = 0, ctrl = 0, items, mask;
    i64 inside = member(df, table, "table", &at), item = Dw_TypeFor(df, table, Str8Lit("T"));
    i64 marks = inside >= 0 ? member(df, inside, "ctrl", &ctrl) : -1;
    if (marks < 0 || item < 0 || at + ctrl + 8 > size || !number(df, inside, "items", b + at, size - at, &items) ||
        !number(df, inside, "bucket_mask", b + at, size - at, &mask))
        return b_false;
    out->ptr = (i64)(at + ctrl);
    u64 to = GetLE(b + at + ctrl, 8), each = Dw_Size(df, item);
    if (!items) {
        out->says = Str8Lit("{}");
        return b_true;
    }
    i64 key = Dw_Strip(df, item);
    u64 key_at = 0, value_at = 0;
    i64 key_is = key >= 0 ? member(df, key, "__0", &key_at) : -1,
        value_is = key >= 0 ? member(df, key, "__1", &value_at) : -1;
    if (!each || each > SHORT_READ || key_is < 0 || items > mask + 1 || mask >= 1ull << 40)
        return b_false;
    u8 *filled = Short_Read(in, to, Min(mask + 1, (u64)MARKS), Min(mask + 1, (u64)MARKS));
    String8 says = Str8Lit("{");
    u32 said = 0;
    b32 pairs = value_is >= 0 && Dw_Size(df, value_is) > 0;
    for (u64 i = 0; filled && i <= mask && i < MARKS && said < SHORT_ITEMS && said < items; i++) {
        if (filled[i] & 0x80)
            continue;
        u8 *pair = Short_Read(in, to - (i + 1) * each, each, each);
        if (!pair)
            return b_false;
        says = Str8F(in->arena, "%.*s%s%.*s", Str8Expand(says), said++ ? ", " : "",
                     Str8Expand(Short_Item(in, key_is, pair + key_at, Dw_Size(df, key_is), deep)));
        if (pairs)
            says = Str8F(in->arena, "%.*s: %.*s", Str8Expand(says),
                         Str8Expand(Short_Item(in, value_is, pair + value_at, Dw_Size(df, value_is), deep)));
    }
    if (!filled)
        return b_false;
    out->says = Str8F(in->arena, "%.*s%s}", Str8Expand(says), said < items ? said ? ", ..." : "..." : "");
    out->full = said < items ? items : 0;
    return b_true;
}

/* A BTreeMap's first items: its lowest leaf on the left. Each node begins as a leaf, and one that isn't has those below it behind
 * that, the first one first */
internal String8 tree_first(ShortIn const *in, i64 tree, u8 const *b, u64 size, u64 len, u32 deep) {
    enum {
        LEVELS = 24
    };
    DwFile *df = in->df;
    String8 const unread = Str8Lit("{...}");
    u64 at = 0, which, height;
    u32 which_len;
    i64 root = member(df, tree, "root", &at), key = Dw_TypeFor(df, tree, Str8Lit("K")),
        value = Dw_TypeFor(df, tree, Str8Lit("V"));
    u64 room = root >= 0 ? Dw_Size(df, root) : 0;
    if (!room || key < 0 || at + room > size)
        return unread;
    i64 some = Rust_VariantOf(df, Dw_Strip(df, root), b + at, room, &which, &which_len);
    if (some < 0 || !df->dies[some].type || df->dies[some].value < 0)
        return unread;
    at += (u64)df->dies[some].value;
    i64 node = member(df, Dw_At(df, df->dies[some].type), "__0", &at);
    if (node < 0 || at + Dw_Size(df, node) > size || !number(df, node, "height", b + at, size - at, &height) ||
        height > LEVELS)
        return unread;
    i64 pointer = inner(df, node, 0, &at, 0);
    i64 leaf = pointer >= 0 && df->dies[pointer].type ? Dw_At(df, df->dies[pointer].type) : -1;
    u64 each = leaf >= 0 ? Dw_Size(df, leaf) : 0, keys = 0, values = 0, count = 0;
    if (!each || each > SHORT_READ || at + 8 > size || member(df, leaf, "keys", &keys) < 0 ||
        member(df, leaf, "vals", &values) < 0)
        return unread;
    i64 filled = member(df, leaf, "len", &count);
    if (filled < 0 || Dw_Size(df, filled) != 2)
        return unread;
    u64 to = GetLE(b + at, 8), below = (each + 7) & ~7ull;
    for (; height; height--) {
        u8 *down = Short_Read(in, to + below, 8, 8);
        if (!down)
            return unread;
        to = GetLE(down, 8);
    }
    u8 *bytes = Short_Read(in, to, each, each);
    u64 has = bytes ? GetLE(bytes + count, 2) : 0, key_size = Dw_Size(df, key),
        value_size = value >= 0 ? Dw_Size(df, value) : 0;
    if (!has || has > 11 || keys + has * key_size > each || values + has * value_size > each)
        return unread;
    String8 says = Str8Lit("{");
    u64 shown = Min(has, (u64)SHORT_ITEMS);
    for (u64 i = 0; i < shown; i++) {
        says = Str8F(in->arena, "%.*s%s%.*s", Str8Expand(says), i ? ", " : "",
                     Str8Expand(Short_Item(in, key, bytes + keys + i * key_size, key_size, deep)));
        if (value_size)
            says = Str8F(in->arena, "%.*s: %.*s", Str8Expand(says),
                         Str8Expand(Short_Item(in, value, bytes + values + i * value_size, value_size, deep)));
    }
    return Str8F(in->arena, "%.*s%s}", Str8Expand(says), len > shown ? ", ..." : "");
}

/* Vec, VecDeque, and what is made of them */
internal b32 list(ShortIn const *in, i64 core, u8 const *b, u64 size, u32 deep, Short *out) {
    DwFile *df = in->df;
    u64 buf = 0, len, first = 0;
    i64 raw = member(df, core, "buf", &buf), item = Dw_TypeFor(df, core, Str8Lit("T"));
    u64 const raw_at = buf;
    if (raw < 0 || item < 0 || !number(df, core, "len", b, size, &len) || inner(df, raw, 0, &buf, 0) < 0 ||
        buf + 8 > size)
        return b_false;
    u64 at = 0;
    if (member(df, core, "head", &at) >= 0 && !number(df, core, "head", b, size, &first))
        return b_false;
    out->ptr = (i64)buf;
    u64 items = GetLE(b + buf, 8), each = Dw_Size(df, item), room = 0, cap_at = 0;
    i64 cap = len ? named(df, raw, "cap", &cap_at, 0) : -1;
    if (cap >= 0 && Dw_Size(df, cap) == 8 && raw_at + cap_at + 8 <= size)
        room = GetLE(b + raw_at + cap_at, 8);
    if (each && room && first < room && len <= room && len > room - first) {
        /* a queue that goes round its end: the first ones are at the end of the room, the others at its beginning */
        String8 says = Str8Lit("[");
        for (u64 i = 0; i < Min(len, (u64)SHORT_ITEMS); i++) {
            u8 *one = each <= SHORT_READ ? Short_Read(in, items + (first + i) % room * each, each, each) : 0;
            says = Str8F(in->arena, "%.*s%s%.*s", Str8Expand(says), i ? ", " : "",
                         Str8Expand(one ? Short_Item(in, item, one, each, deep) : Str8Lit("not read")));
        }
        out->says = Str8F(in->arena, "%.*s%s]", Str8Expand(says), len > SHORT_ITEMS ? ", ..." : "");
    } else {
        out->says = Short_List(in, item, items + first * each, len, deep);
    }
    if (!out->says.size)
        out->says = Str8F(in->arena, "%llu of them", (unsigned long long)len);
    out->full = len > SHORT_ITEMS ? len : 0;
    return b_true;
}

/* a list that is being used up: those that are left */
internal b32 left_of(ShortIn const *in, i64 core, u8 const *b, u64 size, u32 deep, Short *out) {
    DwFile *df = in->df;
    u64 at = 0, end;
    i64 item = Dw_TypeFor(df, core, Str8Lit("T")), first = member(df, core, "ptr", &at);
    u64 each = item >= 0 ? Dw_Size(df, item) : 0;
    if (!each || first < 0 || inner(df, first, 0, &at, 0) < 0 || at + 8 > size ||
        member(df, core, "buf", &(u64){ 0 }) < 0 || !number(df, core, "end", b, size, &end))
        return b_false;
    u64 from = GetLE(b + at, 8), len = end >= from ? (end - from) / each : 0;
    if (end < from || (end - from) % each)
        return b_false;
    out->ptr = (i64)at;
    out->says = Short_List(in, item, from, len, deep);
    if (!out->says.size)
        out->says = Str8F(in->arena, "%llu of them", (unsigned long long)len);
    out->full = len > SHORT_ITEMS ? len : 0;
    return b_true;
}

/* The type behind a pointer to a trait: whose the vtable is that stands beside it, which the debug info says of each. -1: not
 * known */
internal i64 behind(ShortIn const *in, u64 vtable) {
    DwFile *df = in->df;
    String8 path;
    u64 vaddr;
    if (!in->maps || !Proc_FileAddress(in->p, *in->maps, vtable, &path, &vaddr) || !Str8Match(path, df->path))
        return -1;
    for (u32 i = 0; i < df->global_count; i++) {
        Die const *v = &df->dies[df->globals[i]];
        if (v->addr != vaddr || !v->rust || !v->type)
            continue;
        i64 table = Dw_At(df, v->type);
        if (table >= 0 && df->dies[table].tag == T_struct && df->dies[table].origin)
            return Dw_At(df, df->dies[table].origin);
    }
    return -1;
}

/* `Box<dyn T>`, `&dyn T`, and Rc's, Arc's and Weak's, where it lies behind the counts, as its alignment has it */
internal b32 trait_object(ShortIn const *in, i64 t, u8 const *b, u64 size, u32 deep, Short *out) {
    DwFile *df = in->df;
    u64 at = 0, table_at = 0, table, align = 0;
    i64 to = member(df, t, "pointer", &at);
    if (to < 0 || Dw_Size(df, to) != 8 || member(df, t, "vtable", &table_at) < 0 || Max(at, table_at) + 8 > size)
        return b_false;
    table = GetLE(b + table_at, 8);
    i64 is = behind(in, table), leads = Dw_Strip(df, to);
    i64 counts = leads >= 0 && df->dies[leads].type ? Dw_At(df, df->dies[leads].type) : -1;
    b32 is_counted = member(df, counts, "strong", &(u64){ 0 }) >= 0 && member(df, counts, "weak", &(u64){ 0 }) >= 0;
    if (is < 0) {
        /* (a constant's isn't described: then the trait is all that is known) */
        i64 pointer = Dw_Strip(df, to);
        String8 trait = pointer >= 0 && df->dies[pointer].type
                            ? Dw_Name(in->arena, df, Dw_At(df, df->dies[pointer].type))
                            : Str8(0, 0);
        out->ptr = (i64)at;
        out->says = Short_Cut(in->arena, trait, SHORT_NAME);
        return trait.size > 0;
    }
    u8 *said =
        is_counted ? Rt_ReadBytes(in->p, in->arena, table + 16, 8) : 0; /* (how to drop it, its size, its alignment) */
    if (said)
        align = GetLE(said, 8);
    if (is_counted && (!align || align > 4096 || align & (align - 1)))
        return b_false;
    out->ptr = (i64)at;
    u64 addr = GetLE(b + at, 8);
    u8 *strong = is_counted ? Short_Read(in, addr, 8, 8) : 0;
    if (is_counted && (!strong || !GetLE(strong, 8))) {
        /* (a Weak's: nobody has it any more, and it is gone; its type is what is left) */
        out->says = Short_Cut(in->arena, Dw_Name(in->arena, df, is), SHORT_NAME);
        return b_true;
    }
    out->says = Short_Leads(in, is, addr + (is_counted ? Max(align, 16ull) : 0), deep);
    /* (its type, too: the trait alone doesn't say it. A closure's is only `{closure_env#0}`) */
    String8 name = Dw_Name(in->arena, df, is);
    if (out->says.size && out->says.str[0] == '{' && name.size && name.str[0] != '{')
        out->says =
            Str8F(in->arena, "%.*s %.*s", Str8Expand(Short_Cut(in->arena, name, SHORT_NAME)), Str8Expand(out->says));
    return b_true;
}

/* a pointer with how many there are: `&str`, `Box<[T]>`. And what counts who has it, Rc and Arc: what is behind the counts */
internal b32 wide(ShortIn const *in, i64 core, u8 const *b, u64 size, u32 deep, Short *out) {
    DwFile *df = in->df;
    u64 at = 0, len;
    i64 to = member(df, core, "data_ptr", &at);
    if (to < 0 || at + 8 > size || !number(df, core, "length", b, size, &len))
        return b_false;
    i64 pointer = Dw_Strip(df, to),
        item = pointer >= 0 && df->dies[pointer].type ? Dw_At(df, df->dies[pointer].type) : -1;
    if (item < 0)
        return b_false;
    u64 addr = GetLE(b + at, 8);
    String8 name = df->dies[core].name;
    b32 letters = Str8Match(name, Str8Lit("&str")) || Str8Match(name, Str8Lit("&mut str")) ||
                  Str8HasPrefix(name, Str8Lit("alloc::boxed::Box<str")) || Str8HasPrefix(name, Str8Lit("Box<str"));
    b32 list = Str8HasPrefix(name, Str8Lit("&[")) || Str8HasPrefix(name, Str8Lit("&mut [")) ||
               Str8HasPrefix(name, Str8Lit("alloc::boxed::Box<[")) || Str8HasPrefix(name, Str8Lit("Box<["));
    if (!letters && !list)
        return b_false;
    out->ptr = (i64)at;
    if (letters)
        out->says = text(in, addr, len, b_true, deep, &out->full);
    else
        out->says = Short_List(in, item, addr, len, deep);
    u64 each = Dw_Size(df, item), first = Min(len, (u64)SHORT_ITEMS);
    if (list && !out->says.size && name.str[0] == '&' && each && each <= SHORT_READ / SHORT_ITEMS) {
        /* (one that is written in the program lies in its file) */
        u8 *bytes = Rt_ReadBytes(in->p, in->arena, addr, (u32)(first * each));
        String8 says = Str8Lit("[");
        for (u64 i = 0; bytes && i < first; i++)
            says = Str8F(in->arena, "%.*s%s%.*s", Str8Expand(says), i ? ", " : "",
                         Str8Expand(Short_Item(in, item, bytes + i * each, each, deep)));
        if (bytes)
            out->says = Str8F(in->arena, "%.*s%s]", Str8Expand(says), len > first ? ", ..." : "");
    }
    if (!out->says.size)
        out->says = Str8F(in->arena, "%llu of them", (unsigned long long)len);
    if (list)
        out->full = len > SHORT_ITEMS ? len : 0;
    return b_true;
}

/* Rc<T>, Arc<T>: T, behind the counts of who has it */
internal b32 shared(ShortIn const *in, i64 core, u8 const *b, u64 size, u32 deep, Short *out) {
    DwFile *df = in->df;
    u64 at = 0, behind = 0, len;
    i64 wide_one = member(df, core, "ptr", &at);
    wide_one = wide_one >= 0 ? member(df, wide_one, "pointer", &at) : -1;
    u64 thin = at;
    i64 is = inner(df, core, 0, &(u64){ 0 }, 0);
    if (wide_one < 0 || is < 0 || !df->dies[is].type || thin + 8 > size)
        return b_false;
    i64 counted = Dw_At(df, df->dies[is].type);
    i64 its = member(df, counted, "data", &behind);
    if (its < 0)
        its = member(df, counted, "value", &behind);
    out->ptr = (i64)thin;
    u64 to = GetLE(b + thin, 8);
    if (number(df, wide_one, "length", b + thin, size - thin, &len)) {
        if (Str8FindSubstr(df->dies[core].name, Str8Lit("<str")) == STR8_NOT_FOUND || its < 0)
            return b_false;
        out->says = text(in, to + behind, len, b_false, deep, &out->full);
        return out->says.size > 0;
    }
    if (trait_object(in, wide_one, b + thin, size - thin, deep, out)) {
        out->ptr += (i64)thin;
        return b_true;
    }
    if (its < 0 || member(df, wide_one, "vtable", &(u64){ 0 }) >= 0)
        return b_false;
    out->says = Short_Leads(in, its, to + behind, deep);
    return b_true;
}

internal b32 enum_said(ShortIn const *in, i64 core, u8 const *b, u64 size, u32 deep, Short *out, b32 *is_enum) {
    DwFile *df = in->df;
    u64 off;
    u32 len, count;
    i64 v = Rust_VariantOf(df, core, b, size, &off, &len);
    *is_enum = v != Rust_NoEnum;
    if (v == Rust_NoEnum)
        return b_false;
    if (v < 0) {
        out->says = Str8Lit("not read");
        return b_true;
    }
    Die const *m = &df->dies[v];
    i64 its = m->type ? Dw_Strip(df, Dw_At(df, m->type)) : -1;
    u64 at = (u64)Max(m->value, (i64)0);
    b32 tuple = its >= 0 && Rust_IsTuple(df, its, &count);
    String8 in_it = its >= 0 && at <= size ? Short_Members(in, its, b + at, size - at, deep, &count) : Str8(0, 0);
    out->says = !in_it.size
                    ? m->name
                    : Str8F(in->arena, tuple ? "%.*s(%.*s)" : "%.*s {%.*s}", Str8Expand(m->name), Str8Expand(in_it));
    return b_true;
}

/* the library's types that are told by their names */
static char const *const texts[] = { "String", "PathBuf", "OsString" };
static char const *const lists[] = { "Vec<", "VecDeque<" };
static char const *const maps[] = { "HashMap<", "HashSet<" };
static char const *const trees[] = { "BTreeMap<", "BTreeSet<" };
static char const *const counted[] = { "Rc<", "Arc<" };

internal b32 one_of(String8 name, char const *const *these, u32 count) {
    for (u32 i = 0; i < count; i++) {
        String8 is = Str8C(these[i]);
        if (is.str[is.size - 1] == '<' ? Str8HasPrefix(name, is) : Str8Match(name, is))
            return b_true;
    }
    return b_false;
}
#define ONE_OF(name, these) one_of(name, these, ArrayCount(these))

i64 Rust_Around(DwFile *df, i64 core, u64 *off) {
    static struct {
        char const *name, *member;
    } const around[] = { { "RefCell<", "value" }, { "Mutex<", "data" }, { "RwLock<", "data" } };
    *off = 0;
    String8 name = df->dies[core].name;
    if (df->dies[core].tag != T_struct || !Rust_IsLibrary(df, core) || ONE_OF(name, texts) || ONE_OF(name, lists) ||
        ONE_OF(name, maps) || ONE_OF(name, trees) || ONE_OF(name, counted))
        return -1;
    for (u32 i = 0; i < ArrayCount(around); i++)
        if (Str8HasPrefix(name, Str8C(around[i].name)))
            return member(df, core, around[i].member, off);
    return member_count(df, core) == 1 ? member(df, core, 0, off) : -1;
}

b32 Rust_Short(ShortIn const *in, i64 core, u8 const *b, u64 size, u32 deep, Short *out) {
    DwFile *df = in->df;
    String8 name = df->dies[core].name;
    b32 is_enum;
    if (enum_said(in, core, b, size, deep, out, &is_enum) || is_enum)
        return b_true;
    if (wide(in, core, b, size, deep, out) ||
        (member(df, core, "vtable", &(u64){ 0 }) >= 0 && trait_object(in, core, b, size, deep, out)))
        return b_true;
    if (!Rust_IsLibrary(df, core))
        return b_false;
    u64 at = 0, len;
    if (Rust_IsDropped(df, core, b, size, &at)) {
        out->says = Str8Lit("dropped");
        return b_true;
    }
    at = 0;
    if (ONE_OF(name, texts)) {
        i64 vec = inner(df, core, "Vec<u8,", &at, 0);
        u64 to = at;
        if (vec < 0 || inner(df, vec, 0, &to, 0) < 0 || to + 8 > size ||
            !number(df, vec, "len", b + at, size - at, &len))
            return b_false;
        out->ptr = (i64)to;
        out->says = text(in, GetLE(b + to, 8), len, b_false, deep, &out->full);
        if (!out->says.size)
            out->says = Str8F(in->arena, "%llu bytes, not read", (unsigned long long)len);
        return b_true;
    }
    if (ONE_OF(name, lists))
        return list(in, core, b, size, deep, out);
    if (Str8HasPrefix(name, Str8Lit("IntoIter<")) && left_of(in, core, b, size, deep, out))
        return b_true;
    if (ONE_OF(name, maps)) {
        i64 table = inner(df, core, "RawTable<", &at, 0);
        Short its = { .ptr = -1 };
        if (table < 0 || at > size || !map(in, table, b + at, size - at, deep, &its))
            return b_false;
        *out = its;
        out->ptr += its.ptr >= 0 ? (i64)at : 0;
        return b_true;
    }
    if (ONE_OF(name, trees)) {
        i64 tree = inner(df, core, "BTreeMap<", &at, 0);
        if (tree < 0 || at > size || !number(df, tree, "length", b + at, size - at, &len))
            return b_false;
        out->says = len ? tree_first(in, tree, b + at, size - at, len, deep) : Str8Lit("{}");
        out->full = len > SHORT_ITEMS || Str8Match(out->says, Str8Lit("{...}")) ? len : 0;
        return b_true;
    }
    if (ONE_OF(name, counted))
        return shared(in, core, b, size, deep, out);
    i64 its = Rust_Around(df, core, &at);
    if (its < 0 || at + Dw_Size(df, its) > size)
        return b_false;
    Short held;
    if (!Dw_Short(in, its, b + at, size - at, deep, &held))
        return b_false;
    *out = held;
    out->ptr += held.ptr >= 0 ? (i64)at : 0;
    return b_true;
}
