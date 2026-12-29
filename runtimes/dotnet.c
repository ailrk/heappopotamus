#define _GNU_SOURCE
#include "heap_rt.h"
#include "arch.h"
#include "read_threads.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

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

/* ---- an assembly's metadata (ECMA-335): the tables that names, fields and nesting are in ---- */

enum {
    Tab_TypeRef = 0x01,
    Tab_TypeDef = 0x02,
    Tab_Field = 0x04,
    Tab_Constant = 0x0b,
    Tab_Nested = 0x29,
    TABS = 0x2a,
};

typedef struct {
    String8 path, name; /* its file; the assembly's name ("System.Private.CoreLib") */
    u8 whose;           /* TypeWhose */
    u64 module;         /* where the runtime has its Module; 0: not seen yet */
    u8 *strings, *blobs;
    u32 strings_size, blobs_size;
    u8 str_index, blob_index;
    struct {
        u8 *at;
        u32 rows, size;
        u8 col[9]; /* where each column begins */
    } t[TABS];
} Meta;

/* Each table's columns: a number so many bytes; S, G, B an index into the strings, the GUIDs, the blobs; t and two hex
 * digits an index into that table; a small letter one into several (meta_coded) */
internal char const *const meta_columns[TABS] = {
    [0x00] = "2SGGG",     [0x01] = "lSS",      [0x02] = "4SSat04t06", [0x03] = "t04",    [0x04] = "2SB",
    [0x05] = "t06",       [0x06] = "422SBt08", [0x07] = "t08",        [0x08] = "22S",    [0x09] = "t02a",
    [0x0a] = "fSB",       [0x0b] = "2bB",      [0x0c] = "ckB",        [0x0d] = "dB",     [0x0e] = "2eB",
    [0x0f] = "24t02",     [0x10] = "4t04",     [0x11] = "B",          [0x12] = "t02t14", [0x13] = "t14",
    [0x14] = "2Sa",       [0x15] = "t02t17",   [0x16] = "t17",        [0x17] = "2SB",    [0x18] = "2t06g",
    [0x19] = "t02hh",     [0x1a] = "S",        [0x1b] = "B",          [0x1c] = "2iSt1a", [0x1d] = "4t04",
    [0x1e] = "44",        [0x1f] = "4",        [0x20] = "422224BSS",  [0x21] = "4",      [0x22] = "444",
    [0x23] = "22224BSSB", [0x24] = "4t23",     [0x25] = "444t23",     [0x26] = "4SB",    [0x27] = "44SSj",
    [0x28] = "44Sj",      [0x29] = "t02t02",
};

/* the size of an index into one of several tables: 2 bytes, if none of them has too many rows for the bits left */
internal u32 meta_coded(u32 const *rows, char which) {
    static struct {
        char which;
        u8 bits;
        char const *tables;
    } const kinds[] = {
        { 'a', 2, "02011b" },
        { 'b', 2, "040817" },
        { 'c', 5,
          "06040102"
          "08090a00"
          "0e171411"
          "1a1b2023"
          "26272"
          "82a2c2b" },
        { 'd', 1, "0408" },
        { 'e', 2, "020620" },
        { 'f', 3, "02011a061b" },
        { 'g', 1, "1417" },
        { 'h', 1, "060a" },
        { 'i', 1, "0406" },
        { 'j', 2, "262327" },
        { 'k', 3, "060a" },
        { 'l', 2, "001a2301" },
    };
    for (u32 i = 0; i < ArrayCount(kinds); i++) {
        if (kinds[i].which != which)
            continue;
        for (char const *t = kinds[i].tables; *t; t += 2)
            if (rows[Str8ToU64(Str8(t, 2), 16)] >= 1u << (16 - kinds[i].bits))
                return 4;
    }
    return 2;
}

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

internal b32 meta_read(Arena *a, String8 path, Meta *m) {
    MemZero(m, sizeof(*m));
    m->path = path;
    m->name = Str8Chop(Str8PathBase(path), 4);
    String8 f = OS_FileRead(a, path);
    if (f.size < 0x100 || f.str[0] != 'M' || f.str[1] != 'Z')
        return b_false;
    u32 pe = (u32)GetLE(f.str + 0x3c, 4);
    if ((u64)pe + 26 > f.size || !MemMatch(f.str + pe, "PE\0\0", 4))
        return b_false;
    u32 nsec = (u32)GetLE(f.str + pe + 6, 2), opt_size = (u32)GetLE(f.str + pe + 20, 2);
    u32 opt = pe + 24, magic = (u32)GetLE(f.str + opt, 2);
    u64 dirs = opt + (magic == 0x20b ? 112 : 96);
    u32 sections = opt + opt_size;
    if (dirs + 15 * 8 > f.size)
        return b_false;
    u64 cli = pe_offset(f, sections, nsec, (u32)GetLE(f.str + dirs + 14 * 8, 4));
    if (cli >= f.size || cli + 16 > f.size)
        return b_false;
    u64 root = pe_offset(f, sections, nsec, (u32)GetLE(f.str + cli + 8, 4));
    if (root >= f.size || root + 32 > f.size || GetLE(f.str + root, 4) != 0x424A5342)
        return b_false;
    u64 at = root + 16 + GetLE(f.str + root + 12, 4) + 2;
    if (at + 2 > f.size)
        return b_false;
    u32 streams = (u32)GetLE(f.str + at, 2);
    at += 2;
    u64 tables = 0;
    for (u32 i = 0; i < streams && at + 12 < f.size; i++) {
        u64 begin = root + GetLE(f.str + at, 4), size = GetLE(f.str + at + 4, 4);
        u64 most = Min(f.size - at - 8, 32ull);
        String8 name = Str8(f.str + at + 8, 0);
        while (name.size < most && name.str[name.size])
            name.size++;
        if (begin <= f.size && size <= f.size - begin) {
            if (Str8Match(name, Str8Lit("#~")) || Str8Match(name, Str8Lit("#-")))
                tables = begin;
            else if (Str8Match(name, Str8Lit("#Strings")))
                m->strings = f.str + begin, m->strings_size = (u32)size;
            else if (Str8Match(name, Str8Lit("#Blob")))
                m->blobs = f.str + begin, m->blobs_size = (u32)size;
        }
        at += 8 + ((name.size + 4) & ~3ull);
    }
    if (!tables || !m->strings_size || tables + 24 > f.size)
        return b_false;
    u8 heaps = f.str[tables + 6];
    u64 valid = GetLE(f.str + tables + 8, 8);
    u32 rows[256] = { 0 };
    at = tables + 24;
    for (u32 t = 0; t < 64 && at + 4 <= f.size; t++)
        if (valid >> t & 1) {
            rows[t] = (u32)GetLE(f.str + at, 4);
            at += 4;
        }
    m->str_index = heaps & 1 ? 4 : 2;
    m->blob_index = heaps & 4 ? 4 : 2;
    for (u32 t = 0; t < TABS; t++) {
        u32 size = 0, col = 0;
        for (char const *c = meta_columns[t]; c && *c; c++) {
            m->t[t].col[col++] = (u8)size;
            if (*c == '2' || *c == '4')
                size += (u32)(*c - '0');
            else if (*c == 'S')
                size += m->str_index;
            else if (*c == 'G')
                size += heaps & 2 ? 4 : 2;
            else if (*c == 'B')
                size += m->blob_index;
            else if (*c == 't') {
                size += rows[Str8ToU64(Str8(c + 1, 2), 16)] < 65536 ? 2 : 4;
                c += 2;
            } else
                size += meta_coded(rows, *c);
        }
        if ((u64)rows[t] * size > f.size - Min(at, f.size))
            return b_false;
        m->t[t].at = f.str + at;
        m->t[t].rows = rows[t];
        m->t[t].size = size;
        at += (u64)rows[t] * size;
    }
    return b_true;
}

/* what a row (from 1) of a table has in a column; 0 past its end */
internal u32 meta_at(Meta const *m, u32 table, u32 row, u32 col) {
    if (!row || row > m->t[table].rows)
        return 0;
    u32 at = m->t[table].col[col],
        end = col + 1 < 9 && m->t[table].col[col + 1] ? m->t[table].col[col + 1] : m->t[table].size;
    return (u32)GetLE(m->t[table].at + (u64)(row - 1) * m->t[table].size + at, end - at);
}

internal String8 meta_string(Meta const *m, u32 i) {
    u32 n = 0;
    while (i < m->strings_size && i + n < m->strings_size && m->strings[i + n])
        n++;
    return n ? Str8(m->strings + i, n) : Str8(0, 0);
}

/* a blob: its length before it, in one, two or four bytes */
internal String8 meta_blob(Meta const *m, u32 i) {
    if (!i || i + 4 > m->blobs_size)
        return Str8(0, 0);
    u8 *b = m->blobs + i;
    u32 n = b[0], head = 1;
    if ((n & 0xc0) == 0x80)
        n = (n & 0x3f) << 8 | b[1], head = 2;
    else if (n & 0x80)
        n = (n & 0x1f) << 24 | (u32)b[1] << 16 | (u32)b[2] << 8 | b[3], head = 4;
    return n <= m->blobs_size - i - head ? Str8(b + head, n) : Str8(0, 0);
}

internal String8 meta_field(Meta const *m, u32 rid) {
    return meta_string(m, meta_at(m, Tab_Field, rid, 1));
}

/* the row of a sorted table whose column has this value; 0 if none */
internal u32 meta_find(Meta const *m, u32 table, u32 col, u32 value) {
    u32 lo = 1, hi = m->t[table].rows + 1;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (meta_at(m, table, mid, col) < value)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo <= m->t[table].rows && meta_at(m, table, lo, col) == value ? lo : 0;
}

/* the type that a nested one is written in; 0 if it is in none */
internal u32 meta_outer(Meta const *m, u32 rid) {
    return meta_at(m, Tab_Nested, meta_find(m, Tab_Nested, 0, rid), 1);
}

internal u32 meta_named(Meta const *m, String8 ns, String8 name, u32 outer) {
    for (u32 i = 1; i <= m->t[Tab_TypeDef].rows; i++)
        if (Str8Match(meta_string(m, meta_at(m, Tab_TypeDef, i, 1)), name) &&
            Str8Match(meta_string(m, meta_at(m, Tab_TypeDef, i, 2)), ns) && meta_outer(m, i) == outer)
            return i;
    return 0;
}

/* a number as a signature has it: in one, two or four bytes */
internal u32 sig_number(String8 *s) {
    u32 n = s->size ? s->str[0] : 0, more = (n & 0xc0) == 0x80 ? 1 : (n & 0x80) ? 3 : 0;
    if (s->size <= more) {
        s->size = 0;
        return 0;
    }
    n = more == 1 ? n & 0x3f : more == 3 ? n & 0x1f : n;
    for (u32 i = 1; i <= more; i++)
        n = n << 8 | s->str[i];
    *s = Str8Skip(*s, more + 1);
    return n;
}

/* ---- the runtime ---- */

#define DN_METAS 512

typedef struct DnType DnType;

typedef struct {
    String8 name;
    u8 type; /* its CorElementType */
    u32 offset;
    DnType *of; /* the class it is declared in */
    u32 token;  /* its Field row in that class's assembly */
    b32 looked;
    DnType *inside; /* a struct's own type, once looked for; 0: not known */
    Meta *enum_meta;
    u32 enum_rid;  /* an enum's, once looked for */
    DnType *maybe; /* of a Nullable: what it is of */
    u32 maybe_at;  /* and where in it that is */
} DnField;

struct DnType {
    u64 mt;
    String8 name;   /* "Shop.Pair<string, int>.Inner", for a page */
    String8 raw;    /* as the metadata has it: "Shop.Pair`2+Inner"; an array's is its elements' and "[]" */
    String8 module; /* its namespace: "Shop" */
    String8 shown;  /* without it: "Pair<string, int>.Inner" */
    String8 key;    /* the same in each run: its assembly, and its name with all namespaces */
    u8 whose;
    u32 id;                   /* its place in Dn.types */
    u32 base_size, component; /* its size; an array's or a string's element size (0: none) */
    u32 flags, category;
    u64 element; /* an array's element MethodTable */
    u32 rank;
    Meta *meta;
    u32 rid;
    DnType *args[8]; /* what a generic one is made with */
    u32 arg_count;
    DnField *fields;
    u32 field_count;
    i64 series; /* its GCDesc: so many runs of pointers; below 0: a pattern that repeats for each element */
    struct {
        u64 size, start;
    } run[64];
    b32 ends_there; /* what it holds isn't followed: all of a program hangs on it */
};

typedef struct {
    b32 ok;
    u64 tried_ms;
    b32 reads;      /* System.Object was found by its name: tokens and assemblies are where they are looked for */
    b32 wide_token; /* CoreCLR 9 and later: a MethodTable's token is in the upper 24 bits of its second flags */
    u32 major;      /* the runtime's version, of the folder it is in; 0: not said there */
    u64 heap_lo, heap_hi;
    u64 object_mt, string_mt, free_mt;
    u64 gc;     /* GcDacVars: what the collector shows debuggers; 0: not found */
    u64 counts; /* where the number of its collections is; 0: not found */
    u32 apart;  /* so many bytes from one generation's to the next */
    b32 counts_looked;
    u64 unknown;
    u32 map_at; /* where in a Module its table of TypeDefs' MethodTables is; 0: not found */
    Meta metas[DN_METAS];
    u32 meta_count;
    RtCache mts;     /* MethodTable* -> DnType* (as u64), or 1: not one */
    RtCache modules; /* Module* -> Meta* (as u64), or 1: none found */
    DnType **types;
    u32 type_count, type_cap;
    /* the objects somebody was last told of: an address they ask about later is of that moment */
    struct {
        u64 addr, when, mark;
        String8 key;
    } said[256];
    u32 said_count;
    u32 deep;     /* how many steps further a mark is being looked for */
    String8 deps; /* PROGRAM.deps.json: which assemblies are packages */
    String8 app;  /* the folder of the program */
    String8 program;
    b32 deps_looked;
    u32 long_tries; /* looks that took FIRST_MS for a copy of the heap, before there was one */
} Dn;

/* What the collector keeps for debuggers (GcDacVars, gcinterface.dac.h): its layout is versioned: major
 * version 2 is that of CoreCLR 7 to 10. One of the globals in g_dacTable is a pointer to it */
enum {
    Gc_GenerationSize = 8,
    Gc_Generations = 16,
    Gc_GenerationTable = 48,
    Gc_BackgroundState = 72,
    Gc_EphemeralSegment = 80,
    Gc_AllocAllocated = 120,
    Gc_HeapCount = 176,
    Gc_Heaps = 184,
    Gc_InvalidCount = 192,
    Gc_HeapOffsets = 240,
    Gc_GenerationOffsets = 248,
    Gc_SIZE = 256,
};

