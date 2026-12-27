#define _GNU_SOURCE
#include "heap_rt.h"
#include "arch.h"

#include <stdio.h>
#include <string.h>

/* ================================================================== */
/* .NET (CoreCLR)                                                      */
/* ================================================================== */

/*
 * CoreCLR's GC heap is between g_gc_lowest_address and g_gc_highest_address.
 * An object: its header word (the sync block's index) before it, then its
 * MethodTable, then its fields; a string or an array its length (4 bytes)
 * after its MethodTable. Its size: the MethodTable's base size, plus its
 * component size times its length if it has one. Objects follow each other
 * from a region's start; what is not one (the unused end of a thread's
 * allocation context) is skipped to the next word that is.
 *
 * A MethodTable (CoreCLR 6 to 8, stable): flags (u32: the component size in
 * the low half; 0x80000000 if it has one; its category in 0x000C0000: an
 * array 0x80000, a value type 0x40000), base
 * size (u32), flags2 and its type's token (u16s at 8, 10), its parent (+16),
 * its module (+24), its EEClass (+40, or its canonical MethodTable with the
 * low bit set), an array's element type (+48). One is taken for one only if
 * its parents lead to System.Object's (g_pObjectClass). An EEClass: its
 * MethodTable at +16, its fields' descriptions at +24: each 16 bytes, its
 * class's MethodTable, its field's token (24 bits) and flags, its offset from
 * after the MethodTable (27 bits) and its type (5 bits) - read while they
 * point back to the class.
 *
 * The names are in the assemblies' metadata (ECMA-335), read from their
 * files: a module is matched to its file by the name it keeps of itself.
 */

/* ---- an assembly's metadata: its TypeDef and Field tables ---- */

typedef struct {
    String8 path;
    u8 *strings;
    u32 strings_size;
    u8 *typedefs, *fields;
    u32 typedef_rows, field_rows;
    u32 typedef_size, field_size;
    u32 str_index; /* 2 or 4 bytes */
    u32 typedef_name_at, typedef_ns_at, field_name_at;
} Meta;

/* a file offset of an RVA, by its PE sections; ~0 if none holds it */
internal u64 pe_offset(String8 f, u32 sections, u32 nsec, u32 rva) {
    for (u32 i = 0; i < nsec; i++) {
        u8 *s = f.str + sections + i * 40;
        if (sections + i * 40 + 40 > f.size)
            break;
        u32 va = (u32)GetLE(s + 12, 4), size = (u32)GetLE(s + 8, 4), raw = (u32)GetLE(s + 20, 4);
        if (rva >= va && rva < va + size)
            return (u64)raw + (rva - va);
    }
    return ~0ull;
}

/* a coded index's size: 2 bytes if every table it may point to has fewer rows than 2^(16 - tag bits) */
internal u32 coded_size(u32 const *rows, u32 tag_bits, u32 const *tables) {
    for (u32 i = 0; tables[i] != ~0u; i++)
        if (rows[tables[i]] >= (1u << (16 - tag_bits)))
            return 4;
    return 2;
}

