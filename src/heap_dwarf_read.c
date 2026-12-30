/*
 * A file's debug info read, once: of .debug_info the
 * entries that are kept, with what is kept of each: functions with their ranges, variables, types and their members.
 */

#define _GNU_SOURCE
#include "heap_dwarf.h"
#include "arch.h"

#include <string.h>

internal u64 uleb(u8 const *b, u64 n, u64 *at) {
    u64 v = 0;
    for (u32 shift = 0; *at < n && shift < 64; shift += 7) {
        u8 x = b[(*at)++];
        v |= (u64)(x & 0x7f) << shift;
        if (!(x & 0x80))
            break;
    }
    return v;
}

internal i64 sleb(u8 const *b, u64 n, u64 *at) {
    u64 v = 0;
    u32 shift = 0;
    u8 x = 0;
    while (*at < n && shift < 64) {
        x = b[(*at)++];
        v |= (u64)(x & 0x7f) << shift;
        shift += 7;
        if (!(x & 0x80))
            break;
    }
    if (shift < 64 && (x & 0x40))
        v |= ~0ull << shift;
    return (i64)v;
}

typedef struct {
    String8 info, abbrev, str, line_str, str_offsets, addr, ranges, rnglists;
    /* Several programs of a package may have the types that are the same in a file in common (Elf_Common): its sections stand
     * behind the file's own here, and these are how much is its own. What leads there is told so by its form */
    u64 own_info, own_abbrev, own_str, own_line_str;
} Sections;

/* a section, and the same one of the file in common behind it */
internal String8 both_of(Arena *arena, ElfFile const *own, ElfFile const *common, char const *name, u64 *its) {
    String8 a = Elf_Section(arena, own, name);
    *its = a.size;
    ArenaTemp t = ScratchGet(&arena, 1);
    String8 b = Elf_Section(t.arena, common, name);
    if (b.size) {
        u8 *all = PushArrayNoZero(arena, u8, a.size + b.size + 1);
        MemCopy(all, a.str, a.size);
        MemCopy(all + a.size, b.str, b.size);
        all[a.size + b.size] = 0;
        a = Str8(all, a.size + b.size);
    }
    ScratchRelease(t);
    return a;
}

typedef struct {
    u32 code, tag;
    b32 children;
    u32 first, count; /* its attributes in the attrs array */
} Abbrev;

typedef struct {
    u32 name, form;
    i64 implicit;
} AbbrevAttr;

typedef struct {
    u64 u;
    String8 s;
    u8 const *block;
    u64 block_len;
    u8 kind; /* 0 none, 1 a constant, 2 a string, 3 a block, 4 a reference (absolute), 5 an address */
} FormValue;

typedef struct {
    Sections *sec;
    u64 cu, str_base, addr_base;
    u32 addr_size, version;
    u64 rng_base, low; /* where its range lists begin; what their offsets count from */
} Cu;

internal String8 str_at(String8 sec, u64 off) {
    if (off >= sec.size)
        return Str8(0, 0);
    return Str8((u8 *)sec.str + off, strnlen((char const *)sec.str + off, sec.size - off));
}

internal String8 strx(Cu *cu, u64 i) {
    u64 at = cu->str_base + i * 4;
    return at + 4 <= cu->sec->str_offsets.size ? str_at(cu->sec->str, GetLE(cu->sec->str_offsets.str + at, 4))
                                               : Str8(0, 0);
}

internal u64 addrx(Cu *cu, u64 i) {
    u64 at = cu->addr_base + i * cu->addr_size;
    return at + cu->addr_size <= cu->sec->addr.size ? GetLE(cu->sec->addr.str + at, cu->addr_size) : 0;
}

