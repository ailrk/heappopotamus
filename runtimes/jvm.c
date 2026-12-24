#define _GNU_SOURCE
#include "heap_rt.h"

#include <stdio.h>
#include <string.h>

/* ================================================================== */
/* the JVM (HotSpot)                                                   */
/* ================================================================== */

/*
 * HotSpot describes itself for its serviceability agent: libjvm.so exports
 * gHotSpotVMStructs (each field of its own types: type, field, its offset or,
 * if static, its address), gHotSpotVMTypes (their sizes) and its constants,
 * each table with the offsets of its entries' parts beside it. Everything
 * here is read through them, so the JDK's version only changes which names
 * are there (HeapRegion became G1HeapRegion, CompressedOops::_narrow_oop._base
 * CompressedOops::_base).
 *
 * An object: its mark word, then its class (a narrow Klass*, 4 bytes, the
 * fields from +12), or with compact headers (JDK 24 on) its class in the mark
 * word's top bits (from markWord::klass_shift) and its fields from +8. An
 * array's length follows the header. A class (Klass): its name (a Symbol: its
 * length, its bytes), its layout helper (an instance's size; an array's
 * header size and element size), its super; an InstanceKlass, its fields as
 * a stream (UNSIGNED5 numbers: name, signature, offset, access, flags...) the
 * names and signatures indexes in its constant pool.
 *
 * The Java heap (G1): regions of 2^LogOfHRGrainBytes, each its bottom, top
 * (where it is filled up to) and type; a region's objects one after another
 * from its bottom. A humongous object takes whole regions, from its first.
 */

typedef struct {
    b32 ok;
    b32 compact;    /* compact object headers: the class in the mark word */
    b32 narrow_oop; /* references are 4 bytes, base + (n << shift) */
    u64 oop_base, klass_base;
    u32 oop_shift, klass_shift, mark_klass_shift;
    u32 header;   /* an instance's fields start here; an array's length is here */
    u32 klass_at; /* a narrow class's offset (not compact) */
    u64 heap_lo, heap_hi;
    /* G1 */
    u64 biased_base;
    u32 shift_by, log_grain;
    u32 region_bottom, region_top, region_type;
    u32 tag_starts_humongous, tag_continues_humongous;
    /* classes */
    u32 k_name, k_layout, k_super;
    u32 ik_fields, ik_constants;
    u32 cp_size;
    u32 sym_length, sym_body;
    u32 array_u1_data;
    RtCache klasses; /* Klass* -> JvmKlass* (as u64) */
} Jvm;

typedef struct {
    String8 name, sig;
    u32 offset;
} JvmField;

typedef struct {
    String8 name;     /* as Java writes it: java.lang.String, byte[], Toy$Person */
    i32 layout;       /* its layout helper */
    JvmField *fields; /* an instance's, its supers' too, by offset */
    u32 field_count;
    u32 value_at, coder_at; /* java.lang.String's value and coder; a box's value (coder 0) */
} JvmKlass;

/* ---- the self-description: its tables, read once ---- */

typedef struct {
    String8 type, field;
    b32 is_static;
    u64 value; /* its offset, or its address if static */
} VmEntry;

typedef struct {
    VmEntry *structs;
    u32 struct_count;
    VmEntry *types; /* field empty; value its size */
    u32 type_count;
    VmEntry *constants; /* Int's and Long's: type their name; value theirs */
    u32 constant_count;
} VmTables;

internal u64 sym_word(Proc *p, char const *name) {
    b32 ok;
    u64 at = Proc_SymbolAddress(p, Str8C(name));
    return at ? Rt_ReadWord(p, at, &ok) : 0;
}

internal u32 sym_u32(Proc *p, u64 at) {
    u8 *b = at ? Rt_ReadBytes(p, Rt_KeptArena(p), at, 4) : 0;
    return b ? (u32)GetLE(b, 4) : 0;
}

/* a table of entries, stride bytes each, read in batches until one with no name: each entry's parts at
 * the offsets its table says (name, second name, is-static, value, address); into out */
internal u32 vm_read_table(Proc *p, Arena *a, u64 table, u64 stride, u64 name_off, u64 name2_off, u64 static_off,
                           u64 value_off, u32 value_size, u64 address_off, VmEntry **out) {
    u32 cap = 1024, n = 0;
    VmEntry *e = PushArrayNoZero(a, VmEntry, cap);
    if (!table || !stride || stride > 256)
        return 0;
    for (u64 at = table;; at += 64 * stride) {
        u8 *batch = Rt_ReadBytes(p, a, at, (u32)(64 * stride));
        if (!batch)
            break;
        for (u32 k = 0; k < 64; k++) {
            u8 *ent = batch + k * stride;
            u64 name = GetLE(ent + name_off, 8);
            if (!name) {
                *out = e;
                return n;
            }
            if (n == cap) {
                VmEntry *more = PushArrayNoZero(a, VmEntry, cap * 2);
                MemCopy(more, e, n * sizeof(VmEntry));
                e = more;
                cap *= 2;
            }
            VmEntry *v = &e[n++];
            v->type = Rt_ReadCStr(p, a, name, 96);
            v->field = name2_off != ~0ull ? Rt_ReadCStr(p, a, GetLE(ent + name2_off, 8), 96) : Str8(0, 0);
            v->is_static = static_off != ~0ull && GetLE(ent + static_off, 4) != 0;
            v->value = v->is_static ? GetLE(ent + address_off, 8) : GetLE(ent + value_off, value_size);
        }
    }
    *out = e;
    return n;
}

