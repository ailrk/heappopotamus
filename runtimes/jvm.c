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

typedef enum {
    Gc_Unread, /* ZGC, Epsilon, and whatever comes */
    Gc_G1,
    Gc_Serial,
    Gc_Parallel,
    Gc_Shenandoah,
} JvmCollector;

/* where a collector's stretches of objects are told: each a chain of pointers from the heap, to a space's bottom and top */
typedef struct {
    u64 young, old;            /* the generations, or (statics) where a pointer to each is */
    u32 eden, from;            /* in the young one: a pointer to each */
    u32 of_old;                /* in the old one */
    u32 bottom, top;           /* in a space */
    u32 regions, count, state; /* Shenandoah's */
} JvmSpaces;

typedef struct {
    b32 ok;
    b32 compact;    /* compact object headers: the class in the mark word */
    b32 narrow_oop; /* references are 4 bytes, base + (n << shift) */
    b32 wide_klass; /* an object's class is 8 bytes, its address (-XX:-UseCompressedClassPointers, until JDK 25) */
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
    b32 fields_of_six;
    u32 ik_field_count, array_u2_data;
    RtCache klasses; /* Klass* -> JvmKlass* (as u64) */
    /* the heap by type */
    JvmCollector collector;
    b32 typed;       /* all that is needed for it was found */
    u64 heap;        /* the CollectedHeap */
    u32 collections; /* CollectedHeap::_total_collections */
    u32 k_mirror, k_loader, k_vtable, ik_itable, ik_oop_maps, ik_size, cld_loader, cld_klasses, k_next, element_klass;
    u32 mirror_size,
        mirror_statics; /* in a java.lang.Class: how big it is, how many static references are at its end */
    u32 tag_eden;
    JvmSpaces spaces;
    /* what the program holds its objects by (0: not told) */
    u64 threads, loaders;         /* where a pointer to the list of threads is, and one to the first loader */
    u32 list_count, list_threads; /* in the list */
    u32 t_object, t_stack, t_stack_size, t_sp; /* in a thread */
    u32 cld_next, cp_cache, cache_refs;
} Jvm;

typedef struct {
    String8 name, sig;
    u32 offset;
} JvmField;

typedef struct {
    u32 from, count;
} JvmOopMap;

typedef struct {
    String8 name;     /* as Java writes it: java.lang.String, byte[], Toy$Person */
    i32 layout;       /* its layout helper */
    JvmField *fields; /* an instance's, its supers' too, by offset */
    u32 field_count;
    u32 value_at, coder_at; /* java.lang.String's value and coder; a box's value (coder 0) */
    u64 at;                 /* the Klass */
    /* where its objects have references, by HotSpot's own maps (a weak one isn't in them): from, how many */
    JvmOopMap *oop_maps;
    u32 oop_map_count;
    b32 is_mirror; /* java.lang.Class: each of its objects says itself how big it is */
    b32 is_stack;  /* a virtual thread's stack, put away while it waits: as big as it was deep */
    u32 stack_size_at;
    u32 type; /* its place in the census + 1; 0: not yet */
} JvmKlass;

internal b32 read_to(Proc *p, u64 addr, void *to, u32 n) {
    u8 *dst = to;
    u32 got = 0;
    Proc_ReadMany(p, &addr, &dst, &n, &got, 1);
    return got == n;
}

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

/* what the heap by type needs besides */
internal void jvm_typed_of(Proc *p, Jvm *j, VmTables *v, u64 heap) {
    b32 f, all = b_true;
#define FIELD(var, ...)                                                                                                \
    do {                                                                                                               \
        var = (u32)vm_struct(v, NAMES(__VA_ARGS__), &f);                                                               \
        all = all && f;                                                                                                \
    } while (0)
#define NUMBER(var, ...)                                                                                               \
    do {                                                                                                               \
        u64 at_ = vm_struct(v, NAMES(__VA_ARGS__), &f);                                                                \
        var = f ? sym_u32(p, at_) : 0;                                                                                 \
        all = all && f;                                                                                                \
    } while (0)
    j->heap = heap;
    FIELD(j->collections, "CollectedHeap::_total_collections");
    FIELD(j->k_mirror, "Klass::_java_mirror");
    FIELD(j->k_loader, "Klass::_class_loader_data");
    FIELD(j->k_vtable, "Klass::_vtable_len");
    FIELD(j->ik_itable, "InstanceKlass::_itable_len");
    FIELD(j->ik_oop_maps, "InstanceKlass::_nonstatic_oop_map_size");
    FIELD(j->cld_loader, "ClassLoaderData::_class_loader");
    FIELD(j->cld_klasses, "ClassLoaderData::_klasses");
    FIELD(j->k_next, "Klass::_next_link");
    FIELD(j->element_klass, "ObjArrayKlass::_element_klass");
    j->ik_size = (u32)vm_type_size(v, "InstanceKlass");
    NUMBER(j->mirror_size, "java_lang_Class::_oop_size_offset");
    NUMBER(j->mirror_statics, "java_lang_Class::_static_oop_field_count_offset");
    JvmSpaces *s = &j->spaces;
    if (vm_flag(p, v, "UseG1GC", b_false)) {
        j->collector = Gc_G1;
        j->tag_eden = (u32)vm_constant(v, "G1HeapRegionType::EdenTag", vm_constant(v, "HeapRegionType::EdenTag", 2));
    } else if (vm_flag(p, v, "UseSerialGC", b_false)) {
        j->collector = Gc_Serial;
        FIELD(s->young, "SerialHeap::_young_gen", "GenCollectedHeap::_young_gen");
        FIELD(s->old, "SerialHeap::_old_gen", "GenCollectedHeap::_old_gen");
        FIELD(s->eden, "DefNewGeneration::_eden_space");
        FIELD(s->from, "DefNewGeneration::_from_space");
        FIELD(s->of_old, "TenuredGeneration::_the_space");
        FIELD(s->bottom, "ContiguousSpace::_bottom", "Space::_bottom");
        FIELD(s->top, "ContiguousSpace::_top");
        s->young += heap;
        s->old += heap;
    } else if (vm_flag(p, v, "UseParallelGC", b_false)) {
        j->collector = Gc_Parallel;
        s->young = vm_struct(v, NAMES("ParallelScavengeHeap::_young_gen"), &f), all = all && f;
        s->old = vm_struct(v, NAMES("ParallelScavengeHeap::_old_gen"), &f), all = all && f;
        FIELD(s->eden, "PSYoungGen::_eden_space");
        FIELD(s->from, "PSYoungGen::_from_space");
        FIELD(s->of_old, "PSOldGen::_object_space");
        FIELD(s->bottom, "MutableSpace::_bottom");
        FIELD(s->top, "MutableSpace::_top");
    } else if (vm_flag(p, v, "UseShenandoahGC", b_false)) {
        j->collector = Gc_Shenandoah;
        FIELD(s->regions, "ShenandoahHeap::_regions");
        FIELD(s->count, "ShenandoahHeap::_num_regions");
        FIELD(s->bottom, "ShenandoahHeapRegion::_bottom");
        FIELD(s->top, "ShenandoahHeapRegion::_top");
    }
    j->typed = all && j->ik_size && j->mirror_size;
    all = b_true;
    j->threads = vm_struct(v, NAMES("ThreadsSMRSupport::_java_thread_list"), &f), all = all && f;
    j->loaders = vm_struct(v, NAMES("ClassLoaderDataGraph::_head"), &f), all = all && f;
    FIELD(j->list_count, "ThreadsList::_length");
    FIELD(j->list_threads, "ThreadsList::_threads");
    FIELD(j->t_object, "JavaThread::_threadObj");
    FIELD(j->t_stack, "JavaThread::_stack_base");
    FIELD(j->t_stack_size, "JavaThread::_stack_size");
    FIELD(j->t_sp, "JavaThread::_anchor");
    FIELD(j->cld_next, "ClassLoaderData::_next");
    FIELD(j->cp_cache, "ConstantPool::_cache");
    FIELD(j->cache_refs, "ConstantPoolCache::_resolved_references");
    if (!all)
        j->threads = j->loaders = 0;
#undef FIELD
#undef NUMBER
}

