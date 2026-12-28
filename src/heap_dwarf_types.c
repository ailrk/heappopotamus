/*
 * The types in a file's debug info: what one is once its typedefs and qualifiers are seen through, how big, what it is
 * called; a struct's layout by its name; and all types that a file's variables lead to, as a tree (DwType).
 */

#include "heap_dwarf.h"

i64 Dw_At(DwFile *df, u32 off) {
    u32 lo = SortedFrom(df->dies, df->count, off, off);
    return lo < df->count && df->dies[lo].off == off ? (i64)lo : -1;
}

i64 Dw_Parent(DwFile const *df, i64 i) {
    u32 depth = df->dies[i].depth;
    while (depth && --i >= 0)
        if (df->dies[i].depth < depth)
            return i;
    return -1;
}

i64 Dw_Origin(DwFile *df, i64 i) {
    for (u32 guard = 0; guard < 4 && df->dies[i].origin; guard++) {
        i64 origin = Dw_At(df, df->dies[i].origin);
        if (origin < 0)
            break;
        i = origin;
    }
    return i;
}

/* what may be declared in one place and defined in another */
internal b32 is_defined_apart(u16 tag) {
    return tag == T_struct || tag == T_class || tag == T_union || tag == T_enum;
}

internal i64 die_type(DwFile *df, Die const *d) {
    return d->type ? Dw_At(df, d->type) : -1;
}

internal u64 mixed(u64 h, u64 with) {
    h = (h ^ with) * 0x9e3779b97f4a7c15ull;
    return h ^ h >> 32;
}

internal u64 form_of(DwFile *df, i64 i, u32 depth);

/* a type as it is written, `struct node *`: not what that is */
internal u64 written(DwFile *df, i64 i, u32 depth) {
    u64 h = 1;
    for (u32 guard = 0; i >= 0 && guard < 16; guard++) {
        Die const *d = &df->dies[i];
        h = mixed(h, d->tag);
        if (d->name.size)
            return mixed(h, Str8Hash(d->name));
        if (is_defined_apart(d->tag))
            return mixed(h, depth < 4 ? form_of(df, i, depth + 1) : 0);
        if (d->tag == T_array)
            h = mixed(h, Dw_Count(df, i));
        i = die_type(df, d);
    }
    return h;
}

/* what is at a type's name: a struct's size and members, an enum's names, what a typedef is another name for */
internal u64 form_of(DwFile *df, i64 i, u32 depth) {
    Die const *d = &df->dies[i];
    if (d->tag == T_typedef)
        return written(df, die_type(df, d), depth);
    u64 h = d->size;
    for (u32 k = (u32)i + 1; k < df->count && df->dies[k].depth > d->depth; k++) {
        Die const *m = &df->dies[k];
        if (m->depth == d->depth + 1 && (m->tag == T_member || m->tag == T_enumerator)) {
            h = mixed(mixed(h, Str8Hash(m->name)), (u64)m->value);
            h = m->type ? mixed(h, written(df, die_type(df, m), depth)) : h;
        }
    }
    return h;
}

/* the struct or union that a name is of: its own, or, if it has none, a typedef's; -1: of none */
internal i64 record_of(DwFile *df, i64 i) {
    Die const *d = &df->dies[i];
    if (!d->name.size)
        return -1;
    i64 is = d->tag == T_typedef ? die_type(df, d) : i;
    if (is < 0 || (df->dies[is].tag != T_struct && df->dies[is].tag != T_union))
        return -1;
    return is == i || !df->dies[is].name.size ? is : -1;
}

internal int named_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    NamedDie const *x = a, *y = b;
    return x->name != y->name ? (x->name < y->name ? -1 : 1) : x->die < y->die ? -1 : x->die > y->die;
}