internal VmTables vm_tables(Proc *p, Arena *a) {
    VmTables t = { 0 };
    t.struct_count = vm_read_table(
        p, a, sym_word(p, "gHotSpotVMStructs"), sym_word(p, "gHotSpotVMStructEntryArrayStride"),
        sym_word(p, "gHotSpotVMStructEntryTypeNameOffset"), sym_word(p, "gHotSpotVMStructEntryFieldNameOffset"),
        sym_word(p, "gHotSpotVMStructEntryIsStaticOffset"), sym_word(p, "gHotSpotVMStructEntryOffsetOffset"), 8,
        sym_word(p, "gHotSpotVMStructEntryAddressOffset"), &t.structs);
    t.type_count = vm_read_table(p, a, sym_word(p, "gHotSpotVMTypes"), sym_word(p, "gHotSpotVMTypeEntryArrayStride"),
                                 sym_word(p, "gHotSpotVMTypeEntryTypeNameOffset"), ~0ull, ~0ull,
                                 sym_word(p, "gHotSpotVMTypeEntrySizeOffset"), 8, 0, &t.types);
    VmEntry *ints = 0, *longs = 0;
    u32 ni =
        vm_read_table(p, a, sym_word(p, "gHotSpotVMIntConstants"), sym_word(p, "gHotSpotVMIntConstantEntryArrayStride"),
                      sym_word(p, "gHotSpotVMIntConstantEntryNameOffset"), ~0ull, ~0ull,
                      sym_word(p, "gHotSpotVMIntConstantEntryValueOffset"), 4, 0, &ints);
    u32 nl = vm_read_table(p, a, sym_word(p, "gHotSpotVMLongConstants"),
                           sym_word(p, "gHotSpotVMLongConstantEntryArrayStride"),
                           sym_word(p, "gHotSpotVMLongConstantEntryNameOffset"), ~0ull, ~0ull,
                           sym_word(p, "gHotSpotVMLongConstantEntryValueOffset"), 8, 0, &longs);
    t.constants = PushArrayNoZero(a, VmEntry, ni + nl + 1);
    MemCopy(t.constants, ints, ni * sizeof(VmEntry));
    MemCopy(t.constants + ni, longs, nl * sizeof(VmEntry));
    t.constant_count = ni + nl;
    return t;
}

/* the entry type::field: its offset (a field) or address (static); the names tried in turn, the first
 * there (JDKs rename them). 0 if none: *found false */
internal u64 vm_struct(VmTables *t, char const *const *names, b32 *found) {
    for (u32 n = 0; names[n]; n++) {
        String8 want = Str8C(names[n]);
        usize colon = Str8FindSubstr(want, Str8Lit("::"));
        String8 type = Str8Prefix(want, colon), field = Str8Skip(want, colon + 2);
        for (u32 i = 0; i < t->struct_count; i++)
            if (Str8Match(t->structs[i].type, type) && Str8Match(t->structs[i].field, field)) {
                *found = b_true;
                return t->structs[i].value;
            }
    }
    *found = b_false;
    return 0;
}

internal u64 vm_constant(VmTables *t, char const *name, u64 dflt) {
    for (u32 i = 0; i < t->constant_count; i++)
        if (Str8Match(t->constants[i].type, Str8C(name)))
            return t->constants[i].value;
    return dflt;
}

internal u64 vm_type_size(VmTables *t, char const *name) {
    for (u32 i = 0; i < t->type_count; i++)
        if (Str8Match(t->types[i].type, Str8C(name)))
            return t->types[i].value;
    return 0;
}

/* a VM flag's value (a bool), from JVMFlag::flags: each its address, its name; dflt if not found */
internal b32 vm_flag(Proc *p, VmTables *t, char const *name, b32 dflt) {
    b32 found, ok;
    u64 flags_at = vm_struct(t, (char const *[]){ "JVMFlag::flags", 0 }, &found);
    u64 count_at = vm_struct(t, (char const *[]){ "JVMFlag::numFlags", 0 }, &found);
    u64 name_off = vm_struct(t, (char const *[]){ "JVMFlag::_name", 0 }, &found);
    u64 addr_off = vm_struct(t, (char const *[]){ "JVMFlag::_addr", 0 }, &found);
    u64 size = vm_type_size(t, "JVMFlag");
    u64 flags = Rt_ReadWord(p, flags_at, &ok), count = Rt_ReadWord(p, count_at, &ok);
    if (!flags || !size || count > 4096)
        return dflt;
    Arena *a = Rt_KeptArena(p);
    u8 *all = Rt_ReadBytes(p, a, flags, (u32)(count * size));
    for (u64 i = 0; all && i < count; i++) {
        u8 *f = all + i * size;
        if (Str8Match(Rt_ReadCStr(p, a, GetLE(f + name_off, 8), 64), Str8C(name))) {
            u8 *val = Rt_ReadBytes(p, a, GetLE(f + addr_off, 8), 1);
            return val ? val[0] != 0 : dflt;
        }
    }
    return dflt;
}

