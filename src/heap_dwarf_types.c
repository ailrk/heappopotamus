/*
 * The types in a file's debug info: what one is once its typedefs and qualifiers are seen through, how big, what it is
 * called; a struct's layout by its name; and all types that a file's variables lead to, as a tree (DwType).
 */

#include "heap_dwarf.h"

i64 Dw_At(DwFile *df, u32 off) {
    u32 lo = SortedFrom(df->dies, df->count, off, off);
    return lo < df->count && df->dies[lo].off == off ? (i64)lo : -1;
}

/* a struct declared only (incomplete): its definition, by its name */
internal i64 dw_complete(DwFile *df, i64 i) {
    Die *d = &df->dies[i];
    if (!d->decl || !d->name.size)
        return i;
    for (u32 k = 0; k < df->count; k++)
        if (df->dies[k].tag == d->tag && !df->dies[k].decl && Str8Match(df->dies[k].name, d->name))
            return k;
    return i;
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

internal i64 die_type(DwFile *df, Die const *d) {
    return d->type ? Dw_At(df, d->type) : -1;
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

typedef struct {
    DwFile *df;
    Arena *arena;
    DwGlobals *out;
    u32 cap;
    u32 *die_of;     /* of each type taken, its die */
    RtCache at;      /* a die + 1 -> its place + 1 */
    RtCache defined; /* a struct's name -> the die that defines it + 1: made when one is only declared */
    b32 defined_made;
} TypeTree;

/* the definition of a struct that is only declared here (dw_complete looks through the whole file each time) */
internal i64 tree_complete(TypeTree *t, i64 i) {
    DwFile *df = t->df;
    if (i < 0 || !df->dies[i].decl || !df->dies[i].name.size)
        return i;
    if (!t->defined_made) {
        u32 count = 0, cap = 64;
        for (u32 k = 0; k < df->count; k++)
            count += (df->dies[k].tag == T_struct || df->dies[k].tag == T_class || df->dies[k].tag == T_union) &&
                     !df->dies[k].decl && df->dies[k].name.size;
        while (cap < count * 2 + 16)
            cap *= 2;
        t->defined = Rt_CacheMake(t->arena, cap);
        t->defined_made = b_true;
        for (u32 k = 0; k < df->count; k++) {
            Die *d = &df->dies[k];
            b32 found;
            u64 *slot = (d->tag == T_struct || d->tag == T_class || d->tag == T_union) && !d->decl && d->name.size
                            ? Rt_CacheSlot(&t->defined, Str8Hash(d->name) ^ d->tag, &found)
                            : 0;
            if (slot && !found)
                *slot = k + 1;
        }
    }
    b32 found;
    u64 *slot = Rt_CacheSlot(&t->defined, Str8Hash(df->dies[i].name) ^ df->dies[i].tag, &found);
    return found && slot && *slot ? (i64)*slot - 1 : i;
}

/* a type's place in the tree; it is filled in by tree_grow */
internal u32 tree_type(TypeTree *t, i64 die) {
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

/* the types from `from` on, filled in; those they lead to come behind them and are filled in in turn */
internal void tree_grow(TypeTree *t, u32 from) {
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
        core = tree_complete(t, core);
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
                u32 count = 0;
                for (u32 k = (u32)core + 1; k < df->count && df->dies[k].depth > d->depth; k++)
                    count += df->dies[k].depth == d->depth + 1 &&
                             (df->dies[k].tag == T_member || df->dies[k].tag == T_inheritance);
                is.fields = PushArray(t->arena, DwField, count + 1);
                for (u32 k = (u32)core + 1; k < df->count && df->dies[k].depth > d->depth; k++) {
                    Die *m = &df->dies[k];
                    if (m->depth != d->depth + 1 || (m->tag != T_member && m->tag != T_inheritance))
                        continue;
                    /* (a union's members may have no place said: they begin where it does) */
                    is.fields[is.field_count++] = (DwField){ .name = m->name,
                                                             .off = m->value >= 0 ? (u64)m->value : 0,
                                                             .type = tree_type(t, die_type(df, m)),
                                                             .bits = m->value < 0 && d->tag != T_union,
                                                             .base = m->tag == T_inheritance };
                }
                break;
            }
            default:
                break;
            }
        }
        t->out->types[at] = is; /* (after: a type taken meanwhile may have moved them all) */
    }
}

b32 Dwarf_Globals(Proc *p, Mappings maps, String8 path, Arena *arena, DwGlobals *out) {
    MemZero(out, sizeof(*out));
    DwFile *df = Dw_File(p, Dw_State(p), path);
    if (!df)
        return b_false;
    u32 cap = 1 << 10;
    while (cap < df->count && cap < 1 << 22)
        cap *= 2;
    TypeTree t = { .df = df, .arena = arena, .out = out, .at = Rt_CacheMake(arena, cap * 2) };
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
    TypeTree t = { .df = df, .arena = arena, .out = &own, .at = Rt_CacheMake(arena, 1 << 14) };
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
