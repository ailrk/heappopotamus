/*
 * A file's debug info read, once: its sections (an ELF file's, inflated if they are compressed), and of .debug_info the
 * entries that are kept, with what is kept of each: functions with their ranges, variables, types and their members.
 */

#define _GNU_SOURCE
#include "heap_dwarf.h"
#include "arch.h"

#include <elf.h>
#include <string.h>
#include <zlib.h>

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
    i64 v = 0;
    u32 shift = 0;
    u8 x = 0;
    while (*at < n && shift < 64) {
        x = b[(*at)++];
        v |= (i64)(x & 0x7f) << shift;
        shift += 7;
        if (!(x & 0x80))
            break;
    }
    if (shift < 64 && (x & 0x40))
        v |= -((i64)1 << shift);
    return v;
}

typedef struct {
    String8 info, abbrev, str, line_str, str_offsets, addr;
} Sections;

u64 Elf_SectionAddress(String8 f, char const *name) {
    Elf64_Ehdr *eh = (Elf64_Ehdr *)f.str;
    if (eh->e_shoff + (u64)eh->e_shnum * sizeof(Elf64_Shdr) > f.size || eh->e_shstrndx >= eh->e_shnum)
        return 0;
    Elf64_Shdr *sh = (Elf64_Shdr *)(f.str + eh->e_shoff), *names = &sh[eh->e_shstrndx];
    for (u32 i = 0; i < eh->e_shnum; i++)
        if (sh[i].sh_name < names->sh_size && names->sh_offset + sh[i].sh_name < f.size &&
            !strcmp((char const *)f.str + names->sh_offset + sh[i].sh_name, name))
            return sh[i].sh_addr;
    return 0;
}

String8 Elf_Section(Arena *arena, String8 f, char const *name) {
    Elf64_Ehdr *eh = (Elf64_Ehdr *)f.str;
    if (eh->e_shoff + (u64)eh->e_shnum * sizeof(Elf64_Shdr) > f.size || eh->e_shstrndx >= eh->e_shnum)
        return Str8(0, 0);
    Elf64_Shdr *sh = (Elf64_Shdr *)(f.str + eh->e_shoff);
    Elf64_Shdr *names = &sh[eh->e_shstrndx];
    for (u32 i = 0; i < eh->e_shnum; i++) {
        if (sh[i].sh_name >= names->sh_size || names->sh_offset + sh[i].sh_name >= f.size)
            continue;
        if (strcmp((char const *)f.str + names->sh_offset + sh[i].sh_name, name))
            continue;
        if (sh[i].sh_type == SHT_NOBITS || sh[i].sh_offset + sh[i].sh_size > f.size)
            return Str8(0, 0);
        String8 raw = Str8(f.str + sh[i].sh_offset, sh[i].sh_size);
        if (!(sh[i].sh_flags & SHF_COMPRESSED))
            return raw;
        Elf64_Chdr ch;
        if (raw.size < sizeof(ch))
            return Str8(0, 0);
        MemCopy(&ch, raw.str, sizeof(ch));
        if (ch.ch_type != ELFCOMPRESS_ZLIB || ch.ch_size > (1ull << 31))
            return Str8(0, 0); /* zstd: not read */
        u8 *out = PushArrayNoZero(arena, u8, ch.ch_size);
        uLongf len = (uLongf)ch.ch_size;
        if (uncompress(out, &len, raw.str + sizeof(ch), (uLong)(raw.size - sizeof(ch))) != Z_OK || len != ch.ch_size)
            return Str8(0, 0);
        return Str8(out, len);
    }
    return Str8(0, 0);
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
        v->kind = 4;
        break;
    case 0x0e:
        v->s = str_at(cu->sec->str, v->u), v->kind = 2;
        break;
    case 0x1f:
        v->s = str_at(cu->sec->line_str, v->u), v->kind = 2;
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

b32 Dw_Read(Arena *a, String8 path, DwFile *df) {
    MemZero(df, sizeof(*df));
    df->path = path;
    ArenaTemp t = ScratchGet(&a, 1);
    String8 f = OS_FileRead(t.arena, path);
    b32 ok = b_false;
    if (f.size >= sizeof(Elf64_Ehdr) && MemMatch(f.str, ELFMAG, SELFMAG) && f.str[EI_CLASS] == ELFCLASS64) {
        if ((usize)f.str & 15) {
            u8 *aligned = (u8 *)ArenaPushAligned(t.arena, f.size, 16);
            MemCopy(aligned, f.str, f.size);
            f.str = aligned;
        }
        Sections sec = { Elf_Section(t.arena, f, ".debug_info"),        Elf_Section(t.arena, f, ".debug_abbrev"),
                         Elf_Section(t.arena, f, ".debug_str"),         Elf_Section(t.arena, f, ".debug_line_str"),
                         Elf_Section(t.arena, f, ".debug_str_offsets"), Elf_Section(t.arena, f, ".debug_addr") };
        ok = sec.info.size && sec.abbrev.size;
        u32 cap = 1 << 14, n = 0;
        Die *dies = ok ? PushArrayNoZero(a, Die, cap) : 0;
        Abbrev *abbrevs = PushArrayNoZero(t.arena, Abbrev, 1 << 16);
        AbbrevAttr *attrs = PushArrayNoZero(t.arena, AbbrevAttr, 1 << 18);
        u32 unit_cap = 0;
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
            Cu cu = { &sec, cu_at, 8, 8, addr_size, version };
            if (df->unit_count == unit_cap) {
                unit_cap = unit_cap ? unit_cap * 2 : 64;
                Unit *more = PushArrayNoZero(a, Unit, unit_cap);
                if (df->unit_count)
                    MemCopy(more, df->units, df->unit_count * sizeof(Unit));
                df->units = more;
            }
            Unit *unit = &df->units[df->unit_count++];
            *unit = (Unit){ (u32)cu_at, ~0ull, { 0 } };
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
                }
            }
            /* its DIEs; its language (C's 0x01 0x02 0x0c 0x1d 0x2c) */
            u32 depth = 0;
            b32 in_c = b_true;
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
                    (u32)die_at, (u16)ab->tag, (u8)Min(depth, 255u), 0, 0, { 0 }, 0, 0, ~0ull, -1, 0, 0, 0, 0, 0, 0, 0
                };
                b32 high_offset = b_false, bad = b_false;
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
                                                                                 : L_none;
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
                    case 0x1c: /* const_value (an enumerator's) */
                        d.value = (i64)v.u;
                        break;
                    case 0x3a:
                        d.decl_file = (u32)v.u;
                        break;
                    case 0x3b:
                        d.decl_line = (u32)v.u;
                        break;
                    case 0x10: /* stmt_list, a unit's */
                        if (ab->tag == T_compile_unit)
                            unit->lines = v.u;
                        break;
                    case 0x1b: /* comp_dir, a unit's */
                        if (ab->tag == T_compile_unit)
                            unit->dir = Str8Copy(a, v.s);
                        break;
                    case 0x13: /* language, a unit's */
                        in_c = v.u == 0x01 || v.u == 0x02 || v.u == 0x0c || v.u == 0x1d || v.u == 0x2c;
                        break;
                    }
                }
                if (bad)
                    break;
                if (high_offset)
                    d.high += d.low;
                d.c = (u8)in_c;
                if (ab->children)
                    depth++;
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
                dies[n++] = d;
            }
            at = end;
        }
        df->dies = dies;
        df->count = n;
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
        }
    }
    ScratchRelease(t);
    return ok;
}