internal b32 meta_read(Arena *a, String8 path, Meta *m) {
    MemZero(m, sizeof(*m));
    m->path = path;
    String8 f = OS_FileRead(a, path);
    if (f.size < 0x100 || f.str[0] != 'M' || f.str[1] != 'Z')
        return b_false;
    u32 pe = (u32)GetLE(f.str + 0x3c, 4);
    if (pe + 24 > f.size || !MemMatch(f.str + pe, "PE\0\0", 4))
        return b_false;
    u32 nsec = (u32)GetLE(f.str + pe + 6, 2), opt_size = (u32)GetLE(f.str + pe + 20, 2);
    u32 opt = pe + 24, magic = (u32)GetLE(f.str + opt, 2);
    u32 dirs = opt + (magic == 0x20b ? 112 : 96), sections = opt + opt_size;
    if (dirs + 15 * 8 > f.size)
        return b_false;
    u64 cli = pe_offset(f, sections, nsec, (u32)GetLE(f.str + dirs + 14 * 8, 4));
    if (cli + 16 > f.size)
        return b_false;
    u64 root = pe_offset(f, sections, nsec, (u32)GetLE(f.str + cli + 8, 4));
    if (root + 32 > f.size || GetLE(f.str + root, 4) != 0x424A5342)
        return b_false;
    u32 vlen = (u32)GetLE(f.str + root + 12, 4);
    u64 at = root + 16 + vlen + 2;
    u32 streams = (u32)GetLE(f.str + at, 2);
    at += 2;
    u64 tables = 0;
    for (u32 i = 0; i < streams && at + 8 < f.size; i++) {
        u32 off = (u32)GetLE(f.str + at, 4), size = (u32)GetLE(f.str + at + 4, 4);
        String8 name = Str8C((char *)f.str + at + 8);
        if (Str8Match(name, Str8Lit("#~")) || Str8Match(name, Str8Lit("#-")))
            tables = root + off;
        else if (Str8Match(name, Str8Lit("#Strings"))) {
            m->strings = f.str + root + off;
            m->strings_size = size;
        }
        at += 8 + ((name.size + 4) & ~3ull);
    }
    if (!tables || !m->strings || tables + 24 > f.size)
        return b_false;
    u8 heaps = f.str[tables + 6];
    u64 valid = GetLE(f.str + tables + 8, 8);
    u32 rows[64] = { 0 };
    at = tables + 24;
    for (u32 t = 0; t < 64; t++)
        if (valid >> t & 1) {
            rows[t] = (u32)GetLE(f.str + at, 4);
            at += 4;
        }
    m->str_index = heaps & 1 ? 4 : 2;
    u32 guid = heaps & 2 ? 4 : 2, blob = heaps & 4 ? 4 : 2;
#define IDX(t)        (rows[t] < 65536 ? 2u : 4u)
#define CODED(b, ...) coded_size(rows, b, (u32[]){ __VA_ARGS__, ~0u })
    u32 module = 2 + m->str_index + 3 * guid;
    u32 typeref = CODED(2, 0x00, 0x1a, 0x23, 0x01) + 2 * m->str_index;
    m->typedef_size = 4 + 2 * m->str_index + CODED(2, 0x02, 0x01, 0x1b) + IDX(0x04) + IDX(0x06);
    u32 fieldptr = IDX(0x04);
    m->field_size = 2 + m->str_index + blob;
    m->typedef_name_at = 4;
    m->typedef_ns_at = 4 + m->str_index;
    m->field_name_at = 2;
    u64 typedefs = at + (u64)rows[0] * module + (u64)rows[1] * typeref;
    u64 fields = typedefs + (u64)rows[2] * m->typedef_size + (u64)rows[3] * fieldptr;
    if (fields + (u64)rows[4] * m->field_size > f.size)
        return b_false;
    m->typedefs = f.str + typedefs;
    m->fields = f.str + fields;
    m->typedef_rows = rows[2];
    m->field_rows = rows[4];
    return b_true;
#undef IDX
#undef CODED
}

internal String8 meta_string(Meta *m, u8 const *at) {
    u32 i = (u32)GetLE(at, m->str_index);
    if (i >= m->strings_size)
        return Str8(0, 0);
    return Str8C((char *)m->strings + i);
}

/* a TypeDef's name, with its namespace: "System.Collections.Generic.List`1" */
internal String8 meta_type(Arena *arena, Meta *m, u32 rid) {
    if (!rid || rid > m->typedef_rows)
        return Str8(0, 0);
    u8 *row = m->typedefs + (rid - 1) * m->typedef_size;
    String8 name = meta_string(m, row + m->typedef_name_at), ns = meta_string(m, row + m->typedef_ns_at);
    return ns.size ? Str8F(arena, "%.*s.%.*s", Str8Expand(ns), Str8Expand(name)) : name;
}

internal String8 meta_field(Meta *m, u32 rid) {
    if (!rid || rid > m->field_rows)
        return Str8(0, 0);
    return meta_string(m, m->fields + (rid - 1) * m->field_size + m->field_name_at);
}

/* ---- the runtime ---- */

#define DN_METAS 64