internal b32 is_gc_vars(Proc *p, u64 at) {
    u8 w[Gc_SIZE];
    u8 *to = w;
    u32 want = sizeof(w), got = 0;
    Proc_ReadMany(p, &at, &to, &want, &got, 1);
    if (got != sizeof(w) || w[0] != 2 || w[1] > 16 || GetLE(w + Gc_Generations, 8) != 5)
        return b_false;
    u64 size = GetLE(w + Gc_GenerationSize, 8);
    return size >= 64 && size <= 4096 && !(size & 7) && GetLE(w + Gc_GenerationOffsets, 8) > 0x10000;
}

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
    for (u32 i = 0; i < n && !d->gc; i++)
        if (val[i] > 0x10000 && !(val[i] & 7) && Arch_IsAddress(Arch_Here(), val[i]) && is_gc_vars(p, val[i]))
            d->gc = val[i];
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

/* a file of /proc's: it says that it is empty, and is read to its end */
internal String8 proc_text(Arena *arena, String8 path) {
    ArenaTemp t = ScratchGet(&arena, 1);
    FILE *f = fopen(Str8CStr(t.arena, path), "re");
    ScratchRelease(t);
    if (!f)
        return Str8(0, 0);
    u8 *to = PushArrayNoZero(arena, u8, KB(64));
    usize n = fread(to, 1, KB(64), f);
    fclose(f);
    return Str8(to, n);
}

internal b32 name_begins(String8 name, char const *with) {
    String8 w = Str8C(with);
    return Str8HasPrefix(name, w) && (name.size == w.size || name.str[w.size] == '.');
}

/* Whose an assembly is. The framework's are in a folder `shared/Microsoft.NETCore.App/VERSION`, not the program's; which of
 * those beside the program are packages, its .deps.json says. Without that file: by their names */
internal u8 dn_whose(Proc *p, Dn *d, String8 path, String8 name) {
    Arena *a = Rt_KeptArena(p);
    if (!d->deps_looked) {
        d->deps_looked = b_true;
        ArenaTemp t = ScratchGet(&a, 1);
        /* the program: the first argument that ends in .dll, or else the program's own file */
        String8 cmdline = proc_text(t.arena, Str8F(t.arena, "/proc/%d/cmdline", Proc_Pid(p)));
        String8 cwd = Str8F(t.arena, "/proc/%d/cwd", Proc_Pid(p)), main = { 0 };
        for (String8 rest = cmdline; rest.size && !main.size;) {
            String8 arg = Str8Eat(&rest, 0);
            if (Str8Match(Str8Suffix(arg, 4), Str8Lit(".dll")))
                main = arg.str[0] == '/' ? arg : Str8PathJoin(t.arena, cwd, arg);
        }
        if (!main.size) {
            /* (what it was started as may be a script before it) */
            char exe[4096];
            ssize_t n = readlink(Str8CStr(t.arena, Str8F(t.arena, "/proc/%d/exe", Proc_Pid(p))), exe, sizeof(exe));
            main = Str8Cat2(t.arena, n > 0 ? Str8(exe, n) : Proc_Program(p), Str8Lit(".dll"));
        }
        d->app = Str8Copy(a, Str8PathDir(main));
        d->program = Str8Copy(a, Str8Chop(Str8PathBase(main), 4));
        d->deps = OS_FileRead(a, Str8Cat2(t.arena, Str8Chop(main, 4), Str8Lit(".deps.json")));
        ScratchRelease(t);
    }
    if (Str8FindSubstr(path, Str8Lit("/shared/Microsoft.")) != STR8_NOT_FOUND || name_begins(name, "System") ||
        name_begins(name, "Microsoft") || name_begins(name, "mscorlib") || name_begins(name, "netstandard"))
        return Str8Match(name, d->program) ? Whose_Own : Whose_Library;
    if (Str8Match(name, d->program) || !d->deps.size)
        return Whose_Own;
    /* its `"NAME/1.2.3": { "type": "package"` under `libraries`; an assembly of another name is of the package that lists it */
    ArenaTemp t = ScratchGet(&a, 1);
    u8 whose = Whose_Library;
    String8 libraries = Str8Skip(d->deps, Min(Str8FindSubstr(d->deps, Str8Lit("\"libraries\"")), d->deps.size));
    usize at = Str8FindSubstr(libraries, Str8F(t.arena, "\"%.*s/", Str8Expand(name)));
    if (at != STR8_NOT_FOUND) {
        String8 entry = Str8Skip(libraries, at);
        entry = Str8Prefix(entry, Min(Str8FindByte(entry, '}'), entry.size));
        /* (`project`, and `reference`: built beside it) */
        if (Str8FindSubstr(entry, Str8Lit("\"package\"")) == STR8_NOT_FOUND)
            whose = Whose_Own;
    } else if (Str8FindSubstr(d->deps, Str8F(t.arena, "%.*s.dll\"", Str8Expand(name))) == STR8_NOT_FOUND) {
        whose = Whose_Own; /* it is not known there at all: a plugin of the program's */
    }
    ScratchRelease(t);
    return whose;
}

/* a module's assembly metadata: its file the mapped .dll whose name it keeps of itself (a C string among
 * its first words); read once */
internal Meta *dn_module(Proc *p, Dn *d, u64 module) {
    b32 found;
    u64 *slot = Rt_CacheSlot(&d->modules, module, &found);
    if (found)
        return *slot > 1 ? (Meta *)*slot : 0;
    Arena *a = Rt_KeptArena(p);
    ArenaTemp t = ScratchGet(&a, 1);
    Meta *meta = 0;
    u8 *words = module ? Rt_ReadBytes(p, t.arena, module, 64 * 8) : 0;
    Mappings maps = Proc_Maps(p, t.arena);
    for (u32 w = 0; words && w < 64 && !meta; w++) {
        u64 v = GetLE(words + w * 8, 8);
        String8 name = v > 0x10000 ? Rt_ReadCStr(p, t.arena, v, 128) : Str8(0, 0);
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
            if (!meta && d->meta_count < DN_METAS && meta_read(a, Str8Copy(a, path), &d->metas[d->meta_count])) {
                meta = &d->metas[d->meta_count++];
                meta->whose = dn_whose(p, d, meta->path, meta->name);
            }
            if (meta && !meta->module)
                meta->module = module;
        }
    }
    ScratchRelease(t);
    if (slot)
        *slot = meta ? (u64)meta : 1;
    return meta;
}

/* the Module a MethodTable's token is of. Up to CoreCLR 8 it has the one that loaded it, which for a generic one made
 * with another assembly's type is that one's; its own then is in an optional word, after those before it that it has */
internal u64 dn_module_of(Proc *p, Dn *d, u64 mt, u8 const *m) {
    u64 module = GetLE(m + 24, 8);
    u32 has = (u32)GetLE(m + 8, 2);
    if (d->wide_token || !(has & 0x10))
        return module;
    u32 before = (has & 1) + (has >> 1 & 1) + (has >> 2 & 1) + (has >> 3 & 1);
    u64 virtuals = GetLE(m + 12, 2);
    u64 at = before < 2 ? mt + 48 + before * 8 : mt + 64 + (virtuals + 7) / 8 * 8 + (before - 2) * 8;
    b32 ok;
    u64 own = Rt_ReadWord(p, at, &ok);
    return ok ? own : module;
}

internal u32 dn_token(Dn const *d, u8 const *m) {
    return d->wide_token ? (u32)GetLE(m + 8, 4) >> 8 : (u32)GetLE(m + 10, 2);
}

internal Dn *dn_of(Proc *p) {
    b32 fresh;
    Dn *d = Rt_Kept(p, "dotnet", sizeof(Dn), &fresh);
    if (d->ok)
        return d;
    /* not yet: its runtime may only be starting. It is asked again, at most each half second */
    if (!fresh && OS_NowMs() - d->tried_ms < 500)
        return 0;
    d->tried_ms = OS_NowMs();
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
    Arena *a = Rt_KeptArena(p);
    d->mts = Rt_CacheMake(a, 1 << 17);
    d->modules = Rt_CacheMake(a, 1 << 12);
    d->ok = d->heap_hi > d->heap_lo && d->object_mt && d->string_mt;
    if (!d->ok)
        return 0;
    Mappings maps = Proc_Maps(p, a);
    for (u32 i = 0; i < maps.count && !d->major; i++)
        if (Str8Match(Str8PathBase(maps.maps[i].path), Str8Lit("libcoreclr.so")))
            d->major = (u32)Str8ToU64(Str8PathBase(Str8PathDir(maps.maps[i].path)), 10);
    /* where a MethodTable has its token, and a Module its table of TypeDefs: the way that finds System.Object */
    u8 *m = Rt_ReadBytes(p, a, d->object_mt, 64);
    Meta *core = m ? dn_module(p, d, GetLE(m + 24, 8)) : 0;
    u32 rid = core ? meta_named(core, Str8Lit("System"), Str8Lit("Object"), 0) : 0;
    d->reads = rid != 0;
    if (rid) {
        d->wide_token = (u32)GetLE(m + 8, 4) >> 8 == rid && GetLE(m + 10, 2) != rid;
        for (u32 at = 8; at < 4096 && !d->map_at; at += 8) {
            b32 ok;
            u64 table = Rt_ReadWord(p, core->module + at, &ok);
            if (!ok)
                break;
            u64 v = table > 0x10000 && !(table & 7) ? Rt_ReadWord(p, table + rid * 8, &ok) : 0;
            if (v && ok && (v & ~7ull) == d->object_mt)
                d->map_at = at - 8;
        }
    }
    return d;
}

/* ---- its types ---- */

internal DnType *dn_type(Proc *p, Dn *d, u64 mt);

/* the names C# has words for */
internal String8 cs_word(String8 raw) {
    static char const *const words[][2] = {
        { "Object", "object" }, { "String", "string" }, { "Boolean", "bool" },    { "Char", "char" },
        { "SByte", "sbyte" },   { "Byte", "byte" },     { "Int16", "short" },     { "UInt16", "ushort" },
        { "Int32", "int" },     { "UInt32", "uint" },   { "Int64", "long" },      { "UInt64", "ulong" },
        { "Single", "float" },  { "Double", "double" }, { "Decimal", "decimal" }, { "IntPtr", "nint" },
        { "UIntPtr", "nuint" },
    };
    if (Str8HasPrefix(raw, Str8Lit("System.")))
        for (u32 i = 0; i < ArrayCount(words); i++)
            if (Str8Match(Str8Skip(raw, 7), Str8C(words[i][0])))
                return Str8C(words[i][1]);
    return Str8(0, 0);
}

/* `Dictionary<int, Account>.Entry`: each part takes as many of the arguments as its name says it has (Dictionary`2) */
internal String8 dn_with_args(Arena *a, DnType const *t, String8 const *parts, u32 n, b32 full) {
    Out o = OutMake();
    u32 arg = 0;
    for (u32 i = n; i--;) {
        usize tick = Str8FindByte(parts[i], '`');
        String8 name = tick == STR8_NOT_FOUND ? parts[i] : Str8Prefix(parts[i], tick);
        u32 takes = tick == STR8_NOT_FOUND ? 0 : (u32)Str8ToU64(Str8Skip(parts[i], tick + 1), 10);
        OutStr(&o, i + 1 < n ? Str8Lit(".") : Str8(0, 0));
        OutStr(&o, name);
        for (u32 k = 0; k < takes; k++, arg++) {
            DnType const *x = arg < t->arg_count ? t->args[arg] : 0;
            OutStr(&o, k ? Str8Lit(", ") : Str8Lit("<"));
            OutStr(&o, !x ? Str8Lit("?") : full ? x->name : x->shown);
        }
        OutStr(&o, takes ? Str8Lit(">") : Str8(0, 0));
    }
    String8 s = Str8Copy(a, OutString(&o));
    OutRelease(&o);
    return s;
}

internal void dn_names(Arena *a, DnType *t) {
    String8 parts[8];
    u32 n = 0;
    for (u32 rid = t->rid; rid && n < ArrayCount(parts); rid = meta_outer(t->meta, rid)) {
        parts[n++] = meta_string(t->meta, meta_at(t->meta, Tab_TypeDef, rid, 1));
        t->module = meta_string(t->meta, meta_at(t->meta, Tab_TypeDef, rid, 2));
    }
    String8 dot = t->module.size ? Str8Lit(".") : Str8(0, 0);
    String8 before = Str8Cat2(a, t->module, dot);
    t->raw = before;
    for (u32 i = n; i--;)
        t->raw = Str8Cat3(a, t->raw, parts[i], i ? Str8Lit("+") : Str8(0, 0));
    String8 word = cs_word(t->raw);
    if (word.size) /* `string` is in no namespace, as C# writes it */
        t->module = Str8(0, 0);
    t->shown = word.size ? word : dn_with_args(a, t, parts, n, b_false);
    t->name = word.size ? word : Str8Cat2(a, before, dn_with_args(a, t, parts, n, b_true));
}

/* what a generic one is made with: the last of its dictionaries, whose first words are the arguments */
internal void dn_arguments(Proc *p, Dn *d, DnType *t, u8 const *m) {
    if (t->component || !(t->flags & 0x30) || !(GetLE(m + 8, 2) & 1))
        return;
    u64 dicts = GetLE(m + 48, 8);
    b32 ok;
    u64 counts = Rt_ReadWord(p, dicts - 8, &ok);
    u32 of = (u32)(counts >> 32 & 0xffff), n = (u32)(counts >> 48);
    if (!ok || !of || of > 64 || n > ArrayCount(t->args))
        return;
    u64 own = Rt_ReadWord(p, dicts + (of - 1) * 8, &ok);
    for (u32 i = 0; ok && own && i < n; i++) {
        u64 arg = Rt_ReadWord(p, own + i * 8, &ok);
        t->args[i] = ok && !(arg & 2) ? dn_type(p, d, arg) : 0;
    }
    t->arg_count = n;
}

/* where its pointers are, as the collector knows it: words that stand before the MethodTable (gcdesc.h) */
internal void dn_series(Proc *p, DnType *t) {
    if (!(t->flags & 0x01000000))
        return;
    b32 ok;
    i64 n = (i64)Rt_ReadWord(p, t->mt - 8, &ok);
    i64 most = (i64)ArrayCount(t->run);
    if (!ok || n > most || n < -most)
        return;
    b32 all = b_true;
    u64 moves_on = 0;
    if (n < 0) {
        /* pointers, then so many bytes without: a pair of numbers each; and where the first begins */
        t->run[0].start = Rt_ReadWord(p, t->mt - 16, &all);
        for (i64 i = 0; i < -n; i++) {
            t->run[i].size = Rt_ReadWord(p, t->mt - 24 - (u64)i * 8, &ok);
            moves_on |= t->run[i].size;
            all = all && ok;
        }
    } else {
        for (i64 i = 0; i < n; i++) {
            t->run[i].size = Rt_ReadWord(p, t->mt - 24 - (u64)i * 16, &ok);
            all = all && ok;
            t->run[i].start = Rt_ReadWord(p, t->mt - 16 - (u64)i * 16, &ok);
            all = all && ok;
        }
    }
    /* (one that couldn't be read is not known. And next_ref would go through a pattern of nothing for ever) */
    if (all && (n > 0 || moves_on))
        t->series = n;
}