#define NAMES(...) ((char const *[]){ __VA_ARGS__, 0 })

internal Jvm *jvm_of(Proc *p) {
    b32 fresh;
    Jvm *j = Rt_Kept(p, "jvm", sizeof(Jvm), &fresh);
    if (!fresh)
        return j->ok ? j : 0;
    VmTables v = vm_tables(p, Rt_KeptArena(p));
    if (!v.struct_count)
        return 0;
    b32 f, all = b_true, ok;
#define FIELD(var, ...)                                                                                                \
    do {                                                                                                               \
        var = (u32)vm_struct(&v, NAMES(__VA_ARGS__), &f);                                                              \
        all = all && f;                                                                                                \
    } while (0)
#define STATIC(var, ...)                                                                                               \
    do {                                                                                                               \
        u64 at_ = vm_struct(&v, NAMES(__VA_ARGS__), &f);                                                               \
        var = f ? Rt_ReadWord(p, at_, &ok) : 0;                                                                        \
        all = all && f;                                                                                                \
    } while (0)
    j->compact = vm_flag(p, &v, "UseCompactObjectHeaders", b_false);
    j->narrow_oop = vm_flag(p, &v, "UseCompressedOops", b_true);
    STATIC(j->oop_base, "CompressedOops::_base", "CompressedOops::_narrow_oop._base");
    u64 shift;
    STATIC(shift, "CompressedOops::_shift", "CompressedOops::_narrow_oop._shift");
    j->oop_shift = (u32)shift & 0xff;
    STATIC(j->klass_base, "CompressedKlassPointers::_base", "CompressedKlassPointers::_narrow_klass._base");
    STATIC(shift, "CompressedKlassPointers::_shift", "CompressedKlassPointers::_narrow_klass._shift");
    j->klass_shift = (u32)shift & 0xff;
    j->mark_klass_shift = (u32)vm_constant(&v, "markWord::klass_shift", 42);
    if (!j->compact)
        FIELD(j->klass_at, "oopDesc::_compressed_klass", "oopDesc::_metadata._compressed_klass");
    j->header = j->compact ? 8 : j->klass_at + 4;
    /* the heap: CollectedHeap::_reserved, a MemRegion {start, words} */
    u64 heap;
    STATIC(heap, "Universe::_collectedHeap");
    u32 reserved, start, words;
    FIELD(reserved, "CollectedHeap::_reserved");
    FIELD(start, "MemRegion::_start");
    FIELD(words, "MemRegion::_word_size");
    j->heap_lo = Rt_ReadWord(p, heap + reserved + start, &ok);
    j->heap_hi = j->heap_lo + Rt_ReadWord(p, heap + reserved + words, &ok) * 8;
    /* G1: its regions' table, by address */
    u32 hrm, regions, biased, shift_by;
    FIELD(hrm, "G1CollectedHeap::_hrm");
    FIELD(regions, "G1HeapRegionManager::_regions", "HeapRegionManager::_regions");
    FIELD(biased, "G1HeapRegionTable::_biased_base");
    FIELD(shift_by, "G1HeapRegionTable::_shift_by");
    j->biased_base = Rt_ReadWord(p, heap + hrm + regions + biased, &ok);
    j->shift_by = sym_u32(p, heap + hrm + regions + shift_by);
    u64 log_at = vm_struct(&v, NAMES("G1HeapRegion::LogOfHRGrainBytes", "HeapRegion::LogOfHRGrainBytes"), &f);
    j->log_grain = f ? sym_u32(p, log_at) : 0;
    FIELD(j->region_bottom, "G1HeapRegion::_bottom", "HeapRegion::_bottom");
    FIELD(j->region_top, "G1HeapRegion::_top", "HeapRegion::_top");
    FIELD(j->region_type, "G1HeapRegion::_type", "HeapRegion::_type");
    j->tag_starts_humongous = (u32)vm_constant(&v, "G1HeapRegionType::StartsHumongousTag",
                                               vm_constant(&v, "HeapRegionType::StartsHumongousTag", 4));
    j->tag_continues_humongous = (u32)vm_constant(&v, "G1HeapRegionType::ContinuesHumongousTag",
                                                  vm_constant(&v, "HeapRegionType::ContinuesHumongousTag", 5));
    /* classes */
    FIELD(j->k_name, "Klass::_name");
    FIELD(j->k_layout, "Klass::_layout_helper");
    FIELD(j->k_super, "Klass::_super");
    FIELD(j->ik_fields, "InstanceKlass::_fieldinfo_stream");
    FIELD(j->ik_constants, "InstanceKlass::_constants");
    j->cp_size = (u32)vm_type_size(&v, "ConstantPool");
    FIELD(j->sym_length, "Symbol::_length");
    FIELD(j->sym_body, "Symbol::_body");
    FIELD(j->array_u1_data, "Array<u1>::_data");
#undef FIELD
#undef STATIC
    j->klasses = Rt_CacheMake(Rt_KeptArena(p), 1 << 14);
    j->ok = all && j->heap_hi > j->heap_lo && j->biased_base && j->log_grain && j->cp_size;
    return j->ok ? j : 0;
}