void Dw_Definitions(DwFile *df, Arena *arena) {
    u32 count = 0, cap = 64, in_c = 0;
    for (u32 k = 0; k < df->count; k++) {
        Die const *d = &df->dies[k];
        count += is_defined_apart(d->tag) && !d->decl && d->name.size;
        in_c += d->c && !d->decl && d->name.size && (d->tag == T_typedef || is_defined_apart(d->tag));
    }
    while (cap < count * 2 + 16)
        cap *= 2;
    df->defined = Rt_CacheMake(arena, cap);
    for (u32 k = 0; k < df->count; k++) {
        Die *d = &df->dies[k];
        if (!is_defined_apart(d->tag) || d->decl || !d->name.size)
            continue;
        b32 found;
        u64 *slot = Rt_CacheSlot(&df->defined, Str8Hash(d->name) ^ d->tag, &found);
        if (slot && !found)
            *slot = k + 1; /* (the first of a name: each unit that includes a header has it once more) */
    }

    /* A name is a file's own in C: another may have something else by it. (C++ and Rust have them in namespaces, which
     * aren't read) */
    ArenaTemp t = ScratchGet(&arena, 1);
    cap = 64;
    while (cap < in_c * 2 + 16)
        cap *= 2;
    RtCache forms = Rt_CacheMake(t.arena, cap), several = Rt_CacheMake(t.arena, cap);
    b32 found;
    for (u32 k = 0; k < df->count && in_c; k++) {
        Die const *d = &df->dies[k];
        if (!d->c || d->decl || !d->name.size || (d->tag != T_typedef && !is_defined_apart(d->tag)))
            continue;
        u64 key = Str8Hash(d->name) ^ d->tag, form = form_of(df, k, 0);
        u64 *slot = Rt_CacheSlot(&forms, key, &found);
        if (slot && !found)
            *slot = form;
        else if (slot && *slot != form)
            (void)Rt_CacheSlot(&several, key, &found);
    }
    if (several.count) {
        cap = 64;
        while (cap < several.count * 2 + 16)
            cap *= 2;
        df->several = Rt_CacheMake(arena, cap);
        for (u32 i = 0; i < several.cap; i++)
            if (several.keys[i])
                (void)Rt_CacheSlot(&df->several, several.keys[i], &found);
        df->records = PushArrayNoZero(arena, NamedDie, in_c);
        for (u32 k = 0; k < df->count; k++) {
            i64 is = df->dies[k].c && !df->dies[k].decl ? record_of(df, k) : -1;
            if (is >= 0)
                df->records[df->record_count++] = (NamedDie){ Str8Hash(df->dies[k].name) ^ df->dies[k].tag, (u32)is };
        }
        Sort(df->records, df->record_count, sizeof(NamedDie), named_cmp, 0);
    }
    ScratchRelease(t);
}

/* is there more than one thing by this one's name? */
internal b32 has_namesake(DwFile const *df, Die const *d) {
    if (!df->several.count || !d->c || !d->name.size || (d->tag != T_typedef && !is_defined_apart(d->tag)))
        return b_false;
    u64 key = Str8Hash(d->name) ^ d->tag;
    u32 mask = df->several.cap - 1, i = (u32)((key * 0x9e3779b97f4a7c15ull) >> 40) & mask;
    while (df->several.keys[i] && df->several.keys[i] != key)
        i = (i + 1) & mask;
    return df->several.keys[i] == key;
}

/* a struct declared only (incomplete): its definition, by its name. If several have that, nobody can say which */
internal i64 dw_complete(DwFile *df, i64 i) {
    Die *d = &df->dies[i];
    if (!d->decl || !d->name.size || has_namesake(df, d))
        return i;
    b32 found;
    u64 *slot = Rt_CacheSlot(&df->defined, Str8Hash(d->name) ^ d->tag, &found);
    if (!found || !slot || !*slot)
        return i;
    i64 at = (i64)*slot - 1;
    return df->dies[at].tag == d->tag && Str8Match(df->dies[at].name, d->name) ? at : i;
}