/* a value of a form at *at in .debug_info; false if the form is not known (the unit is left) */
internal b32 form_read(Cu *cu, u32 form, i64 implicit, u64 *at, FormValue *v) {
    u8 const *b = cu->sec->info.str;
    u64 n = cu->sec->info.size;
    b32 common = cu->cu >= cu->sec->own_info;
    MemZero(v, sizeof(*v));
#define NEED(k)                                                                                                        \
    if (*at + (k) > n)                                                                                                 \
    return b_false
    switch (form) {
    case 0x01: /* addr */
        NEED(cu->addr_size);
        v->u = GetLE(b + *at, cu->addr_size), v->kind = 5, *at += cu->addr_size;
        return b_true;
    case 0x0b: /* data1 */
    case 0x11: /* ref1 */
    case 0x0c: /* flag */
    case 0x25: /* strx1 */
    case 0x29: /* addrx1 */
        NEED(1);
        v->u = b[*at], *at += 1;
        break;
    case 0x05:
    case 0x12:
    case 0x26:
    case 0x2a:
        NEED(2);
        v->u = GetLE(b + *at, 2), *at += 2;
        break;
    case 0x27:
    case 0x2b:
        NEED(3);
        v->u = GetLE(b + *at, 3), *at += 3;
        break;
    case 0x06:
    case 0x13:
    case 0x0e: /* strp */
    case 0x10: /* ref_addr */
    case 0x17: /* sec_offset */
    case 0x1f: /* line_strp */
    case 0x1c:
    case 0x1d:
    case 0x28:
    case 0x2c:
    case 0x1f20: /* GNU_ref_alt */
    case 0x1f21: /* GNU_strp_alt */
        NEED(4);
        v->u = GetLE(b + *at, 4), *at += 4;
        break;
    case 0x07:
    case 0x14:
    case 0x20:
    case 0x24:
        NEED(8);
        v->u = GetLE(b + *at, 8), *at += 8;
        break;
    case 0x1e:
        NEED(16);
        *at += 16;
        return b_true;
    case 0x0d:
        v->u = (u64)sleb(b, n, at), v->kind = 1;
        return b_true;
    case 0x0f:
    case 0x15:
    case 0x1a:
    case 0x1b:
    case 0x22:
    case 0x23:
        v->u = uleb(b, n, at);
        break;
    case 0x08: { /* string */
        String8 s = str_at(cu->sec->info, *at);
        *at += s.size + 1;
        v->s = s, v->kind = 2;
        return b_true;
    }
    case 0x0a:
        NEED(1);
        v->block_len = b[*at], *at += 1;
        goto block;
    case 0x03:
        NEED(2);
        v->block_len = GetLE(b + *at, 2), *at += 2;
        goto block;
    case 0x04:
        NEED(4);
        v->block_len = GetLE(b + *at, 4), *at += 4;
        goto block;
    case 0x09:
    case 0x18:
        v->block_len = uleb(b, n, at);
    block:
        NEED(v->block_len);
        v->block = b + *at, v->kind = 3, *at += v->block_len;
        return b_true;
    case 0x19: /* flag_present */
        v->u = 1, v->kind = 1;
        return b_true;
    case 0x21: /* implicit_const */
        v->u = (u64)implicit, v->kind = 1;
        return b_true;
    default:
        return b_false;
    }
#undef NEED
    switch (form) {
    case 0x11:
    case 0x12:
    case 0x13:
    case 0x14:
    case 0x15:
        v->u += cu->cu, v->kind = 4;
        break;
    case 0x10:
        v->u += common ? cu->sec->own_info : 0, v->kind = 4;
        break;
    case 0x0e:
        v->s = str_at(cu->sec->str, v->u + (common ? cu->sec->own_str : 0)), v->kind = 2;
        break;
    case 0x1f:
        v->s = str_at(cu->sec->line_str, v->u + (common ? cu->sec->own_line_str : 0)), v->kind = 2;
        break;
    case 0x1c: /* ref_sup4, ref_sup8, and what they were before DWARF 5: into the file in common */
    case 0x24:
    case 0x1f20:
        v->u += cu->sec->own_info, v->kind = 4;
        break;
    case 0x1d: /* strp_sup */
    case 0x1f21:
        v->s = str_at(cu->sec->str, v->u + cu->sec->own_str), v->kind = 2;
        break;
    case 0x1a:
    case 0x25:
    case 0x26:
    case 0x27:
    case 0x28:
        v->s = strx(cu, v->u), v->kind = 2;
        break;
    case 0x1b:
    case 0x29:
    case 0x2a:
    case 0x2b:
    case 0x2c:
        v->u = addrx(cu, v->u), v->kind = 5;
        break;
    default:
        v->kind = 1;
    }
    return b_true;
}