typedef struct {
    b32 tried, ok;
    u64 heap_lo, heap_hi;
    u64 object_mt, string_mt, free_mt;
    Meta metas[DN_METAS];
    u32 meta_count;
    RtCache mts;     /* MethodTable* -> DnType* (as u64), or 1: not one */
    RtCache modules; /* Module* -> Meta* (as u64), or 1: none found */
} Dn;

typedef struct {
    String8 name;
    u8 type; /* its CorElementType */
    u32 offset;
} DnField;

typedef struct {
    String8 name;
    u32 base_size, component; /* its size; an array's or a string's element size (0: none) */
    u32 category;
    u64 element; /* an array's element MethodTable */
    DnField *fields;
    u32 field_count;
} DnType;

/* the runtime's globals without its symbols (a libcoreclr as shipped has none): from the table it keeps
 * for its own debugger (g_dacTable, which it exports: a word for each global, its address), each told by
 * its value. Object's MethodTable has a base size of 24 and no parent; String's has Object for its
 * parent, a base size of 22 and components of 2 bytes; free space's has components of 1 byte and no
 * parent; the heap's bounds are two globals side by side, pages apart, the widest such */
internal b32 dn_from_dac(Proc *p, Dn *d) {
    u64 table = Proc_SymbolAddress(p, Str8Lit("g_dacTable"));
    if (!table)
        return b_false;
    ArenaTemp t = ScratchGet(0, 0);
    enum {
        N = 512
    };
    /* a word for each global: where it is (the first unreadable word ends what is read of the table) */
    u64 addr[N], val[N];
    u8 *bufs[N], word[N][8], head[N][24];
    u32 want[N], got[N], n = 0;
    for (u32 i = 0; i < N; i++) {
        b32 ok;
        u64 at = Rt_ReadWord(p, table + i * 8, &ok);
        if (!ok)
            break;
        if (at > 0x10000 && Arch_IsAddress(Arch_Here(), at) && !(at & 3))
            addr[n++] = at;
    }
    for (u32 i = 0; i < n; i++)
        bufs[i] = word[i], want[i] = 8, got[i] = 0;
    Proc_ReadMany(p, addr, bufs, want, got, n);
    for (u32 i = 0; i < n; i++)
        val[i] = got[i] == 8 ? GetLE(word[i], 8) : 0;
    /* what each points to, as a MethodTable would be: its flags, its base size, its parent */
    for (u32 i = 0; i < n; i++) {
        bufs[i] = head[i], got[i] = 0;
        want[i] = val[i] > 0x10000 && !(val[i] & 7) && Arch_IsAddress(Arch_Here(), val[i]) ? 24 : 0;
    }
    Proc_ReadMany(p, val, bufs, want, got, n);
    u64 lo = 0, hi = 0;
    for (u32 i = 0; i < n; i++) {
        for (u32 j = 0; j < n; j++)
            if (addr[j] == addr[i] + 8 && val[i] > 0x10000 && val[j] > val[i] && !((val[i] | val[j]) & 4095) &&
                val[j] - val[i] >= (16u << 20) && val[j] - val[i] > hi - lo)
                lo = val[i], hi = val[j];
        if (got[i] != 24 || !want[i])
            continue;
        u32 flags = (u32)GetLE(head[i], 4), base = (u32)GetLE(head[i] + 4, 4);
        u64 parent = GetLE(head[i] + 16, 8);
        b32 parts = flags >> 31;
        if (parts && (flags & 0xffff) == 2 && base == 22 && parent)
            for (u32 j = 0; j < n; j++)
                if (val[j] == parent && got[j] == 24 && !(GetLE(head[j], 4) >> 31) && GetLE(head[j] + 4, 4) == 24 &&
                    !GetLE(head[j] + 16, 8)) {
                    d->string_mt = val[i];
                    d->object_mt = parent;
                }
        if (parts && (flags & 0xffff) == 1 && base == 24 && !parent)
            d->free_mt = val[i];
    }
    d->heap_lo = lo;
    d->heap_hi = hi;
    ScratchRelease(t);
    return hi > lo && d->object_mt && d->string_mt;
}