/* its fields, its parents' first: each class's EEClass's descriptions */
internal void dn_fields(Proc *p, Dn *d, DnType *t) {
    Arena *a = Rt_KeptArena(p);
    ArenaTemp s = ScratchGet(&a, 1);
    u64 line[32];
    u32 deep = 0;
    b32 ok = b_true;
    for (u64 c = t->mt; c && c != d->object_mt && deep < ArrayCount(line) && ok; c = Rt_ReadWord(p, c + 16, &ok))
        line[deep++] = c;
    DnField *all = PushArray(s.arena, DnField, 512);
    u32 n = 0;
    while (deep--) {
        u64 c = line[deep], canon = c;
        u8 *cm = Rt_ReadBytes(p, s.arena, c, 64);
        DnType *of = c == t->mt ? t : dn_type(p, d, c);
        if (!cm || !of || !of->meta)
            continue;
        u64 ee = GetLE(cm + 40, 8);
        if (ee & 1) {
            canon = ee & ~1ull;
            ee = Rt_ReadWord(p, canon + 40, &ok);
        }
        u8 *e = ee ? Rt_ReadBytes(p, s.arena, ee, 32) : 0;
        if (!e || GetLE(e + 16, 8) != canon)
            continue;
        u64 list = GetLE(e + 24, 8);
        for (u32 k = 0; list && k < 1024 && n < 512; k++) {
            u8 *fd = Rt_ReadBytes(p, s.arena, list + k * 16, 16);
            if (!fd || GetLE(fd, 8) != canon)
                break;
            u32 w1 = (u32)GetLE(fd + 8, 4), w2 = (u32)GetLE(fd + 12, 4);
            /* (what comes after the last may look like one: which fields the class has, its assembly says) */
            u32 rid = w1 & 0xffffff, last = of->rid < of->meta->t[Tab_TypeDef].rows
                                                ? meta_at(of->meta, Tab_TypeDef, of->rid + 1, 4)
                                                : of->meta->t[Tab_Field].rows + 1;
            if (rid < meta_at(of->meta, Tab_TypeDef, of->rid, 4) || rid >= last)
                break;
            if (w1 & (7u << 24))
                continue; /* static, thread-static or RVA: not in an instance */
            String8 name = meta_field(of->meta, rid);
            /* what the compiler called a property's own field: `<Name>k__BackingField` */
            usize close = Str8FindByte(name, '>');
            if (name.size > 2 && name.str[0] == '<' && close != STR8_NOT_FOUND && close > 1)
                name = Str8Substr(name, 1, close);
            all[n++] = (DnField){
                .name = name, .type = (u8)(w2 >> 27), .offset = w2 & 0x7ffffff, .of = of, .token = w1 & 0xffffff
            };
        }
    }
    t->fields = PushArray(a, DnField, n + 1);
    MemCopy(t->fields, all, n * sizeof(DnField));
    /* two of one name, each private in its class: `Animal.id` and `Dog.id` */
    for (u32 i = 0; i < n; i++)
        for (u32 k = 0; k < n; k++)
            if (k != i && all[k].of != all[i].of && Str8Match(all[k].name, all[i].name)) {
                t->fields[i].name = Str8Cat3(a, all[i].of->shown, Str8Lit("."), all[i].name);
                break;
            }
    t->field_count = n;
    ScratchRelease(s);
}

internal void dn_describe(Proc *p, Dn *d, DnType *t, u8 const *m) {
    Arena *a = Rt_KeptArena(p);
    if (t->mt == d->free_mt) {
        t->name = t->shown = t->raw = t->key = Str8Lit("free space (a collected object's)");
        t->whose = Whose_Runtime;
        return;
    }
    if (t->element) {
        /* a TypeDesc (a pointer's) is no MethodTable: int*[] is `?[]` */
        DnType *e = t->element & 2 ? 0 : dn_type(p, d, t->element);
        t->rank = t->category & 0x20000 ? 1 : Max((t->base_size - 24) / 8, 1u);
        String8 commas = Str8F(a, "[%.*s]", (int)Min(t->rank - 1, 31u), ",,,,,,,,,,,,,,,,,,,,,,,,,,,,,,,");
        /* int[][,] is an array of int[,]: its own brackets come before its elements' */
        usize at = e ? Str8FindByte(e->shown, '[') : 0, full = e ? Str8FindByte(e->name, '[') : 0;
        b32 deep = e && e->element;
        t->shown = !e     ? Str8Cat2(a, Str8Lit("?"), commas)
                   : deep ? Str8Cat3(a, Str8Prefix(e->shown, at), commas, Str8Skip(e->shown, at))
                          : Str8Cat2(a, e->shown, commas);
        t->name = !e     ? t->shown
                  : deep ? Str8Cat3(a, Str8Prefix(e->name, full), commas, Str8Skip(e->name, full))
                         : Str8Cat2(a, e->name, commas);
        t->raw = Str8Cat2(a, e ? e->raw : Str8Lit("?"), commas);
        t->module = e ? e->module : Str8(0, 0);
        t->whose = e ? e->whose : Whose_Library;
        t->meta = e ? e->meta : 0;
        t->key = Str8Cat2(a, e ? e->key : Str8Lit("?"), commas);
        return;
    }
    t->meta = dn_module(p, d, dn_module_of(p, d, t->mt, m));
    t->rid = dn_token(d, m);
    dn_arguments(p, d, t, m);
    if (t->meta && t->rid && t->rid <= t->meta->t[Tab_TypeDef].rows)
        dn_names(a, t);
    else {
        /* its assembly has no file: the program made it as it ran (System.Reflection.Emit: what serializers and proxies do) */
        t->name = t->shown = Str8F(a, "made at run time, no. %u", t->rid & 0xffff);
        t->raw = t->name;
    }
    t->whose = t->meta ? t->meta->whose : Whose_Library;
    String8 assembly = t->meta ? t->meta->name : Str8Lit("?");
    t->key = Str8F(a, "%.*s!%.*s", Str8Expand(assembly), Str8Expand(t->name));
    /* what waits in an `await`, an `async` method of the program's: its method's, not the library's that keeps it */
    if (Str8FindSubstr(t->raw, Str8Lit("+AsyncStateMachineBox")) != STR8_NOT_FOUND)
        for (u32 i = 0; i < t->arg_count; i++) {
            DnType const *m2 = t->args[i];
            usize open = m2 ? Str8FindByte(m2->shown, '<') : STR8_NOT_FOUND;
            usize close = open == STR8_NOT_FOUND ? open : Str8FindSubstr(m2->shown, Str8Lit(">d__"));
            if (close == STR8_NOT_FOUND || close < open)
                continue;
            t->whose = m2->whose;
            t->module = m2->module;
            t->shown = Str8F(a, "%.*s%.*s, async", Str8Expand(Str8Prefix(m2->shown, open)),
                             Str8Expand(Str8Substr(m2->shown, open + 1, close)));
        }
    /* what the runtime knows of the program's code and threads leads to everything */
    static char const *const ends[] = { "System.RuntimeType",         "System.Reflection.",
                                        "System.Threading.Thread",    "System.AppContext",
                                        "System.Runtime.Loader",      "System.Threading.ExecutionContext",
                                        "System.Threading.ThreadPool" };
    for (u32 i = 0; i < ArrayCount(ends); i++)
        t->ends_there |= Str8HasPrefix(t->raw, Str8C(ends[i]));
}

/* a MethodTable, if it is one (its parents lead to System.Object's) */
internal DnType *dn_type(Proc *p, Dn *d, u64 mt) {
    if (!mt || (mt & 7) || mt < 0x10000)
        return 0;
    b32 found;
    u64 *slot = Rt_CacheSlot(&d->mts, mt, &found);
    if (found)
        return *slot > 1 ? (DnType *)*slot : 0;
    Arena *a = Rt_KeptArena(p);
    u8 m[64], *to = m;
    u32 want = sizeof(m), got = 0;
    Proc_ReadMany(p, &mt, &to, &want, &got, 1);
    b32 is = got == sizeof(m), is_interface = b_false;
    if (is && ((u32)GetLE(m, 4) & 0x800c0000) == 0x000c0000) {
        /* an interface: no object is of it; but what a generic one is made with may be, and what an
         * array is of. Its class's description leads back to it, or to the one it shares that with */
        b32 ok;
        u64 ee = GetLE(m + 40, 8), canon = ee & 1 ? ee & ~1ull : mt;
        if (ee & 1)
            ee = Rt_ReadWord(p, canon + 40, &ok);
        is_interface = ee > 0x10000 && !(ee & 7) && Rt_ReadWord(p, ee + 16, &ok) == canon;
    }
    if (is && !is_interface && mt != d->object_mt && mt != d->free_mt) {
        is = b_false;
        u64 up = GetLE(m + 16, 8);
        for (u32 i = 0; i < 64 && up && !is; i++) {
            b32 ok;
            is = up == d->object_mt;
            up = Rt_ReadWord(p, up + 16, &ok);
        }
    }
    u32 base = is ? (u32)GetLE(m + 4, 4) : 0;
    /* a base size, even (a string's is 22: its header, MethodTable, length and terminating char) */
    if (!is || (!is_interface && (base < 16 || base >= (1u << 24) || (base & 1)))) {
        if (slot)
            *slot = 1;
        return 0;
    }
    DnType *t = PushStruct(a, DnType);
    /* known before its parts are: a type's field or argument may lead back to it */
    if (slot)
        *slot = (u64)t;
    t->mt = mt;
    t->flags = (u32)GetLE(m, 4);
    t->base_size = is_interface ? 0 : base; /* 0: no object can be one */
    t->component = t->flags & 0x80000000 ? t->flags & 0xffff : 0;
    t->category = t->flags & 0x000e0000; /* 0x80000 an array (0xa0000 of one dimension, from 0), 0x40000 a value type */
    t->element = (t->category & 0xc0000) == 0x80000 ? GetLE(m + 48, 8) : 0;
    t->name = t->shown = t->raw = t->key = Str8Lit("?");
    if (d->type_count == d->type_cap) {
        u32 cap = d->type_cap ? d->type_cap * 2 : 1024;
        DnType **more = PushArray(a, DnType *, cap);
        if (d->type_count)
            MemCopy(more, d->types, d->type_count * sizeof(*more));
        d->types = more;
        d->type_cap = cap;
    }
    t->id = d->type_count;
    d->types[d->type_count++] = t;
    dn_describe(p, d, t, m);
    dn_series(p, t);
    if (!t->component && t->meta && !is_interface)
        dn_fields(p, d, t);
    return t;
}

internal b32 is_value_type(DnType const *t) {
    return (t->category & 0xc0000) == 0x40000;
}

/* a text, or an array of plain values: what such a one is is its bytes */
internal u8 dn_prim(String8 name);
internal b32 is_bytes(Proc *p, Dn *d, DnType const *t) {
    DnType *e = t->element && !(t->element & 2) ? dn_type(p, d, t->element) : 0;
    return t->mt == d->string_mt || (e && dn_prim(e->raw));
}

/* unaligned: what the collector's description of its pointers reckons with */
internal u64 dn_raw_size(DnType const *t, u8 const *o, u32 have) {
    if (!t->component)
        return t->base_size;
    return have < 12 ? 0 : t->base_size + (u64)t->component * GetLE(o + 8, 4);
}