/* ---- classes ---- */

internal String8 jvm_symbol(Proc *p, Jvm *j, u64 sym, Arena *arena) {
    u8 *h = sym ? Rt_ReadBytes(p, arena, sym, j->sym_body) : 0;
    if (!h)
        return Str8(0, 0);
    u32 len = (u32)GetLE(h + j->sym_length, 2);
    u8 *body = len < 4096 ? Rt_ReadBytes(p, arena, sym + j->sym_body, len) : 0;
    return body ? Str8(body, len) : Str8(0, 0);
}

/* "java/lang/String" -> "java.lang.String"; "[B" -> "byte[]"; "[Ljava/lang/Object;" -> "java.lang.Object[]" */
internal String8 jvm_java_name(Arena *arena, String8 n) {
    u32 dims = 0;
    while (dims < n.size && n.str[dims] == '[')
        dims++;
    String8 base = Str8Skip(n, dims);
    if (dims) {
        static char const *const prims[][2] = {
            { "B", "byte" }, { "C", "char" }, { "D", "double" }, { "F", "float" },
            { "I", "int" },  { "J", "long" }, { "S", "short" },  { "Z", "boolean" }
        };
        for (u32 k = 0; k < ArrayCount(prims); k++)
            if (Str8Match(base, Str8C(prims[k][0])))
                base = Str8C(prims[k][1]);
        if (base.size > 2 && base.str[0] == 'L')
            base = Str8Prefix(Str8Skip(base, 1), base.size - 2);
    }
    u8 *out = PushArrayNoZero(arena, u8, base.size + dims * 2);
    for (usize i = 0; i < base.size; i++)
        out[i] = base.str[i] == '/' ? '.' : base.str[i];
    for (u32 d = 0; d < dims; d++) {
        out[base.size + d * 2] = '[';
        out[base.size + d * 2 + 1] = ']';
    }
    return Str8(out, base.size + dims * 2);
}

/* HotSpot's UNSIGNED5: no zero byte; a byte below 192 ends a number, the others carry 6 bits more */
internal u32 unsigned5(u8 const *b, u32 n, u32 *at) {
    u32 sum = 0, shift = 0;
    for (u32 k = 0; k < 5 && *at < n; k++) {
        u32 x = b[(*at)++] - 1u;
        sum += x << shift;
        if (x < 191)
            break;
        shift += 6;
    }
    return sum;
}

/* a class's own fields (not static, not injected), from its field stream; into out, at most max */
internal u32 jvm_own_fields(Proc *p, Jvm *j, u64 klass, Arena *arena, JvmField *out, u32 max) {
    b32 ok;
    u64 stream = Rt_ReadWord(p, klass + j->ik_fields, &ok), cp = Rt_ReadWord(p, klass + j->ik_constants, &ok);
    u8 *len = stream ? Rt_ReadBytes(p, arena, stream, 4) : 0;
    u32 n = len ? (u32)GetLE(len, 4) : 0;
    u8 *b = n && n < (1u << 20) ? Rt_ReadBytes(p, arena, stream + j->array_u1_data, n) : 0;
    if (!b || !cp)
        return 0;
    u32 at = 0, count = 0;
    u32 java = unsigned5(b, n, &at);
    unsigned5(b, n, &at); /* how many the VM injected: named elsewhere, and after these */
    for (u32 i = 0; i < java && at < n; i++) {
        u32 name = unsigned5(b, n, &at), sig = unsigned5(b, n, &at), offset = unsigned5(b, n, &at);
        u32 access = unsigned5(b, n, &at), flags = unsigned5(b, n, &at);
        if (flags & 1)
            unsigned5(b, n, &at); /* its initial value's index */
        if (flags & 4)
            unsigned5(b, n, &at); /* its generic signature's */
        if (flags & 16)
            unsigned5(b, n, &at); /* its contention group */
        if ((access & 0x0008) || (flags & 2) || count >= max)
            continue; /* static (kept in its class's mirror), or injected (named elsewhere) */
        u64 cp_entries = cp + j->cp_size;
        u8 *syms =
            Rt_ReadBytes(p, arena, cp_entries + (u64)Min(name, sig) * 8, (Max(name, sig) - Min(name, sig) + 1) * 8);
        if (!syms)
            continue;
        u64 name_sym = GetLE(syms + (name - Min(name, sig)) * 8, 8),
            sig_sym = GetLE(syms + (sig - Min(name, sig)) * 8, 8);
        out[count++] = (JvmField){ jvm_symbol(p, j, name_sym, arena), jvm_symbol(p, j, sig_sym, arena), offset };
    }
    return count;
}