internal Dn *dn_of(Proc *p) {
    b32 fresh;
    Dn *d = Rt_Kept(p, "dotnet", sizeof(Dn), &fresh);
    if (!fresh)
        return d->ok ? d : 0;
    if (!dn_from_dac(p, d)) {
        /* else by their names, if the library has its symbols */
        b32 ok;
#define GLOBAL(name) Rt_ReadWord(p, Proc_SymbolAddress(p, Str8Lit(name)), &ok)
        d->heap_lo = GLOBAL("g_gc_lowest_address");
        d->heap_hi = GLOBAL("g_gc_highest_address");
        d->object_mt = GLOBAL("g_pObjectClass");
        d->string_mt = GLOBAL("g_pStringClass");
        d->free_mt = GLOBAL("g_pFreeObjectMethodTable");
#undef GLOBAL
    }
    d->mts = Rt_CacheMake(Rt_KeptArena(p), 1 << 14);
    d->modules = Rt_CacheMake(Rt_KeptArena(p), 1 << 10);
    d->ok = d->heap_hi > d->heap_lo && d->object_mt && d->string_mt;
    return d->ok ? d : 0;
}

/* a module's assembly metadata: its file the mapped .dll whose name it keeps of itself (a C string among
 * its first words); read once */
internal Meta *dn_module(Proc *p, Dn *d, u64 module) {
    b32 found;
    u64 *slot = Rt_CacheSlot(&d->modules, module, &found);
    if (found)
        return *slot > 1 ? (Meta *)*slot : 0;
    Arena *a = Rt_KeptArena(p);
    Meta *meta = 0;
    u8 *words = module ? Rt_ReadBytes(p, a, module, 64 * 8) : 0;
    Mappings maps = Proc_Maps(p, a);
    for (u32 w = 0; words && w < 64 && !meta; w++) {
        u64 v = GetLE(words + w * 8, 8);
        String8 name = v > 0x10000 ? Rt_ReadCStr(p, a, v, 128) : Str8(0, 0);
        if (name.size < 2)
            continue;
        for (u32 i = 0; i < maps.count && !meta; i++) {
            String8 path = maps.maps[i].path;
            String8 base = Str8PathBase(path);
            if (base.size != name.size + 4 || !Str8HasPrefix(base, name) ||
                !Str8Match(Str8Suffix(base, 4), Str8Lit(".dll")))
                continue;
            for (u32 k = 0; k < d->meta_count && !meta; k++)
                if (Str8Match(d->metas[k].path, path))
                    meta = &d->metas[k];
            if (!meta && d->meta_count < DN_METAS && meta_read(a, Str8Copy(a, path), &d->metas[d->meta_count]))
                meta = &d->metas[d->meta_count++];
        }
    }
    if (slot)
        *slot = meta ? (u64)meta : 1;
    return meta;
}