i64 Dw_Strip(DwFile *df, i64 i) {
    for (u32 guard = 0; i >= 0 && guard < 32; guard++) {
        u16 tag = df->dies[i].tag;
        if (tag != T_typedef && tag != T_const && tag != T_volatile && tag != T_restrict && tag != T_atomic)
            return dw_complete(df, i);
        i = df->dies[i].type ? Dw_At(df, df->dies[i].type) : -1;
    }
    return -1;
}

i64 Dw_TypeFor(DwFile *df, i64 i, String8 param) {
    for (u32 k = (u32)i + 1; k < df->count && df->dies[k].depth > df->dies[i].depth; k++)
        if (df->dies[k].tag == T_type_param && df->dies[k].depth == df->dies[i].depth + 1 && df->dies[k].type &&
            Str8Match(df->dies[k].name, param))
            return Dw_At(df, df->dies[k].type);
    return -1;
}

i64 Dw_Member(DwFile *df, i64 t, char const *name) {
    for (u32 k = (u32)t + 1; k < df->count && df->dies[k].depth > df->dies[t].depth; k++)
        if (df->dies[k].tag == T_member && df->dies[k].depth == df->dies[t].depth + 1 &&
            Str8Match(df->dies[k].name, Str8C(name)))
            return k;
    return -1;
}

u64 Dw_Count(DwFile *df, i64 i) {
    u64 n = 1;
    b32 any = b_false;
    for (u32 k = (u32)i + 1; k < df->count && df->dies[k].depth > df->dies[i].depth; k++)
        if (df->dies[k].tag == T_subrange && df->dies[k].depth == df->dies[i].depth + 1) {
            n *= df->dies[k].value > 0 ? (u64)df->dies[k].value : 0;
            any = b_true;
        }
    return any ? n : 0;
}

u64 Dw_Size(DwFile *df, i64 i) {
    i = Dw_Strip(df, i);
    if (i < 0)
        return 0;
    Die *d = &df->dies[i];
    if (d->tag == T_array) {
        i64 e = d->type ? Dw_At(df, d->type) : -1;
        return e >= 0 ? Dw_Size(df, e) * Dw_Count(df, i) : 0;
    }
    if (d->tag == T_pointer || d->tag == T_reference || d->tag == T_rvalue_ref)
        return d->size != ~0ull ? d->size : 8;
    return d->size != ~0ull ? d->size : 0;
}

String8 Dw_Name(Arena *arena, DwFile *df, i64 i) {
    for (u32 guard = 0; i >= 0 && guard < 16; guard++) {
        Die *d = &df->dies[i];
        i64 inner = d->type ? Dw_At(df, d->type) : -1;
        switch (d->tag) {
        case T_typedef:
        case T_base:
            return d->name;
        case T_struct:
            if (!d->name.size)
                return Str8Lit("struct");
            return d->c ? Str8F(arena, "struct %.*s", Str8Expand(d->name)) : d->name;
        case T_class:
            return d->name.size ? d->name : Str8Lit("class");
        case T_function: /* (not by what it returns: `int *` for a pointer to one) */
            return d->name.size ? d->name : Str8Lit("function");
        case T_union:
            if (!d->name.size)
                return Str8Lit("union");
            return d->c ? Str8F(arena, "union %.*s", Str8Expand(d->name)) : d->name;
        case T_enum:
            return d->name.size ? Str8F(arena, "enum %.*s", Str8Expand(d->name)) : Str8Lit("enum");
        case T_pointer:
        case T_reference:
        case T_rvalue_ref:
            if (d->name.size && !d->c)
                return d->name; /* named by its language (Go's "*main.Person") */
            return inner >= 0 ? Str8F(arena, "%.*s *", Str8Expand(Dw_Name(arena, df, inner))) : Str8Lit("void *");
        case T_array: {
            /* `int[2][3]`: each of its dimensions */
            String8 name = inner >= 0 ? Dw_Name(arena, df, inner) : Str8Lit("?");
            for (u32 k = (u32)i + 1; k < df->count && df->dies[k].depth > d->depth; k++)
                if (df->dies[k].tag == T_subrange && df->dies[k].depth == d->depth + 1)
                    name = Str8F(arena, "%.*s[%lld]", Str8Expand(name), (long long)Max(df->dies[k].value, (i64)0));
            return name;
        }
        }
        i = inner; /* const, volatile... */
    }
    return Str8Lit("void");
}

