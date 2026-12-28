/*
 * A value in one line, as its language writes it: `7`, `"rick"`, `{7, "cat 7", ...}`; a list by its first items, a pointer by
 * what it leads to, one step deep. Of a language's own library its file says it (Rust_Short); what is left is told by its
 * members.
 */

#include "heap_dwarf.h"

String8 Short_Cut(Arena *arena, String8 said, usize most) {
    if (said.size <= most)
        return said;
    usize to = most;
    while (to && (said.str[to] & 0xc0) == 0x80)
        to--; /* not through the middle of a letter */
    return Str8F(arena, "%.*s...", Str8Expand(Str8Prefix(said, to)));
}

u8 *Short_Read(ShortIn const *in, u64 at, u64 room, u64 len) {
    i64 chunk = Dw_ChunkHolding(in->chunks, in->chunk_count, at);
    if (chunk < 0 || !len || room > in->chunks[chunk].addr + in->chunks[chunk].size - at || len > room)
        return 0;
    return Rt_ReadBytes(in->p, in->arena, at, (u32)Min(len, (u64)SHORT_READ));
}

/* (a type where there is no value: what is known of it) */
internal String8 short_name(ShortIn const *in, i64 t) {
    i64 core = Dw_Strip(in->df, t);
    String8 name = Dw_Name(in->arena, in->df, t);
    if (core >= 0 && !in->df->dies[core].c && !in->df->dies[core].rust)
        name = Cpp_ShortName(in->arena, name);
    return name.size ? Short_Cut(in->arena, name, SHORT_NAME) : Str8Lit("...");
}

String8 Short_Item(ShortIn const *in, i64 t, u8 const *b, u64 len, u32 deep) {
    Short its;
    return Dw_Short(in, t, b, len, deep + 1, &its) ? its.says : short_name(in, t);
}

String8 Short_List(ShortIn const *in, i64 item, u64 at, u64 count, u32 deep) {
    if (!count)
        return Str8Lit("[]");
    u64 size = Dw_Size(in->df, item), want = Min(count, (u64)SHORT_ITEMS);
    u8 *bytes = size && size <= SHORT_READ / SHORT_ITEMS && count <= ~0ull / size
                    ? Short_Read(in, at, count * size, want * size)
                    : 0;
    if (!bytes)
        return Str8(0, 0);
    String8 says = Str8Lit("[");
    for (u64 i = 0; i < want; i++)
        says = Str8F(in->arena, "%.*s%s%.*s", Str8Expand(says), i ? ", " : "",
                     Str8Expand(Short_Item(in, item, bytes + i * size, size, deep)));
    return Str8F(in->arena, "%.*s%s]", Str8Expand(says), count > want ? ", ..." : "");
}

String8 Short_Leads(ShortIn const *in, i64 pointee, u64 to, u32 deep) {
    u64 size = Dw_Size(in->df, pointee);
    ShortIn there = *in;
    there.steps = in->steps + 1;
    u8 *bytes = !in->steps && size && size <= SHORT_READ ? Short_Read(in, to, size, size) : 0;
    return bytes ? Short_Item(&there, pointee, bytes, size, deep) : short_name(in, pointee);
}

String8 Short_Members(ShortIn const *in, i64 core, u8 const *b, u64 len, u32 deep, u32 *count) {
    DwFile *df = in->df;
    String8 says = Str8(0, 0);
    *count = 0;
    for (u32 k = (u32)core + 1; k < df->count && df->dies[k].depth > df->dies[core].depth; k++) {
        Die const *m = &df->dies[k];
        if ((m->tag != T_member && m->tag != T_inheritance) || m->depth != df->dies[core].depth + 1 || !m->type ||
            m->value < 0)
            continue;
        i64 t = Dw_At(df, m->type);
        u64 size = Dw_Size(df, t);
        if (!size || (u64)m->value + size > len)
            continue;                  /* (Rust's marks have no size, and nothing in them) */
        if (m->tag == T_inheritance) { /* (a base class' members are its own) */
            u32 more;
            String8 its =
                *count < SHORT_ITEMS ? Short_Members(in, Dw_Strip(df, t), b + m->value, size, deep, &more) : Str8(0, 0);
            if (its.size)
                says = Str8F(in->arena, "%.*s%s%.*s", Str8Expand(says), says.size ? ", " : "", Str8Expand(its));
            *count += its.size ? more : 0;
            continue;
        }
        if (Str8HasPrefix(m->name, Str8Lit("_vptr")))
            continue; /* (its class' functions) */
        if (++*count > SHORT_ITEMS)
            continue;
        says = Str8F(in->arena, "%.*s%s%.*s", Str8Expand(says), *count > 1 ? ", " : "",
                     Str8Expand(Short_Item(in, t, b + m->value, size, deep)));
    }
    return *count > SHORT_ITEMS ? Str8F(in->arena, "%.*s, ...", Str8Expand(says)) : says;
}