internal void piece_add(Arena *a, DwFile *df, u64 low, u64 high) {
    if (low >= high)
        return;
    if (df->piece_count == df->piece_cap) {
        u32 cap = df->piece_cap ? df->piece_cap * 2 : 1024;
        Piece *more = PushArrayNoZero(a, Piece, cap);
        if (df->piece_count)
            MemCopy(more, df->pieces, df->piece_count * sizeof(Piece));
        df->pieces = more;
        df->piece_cap = cap;
    }
    df->pieces[df->piece_count++] = (Piece){ low, high };
}

/* the pieces of code that a function is in, or was put into: a list elsewhere, in one form up to DWARF 4 and in another
 * since 5 */
internal void ranges_read(Arena *a, DwFile *df, Cu *cu, u32 form, u64 value) {
    enum {
        PIECES = 256
    };
    u64 base = cu->low;
    if (cu->addr_size != 4 && cu->addr_size != 8)
        return;
    if (cu->version < 5) {
        String8 all = cu->sec->ranges;
        u32 w = cu->addr_size;
        for (u64 at = value, k = 0; k < PIECES && at <= all.size && all.size - at >= 2 * w; k++, at += 2 * w) {
            u64 low = GetLE(all.str + at, w), high = GetLE(all.str + at + w, w);
            if (!low && !high)
                return;
            if (low == (w == 8 ? ~0ull : (1ull << (w * 8)) - 1))
                base = high;
            else
                piece_add(a, df, base + low, base + high);
        }
        return;
    }
    String8 all = cu->sec->rnglists;
    u64 at = value;
    if (form == 0x23) { /* by its number, in a table of the unit's */
        u64 slot = cu->rng_base + value * 4;
        if (slot > all.size || all.size - slot < 4)
            return;
        at = cu->rng_base + GetLE(all.str + slot, 4);
    }
    u32 w = cu->addr_size;
    for (u32 k = 0; k < PIECES && at < all.size; k++) {
        u8 what = all.str[at++];
        u64 low = 0, high = 0;
        b32 whole = what != 5 && what != 6 && what != 7; /* the others have an address as it is */
        if (!whole && all.size - at < w)
            return;
        switch (what) {
        case 0: /* the end */
            return;
        case 1: /* a base, by its number */
            base = addrx(cu, uleb(all.str, all.size, &at));
            continue;
        case 2: /* two addresses by their numbers */
            low = addrx(cu, uleb(all.str, all.size, &at));
            high = addrx(cu, uleb(all.str, all.size, &at));
            break;
        case 3: /* one, and a length */
            low = addrx(cu, uleb(all.str, all.size, &at));
            high = low + uleb(all.str, all.size, &at);
            break;
        case 4: /* two offsets from the base */
            low = base + uleb(all.str, all.size, &at);
            high = base + uleb(all.str, all.size, &at);
            break;
        case 5: /* a base */
            base = GetLE(all.str + at, w), at += w;
            continue;
        case 6: /* two addresses */
            if (all.size - at < 2 * w)
                return;
            low = GetLE(all.str + at, w), high = GetLE(all.str + at + w, w), at += 2 * w;
            break;
        case 7: /* an address and a length */
            low = GetLE(all.str + at, w), at += w;
            high = low + uleb(all.str, all.size, &at);
            break;
        default:
            return;
        }
        piece_add(a, df, low, high);
    }
}