/* ---- a struct's layout, for a runtime ---- */

u64 Dwarf_Layout(Proc *p, String8 path, String8 type, char const *const *members, u32 n, i64 *offs, u32 *sizes) {
    for (u32 m = 0; m < n; m++)
        offs[m] = -1, sizes[m] = 0;
    DwState *s = Dw_State(p);
    DwFile *df = Dw_File(p, s, path);
    if (!df)
        return 0;
    i64 t = -1;
    for (u32 k = 0; k < df->count && t < 0; k++) {
        Die *d = &df->dies[k];
        if ((d->tag == T_struct || d->tag == T_class) && !d->decl && Str8Match(d->name, type))
            t = k;
    }
    if (t < 0)
        return 0;
    for (u32 m = 0; m < n; m++) {
        /* "a.b": member b of member a's type */
        i64 at = t, off = 0;
        String8 rest = Str8C(members[m]);
        while (rest.size && at >= 0) {
            usize dot = Str8FindByte(rest, '.');
            String8 part = dot == STR8_NOT_FOUND ? rest : Str8Prefix(rest, dot);
            rest = dot == STR8_NOT_FOUND ? Str8(0, 0) : Str8Skip(rest, dot + 1);
            Die *d = &df->dies[at];
            i64 found = -1;
            for (u32 k = (u32)at + 1; k < df->count && df->dies[k].depth > d->depth && found < 0; k++)
                if (df->dies[k].tag == T_member && df->dies[k].depth == d->depth + 1 &&
                    Str8Match(df->dies[k].name, part) && df->dies[k].value >= 0)
                    found = k;
            if (found < 0) {
                at = -1;
                break;
            }
            off += df->dies[found].value;
            i64 mt = df->dies[found].type ? Dw_At(df, df->dies[found].type) : -1;
            if (!rest.size) {
                offs[m] = off;
                sizes[m] = mt >= 0 ? (u32)Dw_Size(df, mt) : 0;
            }
            at = mt >= 0 ? Dw_Strip(df, mt) : -1;
        }
    }
    return Dw_Size(df, t);
}

/* ---- all that a file's variables lead to, as a tree ---- */

/* a type's place in the tree; it is filled in by tree_grow */
internal u32 tree_type(DwTree *t, i64 die) {
    if (die < 0)
        return DW_NONE;
    b32 found;
    u64 *slot = Rt_CacheSlot(&t->at, (u64)die + 1, &found);
    if (found && slot && *slot)
        return (u32)*slot - 1;
    DwGlobals *out = t->out;
    if (out->type_count == t->cap) {
        u32 cap = Max(t->cap * 2, 256u);
        DwType *types = PushArray(t->arena, DwType, cap);
        u32 *dies = PushArrayNoZero(t->arena, u32, cap);
        if (out->type_count) {
            MemCopy(types, out->types, out->type_count * sizeof(DwType));
            MemCopy(dies, t->die_of, out->type_count * sizeof(u32));
        }
        out->types = types;
        t->die_of = dies;
        t->cap = cap;
    }
    t->die_of[out->type_count] = (u32)die;
    if (slot)
        *slot = out->type_count + 1;
    return out->type_count++;
}