internal int field_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u32 x = ((JvmField const *)a)->offset, y = ((JvmField const *)b)->offset;
    return x < y ? -1 : x > y;
}

/* a class, read once: its name, layout helper, and (an instance class) its fields and its supers' */
internal JvmKlass *jvm_klass(Proc *p, Jvm *j, u64 klass) {
    if (!klass || (klass & 7))
        return 0;
    b32 found, ok;
    u64 *slot = Rt_CacheSlot(&j->klasses, klass, &found);
    if (found)
        return (JvmKlass *)*slot;
    Arena *a = Rt_KeptArena(p);
    JvmKlass *k = 0;
    String8 name = jvm_symbol(p, j, Rt_ReadWord(p, klass + j->k_name, &ok), a);
    u8 *lh = Rt_ReadBytes(p, a, klass + j->k_layout, 4);
    if (name.size && lh) {
        k = PushStruct(a, JvmKlass);
        k->name = jvm_java_name(a, name);
        k->layout = (i32)GetLE(lh, 4);
        if (k->layout > 0) {
            JvmField *all = PushArrayNoZero(a, JvmField, 512);
            u32 n = 0;
            for (u64 c = klass; c && n < 512; c = Rt_ReadWord(p, c + j->k_super, &ok))
                n += jvm_own_fields(p, j, c, a, all + n, 512 - n);
            Sort(all, n, sizeof(JvmField), field_cmp, 0);
            k->fields = all;
            k->field_count = n;
            for (u32 i = 0; i < n; i++) {
                if (Str8Match(all[i].name, Str8Lit("value")))
                    k->value_at = all[i].offset;
                if (Str8Match(all[i].name, Str8Lit("coder")))
                    k->coder_at = all[i].offset;
            }
        }
    }
    if (slot)
        *slot = (u64)k;
    return k;
}

/* an object's class: from its mark word (compact headers) or its narrow class */
internal u64 jvm_klass_of(Jvm *j, u8 const *o) {
    u64 narrow = j->compact ? GetLE(o, 8) >> j->mark_klass_shift : GetLE(o + j->klass_at, 4);
    return narrow ? j->klass_base + (narrow << j->klass_shift) : 0;
}

/* an object's size in bytes from its class (and its length, an array's), 0 if it can't be told */
internal u64 jvm_size(Jvm *j, JvmKlass *k, u8 const *o, u32 have) {
    if (k->layout > 0)
        return (u64)(k->layout & ~1);
    if (k->layout < 0 && have >= j->header + 4) {
        u64 len = GetLE(o + j->header, 4), head = ((u32)k->layout >> 16) & 0xff, log2 = (u32)k->layout & 0x3f;
        return (head + (len << log2) + 7) & ~7ull;
    }
    return 0;
}

internal u64 jvm_ref(Jvm *j, u8 const *at) {
    if (!j->narrow_oop)
        return GetLE(at, 8);
    u64 n = GetLE(at, 4);
    return n ? j->oop_base + (n << j->oop_shift) : 0;
}

/* ---- fields ---- */

internal u32 sig_size(Jvm *j, u8 c) {
    switch (c) {
    case 'B':
    case 'Z':
        return 1;
    case 'C':
    case 'S':
        return 2;
    case 'I':
    case 'F':
        return 4;
    case 'J':
    case 'D':
        return 8;
    }
    return j->narrow_oop ? 4 : 8;
}

/* a primitive's value as Java writes it */
internal String8 jvm_prim(Arena *arena, u8 c, u8 const *b) {
    switch (c) {
    case 'B':
        return Str8F(arena, "%d", (i8)b[0]);
    case 'Z':
        return b[0] ? Str8Lit("true") : Str8Lit("false");
    case 'C': {
        u32 ch = (u32)GetLE(b, 2);
        return ch >= 32 && ch < 127 ? Str8F(arena, "'%c'", (char)ch) : Str8F(arena, "'\\u%04x'", ch);
    }
    case 'S':
        return Str8F(arena, "%d", (i16)GetLE(b, 2));
    case 'I':
        return Str8F(arena, "%d", (i32)GetLE(b, 4));
    case 'J':
        return Str8F(arena, "%lld", (long long)GetLE(b, 8));
    case 'F': {
        u32 raw = (u32)GetLE(b, 4);
        f32 v;
        MemCopy(&v, &raw, 4);
        return Str8F(arena, "%g", (f64)v);
    }
    case 'D': {
        u64 raw = GetLE(b, 8);
        f64 v;
        MemCopy(&v, &raw, 8);
        return Str8F(arena, "%.17g", v);
    }
    }
    return Str8(0, 0);
}

/* the object at address `at`, size bytes, class k: its header and fields in [from, to) (addresses). bytes
 * (got of them, from address base) hold what is said; hdr its first hdr_got bytes, for what its header
 * says (an array's length) */