internal b32 tag_kept(u32 tag) {
    switch (tag) {
    case T_array:
    case T_class:
    case T_enum:
    case T_param:
    case T_member:
    case T_pointer:
    case T_reference:
    case T_compile_unit:
    case T_struct:
    case T_function:
    case T_typedef:
    case T_union:
    case T_inlined:
    case T_inheritance:
    case T_subrange:
    case T_base:
    case T_const:
    case T_enumerator:
    case T_subprogram:
    case T_type_param:
    case T_variant:
    case T_variant_part:
    case T_namespace:
    case T_variable:
    case T_volatile:
    case T_restrict:
    case T_rvalue_ref:
    case T_atomic:
    case T_lexical:
        return b_true;
    }
    return b_false;
}

internal int fn_cmp(void const *a, void const *b, void *ctx) {
    Die const *d = ctx;
    u64 x = d[*(u32 const *)a].low, y = d[*(u32 const *)b].low;
    return x < y ? -1 : x > y;
}

/* What several units have in common stands in one of its own (T_partial_unit, as dwz writes it), which may not say its language:
 * it is that of the units which import it */
#define LANG_UNSAID 0xffu
typedef struct {
    u32 lang; /* or LANG_UNSAID */
    b32 in_c;
    u32 first; /* its entries begin there, in DwFile.dies */
} UnitLang;
typedef struct {
    u32 unit, off; /* that unit imports the one at `off` */
} Import;
typedef struct {
    u32 die, of; /* a struct in a unit without a language, and the type whose table of functions it would be */
} OfTable;
typedef struct {
    Arena *arena;
    UnitLang *units; /* as DwFile.units */
    Import *imports;
    OfTable *tables;
    u32 unit_count, unit_cap, import_count, import_cap, table_count, table_cap;
} Common;

/* room for one more in a growing array */
#define COMMON_ADD(c, items, n, cap, Type)                                                                             \
    ((c)->n == (c)->cap ? ((c)->items = common_grown((c)->arena, (c)->items, sizeof(Type), &(c)->cap)) : (c)->items,   \
     &(c)->items[(c)->n++])
internal void *common_grown(Arena *arena, void const *items, usize size, u32 *cap) {
    u32 more = *cap ? *cap * 2 : 64;
    u8 *out = PushArrayNoZero(arena, u8, more * size);
    if (*cap)
        MemCopy(out, items, *cap * size);
    *cap = more;
    return out;
}

/* which languages the units have that say none. C goes first: what it shares with another language it declared, too */
internal void common_told(Common *c, DwFile *df) {
    for (u32 only_c = 1; only_c + 1; only_c--)
        for (b32 more = b_true; more;) {
            more = b_false;
            for (u32 i = 0; i < c->import_count; i++) {
                UnitLang from = c->units[c->imports[i].unit];
                u32 after = from.lang == LANG_UNSAID || (only_c && !from.in_c)
                                ? 0
                                : SortedAfter(df->units, df->unit_count, off, c->imports[i].off);
                if (!after || c->units[after - 1].lang != LANG_UNSAID)
                    continue;
                c->units[after - 1].lang = from.lang;
                c->units[after - 1].in_c = from.in_c;
                more = b_true;
                for (u32 k = c->units[after - 1].first; k < (after < c->unit_count ? c->units[after].first : df->count);
                     k++) {
                    df->dies[k].lang = (u8)from.lang;
                    df->dies[k].c = (u8)from.in_c;
                }
            }
        }
    for (u32 i = 0; i < c->table_count; i++)
        if (Lang_Of(&df->dies[c->tables[i].die])->tables)
            df->dies[c->tables[i].die].origin = c->tables[i].of;
}