u64 Dw_VariantValue(DwFile *df, i64 which, i64 variant) {
    Die const *v = &df->dies[variant];
    i64 is = which >= 0 && df->dies[which].type ? Dw_Strip(df, Dw_At(df, df->dies[which].type)) : -1;
    u32 enc = is >= 0 && df->dies[is].tag == T_base ? df->dies[is].encoding : 0, bits = v->encoding * 8;
    if (!bits || (enc != 0x05 && enc != 0x0d))
        return (u64)v->value;
    return (u64)((i64)((u64)v->value << (64 - bits)) >> (64 - bits));
}

/* a Rust enum's variants, each a member that is there or not */
internal void tree_variants(DwTree *t, u32 part, DwType *is) {
    DwFile *df = t->df;
    u32 deep = df->dies[part].depth, count = 0;
    i64 which = df->dies[part].origin ? Dw_At(df, df->dies[part].origin) : -1;
    for (u32 k = part + 1; k < df->count && df->dies[k].depth > deep; k++)
        count += df->dies[k].tag == T_variant && df->dies[k].depth == deep + 1;
    u64 *said = PushArray(t->arena, u64, count + 1);
    u32 said_count = 0;
    for (u32 k = part + 1; k < df->count && df->dies[k].depth > deep; k++)
        if (df->dies[k].tag == T_variant && df->dies[k].depth == deep + 1 && df->dies[k].decl)
            said[said_count++] = Dw_VariantValue(df, which, k);
    DwField *more = PushArray(t->arena, DwField, is->field_count + count + 1);
    if (is->field_count)
        MemCopy(more, is->fields, is->field_count * sizeof(DwField));
    is->fields = more;
    for (u32 k = part + 1; k < df->count && df->dies[k].depth > deep; k++) {
        Die *v = &df->dies[k], *m = v + 1;
        if (v->tag != T_variant || v->depth != deep + 1 || k + 1 >= df->count || m->tag != T_member ||
            m->depth != deep + 2)
            continue;
        DwWhen *when = PushStruct(t->arena, DwWhen);
        if (which >= 0 && df->dies[which].value >= 0)
            *when = (DwWhen){ .off = (u64)df->dies[which].value,
                              .size = (u32)Dw_Size(df, die_type(df, &df->dies[which])),
                              .is = Dw_VariantValue(df, which, k),
                              .not = v->decl ? 0 : said,
                              .not_count = v->decl ? 0 : said_count };
        more[is->field_count++] = (DwField){
            .name = m->name, .off = (u64)Max(m->value, (i64)0), .type = tree_type(t, die_type(df, m)), .when = when
        };
    }
}

/* one of several, each a member that is there or not */
internal void tree_one_of(DwTree *t, OneOf const *of, DwType *is) {
    is->fields = PushArray(t->arena, DwField, of->count);
    for (u32 i = 0; i < of->count; i++) {
        DwWhen *when = PushStruct(t->arena, DwWhen);
        *when = (DwWhen){ .off = of->at, .size = of->at_size, .is = of->first + i };
        is->fields[is->field_count++] = (DwField){
            .name = Str8F(t->arena, "%u", i), .off = of->off, .type = tree_type(t, of->type[i]), .when = when
        };
    }
}