/* a MethodTable, if it is one (its parents lead to System.Object's): its name, size, fields */
internal DnType *dn_type(Proc *p, Dn *d, u64 mt) {
    if (!mt || (mt & 7))
        return 0;
    b32 found;
    u64 *slot = Rt_CacheSlot(&d->mts, mt, &found);
    if (found)
        return *slot > 1 ? (DnType *)*slot : 0;
    Arena *a = Rt_KeptArena(p);
    DnType *t = 0;
    u8 *m = Rt_ReadBytes(p, a, mt, 64);
    b32 is = m != 0;
    if (is && mt != d->object_mt && mt != d->free_mt) {
        is = b_false;
        u64 up = GetLE(m + 16, 8);
        for (u32 i = 0; i < 32 && up && !is; i++) {
            b32 ok;
            is = up == d->object_mt;
            up = Rt_ReadWord(p, up + 16, &ok);
        }
    }
    u32 base = is ? (u32)GetLE(m + 4, 4) : 0;
    /* a base size, even (a string's is 22: its header, MethodTable, length and terminating char) */
    if (is && base >= 16 && base < (1u << 24) && !(base & 1)) {
        t = PushStruct(a, DnType);
        u32 flags = (u32)GetLE(m, 4);
        t->base_size = base;
        t->component = flags & 0x80000000 ? flags & 0xffff : 0;
        t->category = flags & 0x000c0000; /* 0x80000 an array, 0x40000 a value type, 0xc0000 an interface */
        t->element = t->category == 0x00080000 ? GetLE(m + 48, 8) : 0;
        /* its name, from its module's metadata by its token */
        Meta *meta = dn_module(p, d, GetLE(m + 24, 8));
        u32 rid = (u32)GetLE(m + 10, 2);
        if (mt == d->free_mt)
            t->name = Str8Lit("free space (a collected object's)");
        else if (t->element) {
            DnType *e = dn_type(p, d, t->element);
            t->name = Str8F(a, "%.*s[]", Str8Expand(e ? e->name : Str8Lit("?")));
        } else
            t->name = meta ? meta_type(a, meta, rid) : Str8(0, 0);
        if (!t->name.size)
            t->name = Str8F(a, "a type of token 0x02%06x", rid);
        /* its fields, its parents' first: each class's EEClass's descriptions */
        if (!t->component && meta) {
            DnField *all = PushArrayNoZero(a, DnField, 256);
            u32 n = 0;
            for (u64 c = mt; c && n < 256;) {
                u8 *cm = Rt_ReadBytes(p, a, c, 64);
                if (!cm)
                    break;
                u64 canon = c, ee = GetLE(cm + 40, 8);
                if (ee & 1) {
                    canon = ee & ~1ull;
                    b32 ok;
                    ee = Rt_ReadWord(p, canon + 40, &ok);
                }
                Meta *cmeta = dn_module(p, d, GetLE(cm + 24, 8));
                u8 *e = ee ? Rt_ReadBytes(p, a, ee, 32) : 0;
                if (e && GetLE(e + 16, 8) == canon && cmeta) {
                    u64 list = GetLE(e + 24, 8);
                    for (u32 k = 0; list && k < 512 && n < 256; k++) {
                        u8 *fd = Rt_ReadBytes(p, a, list + k * 16, 16);
                        if (!fd || GetLE(fd, 8) != canon)
                            break;
                        u32 w1 = (u32)GetLE(fd + 8, 4), w2 = (u32)GetLE(fd + 12, 4);
                        if (w1 & (7u << 24))
                            continue; /* static, thread-static or RVA: not in an instance */
                        all[n++] = (DnField){ meta_field(cmeta, w1 & 0xffffff), (u8)(w2 >> 27), w2 & 0x7ffffff };
                    }
                }
                c = GetLE(cm + 16, 8);
                if (c == d->object_mt)
                    break;
            }
            t->fields = all;
            t->field_count = n;
        }
    }
    if (slot)
        *slot = t ? (u64)t : 1;
    return t;
}

internal u64 dn_size(DnType *t, u8 const *o, u32 have) {
    u64 size = t->base_size;
    if (t->component) {
        if (have < 12)
            return 0;
        size += (u64)t->component * GetLE(o + 8, 4);
    }
    return (size + 7) & ~7ull;
}

/* ---- fields ---- */

/* a field's size and value by its CorElementType; refs: a reference (said once read) */
internal u32 dn_elem_size(u8 type) {
    switch (type) {
    case 0x02:
    case 0x04:
    case 0x05:
        return 1;
    case 0x03:
    case 0x06:
    case 0x07:
        return 2;
    case 0x08:
    case 0x09:
    case 0x0c:
        return 4;
    }
    return 8;
}

internal b32 dn_is_ref(u8 type) {
    return type == 0x0e || type == 0x12 || type == 0x1c || type == 0x1d || type == 0x14 || type == 0x15;
}

internal String8 dn_value(Arena *arena, u8 type, u8 const *b) {
    switch (type) {
    case 0x02:
        return b[0] ? Str8Lit("true") : Str8Lit("false");
    case 0x03: {
        u32 c = (u32)GetLE(b, 2);
        return c >= 32 && c < 127 ? Str8F(arena, "'%c'", (char)c) : Str8F(arena, "'\\u%04x'", c);
    }
    case 0x04:
        return Str8F(arena, "%d", (i8)b[0]);
    case 0x05:
        return Str8F(arena, "%u", b[0]);
    case 0x06:
        return Str8F(arena, "%d", (i16)GetLE(b, 2));
    case 0x07:
        return Str8F(arena, "%u", (u32)GetLE(b, 2));
    case 0x08:
        return Str8F(arena, "%d", (i32)GetLE(b, 4));
    case 0x09:
        return Str8F(arena, "%u", (u32)GetLE(b, 4));
    case 0x0a:
    case 0x18:
        return Str8F(arena, "%lld", (long long)GetLE(b, 8));
    case 0x0b:
    case 0x19:
        return Str8F(arena, "%llu", (unsigned long long)GetLE(b, 8));
    case 0x0c: {
        u32 raw = (u32)GetLE(b, 4);
        f32 v;
        MemCopy(&v, &raw, 4);
        return Rt_Real(arena, v, 4);
    }
    case 0x0d: {
        u64 raw = GetLE(b, 8);
        f64 v;
        MemCopy(&v, &raw, 8);
        return Rt_Real(arena, v, 8);
    }
    }
    return Str8F(arena, "0x%llx", (unsigned long long)GetLE(b, 8));
}