b32 Dw_Read(Proc *p, Arena *a, String8 path, DwFile *df) {
    MemZero(df, sizeof(*df));
    df->path = path;
    ArenaTemp t = ScratchGet(&a, 1);
    ElfFile f = Dw_Open(t.arena, p, path);
    b32 ok = b_false;
    if (f.there) {
        Sections sec = { .str_offsets = Elf_Section(t.arena, &f, ".debug_str_offsets"),
                         .addr = Elf_Section(t.arena, &f, ".debug_addr"),
                         .ranges = Elf_Section(t.arena, &f, ".debug_ranges"),
                         .rnglists = Elf_Section(t.arena, &f, ".debug_rnglists") };
        ElfFile common = Dw_OpenCommon(t.arena, p, &f);
        sec.info = both_of(t.arena, &f, &common, ".debug_info", &sec.own_info);
        sec.abbrev = both_of(t.arena, &f, &common, ".debug_abbrev", &sec.own_abbrev);
        sec.str = both_of(t.arena, &f, &common, ".debug_str", &sec.own_str);
        sec.line_str = both_of(t.arena, &f, &common, ".debug_line_str", &sec.own_line_str);
        Elf_Close(&common);
        ok = sec.own_info && sec.abbrev.size && sec.info.size <= ~0u; /* (its entries are known by 32 bits) */
        u32 cap = 1 << 14, n = 0;
        Die *dies = ok ? PushArrayNoZero(a, Die, cap) : 0;
        Abbrev *abbrevs = PushArrayNoZero(t.arena, Abbrev, 1 << 16);
        AbbrevAttr *attrs = PushArrayNoZero(t.arena, AbbrevAttr, 1 << 18);
        u32 unit_cap = 0;
        Common shared = { .arena = t.arena };
        for (u64 at = 0; ok && at + 11 <= sec.info.size;) {
            u64 cu_at = at, len = GetLE(sec.info.str + at, 4);
            if (len >= 0xfffffff0)
                break; /* 64-bit DWARF: not read */
            u64 end = at + 4 + len;
            u32 version = (u32)GetLE(sec.info.str + at + 4, 2);
            u64 abbrev_off;
            u32 addr_size, unit_type = 1;
            if (version >= 5) {
                unit_type = sec.info.str[at + 6];
                addr_size = sec.info.str[at + 7];
                abbrev_off = GetLE(sec.info.str + at + 8, 4);
                at += 12;
            } else {
                abbrev_off = GetLE(sec.info.str + at + 6, 4);
                addr_size = sec.info.str[at + 10];
                at += 11;
            }
            b32 in_common = cu_at >= sec.own_info;
            abbrev_off += in_common ? sec.own_abbrev : 0;
            if (end > sec.info.size || (unit_type != 1 && unit_type != 3) || abbrev_off >= sec.abbrev.size) {
                at = end;
                continue;
            }
            /* its abbreviations */
            u32 na = 0, nattr = 0;
            for (u64 q = abbrev_off; q < sec.abbrev.size && na < (1u << 16);) {
                u32 code = (u32)uleb(sec.abbrev.str, sec.abbrev.size, &q);
                if (!code)
                    break;
                Abbrev *ab = &abbrevs[na++];
                ab->code = code;
                ab->tag = (u32)uleb(sec.abbrev.str, sec.abbrev.size, &q);
                ab->children = q < sec.abbrev.size && sec.abbrev.str[q++];
                ab->first = nattr;
                for (;;) {
                    u32 name = (u32)uleb(sec.abbrev.str, sec.abbrev.size, &q);
                    u32 form = (u32)uleb(sec.abbrev.str, sec.abbrev.size, &q);
                    if (!name && !form)
                        break;
                    i64 implicit = form == 0x21 ? sleb(sec.abbrev.str, sec.abbrev.size, &q) : 0;
                    if (nattr < (1u << 18))
                        attrs[nattr++] = (AbbrevAttr){ name, form, implicit };
                }
                ab->count = nattr - ab->first;
            }
            Cu cu = { &sec, cu_at, 8, 8, addr_size, version, 12, 0 };
            if (df->unit_count == unit_cap) {
                unit_cap = unit_cap ? unit_cap * 2 : 64;
                Unit *more = PushArrayNoZero(a, Unit, unit_cap);
                if (df->unit_count)
                    MemCopy(more, df->units, df->unit_count * sizeof(Unit));
                df->units = more;
            }
            Unit *unit = &df->units[df->unit_count++];
            *unit = (Unit){ .off = (u32)cu_at, .common = in_common, .lines = ~0ull };
            /* its unit's DIE first, for where its strings' and addresses' indexes start */
            for (u32 pass = 0; pass < 2; pass++) {
                u64 q = at;
                u32 code = (u32)uleb(sec.info.str, end, &q);
                Abbrev *ab = 0;
                for (u32 k = 0; k < na && !ab; k++)
                    if (abbrevs[k].code == code)
                        ab = &abbrevs[k];
                if (!ab || pass == 1)
                    break;
                for (u32 k = 0; k < ab->count; k++) {
                    FormValue v;
                    AbbrevAttr *aa = &attrs[ab->first + k];
                    if (!form_read(&cu, aa->form, aa->implicit, &q, &v))
                        break;
                    if (aa->name == 0x72)
                        cu.str_base = v.u;
                    if (aa->name == 0x73)
                        cu.addr_base = v.u;
                    if (aa->name == 0x74)
                        cu.rng_base = v.u;
                }
            }
            /* its DIEs; its language, C if it says none */
            u32 depth = 0;
            u32 lang = 0;
            b32 in_c = b_true;
            b32 partial = b_false, lang_said = b_false;
            UnitLang *its = COMMON_ADD(&shared, units, unit_count, unit_cap, UnitLang);
            its->first = n;
            for (u64 q = at; q < end;) {
                u64 die_at = q;
                u32 code = (u32)uleb(sec.info.str, end, &q);
                if (!code) {
                    depth = depth ? depth - 1 : 0;
                    continue;
                }
                Abbrev *ab = 0;
                for (u32 k = 0; k < na && !ab; k++)
                    if (abbrevs[k].code == code)
                        ab = &abbrevs[k];
                if (!ab)
                    break;
                Die d = {
                    .off = (u32)die_at, .tag = (u16)ab->tag, .depth = (u8)Min(depth, 255u), .size = ~0ull, .value = -1
                };
                b32 high_offset = b_false, bad = b_false;
                u32 holder = 0, imports = 0;
                partial = partial || ab->tag == T_partial_unit;
                u32 pieces_at = df->piece_count;
                for (u32 k = 0; k < ab->count && !bad; k++) {
                    AbbrevAttr *aa = &attrs[ab->first + k];
                    FormValue v;
                    if (!form_read(&cu, aa->form, aa->implicit, &q, &v)) {
                        bad = b_true;
                        break;
                    }
                    switch (aa->name) {
                    case 0x03:
                        d.name = v.s;
                        break;
                    case 0x49:
                        d.type = (u32)v.u;
                        break;
                    case 0x31:
                    case 0x47:
                        d.origin = (u32)v.u;
                        break;
                    case 0x1d: /* containing_type: of a Rust vtable's type, whose it is */
                        holder = (u32)v.u;
                        break;
                    case 0x15: /* discr, a variant part's */
                        d.origin = (u32)v.u;
                        break;
                    case 0x16: /* discr_value, a variant's */
                        d.value = (i64)v.u;
                        d.decl = 1;
                        /* (in so many bytes: data1, data2, data4) */
                        d.encoding = aa->form == 0x0b ? 1 : aa->form == 0x05 ? 2 : aa->form == 0x06 ? 4 : 0;
                        break;
                    case 0x0b:
                        d.size = v.u;
                        break;
                    case 0x3c:
                        d.decl = (u8)(v.u != 0);
                        break;
                    case 0x3e:
                        d.encoding = (u32)v.u;
                        break;
                    case 0x11:
                        d.low = v.u;
                        if (ab->tag == T_compile_unit)
                            cu.low = v.u;
                        break;
                    case 0x55: /* ranges */
                        if (ab->tag == T_subprogram || ab->tag == T_inlined || ab->tag == T_lexical)
                            ranges_read(a, df, &cu, aa->form, v.u);
                        break;
                    case 0x12:
                        d.high = v.u;
                        high_offset = v.kind != 5;
                        break;
                    case 0x0d: /* bit_size: a bit field, not said */
                        if (ab->tag == T_member)
                            d.value = -2;
                        break;
                    case 0x38: /* data_member_location: a constant, or DW_OP_plus_uconst */
                        if (d.value == -2)
                            break;
                        if (v.kind == 1)
                            d.value = (i64)v.u;
                        else if (v.kind == 3 && v.block_len && v.block[0] == 0x23) {
                            u64 z = 1;
                            d.value = (i64)uleb(v.block, v.block_len, &z);
                        }
                        break;
                    case 0x40: /* frame_base: the canonical frame address, or the frame pointer's register */
                        if (v.kind == 3 && v.block_len == 1)
                            d.loc = v.block[0] == 0x9c                           ? L_cfa
                                    : Arch_IsFpRegister(Arch_Here(), v.block[0]) ? L_fp
                                    : v.block[0] == 0x50 + Arch_Here()->dwarf_sp ? L_sp
                                                                                 : L_none;
                        /* DW_OP_call_frame_cfa, DW_OP_consts N, DW_OP_plus: clang's, of a function that moves its stack
                         * pointer for what it calls */
                        if (v.kind == 3 && v.block_len >= 4 && v.block[0] == 0x9c && v.block[1] == 0x11 &&
                            v.block[v.block_len - 1] == 0x22) {
                            u64 z = 2;
                            i64 off = sleb(v.block, v.block_len, &z);
                            if (z == v.block_len - 1) {
                                d.loc = L_cfa;
                                d.addr = (u64)off;
                            }
                        }
                        break;
                    case 0x02: /* location: a global's, DW_OP_addr or DW_OP_addrx alone; a local's, from its
                                * frame's base (DW_OP_fbreg and nothing after) */
                        if (v.kind == 3 && v.block_len >= 2 && v.block[0] == 0x91) {
                            u64 z = 1;
                            i64 off = sleb(v.block, v.block_len, &z);
                            if (z == v.block_len) {
                                d.value = off;
                                d.loc = L_frame;
                            }
                            break;
                        }
                        if (v.kind == 3 && v.block_len >= 2 &&
                            (v.block[0] == 0x70 + Arch_Here()->dwarf_fp ||
                             v.block[0] == 0x70 + Arch_Here()->dwarf_sp)) { /* DW_OP_bregN, and nothing after */
                            u64 z = 1;
                            i64 off = sleb(v.block, v.block_len, &z);
                            if (z == v.block_len) {
                                d.value = off;
                                d.loc = v.block[0] == 0x70 + Arch_Here()->dwarf_fp ? L_by_fp : L_by_sp;
                            }
                            break;
                        }
                        if (v.kind == 3 && v.block_len == 1u + addr_size && v.block[0] == 0x03)
                            d.addr = GetLE(v.block + 1, addr_size);
                        else if (v.kind == 3 && v.block_len >= 2 && v.block[0] == 0xa1) {
                            u64 z = 1;
                            d.addr = addrx(&cu, uleb(v.block, v.block_len, &z));
                        }
                        break;
                    case 0x2904: /* go_runtime_type */
                        if (ab->tag != T_member && ab->tag != T_subrange && ab->tag != T_enumerator)
                            d.value = (i64)v.u;
                        break;
                    case 0x2907: /* go_closure_offset */
                        d.value = (i64)v.u;
                        d.loc = L_closure;
                        break;
                    case 0x37: /* count */
                        d.value = (i64)v.u;
                        break;
                    case 0x2f: /* upper_bound */
                        if (d.value < 0)
                            d.value = (i64)v.u + 1;
                        break;
                    case 0x18: /* import */
                        imports = (u32)v.u;
                        break;
                    case 0x1c: /* const_value (an enumerator's) */
                        d.value = (i64)v.u;
                        break;
                    case 0x3a:
                    case 0x58: /* call_file, call_line: of what was put into a function, where it is called there */
                        d.decl_file = (u32)v.u;
                        break;
                    case 0x3b:
                    case 0x59:
                        d.decl_line = (u32)v.u;
                        break;
                    case 0x10: /* stmt_list, a unit's */
                        if (ab->tag == T_compile_unit || ab->tag == T_partial_unit)
                            unit->lines = v.u;
                        break;
                    case 0x1b: /* comp_dir, a unit's */
                        if (ab->tag == T_compile_unit || ab->tag == T_partial_unit)
                            unit->dir = Str8Copy(a, v.s);
                        break;
                    case 0x13: /* language, a unit's */
                        unit->language = (u32)v.u;
                        lang = Lang_OfUnit(v.u);
                        in_c = Lang_IsC(v.u);
                        lang_said = b_true;
                        break;
                    }
                }
                if (bad)
                    break;
                if (high_offset)
                    d.high += d.low;
                if (ab->tag == T_inlined || ab->tag == T_lexical) {
                    if (d.high > d.low)
                        piece_add(a, df, d.low, d.high);
                    d.low = pieces_at;
                    d.high = df->piece_count - pieces_at;
                } else if (ab->tag == T_subprogram && df->piece_count > pieces_at) {
                    d.low = df->pieces[pieces_at].low;
                    d.high = df->pieces[pieces_at].high;
                    df->piece_count = pieces_at;
                }
                d.c = (u8)in_c;
                d.lang = (u8)lang;
                b32 of_table = ab->tag == T_struct && holder;
                if (of_table && Lang_At(lang)->tables)
                    d.origin = holder;
                if (ab->children)
                    depth++;
                if (ab->tag == T_imported_unit && imports)
                    *COMMON_ADD(&shared, imports, import_count, import_cap, Import) =
                        (Import){ shared.unit_count - 1, imports };
                if (!tag_kept(ab->tag))
                    continue;
                if (n == cap) {
                    if (cap >= (1u << 24))
                        break; /* enough of it */
                    Die *more = PushArrayNoZero(a, Die, cap * 2);
                    if (n)
                        MemCopy(more, dies, (usize)n * sizeof(Die));
                    dies = more;
                    cap *= 2;
                }
                if (d.name.size)
                    d.name = Str8Copy(a, d.name);
                if (of_table && partial && !lang_said)
                    *COMMON_ADD(&shared, tables, table_count, table_cap, OfTable) = (OfTable){ n, holder };
                dies[n++] = d;
            }
            its->lang = partial && !lang_said ? LANG_UNSAID : lang;
            its->in_c = in_c;
            at = end;
        }
        df->dies = dies;
        df->count = n;
        common_told(&shared, df);
        ok = ok && n > 0;
        /* the functions by their start, the globals */
        if (ok) {
            df->fns = PushArrayNoZero(a, u32, n);
            df->globals = PushArrayNoZero(a, u32, n);
            for (u32 i = 0; i < n; i++) {
                if (dies[i].tag == T_subprogram && dies[i].high > dies[i].low)
                    df->fns[df->fn_count++] = i;
                if (dies[i].tag == T_variable && dies[i].addr)
                    df->globals[df->global_count++] = i;
            }
            Sort(df->fns, df->fn_count, sizeof(u32), fn_cmp, dies);
            Dw_Definitions(df, a);
        }
    }
    Elf_Close(&f);
    ScratchRelease(t);
    return ok;
}