/* the types from `from` on, filled in; those they lead to come behind them and are filled in in turn */
internal void tree_grow(DwTree *t, u32 from) {
    DwFile *df = t->df;
    for (u32 at = from; at < t->out->type_count; at++) {
        i64 die = t->die_of[at], core = die;
        DwType is = { .element = DW_NONE, .bare = at };
        for (u32 guard = 0; core >= 0 && guard < 32; guard++) {
            Die *d = &df->dies[core];
            b32 through = d->tag == T_typedef || d->tag == T_const || d->tag == T_volatile || d->tag == T_restrict ||
                          d->tag == T_atomic;
            if (!is.described_at && d->value > 0 && d->tag != T_array)
                is.described_at = (u64)d->value;
            if (!is.decl_line)
                is.decl_line = d->decl_line;
            if (!through)
                break;
            core = die_type(df, d);
        }
        core = core >= 0 ? dw_complete(df, core) : core;
        is.name = Dw_Name(t->arena, df, die);
        if (core >= 0) {
            Die *d = &df->dies[core];
            if (core != die)
                is.bare = tree_type(t, core);
            if (!is.described_at && d->value > 0 && d->tag != T_array)
                is.described_at = (u64)d->value;
            is.size = Dw_Size(df, core);
            switch (d->tag) {
            case T_base:
                is.kind = d->encoding == 0x04                                                 ? DwType_Real
                          : d->encoding == 0x02                                               ? DwType_Bool
                          : d->encoding == 0x06 || d->encoding == 0x08 || d->encoding == 0x10 ? DwType_Letter
                          : d->encoding == 0x05 || d->encoding == 0x07 || d->encoding == 0x01 ? DwType_Number
                                                                                              : DwType_Other;
                is.is_signed = d->encoding == 0x05 || d->encoding == 0x06;
                break;
            case T_function:
                is.kind = DwType_Function;
                break;
            case T_enum:
                is.kind = DwType_Enum;
                break;
            case T_pointer:
            case T_reference:
            case T_rvalue_ref:
                is.kind = DwType_Pointer;
                is.element = tree_type(t, die_type(df, d));
                break;
            case T_array:
                is.kind = DwType_Array;
                is.element = tree_type(t, die_type(df, d));
                is.count = Dw_Count(df, core);
                break;
            case T_struct:
            case T_class:
            case T_union: {
                is.kind = d->tag == T_union ? DwType_Union : DwType_Struct;
                i64 room_for = Dw_RoomFor(df, core);
                if (room_for >= 0) {
                    is.fields = PushArray(t->arena, DwField, 1);
                    is.field_count = 1;
                    is.fields[0] = (DwField){ .type = tree_type(t, room_for) };
                    for (u32 k = (u32)core + 1; k < df->count && df->dies[k].depth > d->depth; k++)
                        if (df->dies[k].depth == d->depth + 1 && df->dies[k].tag == T_member)
                            is.fields[0].name = df->dies[k].name;
                    break;
                }
                u32 count = 0;
                for (u32 k = (u32)core + 1; k < df->count && df->dies[k].depth > d->depth; k++)
                    count += df->dies[k].depth == d->depth + 1 &&
                             (df->dies[k].tag == T_member || df->dies[k].tag == T_inheritance);
                OneOf of;
                if (d->tag != T_union && Dw_OneOf(df, core, &of)) {
                    tree_one_of(t, &of, &is);
                    break;
                }
                is.fields = PushArray(t->arena, DwField, count + 1);
                for (u32 k = (u32)core + 1; k < df->count && df->dies[k].depth > d->depth; k++) {
                    Die *m = &df->dies[k];
                    if (m->depth != d->depth + 1 || (m->tag != T_member && m->tag != T_inheritance))
                        continue;
                    i64 of_member = Libcxx_MemberType(df, core, m);
                    /* (a union's members may have no place said: they begin where it does) */
                    is.fields[is.field_count++] =
                        (DwField){ .name = m->name,
                                   .off = m->value >= 0 ? (u64)m->value : 0,
                                   .type = tree_type(t, of_member >= 0 ? of_member : die_type(df, m)),
                                   .bits = m->value < 0 && d->tag != T_union,
                                   .base = m->tag == T_inheritance };
                }
                for (u32 k = (u32)core + 1; k < df->count && df->dies[k].depth > d->depth; k++)
                    if (df->dies[k].tag == T_variant_part && df->dies[k].depth == d->depth + 1)
                        tree_variants(t, k, &is);
                break;
            }
            default:
                break;
            }
        }
        t->out->types[at] = is; /* (after: a type taken meanwhile may have moved them all) */
    }
}

DwTree Dw_TreeMake(Arena *arena, DwFile *df, DwGlobals *out) {
    u32 cap = 1 << 10;
    while (cap < df->count && cap < 1 << 22)
        cap *= 2;
    return (DwTree){ .df = df, .arena = arena, .out = out, .at = Rt_CacheMake(arena, cap * 2) };
}