internal Jvm *jvm_of(Proc *p) {
    b32 fresh;
    Jvm *j = Rt_Kept(p, "jvm", sizeof(Jvm), &fresh);
    if (!fresh)
        return j;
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
    j->wide_klass = !j->compact && !vm_flag(p, &v, "UseCompressedClassPointers", b_true);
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
    j->header = j->compact ? 8 : j->klass_at + (j->wide_klass ? 8 : 4);
    /* the heap: CollectedHeap::_reserved, a MemRegion {start, words} */
    u64 heap;
    STATIC(heap, "Universe::_collectedHeap");
    u32 reserved, start, words;
    FIELD(reserved, "CollectedHeap::_reserved");
    FIELD(start, "MemRegion::_start");
    FIELD(words, "MemRegion::_word_size");
    j->heap_lo = Rt_ReadWord(p, heap + reserved + start, &ok);
    j->heap_hi = j->heap_lo + Rt_ReadWord(p, heap + reserved + words, &ok) * 8;
    b32 basics = all;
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
    b32 g1 = all;
    all = basics;
    /* classes */
    FIELD(j->k_name, "Klass::_name");
    FIELD(j->k_layout, "Klass::_layout_helper");
    FIELD(j->k_super, "Klass::_super");
    j->ik_fields = (u32)vm_struct(&v, NAMES("InstanceKlass::_fieldinfo_stream"), &f);
    if (!f) { /* until JDK 20: six numbers of 2 bytes for each */
        j->fields_of_six = b_true;
        FIELD(j->ik_fields, "InstanceKlass::_fields");
        FIELD(j->ik_field_count, "InstanceKlass::_java_fields_count");
        FIELD(j->array_u2_data, "Array<u2>::_data");
    }
    FIELD(j->ik_constants, "InstanceKlass::_constants");
    j->cp_size = (u32)vm_type_size(&v, "ConstantPool");
    FIELD(j->sym_length, "Symbol::_length");
    FIELD(j->sym_body, "Symbol::_body");
    FIELD(j->array_u1_data, "Array<u1>::_data");
#undef FIELD
#undef STATIC
    j->klasses = Rt_CacheMake(Rt_KeptArena(p), 1 << 17);
    jvm_typed_of(p, j, &v, heap);
    j->typed = j->typed && all && j->heap_hi > j->heap_lo && j->cp_size;
    j->ok = all && g1 && j->heap_hi > j->heap_lo && j->biased_base && j->log_grain && j->cp_size;
    return j;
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

internal void field_add(Proc *p, Jvm *j, u64 cp, u32 name, u32 sig, u32 offset, Arena *arena, JvmField *out,
                        u32 *count) {
    u64 entries = cp + j->cp_size;
    u32 from = Min(name, sig);
    u8 *syms = Rt_ReadBytes(p, arena, entries + (u64)from * 8, (Max(name, sig) - from + 1) * 8);
    if (syms)
        out[(*count)++] = (JvmField){ jvm_symbol(p, j, GetLE(syms + (name - from) * 8, 8), arena),
                                      jvm_symbol(p, j, GetLE(syms + (sig - from) * 8, 8), arena), offset };
}

/* the same as JDKs before 21 have them: access, name, signature, initial value, offset (in two, with 2 bits of what it is) */
internal u32 jvm_fields_of_six(Proc *p, Jvm *j, u64 klass, Arena *arena, JvmField *out, u32 max) {
    b32 ok;
    u64 list = Rt_ReadWord(p, klass + j->ik_fields, &ok), cp = Rt_ReadWord(p, klass + j->ik_constants, &ok);
    u32 n = sym_u32(p, klass + j->ik_field_count) & 0xffff, count = 0;
    u8 *b = list && cp && n ? Rt_ReadBytes(p, arena, list + j->array_u2_data, n * 12) : 0;
    for (u32 i = 0; b && i < n && count < max; i++) {
        u8 const *f = b + i * 12;
        if (!(GetLE(f, 2) & 0x0008))
            field_add(p, j, cp, (u32)GetLE(f + 2, 2), (u32)GetLE(f + 4, 2), (u32)GetLE(f + 8, 4) >> 2, arena, out,
                      &count);
    }
    return count;
}

/* a class's own fields (not static, not injected), from its field stream; into out, at most max */
internal u32 jvm_own_fields(Proc *p, Jvm *j, u64 klass, Arena *arena, JvmField *out, u32 max) {
    if (j->fields_of_six)
        return jvm_fields_of_six(p, j, klass, arena, out, max);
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
        field_add(p, j, cp, name, sig, offset, arena, out, &count);
    }
    return count;
}

internal int field_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u32 x = ((JvmField const *)a)->offset, y = ((JvmField const *)b)->offset;
    return x < y ? -1 : x > y;
}

/* An instance's references: blocks of (offset, how many), after the class's tables of methods */
internal void jvm_oop_maps(Proc *p, Jvm *j, JvmKlass *k, Arena *arena) {
    u32 words = sym_u32(p, k->at + j->ik_oop_maps),
        tables = sym_u32(p, k->at + j->k_vtable) + sym_u32(p, k->at + j->ik_itable);
    if (!words || words > 4096 || tables > (1u << 20))
        return;
    u8 *maps = Rt_ReadBytes(p, arena, k->at + j->ik_size + (u64)tables * 8, words * 8);
    if (!maps)
        return;
    k->oop_maps = PushArrayNoZero(arena, JvmOopMap, words);
    for (u32 i = 0; i < words; i++) {
        k->oop_maps[i].from = (u32)GetLE(maps + i * 8, 4);
        k->oop_maps[i].count = (u32)GetLE(maps + i * 8 + 4, 4);
    }
    k->oop_map_count = words;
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
        k->at = klass;
        k->name = jvm_java_name(a, name);
        k->layout = (i32)GetLE(lh, 4);
        k->is_mirror = Str8Match(k->name, Str8Lit("java.lang.Class"));
        k->is_stack = Str8Match(k->name, Str8Lit("jdk.internal.vm.StackChunk"));
        if (k->layout > 0 && j->typed)
            jvm_oop_maps(p, j, k, a);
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
                if (k->is_stack && Str8Match(all[i].name, Str8Lit("size")))
                    k->stack_size_at = all[i].offset;
            }
        }
    }
    if (slot)
        *slot = (u64)k;
    return k;
}

