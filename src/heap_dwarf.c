/*
 * Debug info (DWARF 4 and 5): what a chunk of a program built with it is.
 *
 * A chunk from malloc says nothing of its type; the code that allocated it
 * does: `Node *n = malloc(sizeof *n)` declares a pointer whose pointee is as
 * big as the chunk. So a chunk is typed by its allocation site's function (a
 * return address in it, its call site's): of the pointers declared in it, the
 * one type of the chunk's size (or dividing it: an array). Failing that, by a
 * typed pointer to it, followed from the program's globals through the chunks
 * already typed. Its fields then by the type's members: integers, floats,
 * enums, text, pointers (to what), structs within.
 *
 * Each file's .debug_info is read once, keeping only what this needs: the
 * functions with their ranges, the variables, the types and their members, and
 * where each was declared. The lines themselves are heap_lines.c's to read.
 */

#define _GNU_SOURCE
#include "arch.h"
#include "heap_lines.h"
#include "heap_rt.h"
#include "heap_unwind.h"

#include <elf.h>
#include <string.h>
#include <zlib.h>

enum {
    T_array = 0x01,
    T_class = 0x02,
    T_enum = 0x04,
    T_param = 0x05,
    T_lexical = 0x0b,
    T_member = 0x0d,
    T_pointer = 0x0f,
    T_reference = 0x10,
    T_compile_unit = 0x11,
    T_struct = 0x13,
    T_function = 0x15, /* the type of one (subroutine_type) */
    T_typedef = 0x16,
    T_union = 0x17,
    T_inheritance = 0x1c,
    T_inlined = 0x1d,
    T_subrange = 0x21,
    T_base = 0x24,
    T_const = 0x26,
    T_enumerator = 0x28,
    T_subprogram = 0x2e,
    T_variable = 0x34,
    T_volatile = 0x35,
    T_restrict = 0x37,
    T_rvalue_ref = 0x42,
    T_atomic = 0x47,
};

typedef struct {
    u32 off; /* in .debug_info */
    u16 tag;
    u8 depth;
    u8 decl; /* a declaration only (an incomplete struct) */
    u8 c;    /* in a C unit: its structs are "struct X" (C++'s, Rust's are "X") */
    String8 name;
    u32 type;   /* its type's offset; 0 none */
    u32 origin; /* abstract_origin or specification's offset */
    u64 size;   /* byte_size; ~0 none */
    i64 value; /* a type's: Go's own description of it (go_type), -1 none; a member's offset (-1 none, a bit field too); a subrange's count; an enumerator's value */
    u64 low, high, addr; /* a function's range; a global's address */
    u32 encoding;
    u8 loc; /* where it is: a function's frame base (L_cfa, L_fp); a variable's place from it (L_frame: value) */
    u32 decl_file, decl_line; /* where it is declared: the file's number in its unit's table; line 0: not said */
} Die;

/* a compilation unit: where its line table begins (~0: it has none), and the directory it was compiled in */
typedef struct {
    u32 off; /* in .debug_info */
    u64 lines;
    String8 dir;
} Unit;

enum {
    L_none,
    L_cfa,     /* the frame base is the canonical frame address (GCC's) */
    L_fp,      /* ... the frame pointer (clang's) */
    L_frame,   /* a variable at the frame base and an offset (DW_OP_fbreg), the offset in value */
    L_closure, /* one that a Go closure holds (DW_AT_go_closure_offset), its offset in value */
};

/* a type a reader can pick, and its size, worked out once */
typedef struct {
    u32 die;
    u64 size;
} PickType;

typedef struct {
    String8 path;
    Die *dies;
    u32 count;
    u32 *fns; /* the functions with a range, by low */
    u32 fn_count;
    u32 *globals; /* the variables with an address */
    u32 global_count;
    Unit *units; /* by off */
    u32 unit_count;
    LineSections lines; /* read when a line is first asked for (lines_read) */
    b32 lines_read;
    PickType *types; /* those a reader can pick from, by name, each once (dw_types); 0: not looked for yet */
    u32 type_count;
} DwFile;

#define DW_FILES 32

/* a type the reader picked for a chunk, or for all of a call site's */
typedef struct {
    u64 place, born; /* a chunk's address and birth; or a call site (`site`) */
    b32 site;
    u32 file; /* in DwState.files */
    i64 type; /* -1: taken back */
} Choice;

typedef struct {
    DwFile files[DW_FILES];
    u32 file_count;
    String8 none[DW_FILES]; /* files with no debug info (looked at once) */
    u32 none_count;
    RtCache typed;  /* a chunk's address -> what it was typed: (file << 48) | (count << 32) | die */
    RtCache inside; /* addresses inside chunks followed from (once each) */
    u64 walked_ms;  /* when the chunks were last typed by pointers (not again for a while) */
    /* the files' unwind tables, each read when a frame of its code is first asked for (Dwarf_FrameBase) */
    String8 unwind_path[DW_FILES];
    UnwindTables unwind[DW_FILES];
    u32 unwind_count;
    Choice *choices;
    u32 choice_count, choice_cap;
} DwState;

/* ---- reading ---- */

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