internal void jvm_object(Jvm *j, RtFields *f, Arena *arena, JvmKlass *k, u8 const *hdr, u32 hdr_got, u8 const *bytes,
                         u32 got, u64 base, u64 at, u64 size, u64 from, u64 to) {
#define IN(off, len)                                                                                                   \
    (at + (off) + (len) > from && at + (off) < to && at + (off) >= base && at + (off) + (len) <= base + got)
#define AT(off) (bytes + (at + (off) - base))
    if (IN(0, 8)) {
        u64 mark = GetLE(AT(0), 8);
        u32 lock = mark & 3, age = (mark >> 3) & 15;
        u64 hash = (mark >> 8) & 0x7fffffff;
        static char const *const locks[] = { "locked (thin)", "unlocked", "locked (a monitor)", "being moved" };
        String8 note = Str8F(arena, "header: mark word: %s, age %u", locks[lock], age);
        if (hash && lock == 1)
            note = Str8F(arena, "%.*s, hash 0x%llx", Str8Expand(note), (unsigned long long)hash);
        if (j->compact)
            note = Str8F(arena, "%.*s; its class: %.*s", Str8Expand(note), Str8Expand(k->name));
        Rt_FieldAdd(f, arena, at, 8, note, 0);
    }
    if (!j->compact && IN(j->klass_at, 4))
        Rt_FieldAdd(f, arena, at + j->klass_at, 4, Str8F(arena, "header: its class: %.*s", Str8Expand(k->name)), 0);
    if (k->layout < 0) {
        /* an array: its length, its elements */
        u64 len = hdr_got >= j->header + 4 ? GetLE(hdr + j->header, 4) : 0;
        if (IN(j->header, 4))
            Rt_FieldAdd(f, arena, at + j->header, 4,
                        Str8F(arena, "%.*s: length %llu", Str8Expand(k->name), (unsigned long long)len), 0);
        u32 head = ((u32)k->layout >> 16) & 0xff, log2 = (u32)k->layout & 0x3f, elem = 1u << log2;
        b32 refs = ((u32)k->layout >> 30) == 2; /* an array of references */
        u8 type = k->name.size > 2 ? k->name.str[0] : 0;
        static char const *const prim[][2] = { { "byte[]", "B" },  { "char[]", "C" },   { "double[]", "D" },
                                               { "float[]", "F" }, { "int[]", "I" },    { "long[]", "J" },
                                               { "short[]", "S" }, { "boolean[]", "Z" } };
        for (u32 q = 0; q < ArrayCount(prim); q++)
            if (Str8Match(k->name, Str8C(prim[q][0])))
                type = (u8)prim[q][1][0];
        /* bytes and booleans 8 to a field, the rest one each */
        u32 group = elem == 1 ? 8 : 1;
        u64 first = from > at + head ? (from - at - head) / (elem * group) * group : 0;
        for (u64 e = first; e < len && at + head + e * elem < to; e += group) {
            u64 off = head + e * elem;
            u32 n = (u32)Min((u64)group, len - e), bytes_n = n * elem;
            if (!IN(off, bytes_n))
                continue;
            if (refs) {
                Rt_FieldAdd(f, arena, at + off, elem,
                            Str8F(arena, "%.*s, element %llu ->", Str8Expand(k->name), (unsigned long long)e),
                            jvm_ref(j, AT(off)));
            } else if (group > 1) {
                /* bytes: their values, and as text if they all could be */
                Out o = OutMake();
                b32 text = type == 'B';
                for (u32 q = 0; q < n; q++) {
                    OutF(&o, "%s%.*s", q ? " " : "", Str8Expand(jvm_prim(arena, type, AT(off + q))));
                    text = text && AT(off + q)[0] >= 32 && AT(off + q)[0] < 127;
                }
                if (text)
                    OutF(&o, "  \"%.*s\"", (int)n, (char const *)AT(off));
                Rt_FieldAdd(f, arena, at + off, bytes_n,
                            Str8F(arena, "%.*s, elements %llu..%llu: %.*s", Str8Expand(k->name), (unsigned long long)e,
                                  (unsigned long long)(e + n - 1), Str8Expand(OutString(&o))),
                            0);
                OutRelease(&o);
            } else {
                Rt_FieldAdd(f, arena, at + off, elem,
                            Str8F(arena, "%.*s, element %llu: %.*s", Str8Expand(k->name), (unsigned long long)e,
                                  Str8Expand(jvm_prim(arena, type, AT(off)))),
                            0);
            }
        }
    } else {
        for (u32 i = 0; i < k->field_count; i++) {
            JvmField *fd = &k->fields[i];
            u8 c = fd->sig.size ? fd->sig.str[0] : 'L';
            u32 n = sig_size(j, c);
            if (fd->offset + n > size || !IN(fd->offset, n))
                continue;
            if (c == 'L' || c == '[')
                Rt_FieldAdd(f, arena, at + fd->offset, n,
                            Str8F(arena, "%.*s.%.*s ->", Str8Expand(k->name), Str8Expand(fd->name)),
                            jvm_ref(j, AT(fd->offset)));
            else
                Rt_FieldAdd(f, arena, at + fd->offset, n,
                            Str8F(arena, "%.*s.%.*s = %.*s", Str8Expand(k->name), Str8Expand(fd->name),
                                  Str8Expand(jvm_prim(arena, c, AT(fd->offset)))),
                            0);
        }
    }
#undef IN
#undef AT
}