/* a primitive array's element type, by its element's name */
internal u8 dn_prim(String8 name) {
    static char const *const names[][2] = { { "System.Boolean", "\x02" }, { "System.Char", "\x03" },
                                            { "System.SByte", "\x04" },   { "System.Byte", "\x05" },
                                            { "System.Int16", "\x06" },   { "System.UInt16", "\x07" },
                                            { "System.Int32", "\x08" },   { "System.UInt32", "\x09" },
                                            { "System.Int64", "\x0a" },   { "System.UInt64", "\x0b" },
                                            { "System.Single", "\x0c" },  { "System.Double", "\x0d" } };
    for (u32 i = 0; i < ArrayCount(names); i++)
        if (Str8Match(name, Str8C(names[i][0])))
            return (u8)names[i][1][0];
    return 0;
}

/* the object at address `at` (its MethodTable there; its header the word before), size bytes: its parts
 * that the page asks about (pg: in addresses, not offsets) */
internal void dn_object(Proc *p, Dn *d, RtFields *f, Arena *arena, DnType *t, u64 mt, PageView const *pg, u64 at,
                        u64 size) {
    u32 got = pg->got;
    u64 base = pg->base, from = pg->from, to = pg->to;
#define IN(off, len) Rt_PageHas(pg, at + (off), (len))
#define AT(off)      Rt_PageAt(pg, at + (off))
    if (IN(0, 8))
        Rt_FieldAdd(f, arena, at, 8, Str8F(arena, "its type: %.*s", Str8Expand(t->name)), 0);
    if (IN(size - 8, 8) && size >= 24)
        Rt_FieldAdd(f, arena, at + size - 8, 8,
                    Str8Lit("the next object's header (its sync block's index, its hash, a lock)"), 0);
    if (mt == d->string_mt) {
        u64 len = IN(8, 4) || (at + 12 <= base + got && at >= base) ? GetLE(AT(8), 4) : 0;
        if (IN(8, 4))
            Rt_FieldAdd(f, arena, at + 8, 4, Str8F(arena, "System.String: %llu characters", (unsigned long long)len),
                        0);
        if (len && IN(12, 2)) {
            Out o = OutMake();
            u64 n = Min(len, (u64)((base + got - (at + 12)) / 2));
            for (u64 i = 0; i < n && i < 60; i++) {
                u32 c = (u32)GetLE(AT(12 + i * 2), 2);
                OutStr(&o, c >= 32 && c < 127 && c != '"' ? Str8((u8 *)&c, 1) : Str8Lit("."));
            }
            Rt_FieldAdd(f, arena, at + 12, (u32)Min(len * 2, (u64)(base + got - (at + 12))),
                        Str8F(arena, "System.String \"%.*s\"%s", Str8Expand(OutString(&o)), len > 60 ? "..." : ""), 0);
            OutRelease(&o);
        }
    } else if (t->component) {
        u64 len = at + 12 <= base + got && at >= base ? GetLE(AT(8), 4) : 0;
        if (IN(8, 4))
            Rt_FieldAdd(f, arena, at + 8, 4,
                        Str8F(arena, "%.*s: length %llu", Str8Expand(t->name), (unsigned long long)len), 0);
        /* its elements: references, or primitives by their type's name (a struct's: left as bytes) */
        DnType *et = t->element ? dn_type(p, d, t->element) : 0;
        u8 prim = et ? dn_prim(et->name) : 0;
        b32 refs = et && et->category != 0x00040000 && t->component == 8 && !prim;
        u32 elem = t->component;
        u64 first = from > at + 16 ? (from - at - 16) / elem : 0;
        for (u64 i = first; i < len && at + 16 + i * elem < to; i++) {
            u64 off = 16 + i * elem;
            if (!IN(off, Min(elem, 8u)))
                continue;
            if (refs)
                Rt_FieldAdd(f, arena, at + off, 8,
                            Str8F(arena, "%.*s, element %llu ->", Str8Expand(t->name), (unsigned long long)i),
                            GetLE(AT(off), 8));
            else if (prim)
                Rt_FieldAdd(f, arena, at + off, elem,
                            Str8F(arena, "%.*s, element %llu: %.*s", Str8Expand(t->name), (unsigned long long)i,
                                  Str8Expand(dn_value(arena, prim, AT(off)))),
                            0);
            else if (et && et->category == 0x00040000)
                /* structs: each element's fields, at their offsets in it (as in its boxed form, after the
                 * MethodTable a box has) */
                for (u32 q = 0; q < et->field_count; q++) {
                    DnField *fd = &et->fields[q];
                    u32 n = dn_elem_size(fd->type);
                    if (fd->type == 0x11 || fd->offset + n > elem || !IN(off + fd->offset, n))
                        continue;
                    String8 what = Str8F(arena, "%.*s [%llu].%.*s", Str8Expand(t->name), (unsigned long long)i,
                                         Str8Expand(fd->name));
                    if (dn_is_ref(fd->type))
                        Rt_FieldAdd(f, arena, at + off + fd->offset, 8, Str8F(arena, "%.*s ->", Str8Expand(what)),
                                    GetLE(AT(off + fd->offset), 8));
                    else
                        Rt_FieldAdd(f, arena, at + off + fd->offset, n,
                                    Str8F(arena, "%.*s = %.*s", Str8Expand(what),
                                          Str8Expand(dn_value(arena, fd->type, AT(off + fd->offset)))),
                                    0);
                }
        }
    } else {
        for (u32 i = 0; i < t->field_count; i++) {
            DnField *fd = &t->fields[i];
            u32 n = dn_elem_size(fd->type), off = 8 + fd->offset;
            if (fd->type == 0x11 || off + n > size || !IN(off, n))
                continue; /* an embedded struct: its size is its own type's */
            if (dn_is_ref(fd->type))
                Rt_FieldAdd(f, arena, at + off, 8,
                            Str8F(arena, "%.*s.%.*s ->", Str8Expand(t->name), Str8Expand(fd->name)), GetLE(AT(off), 8));
            else
                Rt_FieldAdd(f, arena, at + off, n,
                            Str8F(arena, "%.*s.%.*s = %.*s", Str8Expand(t->name), Str8Expand(fd->name),
                                  Str8Expand(dn_value(arena, fd->type, AT(off)))),
                            0);
        }
    }
#undef IN
#undef AT
}