/* an object's class: from its mark word (compact headers) or its narrow class */
internal u64 jvm_klass_of(Jvm *j, u8 const *o) {
    if (j->wide_klass)
        return GetLE(o + j->klass_at, 8);
    u64 narrow = j->compact ? GetLE(o, 8) >> j->mark_klass_shift : GetLE(o + j->klass_at, 4);
    return narrow ? j->klass_base + (narrow << j->klass_shift) : 0;
}

/* where an array's elements begin: not always right after its length */
internal u32 array_head(JvmKlass const *k) {
    return ((u32)k->layout >> 16) & 0xff;
}

/* an object's size in bytes from its class (and its length, an array's), 0 if it can't be told */
internal u64 jvm_size(Jvm *j, JvmKlass *k, u8 const *o, u32 have) {
    if (k->is_mirror && j->mirror_size) /* with the statics of the class it stands for */
        return have >= j->mirror_size + 4 ? GetLE(o + j->mirror_size, 4) * 8 : 0;
    if (k->is_stack && k->stack_size_at) { /* and behind it a bit for each place that may hold a reference */
        u64 words = have >= k->stack_size_at + 4 ? GetLE(o + k->stack_size_at, 4) : 0;
        return (u64)(k->layout & ~1) + words * 8 + (words * (j->narrow_oop ? 2 : 1) + 63) / 64 * 8;
    }
    if (k->layout > 0)
        return (u64)(k->layout & ~1);
    if (k->layout < 0 && have >= j->header + 4) {
        u64 len = GetLE(o + j->header, 4), head = array_head(k), log2 = (u32)k->layout & 0x3f;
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
        return Rt_Real(arena, v, 4);
    }
    case 'D': {
        u64 raw = GetLE(b, 8);
        f64 v;
        MemCopy(&v, &raw, 8);
        return Rt_Real(arena, v, 8);
    }
    }
    return Str8(0, 0);
}

/* the object at address `at`, size bytes, class k: its header and fields that the page asks about (pg: in
 * addresses, not offsets); hdr its first hdr_got bytes, for what its header says (an array's length) */