/* a letter by its number in UTF-8, into at most 4 bytes; how many. 0: it is none that is to be seen */
internal u32 utf8_put(u8 *utf, u32 c) {
    u32 n = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
    if (c < 32 || c == 127 || (c >= 0x80 && c < 0xa0) || (c >= 0xd800 && c < 0xe000) || c > 0x10ffff)
        return 0;
    for (u32 i = n; i-- > 1; c >>= 6)
        utf[i] = (u8)(0x80 | (c & 0x3f));
    utf[0] = n == 1 ? (u8)c : (u8)((0xf0u << (4 - n)) | c);
    return n;
}

/* one of Rust's letters, a number of 4 bytes: 'x' */
internal String8 letter(Arena *arena, u32 c) {
    u8 utf[4];
    u32 n = utf8_put(utf, c);
    return n ? Str8F(arena, "'%.*s'", (int)n, (char const *)utf) : Str8F(arena, "'\\u{%x}'", c);
}

String8 Short_Wide(Arena *arena, u8 const *bytes, u64 len, u32 each, u64 most, u64 *all) {
    u8 *out = PushArrayNoZero(arena, u8, most * 4 + 4);
    usize at = 0;
    *all = 0;
    for (u64 i = 0; i + each <= len; i += each, ++*all) {
        u32 c = (u32)GetLE(bytes + i, each);
        if (!c)
            break;
        u32 next = each == 2 && i + 4 <= len ? (u32)GetLE(bytes + i + 2, 2) : 0;
        if (c >= 0xd800 && c < 0xdc00 && next >= 0xdc00 && next < 0xe000) { /* (UTF-16: a letter in two) */
            c = 0x10000 + ((c - 0xd800) << 10) + (next - 0xdc00);
            i += 2;
        }
        if (*all >= most)
            continue;
        u32 n = c == '"' ? 0 : utf8_put(out + at, c);
        if (!n)
            out[at] = '.';
        at += Max(n, 1u);
    }
    return Str8(out, at);
}

b32 Dw_Short(ShortIn const *in, i64 t, u8 const *b, u64 len, u32 deep, Short *out) {
    DwFile *df = in->df;
    i64 core = Dw_Strip(df, t);
    u64 size = Dw_Size(df, t);
    *out = (Short){ .ptr = -1 };
    if (core < 0 || !size || len < size || deep > SHORT_DEEP + 2)
        return b_false;
    Die *d = &df->dies[core];
    switch (d->tag) {
    case T_base:
        if (d->rust && d->encoding == 0x10 && size == 4)
            out->says = letter(in->arena, (u32)GetLE(b, 4));
        else if (size <= 8)
            out->says = Dw_BaseSaid(in->arena, d, b);
        break;
    case T_enum:
        if (size <= 8)
            out->says = Dw_EnumSaid(in->arena, df, core, GetLE(b, (u32)size));
        break;
    case T_pointer:
    case T_reference:
    case T_rvalue_ref: {
        u64 to = size == 8 ? GetLE(b, 8) : 0;
        out->ptr = 0;
        out->says = !to ? Str8Lit("null") : d->type ? Short_Leads(in, Dw_At(df, d->type), to, deep) : Str8(0, 0);
        break;
    }
    case T_array: {
        i64 item = d->type ? Dw_At(df, d->type) : -1;
        u64 each = item >= 0 ? Dw_Size(df, item) : 0, count = each ? size / each : 0;
        String8 says = Str8Lit("[");
        for (u64 i = 0; i < Min(count, (u64)SHORT_ITEMS); i++)
            says = Str8F(in->arena, "%.*s%s%.*s", Str8Expand(says), i ? ", " : "",
                         Str8Expand(Short_Item(in, item, b + i * each, each, deep)));
        if (count)
            out->says = Str8F(in->arena, "%.*s%s]", Str8Expand(says), count > SHORT_ITEMS ? ", ..." : "");
        out->full = count > SHORT_ITEMS ? count : 0;
        break;
    }
    case T_struct:
    case T_class: {
        if (d->rust ? Rust_Short(in, core, b, size, deep, out) : Cpp_Short(in, core, b, size, deep, out))
            break;
        if (deep >= SHORT_DEEP)
            break;
        u32 count;
        String8 in_it = Short_Members(in, core, b, size, deep, &count);
        if (count)
            out->says = Str8F(in->arena, d->rust && Str8HasPrefix(d->name, Str8Lit("(")) ? "(%.*s)" : "{%.*s}",
                              Str8Expand(in_it));
        break;
    }
    default: /* (a union: which one it holds isn't known) */
        break;
    }
    return out->says.size > 0;
}