/* what a reference is, short: its class, a String's text, a box's value, an array's length */
internal String8 jvm_short(Proc *p, Jvm *j, Arena *arena, u64 ref, u8 const *o, u32 have) {
    if (!ref)
        return Str8Lit("null");
    if (have < 16)
        return Str8F(arena, "0x%llx", (unsigned long long)ref);
    JvmKlass *k = jvm_klass(p, j, jvm_klass_of(j, o));
    if (!k)
        return Str8F(arena, "0x%llx", (unsigned long long)ref);
    if (k->layout < 0) {
        u64 len = GetLE(o + j->header, 4);
        String8 what = Str8F(arena, "%.*s (length %llu)", Str8Expand(k->name), (unsigned long long)len);
        /* a byte[] of text (a String's): what it says */
        u32 at = j->header + 4, n = (u32)Min(len, (u64)(have > at ? have - at : 0));
        b32 text = Str8Match(k->name, Str8Lit("byte[]")) && n;
        for (u32 q = 0; q < n && text; q++)
            text = o[at + q] >= 32 && o[at + q] < 127 && o[at + q] != '"';
        return text ? Str8F(arena, "%.*s \"%.*s\"%s", Str8Expand(what), (int)n, (char const *)o + at,
                            n < len ? "..." : "")
                    : what;
    }
    if (Str8Match(k->name, Str8Lit("java.lang.String")) && k->value_at && k->value_at + 4 <= have) {
        /* its bytes: a byte[] (Latin-1, or UTF-16 if coder is 1) */
        u64 value = jvm_ref(j, o + k->value_at);
        u32 coder = k->coder_at && k->coder_at < have ? o[k->coder_at] : 0;
        u8 *arr = value ? Rt_ReadBytes(p, arena, value, 16 + 128) : 0;
        if (arr) {
            u64 len = GetLE(arr + j->header, 4);
            u32 head = j->header + 4; /* a byte[]'s elements right after its length */
            Out out = OutMake();
            u64 chars = coder ? len / 2 : len;
            for (u64 i = 0; i < chars && i < 60 && head + (coder ? i * 2 + 2 : i + 1) <= 16 + 128; i++) {
                u32 ch = coder ? (u32)GetLE(arr + head + i * 2, 2) : arr[head + i];
                OutStr(&out, ch >= 32 && ch < 127 && ch != '"' ? Str8((u8 *)&ch, 1) : Str8Lit("."));
            }
            String8 text = Str8F(arena, "String \"%.*s\"%s", Str8Expand(OutString(&out)), chars > 60 ? "..." : "");
            OutRelease(&out);
            return text;
        }
    }
    static char const *const boxes[][2] = { { "java.lang.Integer", "I" },   { "java.lang.Long", "J" },
                                            { "java.lang.Short", "S" },     { "java.lang.Byte", "B" },
                                            { "java.lang.Character", "C" }, { "java.lang.Boolean", "Z" },
                                            { "java.lang.Double", "D" },    { "java.lang.Float", "F" } };
    for (u32 q = 0; q < ArrayCount(boxes); q++)
        if (Str8Match(k->name, Str8C(boxes[q][0])) && k->value_at && k->value_at + 8 <= have)
            return Str8F(arena, "%.*s %.*s", Str8Expand(Str8Skip(k->name, 10)),
                         Str8Expand(jvm_prim(arena, (u8)boxes[q][1][0], o + k->value_at)));
    return k->name;
}

/* the G1 region holding addr: its bottom and top, and whether it is part of a humongous object */
internal b32 jvm_region(Proc *p, Jvm *j, u64 addr, u64 *bottom, u64 *top, u32 *tag) {
    b32 ok;
    u64 region = Rt_ReadWord(p, j->biased_base + (addr >> j->shift_by) * 8, &ok);
    if (!ok || !region)
        return b_false;
    u8 *r = Rt_ReadBytes(p, Rt_KeptArena(p), region, Max(j->region_type, Max(j->region_top, j->region_bottom)) + 8);
    if (!r)
        return b_false;
    *bottom = GetLE(r + j->region_bottom, 8);
    *top = GetLE(r + j->region_top, 8);
    *tag = (u32)GetLE(r + j->region_type, 4);
    return *bottom <= addr && addr < *bottom + (1ull << j->log_grain);
}