internal void jvm_object(Jvm *j, RtFields *f, Arena *arena, JvmKlass *k, u8 const *hdr, u32 hdr_got, PageView const *pg,
                         u64 at, u64 size) {
    u64 from = pg->from, to = pg->to;
#define IN(off, len) Rt_PageHas(pg, at + (off), (len))
#define AT(off)      Rt_PageAt(pg, at + (off))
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
    if (!j->compact && IN(j->klass_at, j->header - j->klass_at))
        Rt_FieldAdd(f, arena, at + j->klass_at, j->header - j->klass_at,
                    Str8F(arena, "header: its class: %.*s", Str8Expand(k->name)), 0);
    if (k->layout < 0) {
        /* an array: its length, its elements */
        u64 len = hdr_got >= j->header + 4 ? GetLE(hdr + j->header, 4) : 0;
        if (IN(j->header, 4))
            Rt_FieldAdd(f, arena, at + j->header, 4,
                        Str8F(arena, "%.*s: length %llu", Str8Expand(k->name), (unsigned long long)len), 0);
        u32 head = array_head(k), log2 = (u32)k->layout & 0x3f, elem = 1u << log2;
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
        u32 at = array_head(k), n = (u32)Min(len, (u64)(have > at ? have - at : 0));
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
            JvmKlass *of = jvm_klass(p, j, jvm_klass_of(j, arr));
            u32 head = of && of->layout < 0 ? array_head(of) : 16 + 128;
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

internal u32 jvm_mapping_fields(Proc *p, u64 lo, u64 hi, PageView const *view, Arena *arena, ChunkField **out) {
    u8 const *page = view->bytes;
    u32 got = view->got;
    u64 from = view->from, to = view->to;
    Jvm *j = jvm_of(p);
    if (!j || !j->ok || hi <= j->heap_lo || lo >= j->heap_hi)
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
                jvm_object(j, &f, arena, k, h, 64, &(PageView){ page, got, lo + from, addr, region_end }, start, size);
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
                jvm_object(j, &f, arena, k, o, have,
                           &(PageView){ b, (u32)(walk_to - bottom), bottom, addr, region_end }, at, size);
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

/* ---- the heap by type ---- */

/* a stretch of objects, one after another from lo to top */
typedef struct {
    u64 lo, top;
    b32 young; /* filled since the last collection: many of its objects nobody uses any more */
    b32 big;   /* one object of its own, in regions of its own */
} JvmSpace;
typedef struct {
    JvmSpace *items;
    u32 count;
} JvmSpaceList;

internal u32 jvm_collections(Proc *p, Jvm *j) {
    return sym_u32(p, j->heap + j->collections);
}

/* the words of many places, read at once; 0 for one that can't be read */
internal void read_words(Proc *p, Arena *arena, u64 *src, u64 *to, u32 n) {
    u8 **dst = PushArrayNoZero(arena, u8 *, n + 1);
    u32 *len = PushArrayNoZero(arena, u32, n + 1), *got = PushArray(arena, u32, n + 1);
    for (u32 i = 0; i < n; i++) {
        dst[i] = (u8 *)&to[i];
        len[i] = 8;
    }
    Proc_ReadMany(p, src, dst, len, got, n);
    for (u32 i = 0; i < n; i++)
        to[i] = got[i] == 8 ? GetLE((u8 *)&to[i], 8) : 0;
}

internal void space_add(Proc *p, Jvm *j, JvmSpaceList *to, u64 space, b32 young) {
    b32 ok;
    u64 lo = Rt_ReadWord(p, space + j->spaces.bottom, &ok), top = Rt_ReadWord(p, space + j->spaces.top, &ok);
    if (lo && top > lo && lo >= j->heap_lo && top <= j->heap_hi)
        to->items[to->count++] = (JvmSpace){ lo, top, young, b_false };
}

internal int space_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = ((JvmSpace const *)a)->lo, y = ((JvmSpace const *)b)->lo;
    return x < y ? -1 : x > y;
}

/* where the objects are now, by address; G1's and Shenandoah's in regions */
internal JvmSpaceList jvm_spaces(Proc *p, Jvm *j, Arena *arena) {
    JvmSpaceList l = { 0 };
    b32 ok;
    if (j->collector == Gc_Serial || j->collector == Gc_Parallel) {
        l.items = PushArray(arena, JvmSpace, 3);
        u64 young = Rt_ReadWord(p, j->spaces.young, &ok), old = Rt_ReadWord(p, j->spaces.old, &ok);
        space_add(p, j, &l, Rt_ReadWord(p, young + j->spaces.eden, &ok), b_true);
        space_add(p, j, &l, Rt_ReadWord(p, young + j->spaces.from, &ok), b_false);
        space_add(p, j, &l, Rt_ReadWord(p, old + j->spaces.of_old, &ok), b_false);
        Sort(l.items, l.count, sizeof(JvmSpace), space_cmp, 0); /* (which of them is first is the collector's affair) */
        return l;
    }
    u64 n = 0, table = 0;
    if (j->collector == Gc_G1) {
        n = (j->heap_hi - j->heap_lo) >> j->log_grain;
        table = j->biased_base + (j->heap_lo >> j->shift_by) * 8;
    } else if (j->collector == Gc_Shenandoah) {
        n = Rt_ReadWord(p, j->heap + j->spaces.count, &ok);
        table = Rt_ReadWord(p, j->heap + j->spaces.regions, &ok);
    }
    if (!n || n > (1u << 20))
        return l;
    u64 *src = PushArrayNoZero(arena, u64, n * 3), *regions = PushArray(arena, u64, n),
        *said = PushArray(arena, u64, n * 3);
    for (u64 i = 0; i < n; i++)
        src[i] = table + i * 8;
    read_words(p, arena, src, regions, (u32)n);
    b32 g1 = j->collector == Gc_G1;
    u32 count = 0; /* (one that was never used isn't there) */
    for (u64 i = 0; i < n; i++)
        if (regions[i])
            regions[count++] = regions[i];
    for (u32 i = 0; i < count; i++) {
        src[i * 3] = regions[i] + (g1 ? j->region_bottom : j->spaces.bottom);
        src[i * 3 + 1] = regions[i] + (g1 ? j->region_top : j->spaces.top);
        src[i * 3 + 2] = regions[i] + (g1 ? j->region_type : 0);
    }
    read_words(p, arena, src, said, count * 3);
    l.items = PushArray(arena, JvmSpace, count + 1);
    for (u32 i = 0; i < count; i++) {
        u64 lo = said[i * 3], top = said[i * 3 + 1];
        u32 tag = g1 ? (u32)said[i * 3 + 2] : ~0u;
        if (top <= lo || lo < j->heap_lo || top > j->heap_hi)
            continue;
        if (tag == j->tag_continues_humongous && l.count && l.items[l.count - 1].big) {
            l.items[l.count - 1].top = top;
            continue;
        }
        l.items[l.count++] = (JvmSpace){ lo, top, g1 && tag == j->tag_eden, g1 && tag == j->tag_starts_humongous };
    }
    return l;
}

/* The types met so far, kept from look to look: a class says what it is once. By key: many a class made as the program runs
 * (a lambda's) is one type */
typedef struct {
    Arena *arena;
    HeapType *types;
    u32 count, cap;
    RtCache by_key;
    String8 main_class, main_file; /* what it was started with: a class, or a jar */
} JvmCensus;

internal u32 census_type(JvmCensus *c, HeapType type) {
    b32 found;
    u64 *slot = Rt_CacheSlot(&c->by_key, Str8Hash(type.key), &found);
    if (found)
        return (u32)*slot - 1;
    if (!slot)
        return 0; /* full: the first of all, "other" */
    if (c->count == c->cap) {
        HeapType *more = PushArrayNoZero(c->arena, HeapType, c->cap * 2);
        MemCopy(more, c->types, c->count * sizeof(HeapType));
        c->types = more;
        c->cap *= 2;
    }
    c->types[c->count++] = type;
    *slot = c->count;
    return c->count - 1;
}

/* an object's class; 0: that is no object */
internal JvmKlass *klass_at(Proc *p, Jvm *j, u64 ref, u8 *head, u32 n) {
    if (!ref || !read_to(p, ref, head, n))
        return 0;
    return jvm_klass(p, j, jvm_klass_of(j, head));
}

/* what an object's field refers to; 0: null, or it has none of that name */
internal u64 field_ref(Proc *p, Jvm *j, u64 obj, char const *name) {
    u8 head[16], word[8] = { 0 };
    JvmKlass *k = klass_at(p, j, obj, head, 16);
    for (u32 i = 0; k && i < k->field_count; i++)
        if (Str8Match(k->fields[i].name, Str8C(name)))
            return read_to(p, obj + k->fields[i].offset, word, j->narrow_oop ? 4 : 8) ? jvm_ref(j, word) : 0;
    return 0;
}

/* a String's text, what is no ASCII of it as ? */
internal String8 string_text(Proc *p, Jvm *j, Arena *arena, u64 ref, u32 most) {
    u8 head[24], coder = 0;
    JvmKlass *k = klass_at(p, j, ref, head, 16);
    u64 value = k && Str8Match(k->name, Str8Lit("java.lang.String")) ? field_ref(p, j, ref, "value") : 0;
    JvmKlass *array = value ? klass_at(p, j, value, head, j->header + 4) : 0;
    if (!array || array->layout >= 0)
        return Str8(0, 0);
    read_to(p, ref + k->coder_at, &coder, 1);
    u32 n = (u32)Min(GetLE(head + j->header, 4), (u64)most * (coder ? 2 : 1));
    u8 *b = n ? Rt_ReadBytes(p, arena, value + array_head(array), n) : 0;
    if (!b)
        return Str8(0, 0);
    u32 to = 0;
    for (u32 i = 0; i < n; i += coder ? 2 : 1) {
        u32 ch = coder ? (u32)GetLE(b + i, 2) : b[i];
        b[to++] = ch >= 32 && ch < 127 ? (u8)ch : '?';
    }
    return Str8(b, to);
}

/* the java.lang.Class of a class: an OopHandle, a pointer to where the collector keeps its address */
internal u64 handle_ref(Proc *p, u64 handle) {
    b32 ok;
    u64 slot = Rt_ReadWord(p, handle, &ok);
    return slot ? Rt_ReadWord(p, slot, &ok) : 0;
}

/* Where a class was loaded from, as its loader noted it: `file:/srv/shop.jar`. HotSpot keeps that (a ProtectionDomain) in the
 * java.lang.Class, in a field that Java doesn't see and nothing tells the place of: it is known by what it refers to */
internal String8 klass_source(Proc *p, Jvm *j, Arena *arena, u64 klass) {
    u64 mirror = handle_ref(p, klass + j->k_mirror);
    u8 b[512], head[16];
    JvmKlass *of_classes = klass_at(p, j, mirror, head, 16);
    u32 word = j->narrow_oop ? 4 : 8, n = of_classes ? Min((u32)of_classes->layout & ~1u, (u32)sizeof(b)) : 0;
    if (!n || !read_to(p, mirror, b, n))
        return Str8(0, 0);
    for (u32 at = (j->header + word - 1) / word * word; at + word <= n; at += word) {
        u64 ref = jvm_ref(j, b + at);
        if (ref < j->heap_lo || ref >= j->heap_hi || (ref & 7))
            continue;
        JvmKlass *k = klass_at(p, j, ref, head, 16);
        if (!k || !Str8Match(k->name, Str8Lit("java.security.ProtectionDomain")))
            continue;
        u64 url = field_ref(p, j, field_ref(p, j, ref, "codesource"), "location");
        String8 protocol = string_text(p, j, arena, field_ref(p, j, url, "protocol"), 32);
        String8 file = string_text(p, j, arena, field_ref(p, j, url, "file"), 1024);
        return url ? Str8F(arena, "%.*s:%.*s", Str8Expand(protocol), Str8Expand(file)) : Str8(0, 0);
    }
    return Str8(0, 0);
}

/* the program's command line: the jar it was started with, or its main class */
internal String8 started_with(Proc *p, Arena *arena, b32 *jar) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/cmdline", Proc_Pid(p));
    FILE *f = fopen(path, "re");
    u8 *text = PushArray(arena, u8, KB(64));
    String8 line = Str8(text, f ? fread(text, 1, KB(64), f) : 0);
    if (f)
        fclose(f);
    static char const *const with_value[] = { "-cp", "-classpath",    "--class-path",
                                              "-p",  "--module-path", "--add-modules" };
    *jar = b_false;
    b32 first = b_true;
    while (line.size) {
        String8 arg = Str8Eat(&line, 0);
        if (first || !arg.size) {
            first = b_false;
            continue;
        }
        b32 value = b_false;
        for (u32 i = 0; i < ArrayCount(with_value); i++)
            value = value || Str8Match(arg, Str8C(with_value[i]));
        if (Str8Match(arg, Str8Lit("-jar"))) {
            *jar = b_true;
            return Str8Eat(&line, 0);
        }
        if (value)
            Str8Eat(&line, 0);
        else if (arg.str[0] != '-' && arg.str[0] != '@')
            return arg;
    }
    return Str8(0, 0);
}

#define JVM_TOLD                                                                                                       \
    "The program's own are the classes from a folder, or from the jar its main class is in; those of other jars are "  \
    "libraries', those the JVM loads itself the JDK's."

/* where a class of that name was loaded from, looked for among those of a loader (its ClassLoaderData) */
internal String8 source_of_named(Proc *p, Jvm *j, Arena *arena, u64 loader, String8 name) {
    b32 ok;
    u64 k = Rt_ReadWord(p, loader + j->cld_klasses, &ok);
    for (u32 i = 0; k && i < (1u << 20); i++, k = Rt_ReadWord(p, k + j->k_next, &ok)) {
        JvmKlass *of = jvm_klass(p, j, k);
        if (of && Str8Match(of->name, name))
            return klass_source(p, j, arena, k);
    }
    return Str8(0, 0);
}

/* whose a class is: the JDK's loaders are the JVM's own (null) and the platform's; what another loads is the program's or a
 * library's, by the file it is from */
internal u8 klass_whose(Proc *p, Jvm *j, JvmCensus *c, u64 klass, Arena *arena) {
    b32 ok;
    u64 loader = handle_ref(p, Rt_ReadWord(p, klass + j->k_loader, &ok) + j->cld_loader);
    u8 head[16];
    JvmKlass *of = klass_at(p, j, loader, head, 16);
    if (!of || Str8FindSubstr(of->name, Str8Lit("PlatformClassLoader")) != STR8_NOT_FOUND)
        return Whose_Library;
    if (c->main_class.size && !c->main_file.size)
        c->main_file = source_of_named(p, j, c->arena, Rt_ReadWord(p, klass + j->k_loader, &ok), c->main_class);
    String8 from = klass_source(p, j, arena, klass);
    if (Str8HasPrefix(from, Str8Lit("jrt:")))
        return Whose_Library;
    while (from.size && (from.str[from.size - 1] == '!' ||
                         (from.size > 1 && from.str[from.size - 1] == '/' && from.str[from.size - 2] == '!')))
        from = Str8Chop(from, 1); /* jar:file:/app.jar!/ */
    b32 in_jar = from.size > 4 && Str8Match(Str8Skip(from, from.size - 4), Str8Lit(".jar"));
    b32 mains = c->main_file.size && from.size >= c->main_file.size &&
                Str8Match(Str8Skip(from, from.size - c->main_file.size), c->main_file);
    return in_jar && !mains ? Whose_Library : Whose_Own;
}

/* "Toy$$Lambda/0x00007f00c4001000" and "Toy$$Lambda$14/0x...": the class it is in, and that it is one */
internal b32 made_as_it_runs(String8 *name) {
    usize at = Str8FindSubstr(*name, Str8Lit("$$"));
    usize hidden = Str8FindSubstr(*name, Str8Lit("/0x"));
    if (hidden == STR8_NOT_FOUND)
        hidden = Str8FindSubstr(*name, Str8Lit("+0x"));
    if (hidden != STR8_NOT_FOUND)
        *name = Str8Prefix(*name, hidden);
    if (at == STR8_NOT_FOUND)
        return b_false;
    usize end = at + 2; /* and the number after it: another each time it runs */
    while (end < name->size && name->str[end] != '$')
        end++;
    *name = Str8Prefix(*name, end);
    return Str8FindSubstr(*name, Str8Lit("$$Lambda")) != STR8_NOT_FOUND;
}

internal u32 census_of(Proc *p, Jvm *j, JvmCensus *c, JvmKlass *k) {
    if (k->type)
        return k->type - 1;
    ArenaTemp t = ScratchGet(&c->arena, 1);
    String8 name = k->name;
    HeapType type = { .kind = Type_Value };
    u64 whose_of = k->at;
    if (k->layout < 0) {
        type.kind = Type_Array;
        whose_of = 0; /* its elements' class says it, if they are references */
        for (u64 e = k->at; ((u32)k->layout >> 30) == 2 && e;) {
            b32 ok;
            e = Rt_ReadWord(p, e + j->element_klass, &ok);
            JvmKlass *of = jvm_klass(p, j, e);
            if (!of || of->layout >= 0) {
                whose_of = of ? e : 0;
                break;
            }
            if (((u32)of->layout >> 30) != 2)
                break;
        }
    } else if (made_as_it_runs(&name)) {
        type.kind = Type_Function;
    }
    type.whose = whose_of ? klass_whose(p, j, c, whose_of, t.arena) : (u8)Whose_Library;
    if (Str8HasPrefix(name, Str8Lit("jdk.internal.vm.Filler")))
        type.whose = Whose_Runtime, type.kind = Type_Other; /* what fills a gap: no object of anybody's */
    usize dot = 0;
    for (usize i = 0; i < name.size; i++)
        if (name.str[i] == '.')
            dot = i + 1;
    type.key = name;
    type.module = dot ? Str8Prefix(name, dot - 1) : Str8(0, 0);
    type.name = Str8Skip(name, dot);
    k->type = census_type(c, type) + 1;
    ScratchRelease(t);
    return k->type - 1;
}

internal JvmCensus *jvm_census(Proc *p, Jvm *j) {
    b32 fresh;
    JvmCensus *c = Rt_Kept(p, "jvm types", sizeof(JvmCensus), &fresh);
    if (!fresh)
        return c;
    c->arena = Rt_KeptArena(p);
    c->cap = 4; /* (so small that it grows in every program) */
    c->types = PushArrayNoZero(c->arena, HeapType, c->cap);
    c->by_key = Rt_CacheMake(c->arena, 1 << 17);
    census_type(
        c, (HeapType){ .key = Str8Lit("other"), .name = Str8Lit("other"), .whose = Whose_Runtime, .kind = Type_Other });
    b32 jar;
    String8 with = started_with(p, c->arena, &jar);
    c->main_class = jar ? Str8(0, 0) : with;
    c->main_file = jar ? with : Str8(0, 0);
    Unused(j);
    return c;
}

/* objects one after another in what was read of a space */
typedef struct {
    Proc *p;
    Jvm *j;
    u8 const *bytes;
    u64 lo, got;  /* the space's address, how much of it was read */
    u64 at, next; /* from lo: the object met last, and where the one after it is */
    JvmKlass *k;
    u32 least;
    u64 size, passed; /* passed: bytes that are no object (the ends of threads' buffers) */
} JvmWalker;

internal u64 object_at(JvmWalker *w, u64 at, JvmKlass **k) {
    u64 have = w->got - at;
    u8 const *o = w->bytes + at;
    if (have < w->least || !GetLE(o, 8)) /* (no object's mark word is 0 but for one that is locked just now) */
        return 0;
    *k = jvm_klass(w->p, w->j, jvm_klass_of(w->j, o));
    u64 size = *k ? jvm_size(w->j, *k, o, (u32)Min(have, 0xffffffffull)) : 0;
    return size >= 8 && size <= have ? size : 0;
}

internal b32 jvm_next(JvmWalker *w) {
    w->at = w->next;
    w->least = w->j->compact ? 8 : 16; /* the smallest object */
    for (; w->at + w->least <= w->got; w->at += 8, w->passed += 8) {
        w->size = object_at(w, w->at, &w->k);
        if (!w->size)
            continue;
        w->next = w->at + w->size;
        return b_true;
    }
    w->passed += w->got > w->at ? w->got - w->at : 0;
    w->next = w->got;
    return b_false;
}

/* links counted: from type and to type -> how many */
typedef struct {
    RtCache by_pair;
    HeapTypeLink *items;
    u32 count, cap;
} JvmLinks;

internal void link_add(JvmLinks *l, u32 from, u32 to) {
    b32 found;
    u64 *slot = Rt_CacheSlot(&l->by_pair, ((u64)from << 32 | to) + 1, &found);
    if (!found) {
        if (!slot || l->count == l->cap)
            return;
        l->items[l->count++] = (HeapTypeLink){ from, to, 0 };
        *slot = l->count;
    }
    l->items[*slot - 1].count++;
}

/* the spaces as they were read, by address */
typedef struct {
    JvmSpace const *spaces;
    u8 **bytes;
    u32 count;
    u64 **starts, **reached; /* a bit for every 8 bytes: an object begins there; something leads to it */
    u64 *todo;               /* reached, and not looked through yet */
    u32 todo_count, todo_cap;
    Arena *todo_in;
} JvmRead;

internal b32 bit_at(u64 const *bits, u64 off) {
    return bits[off >> 9] >> (off >> 3 & 63) & 1;
}
internal void bit_set(u64 *bits, u64 off) {
    bits[off >> 9] |= 1ull << (off >> 3 & 63);
}

/* the space an address is in; count: none that was read */
internal u32 space_of(JvmRead const *r, u64 addr) {
    u32 lo = 0, hi = r->count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (r->spaces[mid].top <= addr)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < r->count && addr >= r->spaces[lo].lo && r->bytes[lo] ? lo : r->count;
}

internal u8 const *read_at(JvmRead const *r, u64 addr, u64 len) {
    u32 i = space_of(r, addr);
    return i < r->count && addr + len <= r->spaces[i].top ? r->bytes[i] + (addr - r->spaces[i].lo) : 0;
}

/* An object's references, one after another: by its class's maps, an array's elements, a class's own static fields */
typedef struct {
    JvmKlass const *k;
    u8 const *o;
    u64 size, at, end; /* at, end: in this run of them */
    u32 map;           /* the next run */
} JvmRefs;

internal JvmRefs refs_of(JvmKlass const *k, u8 const *o, u64 size) {
    return (JvmRefs){ .k = k, .o = o, .size = size };
}

internal b32 refs_next(Jvm *j, JvmRefs *r, u64 *to) {
    u32 word = j->narrow_oop ? 4 : 8;
    JvmKlass const *k = r->k;
    for (;;) {
        if (r->at + word <= Min(r->end, r->size)) {
            *to = jvm_ref(j, r->o + r->at);
            r->at += word;
            if (*to)
                return b_true;
            continue;
        }
        u32 run = r->map++;
        if (k->layout < 0) {
            if (run || ((u32)k->layout >> 30) != 2)
                return b_false;
            r->at = array_head(k);
            r->end = r->at + GetLE(r->o + j->header, 4) * word;
        } else if (run < k->oop_map_count) {
            r->at = k->oop_maps[run].from;
            r->end = r->at + (u64)k->oop_maps[run].count * word;
        } else if (k->is_mirror && run == k->oop_map_count) {
            r->at = (u64)(k->layout & ~1);
            r->end = r->at + GetLE(r->o + j->mirror_statics, 4) * word;
        } else {
            return b_false;
        }
    }
}

/* what an object's references lead to, by type */
internal void object_links(Proc *p, Jvm *j, JvmCensus *c, JvmRead const *r, JvmWalker const *w, JvmLinks *links) {
    JvmRefs refs = refs_of(w->k, w->bytes + w->at, w->size);
    for (u64 to; refs_next(j, &refs, &to);) {
        u8 const *there = read_at(r, to, 16);
        JvmKlass *k = there ? jvm_klass(p, j, jvm_klass_of(j, there)) : 0;
        if (k)
            link_add(links, w->k->type - 1, census_of(p, j, c, k));
    }
}

/* ---- what is reached: from the threads, the classes, and what has outlived a collection ---- */

/* something leads to addr: if an object begins there, it is in use, and so is what it leads to */
internal void reach(JvmRead *r, u64 addr) {
    u32 i = addr && !(addr & 7) ? space_of(r, addr) : r->count;
    if (i == r->count)
        return;
    u64 off = addr - r->spaces[i].lo;
    if (!r->starts[i] || !bit_at(r->starts[i], off) || bit_at(r->reached[i], off))
        return;
    bit_set(r->reached[i], off);
    if (r->todo_count == r->todo_cap) {
        u64 *more = PushArrayNoZero(r->todo_in, u64, (usize)r->todo_cap * 2);
        MemCopy(more, r->todo, r->todo_count * sizeof(u64));
        r->todo = more;
        r->todo_cap *= 2;
    }
    r->todo[r->todo_count++] = addr;
}

/* A stretch of memory that may hold references among other things: every word of it that is an object's address counts, as
 * code that is compiled keeps short ones there, those too */
internal void reach_from_words(Jvm *j, JvmRead *r, u8 const *b, u64 n) {
    for (u64 at = 0; at + 8 <= n; at += 8) {
        u64 word = GetLE(b + at, 8);
        if (!word)
            continue;
        reach(r, word);
        if (j->narrow_oop && word) {
            reach(r, jvm_ref(j, b + at));
            reach(r, jvm_ref(j, b + at + 4));
        }
    }
}

/* the threads: their objects, and what their stacks hold */
internal void reach_from_threads(Proc *p, Jvm *j, JvmRead *r) {
    enum {
        PIECE = KB(64)
    };
    b32 ok;
    u64 list = Rt_ReadWord(p, j->threads, &ok);
    u32 n = Min(sym_u32(p, list + j->list_count), 1u << 16);
    u64 at = Rt_ReadWord(p, list + j->list_threads, &ok);
    ArenaTemp t = ScratchGet(&r->todo_in, 1);
    u8 *piece = PushArrayNoZero(t.arena, u8, PIECE);
    for (u32 i = 0; i < n; i++) {
        u64 thread = Rt_ReadWord(p, at + (u64)i * 8, &ok);
        if (!thread)
            continue;
        reach(r, handle_ref(p, thread + j->t_object));
        u64 base = Rt_ReadWord(p, thread + j->t_stack, &ok), size = Rt_ReadWord(p, thread + j->t_stack_size, &ok);
        u64 sp = Rt_ReadWord(p, thread + j->t_sp, &ok); /* 0: it runs Java code just now */
        if (!base || size > GB(1))
            continue;
        u64 from = sp > base - size && sp < base ? sp & ~7ull : base - size;
        for (u64 a = from; a < base; a += PIECE) {
            u32 len = (u32)Min((u64)PIECE, base - a);
            if (read_to(p, a, piece, len)) {
                reach_from_words(j, r, piece, len);
                continue;
            }
            for (u64 q = a; q < a + len; q += KB(4)) /* the pages that guard its end can't be read */
                if (read_to(p, q, piece, (u32)Min((u64)KB(4), a + len - q)))
                    reach_from_words(j, r, piece, Min((u64)KB(4), a + len - q));
        }
    }
    ScratchRelease(t);
}

/* The classes: each one's java.lang.Class (it has the static fields), its loader, and what its code names: strings, lambdas.
 * Where a class keeps those doesn't change, and new classes come before the others: only they are looked at */
typedef struct {
    u64 *handles;
    u32 count, cap;
    RtCache newest; /* a loader -> its class that was the newest */
} JvmHeldBy;

internal void handle_add(JvmHeldBy *h, Arena *arena, u64 slot) {
    if (!slot)
        return;
    if (h->count == h->cap) {
        u64 *more = PushArrayNoZero(arena, u64, (usize)h->cap * 2);
        MemCopy(more, h->handles, h->count * sizeof(u64));
        h->handles = more;
        h->cap *= 2;
    }
    h->handles[h->count++] = slot;
}

internal void reach_from_classes(Proc *p, Jvm *j, JvmRead *r) {
    b32 fresh, ok;
    JvmHeldBy *h = Rt_Kept(p, "jvm classes", sizeof(JvmHeldBy), &fresh);
    Arena *a = Rt_KeptArena(p);
    if (fresh) {
        h->cap = 1024;
        h->handles = PushArrayNoZero(a, u64, h->cap);
        h->newest = Rt_CacheMake(a, 1 << 16);
    }
    u64 loader = Rt_ReadWord(p, j->loaders, &ok);
    for (u32 i = 0; loader && i < (1u << 16); i++, loader = Rt_ReadWord(p, loader + j->cld_next, &ok)) {
        b32 found;
        u64 *slot = Rt_CacheSlot(&h->newest, loader, &found);
        u64 first = Rt_ReadWord(p, loader + j->cld_klasses, &ok), until = found ? *slot : 0;
        if (!found)
            handle_add(h, a, Rt_ReadWord(p, loader + j->cld_loader, &ok));
        if (slot)
            *slot = first;
        u64 k = first;
        for (u32 q = 0; k && k != until && q < (1u << 20); q++, k = Rt_ReadWord(p, k + j->k_next, &ok)) {
            JvmKlass *of = jvm_klass(p, j, k);
            handle_add(h, a, Rt_ReadWord(p, k + j->k_mirror, &ok));
            if (!of || of->layout < 0) /* (an interface has a layout of 0, and constants) */
                continue;
            u64 cache = Rt_ReadWord(p, Rt_ReadWord(p, k + j->ik_constants, &ok) + j->cp_cache, &ok);
            handle_add(h, a, cache ? Rt_ReadWord(p, cache + j->cache_refs, &ok) : 0);
        }
    }
    ArenaTemp t = ScratchGet(&r->todo_in, 1);
    u64 *refs = PushArray(t.arena, u64, h->count + 1);
    read_words(p, t.arena, h->handles, refs, h->count);
    for (u32 i = 0; i < h->count; i++)
        reach(r, refs[i]);
    ScratchRelease(t);
}

/* all that is in use, marked in r->reached */
internal void reach_all(Proc *p, Jvm *j, JvmRead *r, Arena *arena) {
    r->todo_in = arena;
    r->todo_cap = 4096;
    r->todo = PushArrayNoZero(arena, u64, r->todo_cap);
    for (u32 i = 0; i < r->count; i++) {
        if (r->spaces[i].young || !r->bytes[i])
            continue;
        JvmWalker w = { .p = p, .j = j, .bytes = r->bytes[i], .got = r->spaces[i].top - r->spaces[i].lo };
        while (jvm_next(&w)) {
            JvmRefs refs = refs_of(w.k, w.bytes + w.at, w.size);
            for (u64 to; refs_next(j, &refs, &to);) {
                u32 in = space_of(r, to);
                if (in < r->count &&
                    r->spaces[in].young) /* (what is old counts whether something leads to it or not) */
                    reach(r, to);
            }
        }
    }
    reach_from_classes(p, j, r);
    reach_from_threads(p, j, r);
    while (r->todo_count) {
        u64 addr = r->todo[--r->todo_count];
        u32 i = space_of(r, addr);
        u8 const *o = r->bytes[i] + (addr - r->spaces[i].lo);
        u64 have = r->spaces[i].top - addr;
        JvmKlass *k = jvm_klass(p, j, jvm_klass_of(j, o));
        u64 size = k ? jvm_size(j, k, o, (u32)Min(have, 0xffffffffull)) : 0;
        if (!size || size > have)
            continue;
        JvmRefs refs = refs_of(k, o, size);
        for (u64 to; refs_next(j, &refs, &to);)
            reach(r, to);
        if (k->is_stack)
            reach_from_words(j, r, o, size & ~7ull);
    }
}

internal b32 jvm_unread(Jvm *j, HeapTypes *out) {
    MemZero(out, sizeof(*out));
    out->told = Str8Lit(JVM_TOLD);
    out->hint = !j || !j->typed
                    ? Str8Lit("this JVM doesn't say how its heap is laid out: OpenJDK's HotSpot, 21 and later, does")
                    : Str8Lit("this collector's heap isn't read: G1, Serial, Parallel and Shenandoah are");
    return b_true;
}

internal void type_count(JvmCensus *c, u32 of, u64 size, b32 young) {
    HeapType *type = &c->types[of];
    *(young ? &type->young_count : &type->count) += 1;
    *(young ? &type->young_bytes : &type->bytes) += size;
}

/* one count; false: a collection came between, and what was read is half of one heap and half of another */
internal b32 jvm_count(Proc *p, Jvm *j, Arena *arena, HeapTypes *out) {
    enum {
        LINKS = 1 << 16,
        STEP = 32 << 20
    };
    MemZero(out, sizeof(*out));
    ArenaTemp t = ScratchGet(&arena, 1);
    JvmCensus *c = jvm_census(p, j);
    for (u32 i = 0; i < c->count; i++)
        c->types[i].count = c->types[i].bytes = c->types[i].young_count = c->types[i].young_bytes = 0;
    u32 collections = jvm_collections(p, j);
    JvmSpaceList spaces = jvm_spaces(p, j, t.arena);
    u64 total = 0, big = 0;
    for (u32 i = 0; i < spaces.count; i++) {
        total += spaces.items[i].top - spaces.items[i].lo;
        big = Max(big, spaces.items[i].top - spaces.items[i].lo);
    }
    b32 linked = total <= MB(512); /* held whole then, for what refers to what */
    JvmRead read = { .spaces = spaces.items,
                     .bytes = PushArray(t.arena, u8 *, spaces.count + 1),
                     .count = spaces.count };
    read.starts = PushArray(t.arena, u64 *, spaces.count + 1);
    read.reached = PushArray(t.arena, u64 *, spaces.count + 1);
    b32 traced = linked && j->threads && j->loaders;
    Arena *data = ArenaAlloc((linked ? total * 2 : big) + GB(4));
    b32 whole = b_true;
    for (u32 pass = 0; pass < 2 && whole; pass++) {
        /* all is read before any is counted, where it is all held: the less time between, the less moves */
        for (u32 i = 0; i < spaces.count && whole; i++) {
            JvmSpace const *s = &spaces.items[i];
            u64 size = s->top - s->lo;
            if (linked ? !pass : pass) {
                if (!linked)
                    ArenaClear(data);
                read.bytes[i] = PushArrayNoZero(data, u8, size + 8);
                for (u64 at = 0; at < size; at += STEP)
                    if (!read_to(p, s->lo + at, read.bytes[i] + at, (u32)Min((u64)STEP, size - at)))
                        read.bytes[i] = 0, at = size;
            }
            if (!pass)
                continue;
            if (!read.bytes[i]) {
                out->unread += s->young ? 0 : size;
                continue;
            }
            JvmWalker w = { .p = p, .j = j, .bytes = read.bytes[i], .lo = s->lo, .got = size };
            if (traced && s->young) { /* which of these are in use is found when all are known */
                read.starts[i] = PushArray(data, u64, size / 512 + 1);
                read.reached[i] = PushArray(data, u64, size / 512 + 1);
                while (jvm_next(&w))
                    bit_set(read.starts[i], w.at);
                continue;
            }
            while (jvm_next(&w))
                type_count(c, census_of(p, j, c, w.k), w.size, s->young);
            out->unread += s->young ? 0 : w.passed;
            if (!linked)
                read.bytes[i] = 0;
        }
        if (linked && !pass)
            whole = jvm_collections(p, j) == collections;
    }
    if (!linked)
        whole = jvm_collections(p, j) == collections;
    if (whole && traced) {
        reach_all(p, j, &read, data);
        for (u32 i = 0; i < spaces.count; i++) {
            if (!spaces.items[i].young || !read.bytes[i])
                continue;
            JvmWalker w = { .p = p, .j = j, .bytes = read.bytes[i], .got = spaces.items[i].top - spaces.items[i].lo };
            while (jvm_next(&w))
                type_count(c, census_of(p, j, c, w.k), w.size, !bit_at(read.reached[i], w.at));
        }
    }
    JvmLinks links = { .cap = LINKS };
    if (whole && linked) {
        links.by_pair = Rt_CacheMake(t.arena, 2 * LINKS);
        links.items = PushArrayNoZero(arena, HeapTypeLink, LINKS);
        for (u32 i = 0; i < spaces.count; i++) {
            JvmWalker w = { .p = p,
                            .j = j,
                            .bytes = read.bytes[i],
                            .lo = spaces.items[i].lo,
                            .got = read.bytes[i] ? spaces.items[i].top - spaces.items[i].lo : 0 };
            while (jvm_next(&w))
                if (!read.reached[i] || bit_at(read.reached[i], w.at)) /* (garbage holds nothing) */
                    object_links(p, j, c, &read, &w, &links);
        }
    }
    ArenaRelease(data);
    ScratchRelease(t);
    if (!whole)
        return b_false;
    out->types = PushArrayNoZero(arena, HeapType, c->count + 1);
    MemCopy(out->types, c->types, c->count * sizeof(HeapType));
    out->count = c->count;
    out->links = links.items;
    out->link_count = links.count;
    out->told = Str8Lit(JVM_TOLD);
    return b_true;
}

internal b32 jvm_types(Proc *p, Chunk const *chunks, u32 n, Arena *arena, HeapTypes *out) {
    Unused(chunks), Unused(n);
    Jvm *j = jvm_of(p);
    if (!j || !j->typed || j->collector == Gc_Unread)
        return jvm_unread(j, out);
    for (u32 i = 0; i < 4; i++)
        if (jvm_count(p, j, arena, out))
            return b_true;
    return b_false;
}

internal Runtime const Runtime_Jvm = {
    .name = "jvm",
    .language = "Java",
    .moves = b_true,
    .mapping_fields = jvm_mapping_fields,
    .types = jvm_types,
};

HEAP_RUNTIME_EXPORT(Runtime_Jvm);