/* a reference, short: its type, a string's text, an array's length */
internal String8 dn_short(Proc *p, Dn *d, Arena *arena, u64 ref, u8 const *o, u32 have) {
    if (!ref)
        return Str8Lit("null");
    DnType *t = have >= 16 ? dn_type(p, d, GetLE(o, 8)) : 0;
    if (!t)
        return Str8F(arena, "0x%llx", (unsigned long long)ref);
    if (GetLE(o, 8) == d->string_mt) {
        u64 len = GetLE(o + 8, 4);
        Out out = OutMake();
        for (u64 i = 0; i < len && i < 40 && 12 + i * 2 + 2 <= have; i++) {
            u32 c = (u32)GetLE(o + 12 + i * 2, 2);
            OutStr(&out, c >= 32 && c < 127 && c != '"' ? Str8((u8 *)&c, 1) : Str8Lit("."));
        }
        String8 s = Str8F(arena, "\"%.*s\"%s", Str8Expand(OutString(&out)), len > 40 ? "..." : "");
        OutRelease(&out);
        return s;
    }
    if (t->component)
        return Str8F(arena, "%.*s (length %llu)", Str8Expand(t->name), (unsigned long long)GetLE(o + 8, 4));
    return t->name;
}

internal u32 dotnet_mapping_fields(Proc *p, u64 lo, u64 hi, PageView const *view, Arena *arena, ChunkField **out) {
    u8 const *page = view->bytes;
    u32 got = view->got;
    u64 from = view->from, to = view->to;
    Dn *d = dn_of(p);
    if (!d || hi <= d->heap_lo || lo >= d->heap_hi)
        return 0;
    /* objects are walked from where the page's region (of 4 MB, regions' least) or mapping starts */
    u64 a0 = lo + from, a1 = lo + to;
    u64 start = Max(lo, a0 & ~((4ull << 20) - 1));
    if (a1 - start > (8ull << 20))
        return 0;
    u8 *b = Rt_ReadBytes(p, arena, start, (u32)(a1 - start));
    if (!b) {
        b = PushArray(arena, u8, a1 - start);
        MemCopy(b + (a0 - start), page, got);
    }
    RtFields f = { 0 };
    u64 end = a1;
    /* an object's MethodTable is after its header word: the first at +8 from a region's start */
    for (u64 at = start + 8; at + 16 <= end;) {
        u8 const *o = b + (at - start);
        u64 mt = GetLE(o, 8);
        DnType *t = dn_type(p, d, mt);
        u64 size = t ? dn_size(t, o, (u32)(end - at)) : 0;
        if (!size) {
            /* not an object: the unused end of an allocation context; the next is on a word that is */
            u64 gap = at;
            for (at += 8; at + 16 <= end; at += 8) {
                DnType *q = dn_type(p, d, GetLE(b + (at - start), 8));
                if (q && dn_size(q, b + (at - start), (u32)(end - at)))
                    break;
            }
            if (at > a0 && gap < a1)
                Rt_FieldAdd(&f, arena, Max(gap, a0), (u32)(Min(at, a1) - Max(gap, a0)),
                            Str8Lit("no object (zeroes, or not given out yet)"), 0);
            continue;
        }
        if (at + size > a0)
            dn_object(p, d, &f, arena, t, mt, &(PageView){ b, (u32)(a1 - start), start, a0, a1 }, at, size);
        at += size;
    }
    for (u32 i = 0; i < f.count; i++)
        f.items[i].off -= lo;
    /* what each reference is, read at once */
    u32 nr = 0;
    for (u32 i = 0; i < f.count; i++)
        nr += f.ref[i] != 0;
    u64 *src = PushArrayNoZero(arena, u64, nr + 1);
    u8 **dst = PushArrayNoZero(arena, u8 *, nr + 1);
    u32 *want = PushArrayNoZero(arena, u32, nr + 1), *had = PushArray(arena, u32, nr + 1), k = 0;
    for (u32 i = 0; i < f.count; i++)
        if (f.ref[i]) {
            src[k] = f.ref[i];
            dst[k] = PushArrayNoZero(arena, u8, 104);
            want[k++] = 96;
        }
    Proc_ReadMany(p, src, dst, want, had, k);
    for (u32 i = 0, q = 0; i < f.count; i++) {
        String8 *note = &f.items[i].note;
        if (f.ref[i]) {
            *note = Str8F(arena, "%.*s %.*s", Str8Expand(*note),
                          Str8Expand(dn_short(p, d, arena, f.ref[i], dst[q], had[q])));
            q++;
        } else if (note->size && note->str[note->size - 1] == '>')
            *note = Str8F(arena, "%.*s null", Str8Expand(*note));
    }
    *out = f.items;
    return f.count;
}

internal String8 dotnet_mapping(Proc *p, Mapping const *m, Arena *arena) {
    Unused(arena);
    Dn *d = dn_of(p);
    if (d && !m->path.size && m->lo < d->heap_hi && m->hi > d->heap_lo)
        return Str8Lit(".NET GC heap");
    return Str8(0, 0);
}

internal Runtime const Runtime_Dotnet = {
    .name = "dotnet",
    .language = ".NET",
    .moves = b_true,
    .mapping = dotnet_mapping,
    .mapping_fields = dotnet_mapping_fields,
};

HEAP_RUNTIME_EXPORT(Runtime_Dotnet);