internal u32 jvm_mapping_fields(Proc *p, u64 lo, u64 hi, u8 const *page, u32 got, u64 from, u64 to, Arena *arena,
                                ChunkField **out) {
    Jvm *j = jvm_of(p);
    if (!j || hi <= j->heap_lo || lo >= j->heap_hi)
        return 0;
    RtFields f = { 0 };
    u64 a0 = lo + from, a1 = lo + to;
    for (u64 addr = a0; addr < a1;) {
        u64 bottom, top;
        u32 tag;
        u64 grain = 1ull << j->log_grain;
        if (!jvm_region(p, j, addr, &bottom, &top, &tag))
            break;
        u64 region_end = Min(bottom + grain, a1);
        u64 start = bottom;
        if (tag == j->tag_continues_humongous) {
            /* a humongous object's later region: it starts in its first */
            for (u32 back = 0; back < 4096 && tag == j->tag_continues_humongous; back++)
                if (!jvm_region(p, j, start - grain, &start, &top, &tag))
                    break;
            top = region_end;
        }
        b32 humongous = tag == j->tag_starts_humongous || tag == j->tag_continues_humongous;
        u64 walk_to = humongous ? region_end : Min(top, region_end);
        if (walk_to <= addr) {
            Rt_FieldAdd(&f, arena, addr, (u32)(region_end - addr),
                        Str8Lit("free: not given out yet (above the region's top)"), 0);
            addr = region_end;
            continue;
        }
        if (humongous) {
            /* one object: its header from its start, its fields or elements from the page */
            u8 *h = Rt_ReadBytes(p, arena, start, 64);
            JvmKlass *k = h ? jvm_klass(p, j, jvm_klass_of(j, h)) : 0;
            u64 size = k ? jvm_size(j, k, h, 64) : 0;
            if (size)
                jvm_object(j, &f, arena, k, h, 64, page, got, lo + from, start, size, addr, region_end);
            addr = region_end;
            continue;
        }
        if (walk_to - bottom > (64ull << 20))
            break;
        u8 *b = Rt_ReadBytes(p, arena, bottom, (u32)(walk_to - bottom));
        if (!b)
            break;
        for (u64 at = bottom; at < walk_to;) {
            u8 const *o = b + (at - bottom);
            u32 have = (u32)(walk_to - at);
            JvmKlass *k = have >= 16 ? jvm_klass(p, j, jvm_klass_of(j, o)) : 0;
            u64 size = k ? jvm_size(j, k, o, have) : 0;
            if (!size || at + size > walk_to) {
                /* not an object: the unused end of a thread's allocation buffer (filled only when it is
                 * retired). The next object is after it, on a word with a class */
                u64 gap = at;
                for (at += 8; at + 16 <= walk_to; at += 8) {
                    u8 const *q = b + (at - bottom);
                    JvmKlass *qk = jvm_klass(p, j, jvm_klass_of(j, q));
                    u64 qs = qk ? jvm_size(j, qk, q, (u32)(walk_to - at)) : 0;
                    if (qs && at + qs <= walk_to)
                        break;
                }
                if (at + 16 > walk_to)
                    at = walk_to;
                if (at > addr && gap < region_end)
                    Rt_FieldAdd(&f, arena, Max(gap, addr), (u32)(at - Max(gap, addr)),
                                Str8Lit("no object: the unused end of a thread's allocation buffer"), 0);
                continue;
            }
            if (at + size > addr)
                jvm_object(j, &f, arena, k, o, have, b, (u32)(walk_to - bottom), bottom, at, size, addr, region_end);
            at += size;
        }
        if (top < region_end && top >= addr)
            Rt_FieldAdd(&f, arena, top, (u32)(region_end - top),
                        Str8Lit("free: not given out yet (above the region's top)"), 0);
        addr = region_end;
    }
    /* offsets were addresses: from lo */
    for (u32 i = 0; i < f.count; i++)
        f.items[i].off -= lo;
    /* what each reference is: read at once */
    u32 nr = 0;
    for (u32 i = 0; i < f.count; i++)
        nr += f.ref[i] != 0;
    u64 *src = PushArrayNoZero(arena, u64, nr + 1);
    u8 **dst = PushArrayNoZero(arena, u8 *, nr + 1);
    u32 *want = PushArrayNoZero(arena, u32, nr + 1), *had = PushArray(arena, u32, nr + 1), k = 0;
    for (u32 i = 0; i < f.count; i++)
        if (f.ref[i]) {
            src[k] = f.ref[i];
            dst[k] = PushArrayNoZero(arena, u8, 72);
            want[k++] = 64;
        }
    Proc_ReadMany(p, src, dst, want, had, k);
    for (u32 i = 0, q = 0; i < f.count; i++) {
        String8 *note = &f.items[i].note;
        if (f.ref[i]) {
            *note = Str8F(arena, "%.*s %.*s", Str8Expand(*note),
                          Str8Expand(jvm_short(p, j, arena, f.ref[i], dst[q], had[q])));
            q++;
        } else if (note->size && note->str[note->size - 1] == '>') {
            *note = Str8F(arena, "%.*s null", Str8Expand(*note));
        }
    }
    *out = f.items;
    return f.count;
}

internal Runtime const Runtime_Jvm = {
    .name = "jvm",
    .language = "Java",
    .mapping_fields = jvm_mapping_fields,
};

HEAP_RUNTIME_EXPORT(Runtime_Jvm);