/* a section of a file, by name; one compressed with zlib (Go's, a distribution's) inflated into the arena */
/* where a section is in the program's memory, as the file has it; 0 if it is in none, or there is none such */
internal u64 elf_section_address(String8 f, char const *name) {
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

internal String8 elf_section(Arena *arena, String8 f, char const *name) {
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

/* a file's .debug_info, what is kept of it; false if it has none (or not readable) */
internal b32 dw_read(Arena *a, String8 path, DwFile *df) {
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
        Sections sec = { elf_section(t.arena, f, ".debug_info"),        elf_section(t.arena, f, ".debug_abbrev"),
                         elf_section(t.arena, f, ".debug_str"),         elf_section(t.arena, f, ".debug_line_str"),
                         elf_section(t.arena, f, ".debug_str_offsets"), elf_section(t.arena, f, ".debug_addr") };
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

/* ---- types ---- */

internal i64 dw_at(DwFile *df, u32 off) {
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

/* a type with its typedefs and qualifiers seen through */
internal i64 dw_strip(DwFile *df, i64 i) {
    for (u32 guard = 0; i >= 0 && guard < 32; guard++) {
        u16 tag = df->dies[i].tag;
        if (tag != T_typedef && tag != T_const && tag != T_volatile && tag != T_restrict && tag != T_atomic)
            return dw_complete(df, i);
        i = df->dies[i].type ? dw_at(df, df->dies[i].type) : -1;
    }
    return -1;
}

/* an array's element count: its subranges' counts multiplied (0 if not known) */
internal u64 dw_count(DwFile *df, i64 i) {
    u64 n = 1;
    b32 any = b_false;
    for (u32 k = (u32)i + 1; k < df->count && df->dies[k].depth > df->dies[i].depth; k++)
        if (df->dies[k].tag == T_subrange && df->dies[k].depth == df->dies[i].depth + 1) {
            n *= df->dies[k].value > 0 ? (u64)df->dies[k].value : 0;
            any = b_true;
        }
    return any ? n : 0;
}

internal u64 dw_size(DwFile *df, i64 i) {
    i = dw_strip(df, i);
    if (i < 0)
        return 0;
    Die *d = &df->dies[i];
    if (d->tag == T_array) {
        i64 e = d->type ? dw_at(df, d->type) : -1;
        return e >= 0 ? dw_size(df, e) * dw_count(df, i) : 0;
    }
    if (d->tag == T_pointer || d->tag == T_reference || d->tag == T_rvalue_ref)
        return d->size != ~0ull ? d->size : 8;
    return d->size != ~0ull ? d->size : 0;
}

internal String8 dw_name(Arena *arena, DwFile *df, i64 i) {
    for (u32 guard = 0; i >= 0 && guard < 16; guard++) {
        Die *d = &df->dies[i];
        i64 inner = d->type ? dw_at(df, d->type) : -1;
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
            return inner >= 0 ? Str8F(arena, "%.*s *", Str8Expand(dw_name(arena, df, inner))) : Str8Lit("void *");
        case T_array: {
            /* `int[2][3]`: each of its dimensions */
            String8 name = inner >= 0 ? dw_name(arena, df, inner) : Str8Lit("?");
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

/* ---- typing a chunk ---- */

/* the function (its DIE) a file address is in: the narrowest range holding it */
internal i64 dw_function(DwFile *df, u64 vaddr) {
    u32 lo = 0, hi = df->fn_count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (df->dies[df->fns[mid]].low <= vaddr)
            lo = mid + 1;
        else
            hi = mid;
    }
    i64 best = -1;
    for (u32 k = lo; k-- > 0 && k + 64 >= lo;) {
        Die *d = &df->dies[df->fns[k]];
        if (vaddr >= d->low && vaddr < d->high &&
            (best < 0 || d->high - d->low < df->dies[best].high - df->dies[best].low))
            best = df->fns[k];
    }
    return best;
}

/* of the pointers declared in the function at fn (its variables, parameters, those of what it inlined),
 * the one pointee type as big as size, or that many times; -1 if none or more than one. *count: how many */
internal i64 dw_site_type(DwFile *df, i64 fn, u64 size, u64 *count) {
    i64 exact = -1, divides = -1;
    b32 exact_many = b_false, divides_many = b_false;
    u64 div_n = 0;
    for (u32 k = (u32)fn + 1; k < df->count && df->dies[k].depth > df->dies[fn].depth; k++) {
        Die *v = &df->dies[k];
        if (v->tag != T_variable && v->tag != T_param)
            continue;
        u32 type = v->type;
        if (!type && v->origin) {
            i64 o = dw_at(df, v->origin);
            type = o >= 0 ? df->dies[o].type : 0;
        }
        i64 t = type ? dw_strip(df, dw_at(df, type)) : -1;
        if (t < 0 || df->dies[t].tag != T_pointer || !df->dies[t].type)
            continue;
        i64 pointee = dw_at(df, df->dies[t].type), core = dw_strip(df, pointee);
        if (core < 0)
            continue;
        u16 tag = df->dies[core].tag;
        if (tag != T_struct && tag != T_class && tag != T_union)
            continue; /* a struct's: a pointer to char or int says too little */
        u64 tsize = dw_size(df, pointee);
        if (!tsize)
            continue;
        if (tsize == size) {
            if (exact >= 0 && dw_strip(df, exact) != core)
                exact_many = b_true;
            exact = pointee;
        } else if (size % tsize == 0 && size / tsize >= 2) {
            if (divides >= 0 && dw_strip(df, divides) != core)
                divides_many = b_true;
            divides = pointee;
            div_n = size / tsize;
        }
    }
    if (exact >= 0 && !exact_many) {
        *count = 1;
        return exact;
    }
    if (exact < 0 && divides >= 0 && !divides_many) {
        *count = div_n;
        return divides;
    }
    return -1;
}

internal DwState *dw_state(Proc *p) {
    b32 fresh;
    DwState *s = Rt_Kept(p, "dwarf", sizeof(DwState), &fresh);
    if (fresh) {
        s->typed = Rt_CacheMake(Rt_KeptArena(p), 1 << 16);
        s->inside = Rt_CacheMake(Rt_KeptArena(p), 1 << 14);
    }
    return s;
}

internal DwFile *dw_file(Proc *p, DwState *s, String8 path) {
    for (u32 i = 0; i < s->file_count; i++)
        if (Str8Match(s->files[i].path, path))
            return &s->files[i];
    for (u32 i = 0; i < s->none_count; i++)
        if (Str8Match(s->none[i], path))
            return 0;
    Arena *a = Rt_KeptArena(p);
    if (s->file_count < DW_FILES && dw_read(a, Str8Copy(a, path), &s->files[s->file_count]))
        return &s->files[s->file_count++];
    if (s->none_count < DW_FILES)
        s->none[s->none_count++] = Str8Copy(a, path);
    return 0;
}

/* the chunk starting at addr, if one does: its index */
internal i64 chunk_starting(Chunk const *chunks, u32 n, u64 addr) {
    u32 lo = SortedFrom(chunks, n, addr, addr);
    return lo < n && chunks[lo].addr == addr ? (i64)lo : -1;
}

/* the chunk an address is in, if one holds it: its index */
internal i64 chunk_holding(Chunk const *chunks, u32 n, u64 addr) {
    u32 lo = SortedAfter(chunks, n, addr, addr);
    return lo && addr < chunks[lo - 1].addr + chunks[lo - 1].size ? (i64)lo - 1 : -1;
}

/* the pointers in an object of type t at addr (bytes b, n of them): each (where, its pointee type) */
typedef struct {
    u64 target;
    i64 pointee;
} DwRef;

internal void dw_refs(DwFile *df, i64 t, u8 const *b, u64 n, u64 off, DwRef *out, u32 *count, u32 max, u32 depth) {
    t = dw_strip(df, t);
    if (t < 0 || depth > 8 || *count >= max)
        return;
    Die *d = &df->dies[t];
    if (d->tag == T_pointer && d->type && off + 8 <= n) {
        u64 v = GetLE(b + off, 8);
        if (v)
            out[(*count)++] = (DwRef){ v, dw_at(df, d->type) };
    } else if (d->tag == T_struct || d->tag == T_class) {
        for (u32 k = (u32)t + 1; k < df->count && df->dies[k].depth > d->depth && *count < max; k++)
            if ((df->dies[k].tag == T_member || df->dies[k].tag == T_inheritance) &&
                df->dies[k].depth == d->depth + 1 && df->dies[k].value >= 0)
                dw_refs(df, dw_at(df, df->dies[k].type), b, n, off + (u64)df->dies[k].value, out, count, max,
                        depth + 1);
    } else if (d->tag == T_array && d->type) {
        i64 e = dw_at(df, d->type);
        u64 es = dw_size(df, e), c = dw_count(df, t);
        for (u64 i = 0; es && i < c && off + i * es < n && *count < max; i++)
            dw_refs(df, e, b, n, off + i * es, out, count, max, depth + 1);
    }
}

/* whether a type may hold a pointer (its members', its elements') */
internal b32 dw_has_pointers(DwFile *df, i64 t, u32 depth) {
    t = dw_strip(df, t);
    if (t < 0 || depth > 8)
        return b_false;
    Die *d = &df->dies[t];
    if (d->tag == T_pointer || d->tag == T_reference || d->tag == T_rvalue_ref)
        return b_true;
    if (d->tag == T_array)
        return d->type && dw_has_pointers(df, dw_at(df, d->type), depth + 1);
    if (d->tag == T_struct || d->tag == T_class || d->tag == T_union)
        for (u32 k = (u32)t + 1; k < df->count && df->dies[k].depth > d->depth; k++)
            if ((df->dies[k].tag == T_member || df->dies[k].tag == T_inheritance) &&
                df->dies[k].depth == d->depth + 1 && dw_has_pointers(df, dw_at(df, df->dies[k].type), depth + 1))
                return b_true;
    return b_false;
}

/* a file's unwind tables, read once (empty: it has none) */
internal UnwindTables const *dw_unwind(Proc *p, String8 path) {
    DwState *s = dw_state(p);
    for (u32 i = 0; i < s->unwind_count; i++)
        if (Str8Match(s->unwind_path[i], path))
            return &s->unwind[i];
    if (s->unwind_count == DW_FILES)
        return 0;
    Arena *kept = Rt_KeptArena(p);
    UnwindTables *t = &s->unwind[s->unwind_count];
    s->unwind_path[s->unwind_count++] = Str8Copy(kept, path);
    ArenaTemp temp = ScratchGet(&kept, 1);
    String8 f = OS_FileRead(temp.arena, path);
    if (f.size >= sizeof(Elf64_Ehdr) && MemMatch(f.str, ELFMAG, SELFMAG)) {
        if ((usize)f.str & 15) {
            u8 *aligned = (u8 *)ArenaPushAligned(temp.arena, f.size, 16);
            MemCopy(aligned, f.str, f.size);
            f.str = aligned;
        }
        String8 section = Str8Copy(kept, elf_section(temp.arena, f, ".eh_frame"));
        *t = Unwind_Read(kept, section, elf_section_address(f, ".eh_frame"));
    }
    ScratchRelease(temp);
    return t;
}

b32 Dwarf_FrameBase(Proc *p, Mappings maps, u64 pc, u64 fp, u64 *base) {
    if (Arch_FrameBase(Arch_Here(), fp, base))
        return b_true;
    /* where the frame pointer points is where the caller's is saved: the unwind tables say how far under the
     * canonical address that is */
    String8 path;
    u64 vaddr;
    i64 offset;
    UnwindTables const *t = Proc_FileAddress(p, maps, pc, &path, &vaddr) ? dw_unwind(p, path) : 0;
    if (!t || !Unwind_Saved(t, vaddr, Arch_Here()->dwarf_fp, &offset) || offset >= 0)
        return b_false;
    *base = fp - (u64)offset;
    return b_true;
}

/* what the places of a function's variables count from, in the frame with this frame pointer, at pc */
internal b32 dw_frame_base(Proc *p, Mappings maps, DwFile *df, i64 fn, u64 pc, u64 fp, u64 *base) {
    u8 loc = df->dies[fn].loc;
    if (!loc && df->dies[fn].origin) {
        i64 o = dw_at(df, df->dies[fn].origin);
        loc = o >= 0 ? df->dies[o].loc : 0;
    }
    if (loc == L_fp) {
        *base = fp;
        return b_true;
    }
    return loc == L_cfa && Dwarf_FrameBase(p, maps, pc, fp, base);
}

/* a variable's type and name: its own, or those of what it is an instance of (inlined) */
internal i64 dw_var_type(DwFile *df, Die *v) {
    u32 type = v->type;
    if (!type && v->origin) {
        i64 o = dw_at(df, v->origin);
        type = o >= 0 ? df->dies[o].type : 0;
    }
    return type ? dw_at(df, type) : -1;
}

internal String8 dw_var_name(DwFile *df, Die *v) {
    if (v->name.size || !v->origin)
        return v->name;
    i64 o = dw_at(df, v->origin);
    return o >= 0 ? df->dies[o].name : Str8(0, 0);
}

/* the chunks typed by a pointer to them, from the globals through the chunks typed so: breadth first,
 * all that can be reached in a while, kept (later pages find them) */
internal void dw_by_pointers(Proc *p, Mappings maps, DwState *s, u32 fi, DwFile *df, Chunk const *chunks, u32 nchunks,
                             Arena *arena) {
    typedef struct {
        u64 addr, size;
        i64 type;
    } Item;
    u32 cap = 1 << 20, head = 0, tail = 0;
    Item *q = PushArrayNoZero(arena, Item, cap);
    for (u32 g = 0; g < df->global_count && tail < cap; g++) {
        Die *v = &df->dies[df->globals[g]];
        i64 t = v->type ? dw_at(df, v->type) : -1;
        u64 size = t >= 0 ? dw_size(df, t) : 0;
        u64 at = Proc_RuntimeAddress(p, maps, df->path, v->addr);
        if (size && size <= 65536 && at)
            q[tail++] = (Item){ at, size, t };
    }
    DwRef *refs = PushArrayNoZero(arena, DwRef, 4096);
    u64 start = OS_NowMs();
    u32 visits = 0;
    b32 frames_in = b_false;
    for (;; visits++) {
        if (head == tail && !frames_in) {
            /* all that the globals reach is typed: now from the variables of the functions on the threads'
             * stacks (RtFrames), for what only they point to. After the globals, since a frame's variable
             * may be one not set yet, or one of a scope left: what it says is trusted less */
            frames_in = b_true;
            b32 fresh;
            RtFrames *frames = Rt_Kept(p, "frames", sizeof(RtFrames), &fresh);
            for (u32 f = 0; f < frames->count && tail < cap; f++) {
                String8 path;
                u64 vaddr, base;
                if (!Proc_FileAddress(p, maps, frames->pc[f], &path, &vaddr) || !Str8Match(path, df->path))
                    continue;
                i64 fn = dw_function(df, vaddr);
                if (fn < 0 || !dw_frame_base(p, maps, df, fn, frames->pc[f], frames->fp[f], &base))
                    continue;
                for (u32 k = (u32)fn + 1; k < df->count && df->dies[k].depth > df->dies[fn].depth && tail < cap; k++) {
                    Die *v = &df->dies[k];
                    i64 t = v->loc == L_frame ? dw_var_type(df, v) : -1;
                    u64 size = t >= 0 ? dw_size(df, t) : 0;
                    if (size && size <= 65536 && dw_has_pointers(df, t, 0))
                        q[tail++] = (Item){ base + (u64)v->value, size, t };
                }
            }
        }
        if (head == tail || visits >= 1000000)
            break;
        if (!(visits & 1023) && OS_NowMs() - start > 400)
            break; /* enough for one page: the rest at a later one */
        Item it = q[head++];
        u8 *b = Rt_ReadBytes(p, arena, it.addr, (u32)Min(it.size, (u64)65536));
        if (!b)
            continue;
        u32 nref = 0;
        dw_refs(df, it.type, b, Min(it.size, (u64)65536), 0, refs, &nref, 4096, 0);
        for (u32 r = 0; r < nref; r++) {
            u64 ts = refs[r].pointee >= 0 ? dw_size(df, refs[r].pointee) : 0;
            if (!ts)
                continue;
            i64 c = chunk_starting(chunks, nchunks, refs[r].target);
            u64 n = 1;
            if (c >= 0 && chunks[c].size >= ts) {
                b32 found;
                u64 *slot = Rt_CacheSlot(&s->typed, chunks[c].addr, &found);
                if (!slot || *slot)
                    continue; /* typed already (a slot of 0: looked up, never typed) */
                n = chunks[c].size / ts;
                *slot = ((u64)fi << 48) | (Min(n, 0xffffull) << 32) | (u64)refs[r].pointee;
            } else if (c >= 0) {
                continue; /* smaller than what it would be: not one */
            } else {
                /* into a chunk, past its start (after a header of its allocator's, or an element of an
                 * array): as many as fit from there on, each followed; the chunk itself is not typed */
                i64 in = chunk_holding(chunks, nchunks, refs[r].target);
                if (in >= 0)
                    n = (chunks[in].addr + chunks[in].size - refs[r].target) / ts;
                b32 seen;
                u64 *mark = in >= 0 ? Rt_CacheSlot(&s->inside, refs[r].target, &seen) : 0;
                if (in >= 0 && (!mark || seen))
                    continue; /* followed from here before */
            }
            /* followed even if not a chunk of the snapshot (made since: the program goes on); it and each
             * element of it, if they may hold pointers */
            if (!dw_has_pointers(df, refs[r].pointee, 0))
                continue;
            for (u64 e = 0; e < n && e < 65536 && tail < cap; e++)
                q[tail++] = (Item){ refs[r].target + e * ts, ts, refs[r].pointee };
        }
    }
}

/* ---- fields ---- */

#define LEVELS_MAX 8

/* a struct, a union or an array whose fields are being gone through */
typedef struct {
    String8 path, type;
    u64 off, size;
    u32 part;   /* where in the parts it is; NO_FIELD: not among them yet */
    b32 partly; /* it began with fields that are not wanted */
} OpenGroup;

typedef struct {
    Proc *p;
    DwFile *df;
    Arena *arena;
    PageView const *pg;
    RtFields f;
    /* the same fields in parts, if asked for (typed): for the editor's panel */
    b32 typed;
    TypedField *parts;
    u32 part_count, part_cap;
    u32 decl_line;       /* of the struct's own member the field is in */
    Chunk const *chunks; /* to follow a pointer into, one step (0: none is followed) */
    u32 chunk_count;
    /* and of those only some, by their number in the object: what is not wanted isn't read or written out (a
     * struct may have thousands) */
    u32 seen;               /* how many came by */
    u32 keep_from, keep_to; /* the ones wanted */
    b32 finding;            /* none is wanted yet: only which one is at `at` */
    u64 at;
    u32 under; /* that one's number; NO_FIELD: not found */
    /* the structs, unions and arrays the next field is in, the outermost first. Each is a part of its own, before
     * its first field that is wanted */
    OpenGroup open[LEVELS_MAX];
    u32 level;
    b32 other; /* in a union's member that isn't its first */
} Emit;

#define NO_FIELD (~0u)

/* the group that is open at the level the next field is in; NULL at the top */
internal OpenGroup *emit_in_group(Emit *e) {
    return e->level ? &e->open[e->level - 1] : 0;
}

internal void emit_add(Emit *e, u64 off, u32 len, String8 note) {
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
    String8 name = level ? Str8Skip(path, e->open[level - 1].path.size) : path;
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
    if (!e->typed || e->finding || !path.size || e->level == LEVELS_MAX || (in && Str8Match(in->path, path)))
        return b_false;
    e->open[e->level++] = (OpenGroup){ path, type, off, size, NO_FIELD, e->seen < e->keep_from };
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
    return Rt_PageHas(e->pg, off, len);
}

internal String8 emit_base(Emit *e, Die *d, u8 const *b) {
    u64 size = d->size != ~0ull ? d->size : 0;
    switch (d->encoding) {
    case 0x02:
        return b[0] ? Str8Lit("true") : Str8Lit("false");
    case 0x04: {
        if (size == 4) {
            u32 raw = (u32)GetLE(b, 4);
            f32 v;
            MemCopy(&v, &raw, 4);
            return Rt_Real(e->arena, v, 4);
        }
        if (size == 8) {
            u64 raw = GetLE(b, 8);
            f64 v;
            MemCopy(&v, &raw, 8);
            return Rt_Real(e->arena, v, 8);
        }
        break;
    }
    case 0x05:
    case 0x0d: {
        i64 v = (i64)(GetLE(b, (u32)size) << (64 - size * 8)) >> (64 - size * 8);
        return Str8F(e->arena, "%lld", (long long)v);
    }
    case 0x06:
    case 0x08: {
        u8 c = b[0];
        int number = d->encoding == 0x06 ? (int)(i8)c : (int)c; /* 200 is -56 only if it has a sign */
        return c >= 32 && c < 127 ? Str8F(e->arena, "%d '%c'", number, (char)c) : Str8F(e->arena, "%d", number);
    }
    case 0x07:
    case 0x0e:
    case 0x10:
        return Str8F(e->arena, "%llu", (unsigned long long)GetLE(b, (u32)size));
    }
    return Str8F(e->arena, "0x%llx", (unsigned long long)GetLE(b, (u32)Min(size, 8ull)));
}

/* a member of a struct by name: its DIE; -1 if none */
internal i64 dw_member(DwFile *df, i64 t, char const *name) {
    for (u32 k = (u32)t + 1; k < df->count && df->dies[k].depth > df->dies[t].depth; k++)
        if (df->dies[k].tag == T_member && df->dies[k].depth == df->dies[t].depth + 1 &&
            Str8Match(df->dies[k].name, Str8C(name)))
            return k;
    return -1;
}

/* Go's strings and slices, as its debug info has them (a struct "string" of str and len, a struct "[]T"
 * of array, len and cap): a string's text, a slice's length and room, as Go's runtime types say them */
internal b32 emit_go(Emit *e, i64 core, u64 off, String8 path) {
    DwFile *df = e->df;
    Die *d = &df->dies[core];
    if (d->c || !d->name.size)
        return b_false;
    if (Str8Match(d->name, Str8Lit("string")) && d->size == 16 && dw_member(df, core, "str") >= 0 &&
        dw_member(df, core, "len") >= 0) {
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
        emit_add(e, off, 16,
                 Str8F(e->arena, "%.*s = \"%.*s\"%s (string, %llu bytes)", Str8Expand(path),
                       Str8Expand(text ? Rt_Text(e->arena, text, want, want) : Str8Lit("")), len > want ? "..." : "",
                       (unsigned long long)len));
        return b_true;
    }
    if (Str8HasPrefix(d->name, Str8Lit("[]")) && d->size == 24 && dw_member(df, core, "array") >= 0 &&
        dw_member(df, core, "len") >= 0 && dw_member(df, core, "cap") >= 0) {
        if (!emit_in(e, off, 24) || emit_skips(e, off, 24))
            return b_true;
        u8 const *b = Rt_PageAt(e->pg, off);
        u64 len = GetLE(b + 8, 8), cap = GetLE(b + 16, 8);
        if (e->typed)
            emit_part(e, Value_Pointer, off, 8, path, Str8(0, 0),
                      Str8F(e->arena, "%.*s, len %llu, cap %llu", Str8Expand(d->name), (unsigned long long)len,
                            (unsigned long long)cap));
        emit_add(e, off, 8,
                 Str8F(e->arena, "%.*s (%.*s, len %llu, cap %llu) ->", Str8Expand(path), Str8Expand(d->name),
                       (unsigned long long)len, (unsigned long long)cap));
        emit_add(e, off + 8, 8, Str8F(e->arena, "%.*s: len %llu", Str8Expand(path), (unsigned long long)len));
        emit_add(e, off + 16, 8, Str8F(e->arena, "%.*s: cap %llu", Str8Expand(path), (unsigned long long)cap));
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
        emit_part(e, Value_Real, off, (u32)size, path, emit_base(e, d, b), type);
    } else if (yes_no) {
        TypedField *part = emit_part(e, Value_Bool, off, (u32)size, path, emit_base(e, d, b), type);
        part->names = Str8Lit("false:0,true:1");
    } else if (letter) {
        String8 shown = b[0] >= 32 && b[0] < 127 ? Str8F(e->arena, "%.*s '%c'", Str8Expand(type), b[0]) : type;
        String8 value = Str8F(e->arena, "%d", d->encoding == 0x06 ? (int)(i8)b[0] : (int)b[0]);
        emit_part(e, Value_Number, off, 1, path, value, shown);
    } else {
        emit_part(e, Value_Number, off, (u32)size, path, emit_base(e, d, b), type);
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
internal String8 text_shown(Arena *arena, u8 const *b, u64 n) {
    return is_text(b, n) ? Str8Copy(arena, Str8((u8 *)b, n)) : Rt_Text(arena, b, n, n);
}

/* n chars at off (b: the `len` of them that were read), in parts: a text, to be written as one if all of it is shown */
internal void emit_letters(Emit *e, u8 const *b, u64 off, u64 n, u64 len, String8 path) {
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
              Str8F(e->arena, "\"%.*s\"%s", Str8Expand(text_shown(e->arena, b, shown)), shown < text ? "..." : ""),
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

internal void emit_type(Emit *e, i64 t, u64 off, String8 path, u32 depth);

/* what a pointer leads to, said short: text, a number, or a struct's first values; empty if not known.
 * Only into a live chunk that has room for it: elsewhere a pointer may be an old one */
internal String8 pointer_leads(Emit *e, i64 pointee, u64 to) {
    enum {
        FIRST = 3,
        TEXT_MAX = 48,
        READ_MAX = 1024,
        LOOKED_AT = 64 /* fields: the first may all be pointers */
    };
    i64 core = dw_strip(e->df, pointee), in = chunk_holding(e->chunks, e->chunk_count, to);
    u64 size = dw_size(e->df, pointee);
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
        return Str8F(e->arena, "\"%.*s\"%s", Str8Expand(text_shown(e->arena, bytes, len)), cut ? "..." : "");
    }
    PageView view = { bytes, want, 0, 0, want };
    Emit there = { .p = e->p, .df = e->df, .arena = e->arena, .pg = &view, .typed = b_true, .keep_to = LOOKED_AT };
    emit_type(&there, pointee, 0, Str8(0, 0), 0);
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

internal void emit_type(Emit *e, i64 t, u64 off, String8 path, u32 depth) {
    DwFile *df = e->df;
    i64 core = dw_strip(df, t);
    u64 size = dw_size(df, t);
    if (emit_done(e) || core < 0 || depth > 12 || off >= e->pg->to || (size && off + size <= e->pg->from))
        return;
    Die *d = &df->dies[core];
    switch (d->tag) {
    case T_struct:
    case T_class:
    case T_union:
        if (d->tag == T_struct && emit_go(e, core, off, path))
            break;
        b32 opened = emit_open(e, path, dw_name(e->arena, df, t), off, size), other = e->other;
        u32 union_members = 0;
        for (u32 k = (u32)core + 1; k < df->count && df->dies[k].depth > d->depth; k++) {
            Die *m = &df->dies[k];
            if ((m->tag != T_member && m->tag != T_inheritance) || m->depth != d->depth + 1 || !m->type)
                continue;
            if (depth == 0)
                e->decl_line = m->decl_line;
            if (m->value == -2 && e->typed && !emit_skips(e, off, 0))
                emit_part(e, Value_Other, off, 0, Str8F(e->arena, "%.*s.%.*s", Str8Expand(path), Str8Expand(m->name)),
                          Str8Lit("(bit field)"), dw_name(e->arena, df, dw_at(df, m->type)));
            i64 place = d->tag == T_union && m->value == -1 && !m->decl
                            ? 0
                            : m->value; /* (GCC says none of a union's; a declared one is C++'s static) */
            if (place < 0)
                continue; /* a bit field, or a static member */
            if (m->tag == T_inheritance) {
                /* a base class: its members as this one's */
                emit_type(e, dw_at(df, m->type), off + (u64)place, path, depth + 1);
                continue;
            }
            String8 name = m->name.size ? m->name : Str8Lit("(anonymous)");
            e->other = other || (d->tag == T_union && union_members++ > 0);
            emit_type(e, dw_at(df, m->type), off + (u64)place,
                      Str8F(e->arena, "%.*s.%.*s", Str8Expand(path), Str8Expand(name)), depth + 1);
            if (d->tag == T_union && !e->typed)
                break; /* its first member only: which one it holds is not known */
        }
        e->other = other;
        if (opened)
            emit_close(e, d->tag == T_union ? Str8Lit("one of these") : Str8(0, 0));
        break;
    case T_array: {
        i64 el = d->type ? dw_at(df, d->type) : -1;
        i64 ec = el >= 0 ? dw_strip(df, el) : -1;
        u64 es = el >= 0 ? dw_size(df, el) : 0, n = dw_count(df, core);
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
        b32 grouped = (!letters || dim_count > 1) && emit_open(e, path, dw_name(e->arena, df, t), off, size);
        String8 count_said = grouped ? Str8F(e->arena, "%llu of them", (unsigned long long)n) : Str8(0, 0);
        if (letters) {
            u64 each = dims[dim_count - 1];
            if (grouped)
                count_said = Str8F(e->arena, "%llu of them", (unsigned long long)(n / each));
            u64 first = off < e->pg->from ? (e->pg->from - off) / each : 0;
            for (u64 i = first; i < n / each && off + i * each < e->pg->to && !emit_done(e); i++) {
                u64 at = off + i * each;
                if (!emit_in(e, at, 1) || emit_skips(e, at, each))
                    continue;
                u8 const *b = Rt_PageAt(e->pg, at);
                u64 len = Min(each, e->pg->base + e->pg->got - at), text = 0;
                while (text < len && b[text])
                    text++; /* to its end, or its 0 */
                String8 name = index_path(e->arena, path, dims, dim_count - 1, i);
                if (e->typed)
                    emit_letters(e, b, at, each, len, name);
                emit_add(e, at, (u32)len,
                         Str8F(e->arena, "%.*s = \"%.*s\" (char[%llu])", Str8Expand(name),
                               Str8Expand(Rt_Text(e->arena, b, text, 80)), (unsigned long long)each));
            }
            if (grouped)
                emit_close(e, count_said);
            break;
        }
        u64 first = off < e->pg->from ? (e->pg->from - off) / es : 0;
        for (u64 i = first; i < n && off + i * es < e->pg->to && i < first + 4096 && !emit_done(e); i++)
            emit_type(e, el, off + i * es, index_path(e->arena, path, dims, dim_count, i), depth + 1);
        if (grouped)
            emit_close(e, count_said);
        break;
    }
    case T_pointer:
    case T_reference:
    case T_rvalue_ref:
        if (emit_in(e, off, 8) && !emit_skips(e, off, 8)) {
            String8 type = dw_name(e->arena, df, t);
            if (e->typed) {
                u64 to = GetLE(Rt_PageAt(e->pg, off), 8);
                TypedField *part = emit_part(e, Value_Pointer, off, 8, path, Str8(0, 0), type);
                if (to && d->type && e->chunk_count)
                    part->leads = pointer_leads(e, dw_at(df, d->type), to);
            }
            emit_add(e, off, 8,
                     Str8Match(type, path) ? Str8F(e->arena, "%.*s ->", Str8Expand(path))
                                           : Str8F(e->arena, "%.*s (%.*s) ->", Str8Expand(path), Str8Expand(type)));
        }
        break;
    case T_enum: {
        if (!emit_in(e, off, size) || !size || size > 8 || emit_skips(e, off, size))
            break;
        i64 v = (i64)GetLE(Rt_PageAt(e->pg, off), (u32)size);
        u64 bits = size < 8 ? (1ull << (size * 8)) - 1 : ~0ull; /* -1 is as wide as the field, and no wider */
        String8 named = Str8(0, 0);
        for (u32 k = (u32)core + 1; k < df->count && df->dies[k].depth > d->depth && !named.size; k++)
            if (df->dies[k].tag == T_enumerator && ((u64)(df->dies[k].value ^ v) & bits) == 0)
                named = df->dies[k].name;
        if (e->typed) {
            TypedField *part =
                emit_part(e, Value_Enum, off, (u32)size, path,
                          named.size ? named : Str8F(e->arena, "%lld", (long long)v), dw_name(e->arena, df, t));
            part->names = enum_names(e->arena, df, core);
        }
        emit_add(e, off, (u32)size,
                 named.size ? Str8F(e->arena, "%.*s = %.*s (%lld)", Str8Expand(path), Str8Expand(named), (long long)v)
                            : Str8F(e->arena, "%.*s = %lld", Str8Expand(path), (long long)v));
        break;
    }
    case T_base:
        if (size > 8 && e->typed && emit_in(e, off, size) && !emit_skips(e, off, size))
            emit_part(e, Value_Other, off, (u32)size, path,
                      Str8F(e->arena, "not read: %llu bytes wide", (unsigned long long)size), dw_name(e->arena, df, t));
        if (!size || size > 8 || !emit_in(e, off, size) || emit_skips(e, off, size))
            break;
        if (e->typed)
            emit_base_part(e, d, off, size, path, dw_name(e->arena, df, t));
        emit_add(e, off, (u32)size,
                 Str8F(e->arena, "%.*s = %.*s", Str8Expand(path), Str8Expand(emit_base(e, d, Rt_PageAt(e->pg, off)))));
        break;
    }
}

/* ---- a type the reader picks ("read these bytes as Account") ---- */

/* the reader's choice for a chunk: its own, else its call site's; 0 if there is none that holds */
internal Choice *choice_of(DwState *s, Chunk const *c, u64 site_pc) {
    Choice *of_site = 0;
    for (u32 i = 0; i < s->choice_count; i++) {
        Choice *x = &s->choices[i];
        b32 mine = !x->site && x->place == c->addr && x->born == c->born_ns;
        if (x->type < 0 || dw_size(&s->files[x->file], x->type) > c->size)
            continue; /* (one of a site's may be too small for it) */
        if (mine)
            return x;
        if (x->site && site_pc && x->place == site_pc)
            of_site = x;
    }
    return of_site;
}

/* as many of a type of this size as a chunk holds, if they fill it; else one, and the rest is bytes */
internal u64 choice_count(u64 chunk, u64 size) {
    return size && chunk % size == 0 ? chunk / size : 1;
}

typedef struct {
    DwFile *df;
    u32 type;
    u64 size;
} Pick;

internal int type_cmp(void const *a, void const *b, void *ctx) {
    Die const *dies = ctx;
    PickType const *x = a, *y = b;
    String8 nx = dies[x->die].name, ny = dies[y->die].name;
    int by_name = MemCmp(nx.str, ny.str, Min(nx.size, ny.size));
    if (by_name)
        return by_name;
    if (nx.size != ny.size)
        return nx.size < ny.size ? -1 : 1;
    if (x->size != y->size)
        return x->size < y->size ? -1 : 1;
    return x->die < y->die ? -1 : x->die > y->die;
}

internal b32 is_record(u16 tag) {
    return tag == T_struct || tag == T_class || tag == T_union;
}

/* a file's types that can be picked: its structs, classes and unions with a name of their own or a typedef's,
 * and its numbers. (A big C++ program has some hundred thousand: nothing here looks through all of them for one, as
 * dw_strip does for a struct that is only declared) */
internal void dw_types(Proc *p, DwFile *df) {
    if (df->types)
        return;
    Arena *kept = Rt_KeptArena(p);
    ArenaTemp t = ScratchGet(&kept, 1);
    PickType *all = PushArrayNoZero(t.arena, PickType, df->count + 1);
    u32 n = 0;
    for (u32 i = 0; i < df->count; i++) {
        Die *d = &df->dies[i];
        if (!d->name.size || d->decl || Str8Match(d->name, Str8Lit("__ARRAY_SIZE_TYPE__")))
            continue; /* (clang's, for how an array is counted) */
        Die *of = is_record(d->tag) || d->tag == T_base ? d : 0;
        if (d->tag == T_typedef) {
            i64 core = d->type ? dw_at(df, d->type) : -1;
            of = core >= 0 && is_record(df->dies[core].tag) && !df->dies[core].name.size ? &df->dies[core] : 0;
        }
        if (of && of->size && of->size != ~0ull)
            all[n++] = (PickType){ i, of->size };
    }
    Sort(all, n, sizeof(PickType), type_cmp, df->dies);
    df->types = PushArrayNoZero(kept, PickType, n + 1);
    for (u32 i = 0; i < n; i++) {
        /* (each unit that includes a header has its types once more) */
        PickType *last = df->type_count ? &df->types[df->type_count - 1] : 0;
        if (!last || last->size != all[i].size || !Str8Match(df->dies[last->die].name, df->dies[all[i].die].name))
            df->types[df->type_count++] = all[i];
    }
    ScratchRelease(t);
}

/* how well a type fits a chunk of so many bytes: it alone, several of it, a part of it; numbers after structs */
internal u32 pick_rank(Pick const *x, u64 chunk) {
    u32 fit = x->size == chunk ? 0 : chunk % x->size == 0 ? 1 : 2;
    return fit + (x->df->dies[x->type].tag == T_base ? 3 : 0);
}

internal int pick_cmp(void const *a, void const *b, void *ctx) {
    Pick const *x = a, *y = b;
    u64 chunk = *(u64 *)ctx;
    u32 rx = pick_rank(x, chunk), ry = pick_rank(y, chunk);
    if (rx != ry)
        return rx < ry ? -1 : 1;
    if (x->size != y->size)
        return x->size > y->size ? -1 : 1;
    if (x->df != y->df)
        return x->df < y->df ? -1 : 1;
    return x->type < y->type ? -1 : x->type > y->type; /* (dw_types keeps the first of a name) */
}

/* the types that fit in a chunk, the best first: of the file it was allocated in, and of the program's own */
internal u32 dw_picks(Proc *p, Mappings maps, u64 site_pc, u64 size, Arena *arena, Pick **out) {
    DwState *s = dw_state(p);
    String8 path = Str8(0, 0), program = Str8(0, 0);
    u64 vaddr;
    for (u32 i = 0; i < maps.count && !program.size; i++)
        if (maps.maps[i].executable && maps.maps[i].path.size && maps.maps[i].path.str[0] == '/')
            program = maps.maps[i].path;
    DwFile *files[2] = { 0 };
    if (site_pc && Proc_FileAddress(p, maps, site_pc - 1, &path, &vaddr))
        files[0] = dw_file(p, s, path);
    if (program.size && !Str8Match(program, path))
        files[1] = dw_file(p, s, program);
    u32 n = 0, most = 0;
    for (u32 f = 0; f < 2; f++)
        if (files[f]) {
            dw_types(p, files[f]);
            most += files[f]->type_count;
        }
    Pick *picks = PushArrayNoZero(arena, Pick, most + 1);
    for (u32 f = 0; f < 2; f++)
        for (u32 i = 0; files[f] && i < files[f]->type_count; i++) {
            PickType *x = &files[f]->types[i];
            if (x->size <= size)
                picks[n++] = (Pick){ files[f], x->die, x->size };
        }
    Sort(picks, n, sizeof(Pick), pick_cmp, &size);
    *out = picks;
    return n;
}

u32 Dwarf_Types(Proc *p, Mappings maps, u64 site_pc, u64 size, Arena *arena, TypeName **out) {
    Pick *picks;
    u32 n = dw_picks(p, maps, site_pc, size, arena, &picks);
    *out = PushArrayNoZero(arena, TypeName, n + 1);
    for (u32 i = 0; i < n; i++)
        (*out)[i] = (TypeName){ dw_name(arena, picks[i].df, picks[i].type), picks[i].size };
    return n;
}

/* does what was typed name this type: whole (2), or its beginning (1); `struct` may be left out, and capitals */
internal u32 type_named(Arena *arena, Pick const *x, String8 typed) {
    String8 names[2] = { x->df->dies[x->type].name, dw_name(arena, x->df, x->type) };
    u32 best = 0;
    for (u32 i = 0; i < 2; i++) {
        if (typed.size > names[i].size)
            continue;
        b32 same = b_true;
        for (usize k = 0; k < typed.size && same; k++) {
            u8 a = typed.str[k], b = names[i].str[k];
            same = (a >= 'A' && a <= 'Z' ? a + 32 : a) == (b >= 'A' && b <= 'Z' ? b + 32 : b);
        }
        if (same)
            best = Max(best, typed.size == names[i].size ? 2u : 1u);
    }
    return best;
}

String8 Dwarf_Chosen(Proc *p, Chunk const *c, u64 site_pc, b32 *of_site, Arena *arena) {
    DwState *s = dw_state(p);
    Choice *x = choice_of(s, c, site_pc);
    *of_site = x && x->site;
    return x ? dw_name(arena, &s->files[x->file], x->type) : Str8(0, 0);
}

b32 Dwarf_Choose(Proc *p, Mappings maps, Chunk const *c, u64 site_pc, b32 site, String8 typed, Arena *arena,
                 String8 *before, String8 *message) {
    enum {
        SAID = 8
    };
    DwState *s = dw_state(p);
    Choice *old = 0;
    u64 place = site ? site_pc : c->addr;
    for (u32 i = 0; i < s->choice_count && !old; i++) {
        Choice *x = &s->choices[i];
        if (x->site == site && x->place == place && (site || x->born == c->born_ns))
            old = x;
    }
    *before = old && old->type >= 0 ? dw_name(arena, &s->files[old->file], old->type) : Str8Lit("-");
    *message = Str8(0, 0);

    typed = Str8Trim(typed);
    Pick const *chosen = 0;
    if (!Str8Match(typed, Str8Lit("-"))) {
        Pick *picks;
        u32 n = dw_picks(p, maps, site_pc, c->size, arena, &picks), begin = 0;
        if (!n) {
            *message = Str8Lit("the program has no debug info with a type that fits (cc -g)");
            return b_false;
        }
        b32 number = typed.size > 0 && typed.size < 6;
        for (usize i = 0; i < typed.size; i++)
            number = number && typed.str[i] >= '0' && typed.str[i] <= '9';
        u64 which = number ? Str8ToU64(typed, 10) : 0;
        if (which && which <= n)
            chosen = &picks[which - 1];
        String8 several = Str8(0, 0), numbers = Str8(0, 0);
        Pick const *only = 0;
        u32 whole = 0; /* of this very name: there may be two, of two namespaces */
        for (u32 i = 0; i < n && typed.size && !number; i++) {
            u32 named = type_named(arena, &picks[i], typed);
            /* (the same one may be in both files' debug info) */
            b32 again = chosen && chosen->df != picks[i].df && chosen->size == picks[i].size;
            if (named == 2 && !again) {
                chosen = &picks[i];
                numbers = Str8F(arena, "%.*s%s%u", Str8Expand(numbers), whole++ ? ", " : "", i + 1);
            }
            if (named != 1)
                continue;
            only = &picks[i];
            if (begin++ < SAID)
                several = Str8F(arena, "%.*s%s%.*s", Str8Expand(several), several.size ? ", " : "",
                                Str8Expand(dw_name(arena, picks[i].df, picks[i].type)));
        }
        if (whole > 1) {
            *message = Str8F(arena, "%u types are called so: type the number of one in the list, %.*s", whole,
                             Str8Expand(numbers));
            return b_false;
        }
        if (!chosen && begin == 1)
            chosen = only;
        if (!chosen) {
            *message = begin ? Str8F(arena, "%u types begin so: %.*s%s", begin, Str8Expand(several),
                                     begin > SAID ? ", ..." : "")
                             : Str8F(arena,
                                     "no type of the program's that fits in %llu bytes is called so: a name, its "
                                     "beginning, or a number of the list; - takes it back",
                                     (unsigned long long)c->size);
            return b_false;
        }
    }
    if (!old) {
        if (s->choice_count == s->choice_cap) {
            u32 cap = s->choice_cap ? s->choice_cap * 2 : 16;
            Choice *more = PushArrayNoZero(Rt_KeptArena(p), Choice, cap);
            if (s->choice_count)
                MemCopy(more, s->choices, s->choice_count * sizeof(Choice));
            s->choices = more;
            s->choice_cap = cap;
        }
        old = &s->choices[s->choice_count++];
    }
    *old = (Choice){ place, site ? 0 : c->born_ns, site, chosen ? (u32)(chosen->df - s->files) : 0,
                     chosen ? (i64)chosen->type : -1 };
    return b_true;
}

/* a chunk's type, and in which file's debug info; that many of it, one after another; -1 if not known */
internal i64 dw_chunk_type(Proc *p, Mappings maps, Chunk const *c, u64 site_pc, Chunk const *chunks, u32 nchunks,
                           Arena *arena, DwFile **file, u64 *how_many, b32 *chosen) {
    DwState *s = dw_state(p);
    /* the reader's word goes before what is found */
    Choice *choice = choice_of(s, c, site_pc);
    *chosen = choice != 0;
    if (choice) {
        *file = &s->files[choice->file];
        *how_many = choice_count(c->size, dw_size(*file, choice->type));
        return choice->type;
    }
    /* typed before (by pointers): if still the chunk it was */
    b32 found;
    u64 *slot = Rt_CacheSlot(&s->typed, c->addr, &found);
    DwFile *df = 0;
    i64 type = -1;
    u64 count = 1;
    if (found && slot && *slot && (*slot >> 48) < s->file_count) {
        df = &s->files[*slot >> 48];
        type = (i64)(*slot & 0xffffffff);
        count = (*slot >> 32) & 0xffff;
        if (dw_size(df, type) * count > c->size || !count)
            type = -1, df = 0;
    }
    /* by where it was allocated */
    String8 path;
    u64 vaddr;
    if (type < 0 && site_pc && Proc_FileAddress(p, maps, site_pc - 1, &path, &vaddr) && (df = dw_file(p, s, path))) {
        i64 fn = dw_function(df, vaddr);
        if (fn >= 0)
            type = dw_site_type(df, fn, c->size, &count);
    }
    /* by a pointer to it, from the program's globals (once in a while: what is reached is kept) */
    if (type < 0 && OS_NowMs() - s->walked_ms > 5000) {
        String8 program = Str8(0, 0);
        for (u32 i = 0; i < maps.count && !program.size; i++)
            if (maps.maps[i].executable && maps.maps[i].path.size && maps.maps[i].path.str[0] == '/')
                program = maps.maps[i].path; /* the program's own file: its globals */
        DwFile *pf = program.size ? dw_file(p, s, program) : 0;
        if (pf) {
            dw_by_pointers(p, maps, s, (u32)(pf - s->files), pf, chunks, nchunks, arena);
            s->walked_ms = OS_NowMs();
            slot = Rt_CacheSlot(&s->typed, c->addr, &found);
            if (slot && *slot) {
                df = &s->files[*slot >> 48];
                type = (i64)(*slot & 0xffffffff);
                count = (*slot >> 32) & 0xffff;
            }
        }
    }
    *file = df;
    *how_many = count;
    return df ? type : -1;
}

u32 Dwarf_ChunkFields(Proc *p, Mappings maps, Chunk const *c, u64 site_pc, Chunk const *chunks, u32 nchunks,
                      PageView const *page, Arena *arena, ChunkField **out, String8 *what) {
    DwFile *df;
    u64 count;
    b32 chosen;
    i64 type = dw_chunk_type(p, maps, c, site_pc, chunks, nchunks, arena, &df, &count, &chosen);
    *what = Str8(0, 0);
    if (type < 0)
        return 0;
    String8 name = dw_name(arena, df, type);
    *what = count > 1 ? Str8F(arena, "%.*s[%llu]", Str8Expand(name), (unsigned long long)count) : name;
    if (chosen)
        *what = Str8F(arena, "%.*s, as you chose", Str8Expand(*what));
    Emit e = { .p = p, .df = df, .arena = arena, .pg = page };
    u64 ts = dw_size(df, type);
    i64 core = dw_strip(df, type);
    if (count > 1 && ts == 1 && core >= 0 && df->dies[core].tag == T_base &&
        (df->dies[core].encoding == 0x06 || df->dies[core].encoding == 0x08) && page->from < count &&
        page->base <= page->from) {
        /* chars: its text, as one */
        u8 const *b = Rt_PageAt(page, page->from);
        u64 len = Min(count, page->base + page->got) - page->from, text = 0;
        while (text < len && b[text])
            text++;
        emit_add(&e, page->from, (u32)len,
                 Str8F(arena, "\"%.*s\" (%.*s)", Str8Expand(Rt_Text(arena, b, text, 120)), Str8Expand(*what)));
        *out = e.f.items;
        return e.f.count;
    }
    for (u64 i = 0; i < count && ts; i++) {
        u64 off = i * ts;
        if (off >= page->to)
            break;
        if (off + ts <= page->from)
            continue;
        String8 root = count > 1 ? Str8F(arena, "[%llu]", (unsigned long long)i) : name;
        emit_type(&e, type, off, root, 0);
    }
    *out = e.f.items;
    return e.f.count;
}

/* ---- a chunk's object, in parts, and where things are in the source ---- */

/* the unit a DIE is in */
internal Unit const *dw_unit(DwFile *df, u32 die_off) {
    u32 after = SortedAfter(df->units, df->unit_count, off, die_off);
    return after ? &df->units[after - 1] : 0;
}

/* a file's line tables, read once */
internal LineSections const *dw_lines(Proc *p, DwFile *df) {
    if (!df->lines_read) {
        df->lines_read = b_true;
        Arena *kept = Rt_KeptArena(p);
        ArenaTemp t = ScratchGet(&kept, 1);
        String8 f = OS_FileRead(t.arena, df->path);
        if (f.size >= sizeof(Elf64_Ehdr) && MemMatch(f.str, ELFMAG, SELFMAG)) {
            if ((usize)f.str & 15) {
                u8 *aligned = (u8 *)ArenaPushAligned(t.arena, f.size, 16);
                MemCopy(aligned, f.str, f.size);
                f.str = aligned;
            }
            df->lines.line = Str8Copy(kept, elf_section(t.arena, f, ".debug_line"));
            df->lines.line_str = Str8Copy(kept, elf_section(t.arena, f, ".debug_line_str"));
        }
        ScratchRelease(t);
    }
    return &df->lines;
}

b32 Dwarf_Object(Proc *p, Mappings maps, Chunk const *c, u64 site_pc, Chunk const *chunks, u32 nchunks, u64 at,
                 u32 most, b32 follow, Arena *arena, TypedObject *out) {
    enum {
        OBJECT_MAX = 65536
    };
    MemZero(out, sizeof(*out));
    DwFile *df;
    u64 count;
    b32 chosen;
    i64 type = dw_chunk_type(p, maps, c, site_pc, chunks, nchunks, arena, &df, &count, &chosen);
    u64 size = type >= 0 ? dw_size(df, type) : 0;
    if (!size)
        return b_false;
    /* chars one after another are one thing, a text */
    i64 letter = size == 1 && count > 1 ? dw_strip(df, type) : -1;
    if (letter >= 0 && df->dies[letter].tag == T_base &&
        (df->dies[letter].encoding == 0x06 || df->dies[letter].encoding == 0x08)) {
        u32 len = (u32)Min(count, (u64)OBJECT_MAX);
        u8 *bytes = Rt_ReadBytes(p, arena, c->addr, len);
        PageView view = { bytes, len, 0, 0, len };
        Emit e = { .p = p, .df = df, .arena = arena, .pg = &view, .typed = b_true };
        if (bytes)
            emit_letters(&e, bytes, 0, count, len, Str8(0, 0));
        *out = (TypedObject){ .type = Str8F(arena, "%.*s[%llu]", Str8Expand(dw_name(arena, df, type)),
                                            (unsigned long long)count),
                              .count = 1,
                              .chosen = chosen,
                              .size = count,
                              .fields = e.parts,
                              .field_count = e.part_count };
        return b_true;
    }
    u64 index = Min(at / size, count - 1);
    out->type = dw_name(arena, df, type);
    out->chosen = chosen;
    out->count = count;
    out->index = index;
    out->off = index * size;
    out->size = size;

    /* the one the place is in; of a very big one, what is around that place */
    u64 in = at > out->off ? Min(at - out->off, size - 1) : 0;
    u64 from = size > OBJECT_MAX && in > OBJECT_MAX / 2 ? (in - OBJECT_MAX / 2) & ~15ull : 0;
    u32 len = (u32)Min(size - from, (u64)OBJECT_MAX);
    u8 *bytes = Rt_ReadBytes(p, arena, c->addr + out->off + from, len);
    if (bytes) {
        PageView view = { bytes, len, from, from, from + len };
        /* which field the place is in, then those around it */
        Emit find = { .p = p,
                      .df = df,
                      .arena = arena,
                      .pg = &view,
                      .typed = b_true,
                      .finding = b_true,
                      .at = at - out->off,
                      .under = NO_FIELD };
        emit_type(&find, type, 0, Str8(0, 0), 0);
        u32 first = find.under != NO_FIELD && find.under > most / 2 ? find.under - most / 2 : 0;
        Emit e = {
            .p = p, .df = df, .arena = arena, .pg = &view, .typed = b_true, .keep_from = first, .keep_to = first + most
        };
        if (follow) {
            e.chunks = chunks;
            e.chunk_count = nchunks;
        }
        emit_type(&e, type, 0, Str8(0, 0), 0);
        out->fields = e.parts;
        out->field_count = e.part_count;
        out->before = first;
        out->more = e.seen > e.keep_to;
        for (u32 i = 0; i < e.part_count; i++)
            e.parts[i].off += out->off;
    }

    i64 core = dw_strip(df, type);
    Die const *d = core >= 0 ? &df->dies[core] : 0;
    Unit const *unit = d && d->decl_line ? dw_unit(df, d->off) : 0;
    if (unit && unit->lines != ~0ull) {
        out->decl_path = Lines_File(dw_lines(p, df), unit->lines, unit->dir, d->decl_file, arena);
        out->decl_line = d->decl_line;
    }
    return b_true;
}

b32 Dwarf_Line(Proc *p, Mappings maps, u64 pc, Arena *arena, String8 *file, u32 *line) {
    String8 path;
    u64 vaddr;
    DwFile *df = Proc_FileAddress(p, maps, pc, &path, &vaddr) ? dw_file(p, dw_state(p), path) : 0;
    i64 fn = df ? dw_function(df, vaddr) : -1;
    Unit const *unit = fn >= 0 ? dw_unit(df, df->dies[fn].off) : 0;
    return unit && unit->lines != ~0ull && Lines_At(dw_lines(p, df), unit->lines, unit->dir, vaddr, arena, file, line);
}

/* ---- a struct's layout, for a runtime ---- */

u64 Dwarf_Layout(Proc *p, String8 path, String8 type, char const *const *members, u32 n, i64 *offs, u32 *sizes) {
    for (u32 m = 0; m < n; m++)
        offs[m] = -1, sizes[m] = 0;
    DwState *s = dw_state(p);
    DwFile *df = dw_file(p, s, path);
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
            i64 mt = df->dies[found].type ? dw_at(df, df->dies[found].type) : -1;
            if (!rest.size) {
                offs[m] = off;
                sizes[m] = mt >= 0 ? (u32)dw_size(df, mt) : 0;
            }
            at = mt >= 0 ? dw_strip(df, mt) : -1;
        }
    }
    return dw_size(df, t);
}

/* ---- a frame's variables ---- */

u32 Dwarf_FrameFields(Proc *p, Mappings maps, u64 pc, u64 fp, u64 frame, PageView const *page, Arena *arena,
                      ChunkField **out) {
    DwState *s = dw_state(p);
    String8 path;
    u64 vaddr, base;
    DwFile *df = Proc_FileAddress(p, maps, pc, &path, &vaddr) ? dw_file(p, s, path) : 0;
    i64 fn = df ? dw_function(df, vaddr) : -1;
    if (fn < 0 || !dw_frame_base(p, maps, df, fn, pc, fp, &base))
        return 0;
    Emit e = { .p = p, .df = df, .arena = arena, .pg = page };
    for (u32 k = (u32)fn + 1; k < df->count && df->dies[k].depth > df->dies[fn].depth; k++) {
        Die *v = &df->dies[k];
        i64 t = v->loc == L_frame ? dw_var_type(df, v) : -1;
        u64 at = base + (u64)v->value;
        String8 name = dw_var_name(df, v);
        if (t < 0 || at < frame || !name.size)
            continue;
        emit_type(&e, t, at - frame, name, 0);
    }
    *out = e.f.items;
    return e.f.count;
}

/* ---- the variables and the types, as a tree ---- */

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

internal i64 die_type(DwFile *df, Die const *d) {
    return d->type ? dw_at(df, d->type) : -1;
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
        is.name = dw_name(t->arena, df, die);
        if (core >= 0) {
            Die *d = &df->dies[core];
            if (core != die)
                is.bare = tree_type(t, core);
            if (!is.described_at && d->value > 0 && d->tag != T_array)
                is.described_at = (u64)d->value;
            is.size = dw_size(df, core);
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
                is.count = dw_count(df, core);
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
    DwFile *df = dw_file(p, dw_state(p), path);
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
        i64 of = !d->type && d->origin ? dw_at(df, d->origin) : -1;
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
    DwFile *df = Proc_FileAddress(p, maps, pc, &path, &vaddr) ? dw_file(p, dw_state(p), path) : 0;
    i64 fn = df ? dw_function(df, vaddr) : -1;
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