u32 Dw_TreeType(DwTree *t, i64 die) {
    u32 from = t->out->type_count, at = tree_type(t, die);
    tree_grow(t, from);
    return at;
}

/* what was known of one that a type leads to, by its `place` in that, goes into what is known of the type. A `const` before it, or
 * that it is only declared there, is no matter; a typedef may be one of several */
internal void leads_to(DwTree const *t, u32 step, u32 to, u64 place, u64 *h, u32 *open) {
    if (to == DW_NONE)
        return;
    u32 const bare = t->out->types[to].bare;
    u32 by_name = t->df->dies[t->die_of[to]].tag == T_typedef ? t->namesakes[0][to] : 0, is = t->namesakes[step][bare];
    if (by_name)
        *h = mixed(*h, (by_name & ~NAMESAKE_OPEN) | place << 32);
    if (is)
        *h = mixed(*h, (is & ~NAMESAKE_OPEN) | place << 32);
    *open |= is & NAMESAKE_OPEN;
}

u32 Dw_TreeNamesakes(DwTree *t, u32 type) {
    DwFile *df = t->df;
    if (type == DW_NONE || !df->several.count)
        return 0;
    /* step by step: what each is itself, then with those it leads to, then with theirs (of a type that is another by a name,
     * see leads_to) */
    u32 from = t->told, count = t->out->type_count;
    if (count > t->told_cap) {
        u32 cap = Max(t->told_cap * 2, count);
        for (u32 k = 0; k < ArrayCount(t->namesakes); k++) {
            u32 *more = PushArrayNoZero(t->arena, u32, cap);
            if (from)
                MemCopy(more, t->namesakes[k], from * sizeof(u32));
            t->namesakes[k] = more;
        }
        t->told_cap = cap;
    }
    for (u32 i = from; i < count; i++) {
        Die const *d = &df->dies[t->die_of[i]];
        t->namesakes[0][i] = !has_namesake(df, d) ? 0
                             : d->decl            ? NAMESAKE_OPEN | 2
                                                  : ((u32)form_of(df, t->die_of[i], 0) & ~NAMESAKE_OPEN) | 2;
    }
    for (u32 k = 1; k < ArrayCount(t->namesakes); k++)
        for (u32 i = from; i < count; i++) {
            DwType const *is = &t->out->types[i];
            u64 h = 0;
            u32 self = t->namesakes[0][i], open = self & NAMESAKE_OPEN;
            if (is->bare == i)
                leads_to(t, k - 1, is->element, 1, &h, &open);
            for (u32 f = 0; is->bare == i && f < is->field_count; f++)
                leads_to(t, k - 1, is->fields[f].type, f + 2, &h, &open);
            t->namesakes[k][i] = h ? ((u32)mixed(h, self) & ~NAMESAKE_OPEN) | 2 | open : self;
        }
    t->told = count;
    return t->namesakes[ArrayCount(t->namesakes) - 1][type];
}

u32 Dw_TreeKnown(DwTree *t, u32 type) {
    DwFile *df = t->df;
    u32 const bare = t->out->types[type].bare;
    Die const *d = &df->dies[t->die_of[bare]];
    if (!d->name.size)
        d = &df->dies[t->die_of[type]];
    u64 const name = Str8Hash(d->name) ^ d->tag, form = form_of(df, t->die_of[bare], 0);
    u32 lo = 0, hi = df->record_count, is = bare, told = 0;
    while (lo < hi) {
        u32 mid = lo + (hi - lo) / 2;
        if (df->records[mid].name < name)
            lo = mid + 1;
        else
            hi = mid;
    }
    for (; lo < df->record_count && df->records[lo].name == name; lo++) {
        u32 die = df->records[lo].die;
        if (form_of(df, die, 0) != form)
            continue;
        u32 other = Dw_TreeType(t, die), its = Dw_TreeNamesakes(t, other);
        if (its & NAMESAKE_OPEN || its == told)
            continue;
        if (told)
            return bare; /* (two that know differ: it may be either) */
        told = its;
        is = other;
    }
    return is;
}