internal u64 dn_size(DnType const *t, u8 const *o, u32 have) {
    return (dn_raw_size(t, o, have) + 7) & ~7ull;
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

/* one letter, as UTF-8 */
internal String8 dn_letter(Arena *arena, u32 c) {
    u8 *b = PushArrayNoZero(arena, u8, 4);
    u32 n = 0;
    if (c < 0x80)
        b[n++] = (u8)c;
    else if (c < 0x800)
        b[n++] = (u8)(0xc0 | c >> 6), b[n++] = (u8)(0x80 | (c & 63));
    else if (c < 0x10000)
        b[n++] = (u8)(0xe0 | c >> 12), b[n++] = (u8)(0x80 | (c >> 6 & 63)), b[n++] = (u8)(0x80 | (c & 63));
    else
        b[n++] = (u8)(0xf0 | c >> 18), b[n++] = (u8)(0x80 | (c >> 12 & 63)), b[n++] = (u8)(0x80 | (c >> 6 & 63)),
        b[n++] = (u8)(0x80 | (c & 63));
    return Str8(b, n);
}

/* as C# writes one that is no number */
internal String8 dn_real(Arena *arena, f64 v, u32 size) {
    if (v != v)
        return Str8Lit("NaN");
    if (v - v != 0)
        return v > 0 ? Str8Lit("Infinity") : Str8Lit("-Infinity");
    return Rt_Real(arena, v, size);
}

internal String8 dn_value(Arena *arena, u8 type, u8 const *b) {
    switch (type) {
    case 0x02:
        return b[0] ? Str8Lit("true") : Str8Lit("false");
    case 0x03: {
        u32 c = (u32)GetLE(b, 2);
        return c >= 32 && (c < 0x7f || c >= 0xa1) && (c < 0xd800 || c >= 0xe000) && (c < 0x2000 || c >= 0x2010)
                   ? Str8F(arena, "'%.*s'", Str8Expand(dn_letter(arena, c)))
                   : Str8F(arena, "'\\u%04x'", c);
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
        return dn_real(arena, v, 4);
    }
    case 0x0d: {
        u64 raw = GetLE(b, 8);
        f64 v;
        MemCopy(&v, &raw, 8);
        return dn_real(arena, v, 8);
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
        u8 prim = et ? dn_prim(et->raw) : 0;
        b32 refs = et && !is_value_type(et) && t->component == 8 && !prim;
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
            else if (et && is_value_type(et))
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

/* ---- the heap, read as one ---- */

/* A piece of the heap with objects one after another: a region (from CoreCLR 7), or a segment, or a part of one */
typedef struct {
    u64 at, end, committed;
    u32 gen; /* 0 the newest; 3 the big objects', 4 the pinned ones' */
    u8 const *bytes;
    u32 first, count; /* its objects, in DnHeap.at and .type */
} DnSeg;

typedef struct {
    DnSeg *segs;
    u32 seg_count, seg_cap;
    u32 *at; /* each object: so many words from its segment's start; and its type's id */
    u32 *type;
    u32 count, cap;
    u64 free, waiting, unread; /* bytes: free between objects, given to a thread and not filled, not made out */
    u64 when;                  /* the number of the collection before it */
    b32 collected;             /* there was a collection: so the newest are told from the others */
} DnHeap;

#define DN_MOST                                                                                                        \
    ((4ull << 30) -                                                                                                    \
     4096) /* a heap that is bigger isn't read by type: a segment is read in one, and its size has 32 bits */

internal void seg_add(DnHeap *h, Arena *arena, u64 at, u64 end, u64 committed, u32 gen) {
    if (h->seg_count == h->seg_cap) {
        u32 cap = h->seg_cap ? h->seg_cap * 2 : 64;
        DnSeg *more = PushArray(arena, DnSeg, cap);
        if (h->seg_count)
            MemCopy(more, h->segs, h->seg_count * sizeof(DnSeg));
        h->segs = more;
        h->seg_cap = cap;
    }
    h->segs[h->seg_count++] = (DnSeg){ .at = at, .end = end, .committed = Max(committed, end), .gen = gen };
}

internal int by_start(void const *x, void const *y, void *ctx) {
    Unused(ctx);
    u64 a = ((DnSeg const *)x)->at, b = ((DnSeg const *)y)->at;
    return a < b ? -1 : a > b;
}

/* one of the collector's heaps (a server's has one for each processor): its five generations, each a list of segments.
 * Where one ends is in it, but for the one that is being filled, whose end the heap has */
internal b32 heap_segments(Proc *p, DnHeap *h, Arena *arena, u64 table, u64 gen_size, i32 const *gen_off, u64 filled,
                           u64 filled_end) {
    b32 ok = b_true, in_regions = gen_off[2] < 0;
    u64 start[5], from[5] = { 0 };
    for (u32 g = 0; g < 5; g++) {
        start[g] = Rt_ReadWord(p, table + g * gen_size + (u64)gen_off[1], &ok);
        if (!in_regions && ok)
            from[g] = Rt_ReadWord(p, table + g * gen_size + (u64)gen_off[2], &ok);
        if (!ok)
            return b_false;
    }
    for (u32 g = 0; g < 5; g++) {
        if (!in_regions && g < 2)
            continue; /* they are at the end of the segment being filled, of which generation 2 has the beginning */
        u64 seg = start[g];
        for (u32 i = 0; seg; i++) {
            u8 w[64], *to = w;
            u32 want = sizeof(w), got = 0;
            Proc_ReadMany(p, &seg, &to, &want, &got, 1);
            if (got != sizeof(w) || i > (1u << 20))
                return b_false;
            u64 end = GetLE(w, 8), committed = GetLE(w + 8, 8), mem = GetLE(w + 32, 8);
            if (seg == filled)
                end = filled_end;
            if (mem < 0x10000 || end < mem || end - mem > (1ull << 40))
                return b_false;
            if (!in_regions && seg == filled && from[1] >= mem && from[0] >= from[1] && end >= from[0]) {
                seg_add(h, arena, mem, from[1], 0, 2);
                seg_add(h, arena, from[1], from[0], 0, 1);
                seg_add(h, arena, from[0], end, committed, 0);
            } else {
                seg_add(h, arena, mem, end, committed, g);
            }
            seg = GetLE(w + 48, 8);
        }
    }
    return b_true;
}

internal b32 read_segments(Proc *p, Dn *d, DnHeap *h, Arena *arena) {
    u8 w[Gc_SIZE], *to = w;
    u32 want = sizeof(w), got = 0;
    if (!d->gc)
        return b_false;
    Proc_ReadMany(p, &d->gc, &to, &want, &got, 1);
    if (got != sizeof(w))
        return b_false;
#define WORD(off) GetLE(w + (off), 8)
#define INT(at)   (i32)(u32) Rt_ReadWord(p, (at), &ok)
    b32 ok = b_true;
    u64 gen_size = WORD(Gc_GenerationSize);
    i32 gen_off[3];
    for (u32 i = 0; i < 3 && ok; i++)
        gen_off[i] = INT(WORD(Gc_GenerationOffsets) + i * 4);
    /* it is at work: what it moves is in two places, or in none */
    if (WORD(Gc_InvalidCount) && INT(WORD(Gc_InvalidCount)) > 0)
        return b_false;
    if (!ok || gen_off[1] < 0 || (u64)gen_off[1] + 8 > gen_size)
        return b_false;
    i32 heaps = WORD(Gc_HeapCount) ? INT(WORD(Gc_HeapCount)) : 0;
    if (heaps > 0 && WORD(Gc_Heaps) && WORD(Gc_HeapOffsets)) {
        u64 list = Rt_ReadWord(p, WORD(Gc_Heaps), &ok), off = WORD(Gc_HeapOffsets);
        i32 end_at = INT(off), filled_at = INT(off + 4), table_at = INT(off + 18 * 4);
        if (!ok || heaps > 4096 || end_at < 0 || filled_at < 0 || table_at < 0)
            return b_false;
        for (i32 i = 0; i < heaps && ok; i++) {
            u64 heap = Rt_ReadWord(p, list + (u64)i * 8, &ok);
            u64 filled = Rt_ReadWord(p, heap + (u64)filled_at, &ok), end = Rt_ReadWord(p, heap + (u64)end_at, &ok);
            ok = ok && heap_segments(p, h, arena, heap + (u64)table_at, gen_size, gen_off, filled, end);
        }
    } else {
        u64 filled = Rt_ReadWord(p, WORD(Gc_EphemeralSegment), &ok), end = Rt_ReadWord(p, WORD(Gc_AllocAllocated), &ok);
        ok = ok && heap_segments(p, h, arena, WORD(Gc_GenerationTable), gen_size, gen_off, filled, end);
    }
#undef WORD
#undef INT
    if (h->seg_count)
        Sort(h->segs, h->seg_count, sizeof(DnSeg), by_start, 0);
    for (u32 i = 0; i < h->seg_count; i++)
        h->collected |=
            h->segs[i].gen && h->segs[i].gen < 3 && h->segs[i].at >= d->heap_lo && h->segs[i].end > h->segs[i].at;
    return ok && h->seg_count;
}

/* Where the collector counts its collections (what GC.CollectionCount(0) says). It isn't among what debuggers are shown, and
 * told by its shape: five records (dynamic_data), one for each generation, each ending in a pointer to a row of one table,
 * one after another. The count is so many words before that pointer. A server's collector has them in its first heap */
internal void find_counts(Proc *p, Dn *d) {
    enum {
        ROW = 56,
        BEFORE = 72,
        MOST = 8 << 20,
    };
    d->counts_looked = b_true;
    ArenaTemp t = ScratchGet(0, 0);
    Mappings maps = Proc_Maps(p, t.arena);
    b32 ok;
    i32 heaps = (i32)(u32)Rt_ReadWord(p, Rt_ReadWord(p, d->gc + Gc_HeapCount, &ok), &ok);
    u64 list = Rt_ReadWord(p, d->gc + Gc_Heaps, &ok), first = 0;
    if (list && heaps > 0)
        first = Rt_ReadWord(p, Rt_ReadWord(p, list, &ok), &ok);
    /* the library's own data, and what follows it without a file: its variables that begin as zeroes */
    u64 lo = 0, hi = 0;
    for (u32 i = 0; i < maps.count; i++) {
        Mapping const *m = &maps.maps[i];
        if (Str8Match(Str8PathBase(m->path), Str8Lit("libcoreclr.so")))
            lo = lo ? lo : m->lo, hi = m->hi;
        else if (hi && m->lo == hi && !m->path.size && hi - lo < MOST * 4)
            hi = m->hi;
        else if (hi)
            break;
    }
    u64 from = first ? first : lo, to = first ? first + (64 << 10) : hi;
    for (u32 i = 0; i < maps.count && !d->counts; i++) {
        u64 a = Max(maps.maps[i].lo, from), b = Min(maps.maps[i].hi, to);
        if (a >= b || b - a > MOST)
            continue;
        u8 *w = Rt_ReadBytes(p, t.arena, a, (u32)(b - a));
        u64 n = w ? (b - a) / 8 : 0;
        for (u64 k = BEFORE / 8; k < n && !d->counts; k++) {
            u64 row = GetLE(w + k * 8, 8);
            if (row < lo || row >= hi || (row & 7))
                continue;
            for (u32 apart = 18; apart <= 32 && !d->counts; apart++) {
                u32 same = 1;
                while (same < 5 && k + same * apart < n && GetLE(w + (k + same * apart) * 8, 8) == row + same * ROW)
                    same++;
                if (same == 5) {
                    d->counts = a + k * 8 - BEFORE;
                    d->apart = apart * 8;
                }
            }
        }
    }
    ScratchRelease(t);
}

/* The number of the last collection; while one works beside the program, where it is with that, too: it ends in taking what
 * is dead, and something else may be put there. Not known: another each time, so that no address is relied on */
internal u64 collection_number(Proc *p, Dn *d) {
    if (!d->counts_looked)
        find_counts(p, d);
    b32 ok = d->counts != 0;
    u64 n = ok ? Rt_ReadWord(p, d->counts, &ok) : 0;
    u64 state = ok ? Rt_ReadWord(p, Rt_ReadWord(p, d->gc + Gc_BackgroundState, &ok), &ok) & 3 : 0;
    return ok ? (n << 2 | state) + 1 : ~0ull - ++d->unknown;
}

/* did a collection come between? One moves the ends of what is older, or makes regions of one generation another's; that
 * the newest have grown, and that a big one came, is no harm */
internal b32 same_segments(DnHeap const *a, DnHeap const *b) {
    u32 j = 0;
    for (u32 i = 0; i < a->seg_count; i++) {
        while (j < b->seg_count && b->segs[j].at < a->segs[i].at)
            j++;
        if (j == b->seg_count || b->segs[j].at != a->segs[i].at || b->segs[j].gen != a->segs[i].gen ||
            b->segs[j].end < a->segs[i].end ||
            (b->segs[j].end != a->segs[i].end && (a->segs[i].gen == 1 || a->segs[i].gen == 2)))
            return b_false;
    }
    return b_true;
}

internal void object_add(DnHeap *h, Arena *arena, u32 at, u32 type) {
    if (h->count == h->cap) {
        u32 cap = h->cap ? h->cap * 2 : 1 << 16;
        u32 *ats = PushArrayNoZero(arena, u32, cap), *types = PushArrayNoZero(arena, u32, cap);
        if (h->count) {
            MemCopy(ats, h->at, h->count * sizeof(u32));
            MemCopy(types, h->type, h->count * sizeof(u32));
        }
        h->at = ats;
        h->type = types;
        h->cap = cap;
    }
    h->at[h->count] = at;
    h->type[h->count++] = type;
}

internal b32 is_late(u64 until) {
    return until && OS_NowMs() >= until;
}

/* A segment's objects, one after another, from *from on. Between them: what a thread was given to fill, and hasn't yet:
 * zeroes. false: it isn't through, as it got late (until: a time in ms, 0: none) */
internal b32 walk_segment(Proc *p, Dn *d, DnHeap *h, Arena *arena, DnSeg *s, u64 *from, u64 until) {
    u64 n = s->end - s->at, at = *from;
    if (!at)
        s->first = h->count;
    for (u32 steps = 1; at + 16 <= n; steps++) {
        if (!(steps & 4095) && is_late(until)) {
            *from = at;
            return b_false;
        }
        u8 const *o = s->bytes + at;
        u64 mt = GetLE(o, 8);
        /* (the lowest bits are the collector's own marks) */
        DnType *t = mt ? dn_type(p, d, mt & ~7ull) : 0;
        u64 size = t ? dn_size(t, o, (u32)Min(n - at, 64ull)) : 0;
        if (!size || size > n - at) {
            u64 begin = at;
            for (at += 8; at + 16 <= n; at += 8) {
                u64 next = GetLE(s->bytes + at, 8);
                if (!next)
                    continue;
                DnType *q = dn_type(p, d, next & ~7ull);
                u64 its = q ? dn_size(q, s->bytes + at, (u32)Min(n - at, 64ull)) : 0;
                if (its && its <= n - at)
                    break;
            }
            at = at + 16 > n ? n : at;
            *(mt ? &h->unread : &h->waiting) += at - begin;
            continue;
        }
        if (t->mt == d->free_mt)
            h->free += size;
        else
            object_add(h, arena, (u32)(at / 8), t->id);
        at += size;
    }
    s->count = h->count - s->first;
    *from = 0;
    return b_true;
}

/* how much memory may be taken: a quarter of what is there to be had */
internal u64 memory_free(void) {
    ArenaTemp t = ScratchGet(0, 0);
    String8 info = proc_text(t.arena, Str8Lit("/proc/meminfo"));
    usize at = Str8FindSubstr(info, Str8Lit("MemAvailable:"));
    u64 kb = at == STR8_NOT_FOUND ? 0 : Str8ToU64(Str8Trim(Str8Prefix(Str8Skip(info, at + 13), 15)), 10);
    ScratchRelease(t);
    return kb ? kb * 256 : DN_MOST;
}

/* Whether two moments have the same heap. A collection writes into its records (one for each generation: how many there were,
 * when it began, how long it took, what is left) at its beginning and again at its end; and while it moves objects it says
 * that its structures can't be relied on. So: the records are the same, and it said so at neither. That the count alone is
 * the same isn't enough: one that had begun, and not moved anything yet, may be through at the other. 0: it is at work */
internal u64 heap_stamp(Proc *p, Dn *d) {
    enum {
        WORDS = 10, /* from the generation's size to the end of its record; what is before, allocating changes, too */
    };
    b32 ok = b_true;
    u64 invalid = Rt_ReadWord(p, d->gc + Gc_InvalidCount, &ok);
    if (!ok || (invalid && (i32)(u32)Rt_ReadWord(p, invalid, &ok) > 0))
        return 0;
    u64 stamp = collection_number(p, d);
    if (!d->counts)
        return stamp;
    u64 at[5];
    u8 w[5][WORDS * 8], *to[5];
    u32 want[5], got[5] = { 0 };
    for (u32 g = 0; g < 5; g++)
        at[g] = d->counts - 8 + g * (u64)d->apart, to[g] = w[g], want[g] = sizeof(w[g]);
    Proc_ReadMany(p, at, to, want, got, 5);
    for (u32 g = 0; g < 5; g++) {
        if (got[g] != sizeof(w[g]))
            return 0;
        for (u32 i = 0; i < WORDS; i++)
            stamp = (stamp ^ GetLE(w[g] + i * 8, 8)) * 0x9e3779b97f4a7c15ull + (stamp >> 29);
    }
    return stamp | 1;
}

/* Waits for the end of a collection: of the one that is at work, else of the next. Then the heap is as small as it gets, as
 * what is new is just taken out of it, and the time to the next one is all there yet. Not for long: none may come */
internal void wait_collected(Proc *p, Dn *d, u64 until) {
    enum {
        LOOK_US = 60,
        MOST_MS = 120
    };
    u64 most = Min(OS_NowMs() + MOST_MS, until), begun = collection_number(p, d) >> 2;
    for (b32 at_work = b_false; !is_late(most); usleep(LOOK_US)) {
        b32 now = !heap_stamp(p, d);
        if (!now && (at_work || collection_number(p, d) >> 2 != begun))
            return;
        at_work = now;
    }
}

/* All of the heap's bytes as they were at one moment, as far as that can be had of a program that runs: read, and read again
 * if a collection came between. false: they can't be had now; or, *much then its size, there are too many */
#define ROOM_MOST (512ull << 20) /* of a bigger heap no two copies are held */
/* So long it is tried. On a slow machine, or with a small young heap, some 400 ms bring none in one look of six: until there is a
 * first one, a look waits longer; but only the first few, as there may never be any */
#define COPY_MS    400
#define FIRST_MS   1500
#define FIRST_MOST 3
internal b32 heap_copy(Proc *p, Dn *d, DnHeap *h, Arena *arena, u64 ms, u64 *much) {
    /* (with its objects' places and what each is held by it comes to some half more) */
    u64 most = Min(memory_free() / 3 * 2, (u64)DN_MOST), until = OS_NowMs() + ms;
    u8 *room =
        0; /* where the bytes go: the same for each try, so that the system needn't find memory while time counts */
    u64 room_size = 0, last = 0;
    MemZero(h, sizeof(*h));
    if (read_segments(p, d, h, arena)) /* (about: it may be changing) */
        for (u32 i = 0; i < h->seg_count; i++)
            last += h->segs[i].end - h->segs[i].at + 8;
    for (u32 times = 0, at_once = 0; (!d->counts && times < 12) || !times || !is_late(until); times++) {
        /* as much as there was at the last try, and some more: it grows as it is read */
        if (last > room_size && last < ROOM_MOST) {
            room_size = last + last / 2;
            room = PushArrayNoZero(arena, u8, room_size);
            /* (what is read right after a collection is little; and a try that comes too late has touched the rest) */
            for (u64 k = 0; k < Min(room_size, (u64)MB(32)); k += 4096)
                room[k] = 0;
        }
        ArenaTemp t = ArenaTempBegin(arena);
        MemZero(h, sizeof(*h));
        DnHeap after = { 0 };
        u64 all = 0, stamp = heap_stamp(p, d);
        h->when = collection_number(p, d);
        b32 ok = stamp && read_segments(p, d, h, arena);
        for (u32 i = 0; ok && i < h->seg_count; i++)
            all += h->segs[i].end - h->segs[i].at;
        last = all + h->seg_count * 8;
        if (ok && all > most) {
            *much = all;
            return b_false;
        }
        if (ok) {
            /* all at once: between two collections there may be a millisecond */
            u32 n = 0, most_pieces = h->seg_count + (u32)(all / READ_PIECE);
            u64 *src = PushArrayNoZero(arena, u64, most_pieces);
            u8 **dst = PushArrayNoZero(arena, u8 *, most_pieces);
            u32 *want = PushArrayNoZero(arena, u32, most_pieces), *got = PushArray(arena, u32, most_pieces);
            u8 *to = last <= room_size ? room : PushArrayNoZero(arena, u8, last);
            for (u32 i = 0; i < h->seg_count; i++) {
                u64 size = h->segs[i].end - h->segs[i].at;
                h->segs[i].bytes = to;
                n = read_pieces(h->segs[i].at, to, size, src, dst, want, n);
                to += size;
            }
            read_threads(p, src, dst, want, got, n);
            for (u32 i = 0; i < n; i++)
                ok = ok && got[i] == want[i];
        }
        if (ok && read_segments(p, d, &after, arena) && same_segments(h, &after) &&
            (!d->counts || heap_stamp(p, d) == stamp))
            return b_true;
        /* (just ended, it is still writing its records: nothing was moved, and there is no better time) */
        b32 settles = stamp && ok && d->counts && collection_number(p, d) == h->when;
        ArenaTempEnd(t);
        at_once = settles ? at_once + 1 : 0;
        if (d->counts && (!at_once || at_once > 3))
            wait_collected(p, d, until);
        else if (d->counts)
            continue;
        else if (times >= 6)
            usleep(Min(times - 5, 6u) * 1500 + times * 7);
    }
    return b_false;
}

internal b32 heap_read(Proc *p, Dn *d, DnHeap *h, Arena *arena) {
    u64 much = 0, from = 0;
    if (!heap_copy(p, d, h, arena, COPY_MS, &much))
        return b_false;
    for (u32 i = 0; i < h->seg_count; i++)
        walk_segment(p, d, h, arena, &h->segs[i], &from, 0);
    return b_true;
}

/* the object at an address: its number; ~0 if none begins there */
internal u32 object_at(DnHeap const *h, u64 addr) {
    u32 lo = 0, hi = h->seg_count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (h->segs[mid].at <= addr)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (!lo || (addr & 7))
        return ~0u;
    DnSeg const *s = &h->segs[lo - 1];
    if (addr >= s->end || !s->count)
        return ~0u;
    u32 want = (u32)((addr - s->at) / 8), a = s->first, b = s->first + s->count;
    /* objects are some of a size: a guess by where it is in the segment is near */
    while (b - a > 32) {
        u32 x = h->at[a], y = h->at[b - 1];
        if (want < x || want > y)
            return ~0u;
        u32 guess = a + (u32)((u64)(want - x) * (b - 1 - a) / Max(y - x, 1u));
        guess = Min(Max(guess, a + (b - a) / 16), b - 1 - (b - a) / 16);
        if (h->at[guess] <= want)
            a = guess;
        else
            b = guess;
    }
    for (; a < b && h->at[a] <= want; a++)
        if (h->at[a] == want)
            return a;
    return ~0u;
}

internal u32 segment_of(DnHeap const *h, u32 object) {
    u32 lo = 0, hi = h->seg_count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (h->segs[mid].first <= object)
            lo = mid + 1;
        else
            hi = mid;
    }
    while (lo && !h->segs[lo - 1].count)
        lo--;
    return lo - 1;
}

/* an object's pointers, one after another, as the collector would follow them */
typedef struct {
    DnType const *t;
    u8 const *o;
    u64 size; /* unaligned */
    i64 run;
    u64 at, to;
} DnRefs;

internal DnRefs refs_of(DnType const *t, u8 const *o, u64 have) {
    DnRefs r = { .t = t, .o = o, .size = Min(dn_raw_size(t, o, 64), have), .run = -1 };
    if (t->series < 0)
        r.at = r.to = t->run[0].start;
    return r;
}

/* the next one's place in the object; false after the last */
internal b32 next_ref(DnRefs *r, u64 *off, u64 *to) {
    i64 n = r->t->series;
    if (!n)
        return b_false;
    while (r->at >= r->to) {
        r->run++;
        if (n > 0) {
            if (r->run >= n)
                return b_false;
            r->at = r->t->run[r->run].start;
            r->to = r->at + r->t->run[r->run].size + r->size;
        } else {
            /* the pattern: after each run of pointers what has none, and at its end from the beginning */
            if (r->run)
                r->at += r->t->run[(r->run - 1) % -n].size >> 32;
            r->to = r->at + (r->t->run[r->run % -n].size & 0xffffffff) * 8;
            if (r->at + 8 > r->size - 8)
                return b_false;
        }
        if (r->to > r->size || r->at < 8)
            return b_false;
    }
    *off = r->at;
    *to = GetLE(r->o + r->at, 8);
    r->at += 8;
    return b_true;
}

/* ---- by type ---- */

typedef struct {
    u64 *keys; /* from << 32 | to, plus one */
    u64 *counts;
    u32 cap, count;
} DnLinks;

internal void link_add(DnLinks *l, u32 from, u32 to) {
    u64 key = ((u64)from << 32 | to) + 1;
    u32 i = (u32)(key * 0x9e3779b97f4a7c15ull >> 40) & (l->cap - 1);
    while (l->keys[i] && l->keys[i] != key)
        i = (i + 1) & (l->cap - 1);
    if (!l->keys[i]) {
        if (l->count >= l->cap / 4 * 3)
            return;
        l->keys[i] = key;
        l->count++;
    }
    l->counts[i]++;
}

/* The heap being counted. A big one takes longer than a look may (LOOK_MS): then it goes on with its copy at the next one.
 * One at a time: a plugin reads one program */
#define LOOK_MS 300
typedef struct {
    Arena *arena; /* 0: nothing is being counted */
    Proc *of;
    Dn const *dn;
    u32 execs;
    DnHeap h;
    enum {
        Step_Walk,  /* the objects are found */
        Step_Count, /* each to its type */
        Step_Hold,  /* what the program's own hold */
        Step_Link,  /* which points to which */
        Step_Done,
    } step;
    u32 seg, object; /* so far it is, in its step */
    u64 from;
    u32 types; /* so many types are known, once all objects are */
    HeapType *all;
    u32 *holder, *queue, next, last;
    u8 *young;
    DnLinks links;
} DnWork;
internal DnWork dn_work;

internal void work_end(DnWork *w) {
    if (w->arena)
        ArenaRelease(w->arena);
    MemZero(w, sizeof(*w));
}

/* each object to its type */
internal void count_object(Dn const *d, DnWork *w, DnSeg const *s, u32 k) {
    /* before the first collection nothing has outlived one: then they are all just there */
    b32 new = !s->gen && w->h.collected;
    DnType const *t = d->types[w->h.type[k]];
    u64 size = dn_size(t, s->bytes + (u64)w->h.at[k] * 8, 64);
    HeapType *x = &w->all[t->id];
    *(new ? &x->young_count : &x->count) += 1;
    *(new ? &x->young_bytes : &x->bytes) += size;
    w->young[k] = (u8)new;
    if (t->whose == Whose_Own) {
        w->holder[k] = t->id + 1;
        w->queue[w->last++] = k;
    }
}

/* what an object holds that nobody nearer does. The program's own begin all at once, and it goes on step by step */
internal void hold_object(Dn const *d, DnWork *w, u32 k) {
    DnHeap const *h = &w->h;
    DnSeg const *s = &h->segs[segment_of(h, k)];
    DnType const *t = d->types[h->type[k]];
    u64 begin = (u64)h->at[k] * 8, off, to;
    if (t->ends_there)
        return;
    for (DnRefs r = refs_of(t, s->bytes + begin, s->end - s->at - begin); next_ref(&r, &off, &to);) {
        u32 q = to ? object_at(h, to) : ~0u;
        if (q == ~0u || w->holder[q])
            continue;
        w->holder[q] = w->holder[k];
        w->queue[w->last++] = q;
        DnType const *qt = d->types[h->type[q]];
        DnSeg const *qs = &h->segs[segment_of(h, q)];
        u64 size = dn_size(qt, qs->bytes + (u64)h->at[q] * 8, 64);
        if (!w->young[q]) {
            w->all[w->holder[k] - 1].holds += size;
            w->all[qt->id].held += size;
        }
    }
}

internal void link_object(Dn const *d, DnWork *w, DnSeg const *s, u32 k) {
    DnHeap const *h = &w->h;
    DnType const *t = d->types[h->type[k]];
    u64 begin = (u64)h->at[k] * 8, off, to;
    for (DnRefs r = refs_of(t, s->bytes + begin, s->end - s->at - begin); next_ref(&r, &off, &to);) {
        u32 q = to ? object_at(h, to) : ~0u;
        if (q != ~0u)
            link_add(&w->links, t->id, h->type[q]);
    }
}

/* goes on where it was; true: it is done */
internal b32 work_on(Proc *p, Dn *d, DnWork *w, u64 until) {
    DnHeap *h = &w->h;
    for (; w->step == Step_Walk && w->seg < h->seg_count; w->seg++)
        if (!walk_segment(p, d, h, w->arena, &h->segs[w->seg], &w->from, until))
            return b_false;
    if (w->step == Step_Walk) {
        w->types = d->type_count;
        w->all = PushArray(w->arena, HeapType, w->types);
        w->holder = PushArray(w->arena, u32, h->count + 1);
        w->queue = PushArrayNoZero(w->arena, u32, h->count + 1);
        w->young = PushArray(w->arena, u8, h->count + 1);
        w->links.cap = 1 << 16;
        w->links.keys = PushArray(w->arena, u64, w->links.cap);
        w->links.counts = PushArray(w->arena, u64, w->links.cap);
        w->seg = w->object = 0;
        w->step = Step_Count;
    }
    while (w->step != Step_Done) {
        if (w->step == Step_Hold) {
            for (; w->next < w->last; w->next++) {
                if (!(w->next & 4095) && is_late(until))
                    return b_false;
                hold_object(d, w, w->queue[w->next]);
            }
            w->seg = w->object = 0;
            w->step = Step_Link;
            continue;
        }
        for (; w->seg < h->seg_count; w->seg++) {
            DnSeg const *s = &h->segs[w->seg];
            for (w->object = Max(w->object, s->first); w->object < s->first + s->count; w->object++) {
                if (!(w->object & 4095) && is_late(until))
                    return b_false;
                if (w->step == Step_Count)
                    count_object(d, w, s, w->object);
                else
                    link_object(d, w, s, w->object);
            }
        }
        w->step = w->step == Step_Count ? Step_Hold : Step_Done;
    }
    return b_true;
}

/* of a hundred parts so many (about: what each step costs beside the others was measured) */
internal u32 work_done(DnWork const *w) {
    u64 count = Max(w->h.count, 1u), segs = Max(w->h.seg_count, 1u);
    u64 n = w->step == Step_Walk    ? w->seg * 30 / segs
            : w->step == Step_Count ? 30 + w->object * 10ull / count
            : w->step == Step_Hold  ? 40 + w->next * 30ull / count
                                    : 70 + w->object * 30ull / count;
    return (u32)Min(Max(n, 1ull), 99ull);
}

internal void work_tell(Proc *p, Dn *d, DnWork *w, Arena *arena, HeapTypes *out) {
    u32 *place = PushArray(w->arena, u32, w->types);
    MemZero(out, sizeof(*out));
    out->types = PushArray(arena, HeapType, w->types);
    for (u32 i = 0; i < w->types; i++) {
        DnType const *t = d->types[i];
        if (!w->all[i].count && !w->all[i].young_count)
            continue;
        HeapType x = w->all[i];
        x.key = Str8Copy(arena, t->key);
        x.module = Str8Copy(arena, t->module);
        x.name = Str8Copy(arena, t->shown);
        x.whose = t->whose;
        x.kind = is_bytes(p, d, t) ? Type_Bytes : t->element ? Type_Array : Type_Value;
        place[i] = out->count;
        out->types[out->count++] = x;
    }
    out->links = PushArray(arena, HeapTypeLink, w->links.count + 1);
    for (u32 i = 0; i < w->links.cap; i++)
        if (w->links.keys[i])
            out->links[out->link_count++] = (HeapTypeLink){ place[(w->links.keys[i] - 1) >> 32],
                                                            place[(u32)(w->links.keys[i] - 1)], w->links.counts[i] };
    u64 later = 0;
    for (u32 i = 0; i < w->h.seg_count; i++)
        later += w->h.segs[i].committed - w->h.segs[i].end;
    out->rooms = PushArray(arena, HeapRoom, 3);
    if (w->h.free)
        out->rooms[out->room_count++] = (HeapRoom){
            Str8Lit("free between objects"),
            Str8Lit("What was collected and not moved together: the next collection may fill it, or give it back"),
            w->h.free
        };
    if (w->h.waiting)
        out->rooms[out->room_count++] =
            (HeapRoom){ Str8Lit("given to threads"),
                        Str8Lit("Each thread gets some KB at a time, which it fills by itself"), w->h.waiting };
    if (later)
        out->rooms[out->room_count++] =
            (HeapRoom){ Str8Lit("kept for later"),
                        Str8Lit("The collector has it from the system, and there is nothing in it yet"), later };
    out->unread = w->h.unread;
    out->holds_known = b_true;
    out->told = d->deps.size ? Str8F(arena,
                                     "%.*s.deps.json says which assemblies are packages; the framework's are the "
                                     "ones in its own folder, and those called System or Microsoft.",
                                     Str8Expand(d->program))
                             : Str8Lit("There is no .deps.json beside the program: its own is what isn't in the "
                                       "framework's folder, nor called System or Microsoft.");
}

internal b32 dotnet_types(Proc *p, Chunk const *chunks, u32 n, Arena *arena, HeapTypes *out) {
    Unused(chunks);
    Unused(n);
    Dn *d = dn_of(p);
    DnWork *w = &dn_work;
    if (!d)
        return b_false;
    if (!d->gc || !d->reads || (d->major && (d->major < 8 || d->major > 10))) {
        out->never = d->major ? Str8F(arena, ".NET %u's heap isn't read by type: .NET 8, 9 and 10 are", d->major)
                              : Str8Lit("this .NET's heap isn't read by type: .NET 8, 9 and 10 are");
        return b_false;
    }
    /* what was begun of another program, or of the one before an exec, is let go */
    if (w->arena && (w->of != p || w->dn != d || w->execs != Proc_ExecsSeen(p)))
        work_end(w);
    if (!w->arena) {
        u64 much = 0;
        w->arena = ArenaAlloc(DN_MOST * 4);
        w->of = p;
        w->dn = d;
        w->execs = Proc_ExecsSeen(p);
        b32 first = d->long_tries < FIRST_MOST;
        d->long_tries += first;
        b32 copied = heap_copy(p, d, &w->h, w->arena, first ? FIRST_MS : COPY_MS, &much);
        if (copied)
            d->long_tries = FIRST_MOST;
        if (!copied) {
            work_end(w);
            if (much)
                out->never =
                    Str8F(arena, "its heap has %llu MB, too much to be copied and read by type here: %llu MB would do",
                          (unsigned long long)(much >> 20),
                          (unsigned long long)(Min(memory_free() / 3 * 2, (u64)DN_MOST) >> 20));
            return b_false;
        }
    }
    b32 done = work_on(p, d, w, OS_NowMs() + LOOK_MS);
    if (done) {
        work_tell(p, d, w, arena, out);
        work_end(w);
    } else {
        out->working = work_done(w);
    }
    return done;
}

/* ---- single objects: their fields with names and values ---- */

#define MOST_FIELDS 256 /* of one object; of an array or a list so many items */
#define MOST_ITEMS  64

/* n bytes at an address, as the heap was read; 0 if they are not in it */
internal u8 const *heap_bytes(DnHeap const *h, u64 addr, u64 n) {
    for (u32 lo = 0, hi = h->seg_count; lo < hi;) {
        u32 mid = (lo + hi) / 2;
        DnSeg const *s = &h->segs[mid];
        if (addr < s->at)
            hi = mid;
        else if (addr >= s->end)
            lo = mid + 1;
        else
            return n <= s->end - addr ? s->bytes + (addr - s->at) : 0;
    }
    return 0;
}

/* an assembly's TypeDef or TypeRef (a TypeDefOrRef of a signature): the assembly it is in, of those seen so far, and its
 * row there; false if not known */
internal b32 dn_resolve(Dn *d, Meta *m, u32 token, Meta **in, u32 *rid) {
    u32 row = token >> 2, kind = token & 3;
    if (kind == 0) {
        *in = m;
        *rid = row;
        return row && row <= m->t[Tab_TypeDef].rows;
    }
    if (kind != 1 || !row || row > m->t[Tab_TypeRef].rows)
        return b_false;
    u32 scope = meta_at(m, Tab_TypeRef, row, 0);
    String8 name = meta_string(m, meta_at(m, Tab_TypeRef, row, 1)),
            ns = meta_string(m, meta_at(m, Tab_TypeRef, row, 2));
    if ((scope & 3) == 3) { /* written in another */
        Meta *of;
        u32 outer;
        if (scope >> 2 >= row || !dn_resolve(d, m, (scope >> 2) << 2 | 1, &of, &outer))
            return b_false;
        *in = of;
        *rid = meta_named(of, ns, name, outer);
        return *rid != 0;
    }
    for (u32 i = 0; i < d->meta_count; i++)
        if ((*rid = meta_named(&d->metas[i], ns, name, 0)) != 0) {
            *in = &d->metas[i];
            return b_true;
        }
    return b_false;
}

/* the MethodTable of a type that is not generic, from its Module's table (a list of pieces, each of so many rows) */
internal DnType *dn_loaded(Proc *p, Dn *d, Meta const *m, u32 rid) {
    b32 ok = b_true;
    if (!d->map_at || !m->module)
        return 0;
    for (u64 piece = m->module + d->map_at; piece && ok;) {
        u32 rows = (u32)Rt_ReadWord(p, piece + 16, &ok);
        if (ok && rid < rows) {
            u64 mt = Rt_ReadWord(p, Rt_ReadWord(p, piece + 8, &ok) + rid * 8, &ok);
            return ok ? dn_type(p, d, mt & ~7ull) : 0;
        }
        rid -= Min(rid, rows);
        piece = ok ? Rt_ReadWord(p, piece, &ok) : 0;
    }
    return 0;
}

internal b32 is_generic(DnType const *t, char const *raw) {
    return Str8Match(t->raw, Str8C(raw));
}

internal void field_look(Proc *p, Dn *d, DnField *f);

/* a type in a signature: which one it is, if the runtime has it and it can be found; 0: not known. (of: the class whose field it
 * is, for its T) */
internal DnType *sig_type(Proc *p, Dn *d, Meta *m, String8 *sig, DnType const *of) {
    static char const *const plain[] = { 0,       0,        "Boolean", "Char",   "SByte",  "Byte",   "Int16", "UInt16",
                                         "Int32", "UInt32", "Int64",   "UInt64", "Single", "Double", "String" };
    u32 kind = sig_number(sig), rid = 0;
    Meta *in = 0;
    if (kind < ArrayCount(plain) || kind == 0x18 || kind == 0x19 || kind == 0x1c) {
        char const *name = kind == 0x18 ? "IntPtr" : kind == 0x19 ? "UIntPtr" : kind == 0x1c ? "Object" : plain[kind];
        Meta *core = name && d->meta_count ? &d->metas[0] : 0; /* (System.Object's assembly was the first) */
        return core ? dn_loaded(p, d, core, meta_named(core, Str8Lit("System"), Str8C(name), 0)) : 0;
    }
    if (kind == 0x13) {
        u32 n = sig_number(sig);
        return n < of->arg_count ? of->args[n] : 0;
    }
    if (kind == 0x11 || kind == 0x12)
        return dn_resolve(d, m, sig_number(sig), &in, &rid) ? dn_loaded(p, d, in, rid) : 0;
    if (kind != 0x15)
        return 0;
    /* a generic one: which of those that were seen is it, by its name and what it is made with */
    sig_number(sig);
    b32 known = dn_resolve(d, m, sig_number(sig), &in, &rid);
    u32 n = sig_number(sig);
    DnType *args[8] = { 0 };
    for (u32 i = 0; i < n && i < ArrayCount(args); i++) {
        args[i] = sig_type(p, d, m, sig, of);
        known = known && args[i];
    }
    for (u32 i = 0; known && n <= ArrayCount(args) && i < d->type_count; i++) {
        DnType *t = d->types[i];
        b32 same = t->meta == in && t->rid == rid && t->arg_count == n && !t->element;
        for (u32 k = 0; same && k < n; k++)
            same = t->args[k] == args[k];
        if (same)
            return t;
    }
    return 0;
}

/* at what multiple of bytes a value of this type begins */
internal u32 dn_align(Proc *p, Dn *d, DnType *t, u32 deep) {
    u32 most = 1;
    for (u32 i = 0; i < t->field_count; i++) {
        DnField *f = &t->fields[i];
        if (f->type == 0x11)
            field_look(p, d, f);
        u32 one = f->type != 0x11         ? dn_elem_size(f->type)
                  : f->inside && deep < 4 ? dn_align(p, d, f->inside, deep + 1)
                                          : 8;
        most = Max(most, one);
    }
    return most;
}

/* what a field's declaration says that the runtime's description of it doesn't: which struct, which enum */
internal void field_look(Proc *p, Dn *d, DnField *f) {
    if (f->looked)
        return;
    f->looked = b_true;
    Meta *m = f->of->meta, *in = 0;
    String8 sig = meta_blob(m, meta_at(m, Tab_Field, f->token, 2));
    if (!sig.size || sig.str[0] != 6)
        return;
    sig = Str8Skip(sig, 1);
    while (sig.size && (sig.str[0] == 0x1f || sig.str[0] == 0x20)) { /* a modifier: `volatile` */
        sig = Str8Skip(sig, 1);
        sig_number(&sig);
    }
    if (!sig.size)
        return;
    u32 rid = 0;
    String8 rest = Str8Skip(sig, 1);
    if (sig.str[0] == 0x11 && f->type != 0x11) {
        if (dn_resolve(d, m, sig_number(&rest), &in, &rid))
            f->enum_meta = in, f->enum_rid = rid;
        return;
    }
    if (f->type != 0x11)
        return;
    if (sig.str[0] == 0x15) {
        sig_number(&rest);
        b32 known = dn_resolve(d, m, sig_number(&rest), &in, &rid);
        if (known && sig_number(&rest) == 1 &&
            Str8Match(meta_string(in, meta_at(in, Tab_TypeDef, rid, 1)), Str8Lit("Nullable`1"))) {
            f->maybe = sig_type(p, d, m, &rest, f->of);
            f->maybe_at = f->maybe ? dn_align(p, d, f->maybe, 0) : 0;
            return;
        }
    }
    DnType *t = sig_type(p, d, m, &sig, f->of);
    if (t && is_value_type(t))
        f->inside = t;
}

/* an enum's name for a value: its constants; a sum of several as `A | B`; empty if it has none */
internal String8 enum_name(Arena *arena, Meta const *m, u32 rid, u64 value, u32 size) {
    u32 first = meta_at(m, Tab_TypeDef, rid, 4),
        end = rid < m->t[Tab_TypeDef].rows ? meta_at(m, Tab_TypeDef, rid + 1, 4) : m->t[Tab_Field].rows + 1;
    u64 mask = size >= 8 ? ~0ull : (1ull << size * 8) - 1, left = value & mask;
    String8 sum = { 0 };
    for (u32 pass = 0; pass < 2; pass++)
        for (u32 f = end; f-- > first;) {
            u32 c = (meta_at(m, Tab_Field, f, 0) & 0x40) ? meta_find(m, Tab_Constant, 1, f << 2) : 0;
            if (!c)
                continue;
            String8 blob = meta_blob(m, meta_at(m, Tab_Constant, c, 2));
            u64 v = blob.size >= size ? GetLE(blob.str, size) & mask : ~0ull;
            if (!pass && v == (value & mask))
                return meta_field(m, f);
            if (pass && v && (left & v) == v) {
                left &= ~v;
                sum = sum.size ? Str8Cat3(arena, meta_field(m, f), Str8Lit(" | "), sum) : meta_field(m, f);
            }
        }
    return left ? Str8(0, 0) : sum;
}

/* A string's letters in quotes, at most so many */
internal String8 dn_text(Arena *arena, u8 const *utf16, u64 len, u64 most) {
    Out o = OutMake();
    OutStr(&o, Str8Lit("\""));
    u64 i = 0;
    for (; i < len && i < most; i++) {
        u32 c = (u32)GetLE(utf16 + i * 2, 2);
        if (c >= 0xd800 && c < 0xdc00 && i + 1 < len) {
            u32 low = (u32)GetLE(utf16 + i * 2 + 2, 2);
            if (low >= 0xdc00 && low < 0xe000)
                c = 0x10000 + ((c - 0xd800) << 10) + (low - 0xdc00), i++;
        }
        u8 b[4];
        u32 n = 0;
        if (c == '\n' || c == '\t' || c == '\r') {
            OutStr(&o, c == '\n' ? Str8Lit("\\n") : c == '\t' ? Str8Lit("\\t") : Str8Lit("\\r"));
            continue;
        }
        if (c < 32 || (c >= 0x7f && c < 0xa0) || (c >= 0xd800 && c < 0xe000) || (c >= 0x200b && c < 0x2030) ||
            c == 0xfeff)
            c = '.';
        if (c < 0x80)
            b[n++] = (u8)c;
        else if (c < 0x800)
            b[n++] = (u8)(0xc0 | c >> 6), b[n++] = (u8)(0x80 | (c & 63));
        else if (c < 0x10000)
            b[n++] = (u8)(0xe0 | c >> 12), b[n++] = (u8)(0x80 | (c >> 6 & 63)), b[n++] = (u8)(0x80 | (c & 63));
        else
            b[n++] = (u8)(0xf0 | c >> 18), b[n++] = (u8)(0x80 | (c >> 12 & 63)), b[n++] = (u8)(0x80 | (c >> 6 & 63)),
            b[n++] = (u8)(0x80 | (c & 63));
        OutStr(&o, Str8(b, n));
    }
    OutStr(&o, i < len ? Str8Lit("\"...") : Str8Lit("\""));
    String8 s = Str8Copy(arena, OutString(&o));
    OutRelease(&o);
    return s;
}

/* how many letters: one of two halves is one */
internal u64 dn_letters(u8 const *utf16, u64 len) {
    u64 n = len;
    for (u64 i = 1; i < len; i++) {
        u32 a = (u32)GetLE(utf16 + i * 2 - 2, 2), b = (u32)GetLE(utf16 + i * 2, 2);
        n -= a >= 0xd800 && a < 0xdc00 && b >= 0xdc00 && b < 0xe000;
    }
    return n;
}

/* a text as it is, at most so many letters of it */
internal String8 dn_text_whole(Arena *arena, u8 const *utf16, u64 len, u64 most) {
    Out o = OutMake();
    for (u64 i = 0, n = 0; i < len && n < most; i++, n++) {
        u32 c = (u32)GetLE(utf16 + i * 2, 2), low = i + 1 < len ? (u32)GetLE(utf16 + i * 2 + 2, 2) : 0;
        if (c >= 0xd800 && c < 0xdc00 && low >= 0xdc00 && low < 0xe000)
            c = 0x10000 + ((c - 0xd800) << 10) + (low - 0xdc00), i++;
        else if (c >= 0xd800 && c < 0xe000)
            c = 0xfffd; /* a half without the other */
        ArenaTemp t = ScratchGet(&arena, 1);
        OutStr(&o, dn_letter(t.arena, c));
        ScratchRelease(t);
    }
    String8 s = Str8Copy(arena, OutString(&o));
    OutRelease(&o);
    return s;
}

/* a day and a time of so many ticks (100 ns since the year 1) */
internal String8 dn_date(Arena *arena, u64 ticks) {
    u64 seconds = ticks / 10000000, days = seconds / 86400, s = seconds % 86400;
    /* the days of 400 years are always as many (146,097); from the 1st of March of the year 0 leap days come last */
    u64 z = days + 306, era = z / 146097, doe = z % 146097;
    u64 yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100),
        mp = (5 * doy + 2) / 153;
    u64 day = doy - (153 * mp + 2) / 5 + 1, month = mp < 10 ? mp + 3 : mp - 9, year = yoe + era * 400 + (month <= 2);
    String8 date = Str8F(arena, "%04llu-%02llu-%02llu", (unsigned long long)year, (unsigned long long)month,
                         (unsigned long long)day);
    return s || ticks % 10000000
               ? Str8F(arena, "%.*s %02llu:%02llu:%02llu", Str8Expand(date), (unsigned long long)(s / 3600),
                       (unsigned long long)(s / 60 % 60), (unsigned long long)(s % 60))
               : date;
}

/* a struct of the framework's that says itself better than its fields do; empty: it is another */
internal String8 struct_says(Arena *arena, DnType const *t, u8 const *b, u32 have) {
    if (is_generic(t, "System.Decimal") && have >= 16) {
        u32 flags = (u32)GetLE(b, 4), scale = flags >> 16 & 0xff;
        u64 low = GetLE(b + 8, 8);
        if (GetLE(b + 4, 4) || scale > 28)
            return Str8Lit("a decimal of more than 19 digits");
        String8 digits = Str8U64(arena, low);
        while (digits.size <= scale)
            digits = Str8Cat2(arena, Str8Lit("0"), digits);
        String8 whole = Str8Chop(digits, scale);
        return Str8F(arena, "%s%.*s%s%.*s", flags >> 31 ? "-" : "", Str8Expand(whole), scale ? "." : "", (int)scale,
                     (char *)digits.str + whole.size);
    }
    if (is_generic(t, "System.DateTime") && have >= 8)
        return dn_date(arena, GetLE(b, 8) & 0x3fffffffffffffffull);
    if (is_generic(t, "System.DateOnly") && have >= 4)
        return dn_date(arena, GetLE(b, 4) * 864000000000ull);
    if (is_generic(t, "System.TimeSpan") && have >= 8) {
        i64 ticks = (i64)GetLE(b, 8);
        u64 all = ticks < 0 ? 0 - (u64)ticks : (u64)ticks, s = all / 10000000;
        return Str8F(arena, "%s%llu:%02llu:%02llu.%03llu", ticks < 0 ? "-" : "", (unsigned long long)(s / 3600),
                     (unsigned long long)(s / 60 % 60), (unsigned long long)(s % 60),
                     (unsigned long long)(all / 10000 % 1000));
    }
    if (is_generic(t, "System.Half") && have >= 2) {
        u32 h = (u32)GetLE(b, 2), exp = h >> 10 & 31, part = h & 1023;
        f64 v = exp ? 1 + part / 1024.0 : part / 1024.0;
        for (u32 i = exp ? exp : 1; i < 15; i++)
            v /= 2;
        for (u32 i = 15; i < exp; i++)
            v *= 2;
        if (exp == 31)
            return part ? Str8Lit("NaN") : h >> 15 ? Str8Lit("-Infinity") : Str8Lit("Infinity");
        return dn_real(arena, h >> 15 ? -v : v, 4);
    }
    if (is_generic(t, "System.Guid") && have >= 16)
        return Str8F(arena, "%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x", (u32)GetLE(b, 4), (u32)GetLE(b + 4, 2),
                     (u32)GetLE(b + 6, 2), b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
    return Str8(0, 0);
}

internal DnField const *field_called(DnType const *t, char const *name) {
    for (u32 i = 0; i < t->field_count; i++)
        if (Str8Match(t->fields[i].name, Str8C(name)))
            return &t->fields[i];
    return 0;
}

/* how many there are in what is made to hold others: its count, by the field that has it; less what was taken out */
internal b32 items_in(DnType const *t, u8 const *o, u64 *n) {
    static char const *const kinds[][3] = {
        { "System.Collections.Generic.List`1", "_size", 0 },
        { "System.Collections.Generic.Dictionary`2", "_count", "_freeCount" },
        { "System.Collections.Generic.HashSet`1", "_count", "_freeCount" },
        { "System.Collections.Generic.Queue`1", "_size", 0 },
        { "System.Collections.Generic.Stack`1", "_size", 0 },
        { "System.Collections.Generic.LinkedList`1", "count", 0 },
        { "System.Collections.Generic.SortedDictionary`2", 0, 0 },
    };
    for (u32 i = 0; i < ArrayCount(kinds); i++) {
        DnField const *count = is_generic(t, kinds[i][0]) && kinds[i][1] ? field_called(t, kinds[i][1]) : 0;
        DnField const *less = count && kinds[i][2] ? field_called(t, kinds[i][2]) : 0;
        if (!count)
            continue;
        *n = GetLE(o + 8 + count->offset, 4) - (less ? GetLE(o + 8 + less->offset, 4) : 0);
        return b_true;
    }
    return b_false;
}

/* the letters of a string object; 0 if it is none */
internal u8 const *string_at(Dn const *d, DnHeap const *h, u64 addr, u64 *len) {
    u32 k = object_at(h, addr);
    u8 const *o = k != ~0u && d->types[h->type[k]]->mt == d->string_mt ? heap_bytes(h, addr, 16) : 0;
    *len = o ? GetLE(o + 8, 4) : 0;
    o = o ? heap_bytes(h, addr, 12 + *len * 2) : 0;
    return o ? o + 12 : 0;
}

/* how many letters a string has of which `shown` are said; 0: they are all of it, or it is none */
internal u64 string_full(Dn const *d, DnHeap const *h, u64 addr, u64 shown) {
    u64 len;
    u8 const *letters = string_at(d, h, addr, &len);
    return letters && len > shown ? dn_letters(letters, len) : 0;
}

/* an object in a few words; empty: its type's name has to do */
#define SAID_LETTERS 60
internal String8 object_says(Dn *d, DnHeap const *h, Arena *arena, DnType const *t, u64 addr) {
    u8 const *o = heap_bytes(h, addr, 16);
    u64 n;
    if (!o)
        return Str8(0, 0);
    if (t->mt == d->string_mt) {
        u64 len = GetLE(o + 8, 4);
        o = heap_bytes(h, addr, 12 + len * 2);
        return o ? dn_text(arena, o + 12, len, SAID_LETTERS) : Str8(0, 0);
    }
    if (t->component) {
        n = GetLE(o + 8, 4);
        return Str8F(arena, "%llu of them", (unsigned long long)n);
    }
    o = heap_bytes(h, addr, t->base_size);
    if (!o)
        return Str8(0, 0);
    if (is_value_type(t)) { /* in a box: what a value is when an `object` holds it */
        u8 prim = dn_prim(t->raw);
        if (prim)
            return dn_value(arena, prim, o + 8);
        if (t->field_count == 1 && t->meta && Str8Match(t->fields[0].name, Str8Lit("value__")))
            return enum_name(arena, t->meta, t->rid, GetLE(o + 8, dn_elem_size(t->fields[0].type)),
                             dn_elem_size(t->fields[0].type));
        return struct_says(arena, t, o + 8, t->base_size - 16);
    }
    if (items_in(t, o, &n))
        return Str8F(arena, "%llu of them", (unsigned long long)n);
    return Str8(0, 0);
}

internal b32 is_enum(DnType const *t) {
    return is_value_type(t) && t->field_count == 1 && t->meta && Str8Match(t->fields[0].name, Str8Lit("value__"));
}

typedef struct {
    Dn *d;
    Proc *p;
    DnHeap const *h;
    Arena *arena;
    ObjectField *items;
    u32 count;
} DnFields;

/* A value at off in an object: a plain one, a reference, or a struct, whose own fields then follow, each by its path */
internal void field_add(DnFields *x, String8 name, DnField *f, u8 type, DnType *inside, u8 const *o, u64 off, u64 size,
                        u32 deep) {
    if (x->count >= MOST_FIELDS || off + 1 > size)
        return;
    Arena *arena = x->arena;
    ObjectField *to = &x->items[x->count];
    MemZero(to, sizeof(*to));
    to->name = name;
    to->off = (u32)off;
    if (type != 0x11) {
        u32 len = dn_elem_size(type);
        if (off + len > size)
            return;
        to->len = len;
        u64 v = GetLE(o + off, len);
        if (dn_is_ref(type)) {
            DnType *t = 0;
            u32 k = v ? object_at(x->h, v) : ~0u;
            if (k != ~0u)
                t = x->d->types[x->h->type[k]];
            to->says = !v  ? Str8Lit("null")
                       : t ? object_says(x->d, x->h, arena, t, v)
                           : Str8F(arena, "0x%llx", (unsigned long long)v);
            if (t) {
                to->to = v;
                to->full = string_full(x->d, x->h, v, SAID_LETTERS);
                to->to_key = t->key;
                to->kind = t->element ? Type_Array : Type_Value;
            }
        } else {
            if (f)
                field_look(x->p, x->d, f);
            if (f && f->enum_rid)
                to->says = enum_name(arena, f->enum_meta, f->enum_rid, v, len);
            if (!to->says.size)
                to->says = dn_value(arena, type, o + off);
        }
        x->count++;
        return;
    }
    if (f && !inside) {
        field_look(x->p, x->d, f);
        inside = f->inside;
        if (f->maybe) {
            /* a bool before it: is there one? */
            u64 at = off + f->maybe_at, its = f->maybe->base_size - 16;
            u8 prim = dn_prim(f->maybe->raw);
            if (at + 1 > size)
                return;
            if (o[off] && is_enum(f->maybe)) {
                u32 n = dn_elem_size(f->maybe->fields[0].type);
                to->says =
                    at + n <= size ? enum_name(arena, f->maybe->meta, f->maybe->rid, GetLE(o + at, n), n) : Str8(0, 0);
                prim = f->maybe->fields[0].type;
            }
            if (o[off] && !prim) {
                field_add(x, name, 0, 0x11, f->maybe, o, at, size, deep + 1);
                return;
            }
            u32 n = prim ? dn_elem_size(prim) : (u32)Min(its, size - at);
            if (at + n > size)
                return;
            to->len = f->maybe_at + n;
            if (!o[off])
                to->says = Str8Lit("null");
            else if (!to->says.size)
                to->says = dn_value(arena, prim, o + at);
            x->count++;
            return;
        }
    }
    u32 its = inside ? inside->base_size - 16 : 0;
    if (inside && off + Min(its, 1u) <= size) {
        String8 says = struct_says(arena, inside, o + off, (u32)Min(size - off, (u64)its));
        if (says.size) {
            to->len = its;
            to->says = says;
            x->count++;
            return;
        }
        /* one field, and room for several: `[InlineArray(4)]`, or a `fixed` buffer */
        DnField *only = inside->field_count == 1 ? &inside->fields[0] : 0;
        if (only && only->type == 0x11)
            field_look(x->p, x->d, only);
        u32 each = !only                ? 0
                   : only->type != 0x11 ? dn_elem_size(only->type)
                   : only->inside       ? only->inside->base_size - 16
                                        : 0;
        if (deep < 4 && each && its / each >= 2 && its % each == 0) {
            for (u32 i = 0; i < its / each && i < MOST_ITEMS; i++)
                field_add(x, Str8F(arena, "%.*s[%u]", Str8Expand(name), i), only, only->type, 0, o, off + i * each,
                          size, deep + 1);
            return;
        }
        if (deep < 4 && inside->field_count) {
            for (u32 i = 0; i < inside->field_count; i++) {
                DnField *g = &inside->fields[i];
                field_add(x, Str8Cat3(arena, name, Str8Lit("."), g->name), g, g->type, 0, o, off + g->offset, size,
                          deep + 1);
            }
            return;
        }
    }
    to->len = (u32)Min(size - off, (u64)Max(its, 1u));
    to->says = inside ? inside->shown : Str8Lit("a struct");
    x->count++;
}

/* the i-th of an array's elements, under a name */
internal void item_add(DnFields *x, String8 name, DnType const *array, u8 const *o, u64 at, u64 size) {
    DnType *e = dn_type(x->p, x->d, array->element & ~3ull);
    u8 prim = e ? dn_prim(e->raw) : 0;
    if (prim)
        field_add(x, name, 0, prim, 0, o, at, size, 0);
    else if (e && is_enum(e)) {
        field_add(x, name, 0, e->fields[0].type, 0, o, at, size, 0);
        if (x->count && e->meta) {
            u32 n = dn_elem_size(e->fields[0].type);
            String8 says = at + n <= size ? enum_name(x->arena, e->meta, e->rid, GetLE(o + at, n), n) : Str8(0, 0);
            if (says.size)
                x->items[x->count - 1].says = says;
        }
    } else if (e && is_value_type(e))
        field_add(x, name, 0, 0x11, e, o, at, size, 0);
    else
        field_add(x, name, 0, 0x1c, 0, o, at, size, 0);
}

internal void more_items(DnFields *x, u64 n) {
    if (n > MOST_ITEMS && x->count < MOST_FIELDS)
        x->items[x->count++] =
            (ObjectField){ .name = Str8Lit("..."),
                           .says = Str8F(x->arena, "and %llu more", (unsigned long long)(n - MOST_ITEMS)) };
}

/* What is in a List or a Dictionary: its items, which are in an array of its own; where they are is not in this object. false:
 * it is something else */
internal b32 container_items(DnFields *x, DnType const *t, u8 const *o) {
    b32 list = is_generic(t, "System.Collections.Generic.List`1"),
        table = is_generic(t, "System.Collections.Generic.Dictionary`2");
    DnField const *in = list ? field_called(t, "_items") : table ? field_called(t, "_entries") : 0;
    DnField const *count = list ? field_called(t, "_size") : table ? field_called(t, "_count") : 0;
    if (!in || !count)
        return b_false;
    u64 array = GetLE(o + 8 + in->offset, 8), used = GetLE(o + 8 + count->offset, 4), shown = 0, n = 0;
    items_in(t, o, &n);
    u32 k = array ? object_at(x->h, array) : ~0u;
    if (k == ~0u)
        return n == 0;
    DnType const *at = x->d->types[x->h->type[k]];
    u8 const *head = heap_bytes(x->h, array, 16);
    u64 size = head && at->component ? dn_raw_size(at, head, 16) : 0;
    u8 const *b = size ? heap_bytes(x->h, array, size) : 0;
    DnType const *entry = table && b ? dn_type(x->p, x->d, at->element) : 0;
    DnField *key = 0, *value = 0, *next = 0;
    for (u32 i = 0; entry && i < entry->field_count; i++) {
        DnField *f = &entry->fields[i];
        *(Str8Match(f->name, Str8Lit("key")) ? &key : Str8Match(f->name, Str8Lit("value")) ? &value : &next) = f;
        if (Str8Match(f->name, Str8Lit("hashCode")))
            next = 0;
    }
    for (u32 i = 0; entry && i < entry->field_count && !(next && Str8Match(next->name, Str8Lit("next"))); i++)
        next = &entry->fields[i];
    if (!b || (table && (!key || !value || !next)))
        return b_false;
    for (u64 i = 0; i < used && shown < MOST_ITEMS && x->count < MOST_FIELDS; i++) {
        u64 off = 16 + i * at->component;
        if (off + at->component > size)
            break;
        u32 before = x->count;
        if (list) {
            item_add(x, Str8F(x->arena, "[%llu]", (unsigned long long)i), at, b, off, size);
        } else {
            if ((i32)GetLE(b + off + next->offset, 4) < -1)
                continue; /* taken out */
            field_add(x, Str8Lit("key"), key, key->type, 0, b, off + key->offset, size, 3);
            String8 says = x->count > before ? x->items[before].says : Str8(0, 0);
            if (!says.size && x->count > before && x->items[before].to_key.size)
                says = Str8F(x->arena, "%llu", (unsigned long long)i);
            x->count = before;
            field_add(x, Str8F(x->arena, "[%.*s]", Str8Expand(says)), value, value->type, 0, b, off + value->offset,
                      size, 0);
        }
        /* they are in another object */
        for (u32 q = before; q < x->count; q++)
            x->items[q].off = in->offset + 8, x->items[q].len = 8;
        shown++;
    }
    more_items(x, n);
    return b_true;
}

internal u64 hash_on(u64 hash, String8 s) {
    for (usize i = 0; i < s.size; i++)
        hash = (hash ^ s.str[i]) * 0x100000001b3ull;
    return (hash ^ 0xff) * 0x100000001b3ull;
}

/* an object whole: itself in a few words, its fields, and what it is known by once it was moved */
internal b32 object_fill(Proc *p, Dn *d, DnHeap const *h, Arena *arena, u32 k, b32 with_fields, HeapObject *out) {
    DnSeg const *s = &h->segs[segment_of(h, k)];
    DnType *t = d->types[h->type[k]];
    u64 at = (u64)h->at[k] * 8, size = dn_raw_size(t, s->bytes + at, 64);
    u8 const *o = s->bytes + at;
    MemZero(out, sizeof(*out));
    out->addr = s->at + at;
    out->when = h->when;
    out->size = (u32)Min(dn_size(t, o, 64), 0xffffffffull);
    out->key = t->key;
    out->says = object_says(d, h, arena, t, out->addr);
    out->full = string_full(d, h, out->addr, SAID_LETTERS);
    if (is_bytes(p, d, t)) {
        u64 head = t->mt == d->string_mt ? 12 : t->base_size - 8;
        out->data = out->addr + head;
        out->data_len = (u64)t->component * GetLE(o + 8, 4);
    }
    if (!with_fields)
        return b_true;
    DnFields x = { d, p, h, arena, PushArray(arena, ObjectField, MOST_FIELDS + 1), 0 };
    if (t->mt == d->string_mt) {
        u64 len = GetLE(o + 8, 4);
        x.items[x.count++] =
            (ObjectField){ .name = Str8Lit("Length"), .off = 8, .len = 4, .says = Str8U64(arena, len) };
        x.items[x.count++] = (ObjectField){ .name = Str8Lit("text"),
                                            .off = 12,
                                            .len = (u32)Min(len * 2, 0xffffffffull),
                                            .says = dn_text(arena, o + 12, len, 76),
                                            .full = string_full(d, h, out->addr, 76) };
    } else if (t->component) {
        u64 n = GetLE(o + 8, 4), first = t->base_size - 8;
        for (u64 i = 0; i < n && i < MOST_ITEMS; i++) {
            /* of several dimensions: their lengths, and where each begins, come before the first */
            String8 name = Str8F(arena, "[%llu]", (unsigned long long)i);
            if (t->rank > 1) {
                u64 rest = i;
                name = Str8Lit("]");
                for (u32 r = t->rank; r--;) {
                    u64 len = Max(GetLE(o + 16 + r * 4, 4), 1ull);
                    name =
                        Str8F(arena, "%s%llu%.*s", r ? ", " : "[", (unsigned long long)(rest % len), Str8Expand(name));
                    rest /= len;
                }
            }
            item_add(&x, name, t, o, first + i * t->component, size);
        }
        more_items(&x, n);
    } else if (!container_items(&x, t, o)) {
        x.count = 0;
        if (is_value_type(t) && dn_prim(t->raw))
            field_add(&x, Str8Lit("value"), 0, dn_prim(t->raw), 0, o, 8, size, 0);
        else
            for (u32 i = 0; i < t->field_count; i++) {
                DnField *f = &t->fields[i];
                field_add(&x, f->name, f, f->type, 0, o, 8 + f->offset, size - 8, 0);
            }
    }
    out->fields = x.items;
    out->field_count = x.count;
    u64 mark = 0xcbf29ce484222325ull;
    b32 told = out->says.size != 0;
    mark = hash_on(mark, out->says);
    for (u32 i = 0; i < x.count; i++) {
        /* (an address that says nothing else is no value) */
        b32 bare = Str8HasPrefix(x.items[i].says, Str8Lit("0x"));
        told |= x.items[i].says.size && !bare && !Str8Match(x.items[i].says, Str8Lit("null"));
        mark = hash_on(hash_on(mark, bare ? Str8(0, 0) : x.items[i].says), x.items[i].to_key);
    }
    /* one that only leads to others is told by what those say, up to two steps further */
    if (!told && d->deep < 2) {
        d->deep++;
        for (u32 i = 0; i < Min(x.count, 8u); i++) {
            u32 to = x.items[i].to ? object_at(h, x.items[i].to) : ~0u;
            if (to == ~0u)
                continue;
            ArenaTemp tmp = ScratchGet(&arena, 1);
            HeapObject next;
            object_fill(p, d, h, tmp.arena, to, b_true, &next);
            told |= next.mark != 0;
            mark = (mark ^ next.mark) * 0x100000001b3ull;
            ScratchRelease(tmp);
        }
        d->deep--;
    }
    out->mark = told ? mark | 1 : 0;
    return b_true;
}

/* one a step further, for its mark only: what a field leads to is known again by it */
internal void fields_marked(Proc *p, Dn *d, DnHeap const *h, HeapObject *x) {
    for (u32 i = 0; i < x->field_count; i++) {
        u32 k = x->fields[i].to ? object_at(h, x->fields[i].to) : ~0u;
        if (k == ~0u)
            continue;
        ArenaTemp t = ScratchGet(0, 0);
        HeapObject to;
        object_fill(p, d, h, t.arena, k, b_true, &to);
        x->fields[i].to_mark = to.mark;
        ScratchRelease(t);
    }
}

internal void object_said(Dn *d, HeapObject const *x) {
    u32 at = d->said_count++ % ArrayCount(d->said);
    d->said[at].addr = x->addr;
    d->said[at].when = x->when;
    d->said[at].mark = x->mark;
    d->said[at].key = x->key;
}

/* what is said of an object, in the arena of who asked (a type's key and names stay as long as the program is read) */
internal u32 dotnet_values(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, u64 skip, u32 max,
                           HeapObject *out) {
    Unused(chunks);
    Unused(n);
    Dn *d = dn_of(p);
    u32 count = 0;
    if (!d)
        return 0;
    Arena *own = ArenaAlloc(DN_MOST * 4);
    DnHeap h;
    if (heap_read(p, d, &h, own))
        for (u32 k = 0; k < h.count && count < max; k++) {
            if (!Str8Match(d->types[h.type[k]]->key, key))
                continue;
            if (skip) {
                skip--;
                continue;
            }
            object_fill(p, d, &h, arena, k, b_true, &out[count]);
            fields_marked(p, d, &h, &out[count]);
            object_said(d, &out[count++]);
        }
    ArenaRelease(own);
    return count;
}

/* the object that somebody had at addr with this mark, after the collection `when`: its number; ~0: it isn't there any more, or
 * can't be told from others */
internal u32 object_again(Proc *p, Dn *d, DnHeap const *h, String8 key, u64 addr, u64 mark, u64 when) {
    HeapObject x;
    if (when == h->when) {
        u32 at = object_at(h, addr);
        if (at == ~0u || !Str8Match(d->types[h->type[at]]->key, key))
            return ~0u;
        ArenaTemp t = ScratchGet(0, 0);
        object_fill(p, d, h, t.arena, at, b_true, &x);
        ScratchRelease(t);
        return x.mark == mark ? at : ~0u;
    }
    /* moved, maybe: the one that says the same, if there is just one */
    u32 one = ~0u, same = 0;
    for (u32 k = 0; mark && k < h->count && same < 2; k++) {
        if (!Str8Match(d->types[h->type[k]]->key, key))
            continue;
        ArenaTemp t = ScratchGet(0, 0);
        object_fill(p, d, h, t.arena, k, b_true, &x);
        if (x.mark == mark)
            one = k, same++;
        ScratchRelease(t);
    }
    return same == 1 ? one : ~0u;
}

internal b32 dotnet_value_at(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, u64 addr, u64 mark,
                             u64 when, HeapObject *out) {
    Unused(chunks);
    Unused(n);
    Dn *d = dn_of(p);
    if (!d)
        return b_false;
    Arena *own = ArenaAlloc(DN_MOST * 4);
    DnHeap h;
    u32 k = heap_read(p, d, &h, own) ? object_again(p, d, &h, key, addr, mark, when) : ~0u;
    if (k != ~0u) {
        object_fill(p, d, &h, arena, k, b_true, out);
        fields_marked(p, d, &h, out);
        object_said(d, out);
    }
    ArenaRelease(own);
    return k != ~0u;
}

/* whose the addresses are (the word in front of an object, its lock, ends the one before it, whose size has it) */
internal b32 dotnet_objects_at(Proc *p, Chunk const *chunks, u32 n, Arena *arena, u64 const *addrs, u32 count,
                               Object *out, Field *field_of, ObjectLife *life) {
    Unused(chunks);
    Unused(n);
    Unused(life);
    Dn *d = dn_of(p);
    if (!d)
        return b_false;
    Arena *own = ArenaAlloc(DN_MOST * 4);
    DnHeap h;
    b32 read = heap_read(p, d, &h, own);
    for (u32 i = 0; read && i < count; i++) {
        u32 s = 0;
        while (s < h.seg_count && !(addrs[i] >= h.segs[s].at && addrs[i] < h.segs[s].end && h.segs[s].count))
            s++;
        if (s == h.seg_count)
            continue;
        u32 lo = h.segs[s].first, hi = lo + h.segs[s].count, first = lo;
        u64 off = addrs[i] - h.segs[s].at;
        while (lo < hi) {
            u32 mid = lo + (hi - lo) / 2;
            if ((u64)h.at[mid] * 8 <= off)
                lo = mid + 1;
            else
                hi = mid;
        }
        Object of;
        if (lo == first || !object_fill(p, d, &h, arena, lo - 1, b_true, &of) || addrs[i] - of.addr >= of.size)
            continue;
        object_said(d, &of);
        Rt_ObjectOf(&of, addrs[i], &out[i], &field_of[i]);
    }
    ArenaRelease(own);
    return read;
}

/* Where the object is now that was at addr when somebody was told of it. false: a collection came in between, and it can't
 * be told from others */
internal b32 address_now(Proc *p, Dn *d, DnHeap const *h, u64 *addr) {
    u32 most = Min(d->said_count, (u32)ArrayCount(d->said));
    for (u32 back = 1; back <= most; back++) {
        u32 i = (d->said_count - back) % ArrayCount(d->said);
        if (d->said[i].addr != *addr)
            continue;
        if (d->said[i].when == h->when)
            return b_true;
        u32 k = object_again(p, d, h, d->said[i].key, *addr, d->said[i].mark, d->said[i].when);
        if (k == ~0u)
            return b_false;
        DnSeg const *s = &h->segs[segment_of(h, k)];
        *addr = s->at + (u64)h->at[k] * 8;
        return b_true;
    }
    return object_at(h, *addr) != ~0u;
}

/* a text whole: the object itself, or the one that a field of it leads to */
internal String8 dotnet_value_whole(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, u64 addr, u64 mark,
                                    u64 when, u32 field, u64 most, u64 *all) {
    Unused(chunks);
    Unused(n);
    Dn *d = dn_of(p);
    String8 whole = { 0 };
    *all = 0;
    if (!d)
        return whole;
    Arena *own = ArenaAlloc(DN_MOST * 4);
    DnHeap h;
    u32 k = heap_read(p, d, &h, own) ? object_again(p, d, &h, key, addr, mark, when) : ~0u;
    if (k != ~0u) {
        HeapObject x;
        object_fill(p, d, &h, own, k, b_true, &x);
        b32 itself = field == ~0u || d->types[h.type[k]]->mt == d->string_mt;
        u64 len, at = itself ? x.addr : field < x.field_count ? x.fields[field].to : 0;
        u8 const *letters = at ? string_at(d, &h, at, &len) : 0;
        if (letters) {
            whole = dn_text_whole(arena, letters, len, most);
            *all = dn_letters(letters, len);
        }
    }
    ArenaRelease(own);
    return whole;
}

/* what points to an object. Who else may hold it (a static field of a plain value's kind, a thread's stack, a handle) isn't
 * looked at: that is said, where nothing is found */
internal u32 dotnet_held_by(Proc *p, Chunk const *chunks, u32 n, Arena *arena, u64 addr, u32 max, HeapObject *out,
                            ObjectField *field_of) {
    Unused(chunks);
    Unused(n);
    Dn *d = dn_of(p);
    u32 count = 0;
    if (!d)
        return 0;
    Arena *own = ArenaAlloc(DN_MOST * 4);
    DnHeap h;
    b32 read = heap_read(p, d, &h, own);
    b32 found = read && address_now(p, d, &h, &addr);
    for (u32 i = 0; found && i < h.seg_count; i++) {
        DnSeg const *s = &h.segs[i];
        for (u32 k = s->first; k < s->first + s->count; k++) {
            DnType *t = d->types[h.type[k]];
            u64 off, to, begin = (u64)h.at[k] * 8;
            for (DnRefs r = refs_of(t, s->bytes + begin, s->end - s->at - begin); next_ref(&r, &off, &to);) {
                if (to != addr)
                    continue;
                if (count < max) {
                    ArenaTemp tmp = ScratchGet(&arena, 1);
                    HeapObject x;
                    object_fill(p, d, &h, arena, k, b_false, &out[count]);
                    object_fill(p, d, &h, tmp.arena, k, b_true, &x);
                    /* where the runtime has the program's static fields: arrays that never move, which a program itself
                     * can't make of references */
                    if (s->gen == 4 && t->component == 8 && Str8Match(t->raw, Str8Lit("System.Object[]")))
                        out[count] = (HeapObject){ .says = Str8Lit("a static field, or a text in the code") };
                    else
                        out[count].mark = x.mark;
                    field_of[count] = (ObjectField){ .off = (u32)off, .len = 8, .to = addr };
                    for (u32 f = 0; f < x.field_count; f++)
                        if (x.fields[f].off == off && x.fields[f].to == addr)
                            field_of[count].name = Str8Copy(arena, x.fields[f].name);
                    if (!field_of[count].name.size && t->component)
                        field_of[count].name =
                            Str8F(arena, "[%llu]", (unsigned long long)((off - (t->base_size - 8)) / t->component));
                    ScratchRelease(tmp);
                }
                count++;
                break;
            }
        }
    }
    if (!count && max) {
        /* (that nobody holds it is a strong word: a stranger reads a leak) */
        out[0] =
            (HeapObject){ .says =
                              found ? Str8Lit("no object: a thread's stack, a handle or the runtime itself, which are "
                                              "not looked at")
                                    : Str8Lit("not known just now: a collection came in between") };
        field_of[0] = (ObjectField){ 0 };
        count = 1;
    }
    ArenaRelease(own);
    return count;
}

internal Runtime const Runtime_Dotnet = {
    .name = "dotnet",
    .language = ".NET",
    .moves = b_true,
    .mapping = dotnet_mapping,
    .mapping_fields = dotnet_mapping_fields,
    .types = dotnet_types,
    .values = dotnet_values,
    .value_at = dotnet_value_at,
    .objects_at = dotnet_objects_at,
    .held_by = dotnet_held_by,
    .value_whole = dotnet_value_whole,
};

HEAP_RUNTIME_EXPORT(Runtime_Dotnet);