b32 Dwarf_Globals(Proc *p, Mappings maps, String8 path, Arena *arena, DwGlobals *out) {
    MemZero(out, sizeof(*out));
    DwFile *df = Dw_File(p, Dw_State(p), path);
    if (!df)
        return b_false;
    DwTree t = Dw_TreeMake(arena, df, out);
    out->globals = PushArray(arena, DwGlobal, df->global_count + 1);
    u64 bias = 0;
    b32 biased = b_false;
    for (u32 i = 0; i < df->global_count; i++) {
        Die *d = &df->dies[df->globals[i]];
        /* (one file is moved as a whole: how far, asked once) */
        if (!biased) {
            u64 at = Proc_RuntimeAddress(p, maps, path, d->addr);
            if (!at)
                continue;
            bias = at - d->addr;
            biased = b_true;
        }
        /* a C++ variable's name and type may be with its declaration */
        i64 of = !d->type && d->origin ? Dw_At(df, d->origin) : -1;
        Die *said = of >= 0 ? &df->dies[of] : d;
        out->globals[out->global_count++] = (DwGlobal){ .name = d->name.size ? d->name : said->name,
                                                        .addr = d->addr + bias,
                                                        .type = tree_type(&t, die_type(df, said)) };
    }
    tree_grow(&t, 0);
    return b_true;
}

u32 Dwarf_GoClosure(Proc *p, Mappings maps, u64 pc, Arena *arena, DwGlobals *types, DwField **vars) {
    String8 path;
    u64 vaddr;
    DwFile *df = Proc_FileAddress(p, maps, pc, &path, &vaddr) ? Dw_File(p, Dw_State(p), path) : 0;
    i64 fn = df ? Dw_Function(df, vaddr) : -1;
    *vars = 0;
    if (fn < 0 || df->dies[fn].low != vaddr)
        return 0;
    u32 count = 0;
    for (u32 k = (u32)fn + 1; k < df->count && df->dies[k].depth > df->dies[fn].depth; k++)
        count += df->dies[k].loc == L_closure;
    if (!count)
        return 0;
    /* (a tree of its own behind the types there are: one of them may come twice, and `bare` doesn't join the two) */
    DwGlobals own = { 0 };
    DwTree t = { .df = df, .arena = arena, .out = &own, .at = Rt_CacheMake(arena, 1 << 14) };
    *vars = PushArray(arena, DwField, count);
    u32 n = 0;
    for (u32 k = (u32)fn + 1; k < df->count && df->dies[k].depth > df->dies[fn].depth; k++)
        if (df->dies[k].loc == L_closure)
            (*vars)[n++] = (DwField){ .name = df->dies[k].name,
                                      .off = (u64)df->dies[k].value,
                                      .type = tree_type(&t, die_type(df, &df->dies[k])) };
    tree_grow(&t, 0);
    DwType *all = PushArrayNoZero(arena, DwType, types->type_count + own.type_count + 1);
    if (types->type_count)
        MemCopy(all, types->types, types->type_count * sizeof(DwType));
    u32 first = types->type_count;
#define MOVED(i) ((i) == DW_NONE ? DW_NONE : (i) + first)
    for (u32 i = 0; i < own.type_count; i++) {
        DwType is = own.types[i];
        is.bare = MOVED(is.bare);
        is.element = MOVED(is.element);
        for (u32 f = 0; f < is.field_count; f++)
            is.fields[f].type = MOVED(is.fields[f].type);
        all[first + i] = is;
    }
    for (u32 i = 0; i < n; i++)
        (*vars)[i].type = MOVED((*vars)[i].type);
#undef MOVED
    types->types = all;
    types->type_count += own.type_count;
    return n;
}
