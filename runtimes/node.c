#define _GNU_SOURCE
#include "heap_rt.h"

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

/* ================================================================== */
/* Node.js (V8)                                                        */
/* ================================================================== */

/*
 * V8 says much of itself: Node keeps V8's postmortem constants (v8dbg_*, in its symbols), each a number
 * in the program: the instance types by class (v8dbg_type_JSObject__JS_OBJECT_TYPE), where each class
 * keeps its fields (v8dbg_class_Map__instance_type__uint16_t), how strings are encoded, how a map's
 * descriptors say where each property is. llnode and mdb_v8 were built on them.
 *
 * Its heap is pages (256 KB, a large object's bigger), each starting with a header (its flags, its
 * metadata: the page itself, its size, where its objects start and end, the space that owns it, which
 * says its id: new, old, code, large objects...); objects follow one another, each starting with its
 * map (a map's map is the meta map, whose map is itself). An object's size is its map's, or, for those
 * whose size varies, its own: a string's length, an array's. Every object is a chunk, its region its
 * space.
 *
 * What V8 does not say is found by its values: the pages (at each 256 KB of the anonymous mappings, a
 * header whose metadata says that page), the metadata's layout (the word that is the page, its size,
 * its objects' bounds), and the size of the kinds of object the constants leave out (free space, which
 * says its size in bytes, and arrays of other kinds, by their length: whichever lands on the next
 * object's map, learnt for each kind). Pointer compression (4-byte references) is not read.
 */

enum {
    V8_PAGE = 256 << 10,
    V8_PAGE_LEAST = 8 << 10, /* one that isn't full may be cut to what it has */
    V8_TYPES = 4096,
    V8_NEAR = 4096,
    V8_PAGES_MAX = 1 << 14,
    V8_NO_LUCK = 256, /* a size of so many bytes that ends just where the page does isn't luck */
};

#ifndef WALK_READ_MAX              /* (tests/run.sh builds it with less) */
#define WALK_READ_MAX (1ull << 30) /* bytes of pages read at most each look */
#endif

/* how an object whose map says no size is sized, learnt for its kind */
enum {
    R_UNKNOWN,
    R_BYTES,  /* the small integer at 8 is its size in bytes (free space, up to Node 22) */
    R_WORDS,  /* ... its size in words (free space, Node 24) */
    R_TAGGED, /* ... its length, in words after a header of two (arrays) */
    R_BYTE,   /* ... its length in bytes after a header of two (byte arrays) */
    R_CODE,   /* ... after the header that a function's code has */
    R_NONE,   /* none of them: found by the next map */
};

/* the kinds of object, for what is said of them */
enum {
    C_OTHER,
    C_JS,
    C_STRING,
    C_ARRAY,
    C_NUMBER,
    C_FREE,
};

/* what the heap by type has to know of a kind, for each object */
enum {
    K_CLOSED = 1,       /* leads to nearly everything, or weakly: not gone through */
    K_TABLE = 2,        /* has a table of its own: a Map, a Set */
    K_WEAK_TABLE = 4,   /* and that weakly */
    K_SITE = 8,         /* a place that makes literals: what it copies */
    K_LITERAL = 16,     /* the names in a literal */
    K_OF_FUNCTION = 32, /* what a function's code has with it */
    K_RAW = 64,         /* bytes, no references */
};

typedef struct {
    String8 name;
    u64 addr;
    u32 value;
} V8Const;

typedef struct {
    b32 ok, settled;   /* settled: it is known whether it can be read */
    char const *lacks; /* the first constant that it needs and hasn't: not read then */
    /* the constants */
    V8Const *consts;
    u32 const_count;
    i64 tagged, smi_shift, first_nonstring, rep_mask, enc_mask, seq_tag, cons_tag, sliced_tag, thin_tag, ext_tag,
        one_byte_tag;
    i64 m_type, m_words, m_inobj_start, m_bf3, m_descs, m_ctor;
    i64 s_len, s_hash, seq1_chars, seq2_chars, cons_first, cons_second, sliced_parent, sliced_offset, thin_actual;
    i64 fa_len, hn_value, odd_kind, o_props, o_elements, f_shared, sfi_name;
    i64 d_header, d_size, d_key, d_details, d_value, p_index_mask, p_index_shift, p_loc_mask, p_loc_shift, p_loc_field,
        bf3_own_mask, bf3_own_shift, bf3_dict_shift;
    i64 odd_true, odd_false, odd_null, odd_undefined;
    i64 t_map, t_fixed, t_fixed_double, t_byte_array, t_heap_number, t_oddball, t_js_array, t_first_fn, t_last_fn,
        t_scope_info, t_property_array;
    String8 type_name[V8_TYPES];
    u8 type_cat[V8_TYPES], type_has[V8_TYPES];
    u8 rule[V8_TYPES];
    struct {
        u32 tries, fits[R_BYTE + 1];
    } tally[V8_TYPES]; /* of this walk, for a kind whose rule isn't known: how often each fitted */
    i64 bytecode_data;
    /* the pages' metadata, its layout */
    i32 md_page, md_size, md_start, md_end, md_owner;
    u32 layout_pages; /* so many pages said so */
    u64 meta;         /* the meta map */
    /* the last walk's: maps' types and sizes, their names; the pages */
    Arena *walk_arena;
    u64 near_map[V8_NEAR], near_info[V8_NEAR]; /* the last ones asked for, in front of it */
    RtCache map_info;                          /* a map's address -> (type << 16 | words << 8 | 1), 0 not a map */
    RtCache map_name;                          /* a map's address -> index + 1 in names */
    String8 *names;
    u32 name_count, name_cap;
    /* apart from the names, as there may be many more of these than maps: a function's (its SharedFunctionInfo's) type + 1; a
     * script's: whose it is (v8_script_is_own), and 2 further on the type of its functions. What finds no room is asked anew */
    RtCache functions, scripts;
    u64 *page_lo, *page_hi;
    u32 *page_slot; /* by an address' 256 KB: the page + 1, open addressing; 0 slots: not made yet */
    u32 page_slots;
    u8 **page_bytes;
    u32 page_count;
    u64 *page_start, *page_flags, *page_owner, *page_md; /* its first object; what its head said as the walk began */
    b32 cut;                                             /* there was more than is read */
    u64 left_out;                                        /* ... so many bytes */
    i64 areas; /* from the heap's address: where it says how far what is handed out just now is used; 0: not found yet */
    u8 *stack; /* the main thread's, of the same moment */
    u64 stack_bytes;
    b32 at_once, torn; /* asked: only if all is of one moment; and it wasn't */
    b32 whole;         /* asked: only if none of it is left out (cut) */
    /* the heap by type (below) */
    i64 f_context, f_initial, sfi_script, script_name, m_proto, t_first_context, t_last_context, t_symbol, t_sfi,
        t_script;
    i64 date_value, regexp_source, symbol_name, typed_external, typed_base, view_bytes, buffer_store, buffer_bytes;
    i64 nd_start, nd_entry, num_start, num_entry, scope_locals, scope_first;
    struct V8Census *census;
    u64 seen_heads, when; /* the heads of the last look, and how often they were others */
} V8;

/* A constant's value (v8dbg_NAME: an int). None is guessed at: a version of V8 that has not one of them, by another name maybe,
 * isn't read at all, as what is counted without it would be wrong and nothing would say so */
internal i64 v8k(V8 *v, char const *name) {
    String8 want = Str8C(name);
    for (u32 i = 0; i < v->const_count; i++)
        if (v->consts[i].name.size == want.size + 6 && Str8Match(Str8Skip(v->consts[i].name, 6), want))
            return (i64)(i32)v->consts[i].value;
    v->lacks = v->lacks ? v->lacks : name;
    return 0;
}
/* one that says how far to shift, how big an entry is, or where in the bytes of a map: it has to be from lo to hi */
internal i64 v8k_in(V8 *v, char const *name, i64 lo, i64 hi) {
    i64 k = v8k(v, name);
    if (lo <= k && k <= hi)
        return k;
    v->lacks = v->lacks ? v->lacks : name;
    return lo;
}
/* Where a class keeps a reference: v8dbg_class_CLASS__FIELD__TYPE. The type is C++'s name for what it leads to, another one in
 * nearly each version (.._Map_Hole_, .._Map_TheHole_), so it isn't asked for. One field may be there twice, by two types: both
 * have to say the same */
internal i64 v8k_ref(V8 *v, char const *field) {
    String8 want = Str8C(field);
    i64 at = -1;
    b32 one = b_true;
    for (u32 i = 0; i < v->const_count; i++) {
        String8 name = v->consts[i].name;
        if (!Str8HasPrefix(name, Str8Lit("v8dbg_class_")) || !Str8HasPrefix(Str8Skip(name, 12), want) ||
            !Str8HasPrefix(Str8Skip(name, 12 + want.size), Str8Lit("__")))
            continue;
        i64 k = (i64)(i32)v->consts[i].value;
        one = one && (at < 0 || at == k) && k >= 8 && k < 4096 && !(k & 7);
        at = k;
    }
    if (at >= 0 && one)
        return at;
    v->lacks = v->lacks ? v->lacks : field;
    return 8;
}

internal V8 *v8_ctx(Proc *p) {
    b32 fresh;
    V8 *v = Rt_Kept(p, "node", sizeof(V8), &fresh);
    if (!fresh && v->settled)
        return v->ok ? v : 0;
    Arena *a = Rt_KeptArena(p);
    String8 *names = PushArrayNoZero(a, String8, 2048);
    u64 *addrs = PushArrayNoZero(a, u64, 2048);
    u32 n = Proc_SymbolsStarting(p, Str8Lit("v8dbg_"), names, addrs, 2048);
    if (!n)
        return 0;
    v->consts = PushArrayNoZero(a, V8Const, n);
    for (u32 i = 0; i < n; i++)
        v->consts[i] = (V8Const){ names[i], addrs[i], 0 };
    /* All or none: a program that is just being started has not all of its file yet, and what is missing now is there at the
     * next look */
    u8 **to = PushArrayNoZero(a, u8 *, n);
    u32 *len = PushArrayNoZero(a, u32, n), *got = PushArray(a, u32, n);
    for (u32 i = 0; i < n; i++)
        to[i] = (u8 *)&v->consts[i].value, len[i] = 4;
    Proc_ReadMany(p, addrs, to, len, got, n);
    for (u32 i = 0; i < n; i++)
        if (got[i] != 4)
            return 0;
    v->const_count = n;
    v->settled = b_true;
    v->tagged = v8k(v, "TaggedSize");
    if (v->tagged != 8)
        return 0; /* pointer compression: not read */
    v->smi_shift = v8k_in(v, "SmiShiftSize", 0, 62) + 1;
    v->first_nonstring = v8k(v, "FirstNonstringType");
    v->rep_mask = v8k(v, "StringRepresentationMask");
    v->enc_mask = v8k(v, "StringEncodingMask");
    v->seq_tag = v8k(v, "SeqStringTag");
    v->cons_tag = v8k(v, "ConsStringTag");
    v->ext_tag = v8k(v, "ExternalStringTag");
    v->sliced_tag = v8k(v, "SlicedStringTag");
    v->thin_tag = v8k(v, "ThinStringTag");
    v->one_byte_tag = v8k(v, "OneByteStringTag");
    v->m_type = v8k_in(v, "class_Map__instance_type__uint16_t", 0, 22);
    v->m_words = v8k_in(v, "class_Map__instance_size_in_words__char", 0, 23);
    v->m_inobj_start = v8k_in(v, "class_Map__inobject_properties_start_or_constructor_function_index__char", 0, 63);
    v->m_bf3 = v8k_in(v, "class_Map__bit_field3__int", 0, 60);
    v->m_descs = v8k_in(v, "class_Map__instance_descriptors_offset", 0, 56);
    v->m_ctor = v8k_ref(v, "Map__constructor_or_back_pointer");
    v->s_len = v8k_in(v, "class_String__length__int32_t", 8, 12);
    v->s_hash = 8;
    v->seq1_chars = v8k_in(v, "class_SeqOneByteString__chars__char", 0, 64);
    v->seq2_chars = v8k_in(v, "class_SeqTwoByteString__chars__char", 0, 64);
    v->cons_first = v8k_ref(v, "ConsString__first");
    v->cons_second = v8k_ref(v, "ConsString__second");
    v->sliced_parent = v8k_ref(v, "SlicedString__parent");
    v->sliced_offset = v8k(v, "class_SlicedString__offset__SMI");
    v->thin_actual = v8k_ref(v, "ThinString__actual");
    v->fa_len = v8k(v, "class_FixedArrayBase__length__SMI");
    v->bytecode_data = v8k(v, "class_BytecodeArray__data__uintptr_t");
    v->hn_value = v8k(v, "class_HeapNumber__value__double");
    v->odd_kind = v8k(v, "class_Oddball__kind__int");
    v->o_props = v8k_ref(v, "JSReceiver__raw_properties_or_hash");
    v->o_elements = v8k_ref(v, "JSObject__elements");
    v->f_shared = v8k_ref(v, "JSFunction__shared");
    v->sfi_name = v8k_ref(v, "SharedFunctionInfo__name_or_scope_info");
    v->d_header = v8k(v, "class_DescriptorArray__header_size__uintptr_t");
    v->d_size = v8k_in(v, "prop_desc_size", 1, 64);
    v->d_key = v8k(v, "prop_desc_key");
    v->d_details = v8k(v, "prop_desc_details");
    v->d_value = v8k(v, "prop_desc_value");
    v->p_index_mask = v8k(v, "prop_index_mask");
    v->p_index_shift = v8k_in(v, "prop_index_shift", 0, 63);
    v->p_loc_mask = v8k(v, "prop_location_mask");
    v->p_loc_shift = v8k_in(v, "prop_location_shift", 0, 63);
    v->p_loc_field = v8k(v, "prop_location_Field");
    v->bf3_own_mask = v8k(v, "bit_field3_number_of_own_descriptors_mask");
    v->bf3_own_shift = v8k_in(v, "bit_field3_number_of_own_descriptors_shift", 0, 31);
    v->bf3_dict_shift = v8k_in(v, "bit_field3_is_dictionary_map_shift", 0, 31);
    v->odd_true = v8k(v, "OddballTrue");
    v->odd_false = v8k(v, "OddballFalse");
    v->odd_null = v8k(v, "OddballNull");
    v->odd_undefined = v8k(v, "OddballUndefined");
    v->f_context = v8k_ref(v, "JSFunction__context");
    v->f_initial = v8k_ref(v, "JSFunction__prototype_or_initial_map");
    v->sfi_script = v8k_ref(v, "SharedFunctionInfo__script");
    v->script_name = v8k_ref(v, "Script__name");
    v->m_proto = v8k_ref(v, "Map__prototype");
    v->date_value = v8k_ref(v, "JSDate__value");
    v->regexp_source = v8k_ref(v, "JSRegExp__source");
    v->symbol_name = v8k_ref(v, "Symbol__name");
    v->typed_external = v8k(v, "class_JSTypedArray__external_pointer__uintptr_t");
    v->typed_base = v8k_ref(v, "JSTypedArray__base_pointer");
    v->view_bytes = v8k(v, "class_JSArrayBufferView__byte_length__size_t");
    v->buffer_store = v8k(v, "class_JSArrayBuffer__backing_store__uintptr_t");
    v->buffer_bytes = v8k(v, "class_JSArrayBuffer__byte_length__size_t");
    /* tables of names and of numbers: words before the first entry, and in each */
    v->nd_start = v8k(v, "namedictionary_prefix_start_index") + v8k(v, "namedictionaryshape_prefix_size");
    v->nd_entry = v8k_in(v, "namedictionaryshape_entry_size", 1, 64);
    v->num_start = v8k(v, "namedictionary_prefix_start_index") + v8k(v, "numberdictionaryshape_prefix_size");
    v->num_entry = v8k_in(v, "numberdictionaryshape_entry_size", 1, 64);
    v->scope_locals = v8k(v, "scopeinfo_idx_ncontextlocals");
    v->scope_first = v8k(v, "scopeinfo_idx_first_vars");
    v->t_first_context = v8k(v, "FirstContextType");
    v->t_last_context = v8k(v, "LastContextType");
    v->t_first_fn = v8k(v, "FirstJSFunctionType");
    v->t_last_fn = v8k(v, "LastJSFunctionType");
    /* the instance types by name: v8dbg_type_CLASS__TYPE. What the classes are that something is done about */
    static struct {
        char const *name;
        u8 has;
    } const kinds[] = {
        { "JSWeakMap", K_CLOSED | K_WEAK_TABLE },
        { "JSWeakSet", K_CLOSED | K_WEAK_TABLE },
        { "JSWeakRef", K_CLOSED },
        { "WeakCell", K_CLOSED },
        { "JSGlobalObject", K_CLOSED },
        { "JSGlobalProxy", K_CLOSED },
        { "Map", K_CLOSED },
        { "Script", K_CLOSED },
        { "SharedFunctionInfo", K_CLOSED },
        { "JSMap", K_TABLE },
        { "JSSet", K_TABLE },
        { "AllocationSite", K_SITE },
        { "ObjectBoilerplateDescription", K_LITERAL | K_OF_FUNCTION },
        { "ArrayBoilerplateDescription", K_OF_FUNCTION },
        { "ClassBoilerplate", K_OF_FUNCTION },
        { "BytecodeArray", K_OF_FUNCTION },
        { "BytecodeWrapper", K_OF_FUNCTION },
        { "InterpreterData", K_OF_FUNCTION },
        { "Code", K_OF_FUNCTION },
        { "CodeWrapper", K_OF_FUNCTION },
        { "FixedArray", K_OF_FUNCTION },
        { "TrustedFixedArray", K_OF_FUNCTION },
        { "TrustedByteArray", K_RAW },
        { "ByteArray", K_RAW },
        { "FixedDoubleArray", K_RAW },
        { "HeapNumber", K_RAW },
        /* (asked for by their names further on) */
        { "JSObject", 0 },
        { "JSArray", 0 },
        { "JSDate", 0 },
        { "JSRegExp", 0 },
        { "JSTypedArray", 0 },
        { "JSArrayBuffer", 0 },
        { "Tuple2", 0 },
        { "InternalizedString", 0 },
    };
    b32 met[ArrayCount(kinds)] = { 0 };
    for (u32 i = 0; i < n; i++) {
        String8 nm = v->consts[i].name;
        if (!Str8HasPrefix(nm, Str8Lit("v8dbg_type_")))
            continue;
        String8 rest = Str8Skip(nm, 11);
        usize sep = Str8FindSubstr(rest, Str8Lit("__"));
        u64 t = v->consts[i].value;
        if (sep == STR8_NOT_FOUND || t >= V8_TYPES)
            continue;
        String8 cls = Str8Prefix(rest, sep), tname = Str8Skip(rest, sep + 2);
        v->type_name[t] = cls;
        v->type_cat[t] = t < (u64)v->first_nonstring                               ? C_STRING
                         : Str8HasPrefix(cls, Str8Lit("JS"))                       ? C_JS
                         : Str8Match(cls, Str8Lit("HeapNumber"))                   ? C_NUMBER
                         : Str8FindSubstr(cls, Str8Lit("Array")) != STR8_NOT_FOUND ? C_ARRAY
                                                                                   : C_OTHER;
        /* (what is known isn't guessed at) */
        static char const *const tagged[] = { "TrustedFixedArray", "WeakFixedArray", "ProtectedFixedArray" };
        for (u32 k = 0; k < ArrayCount(tagged); k++)
            if (Str8Match(cls, Str8C(tagged[k])))
                v->rule[t] = R_TAGGED;
        if (Str8Match(cls, Str8Lit("TrustedByteArray")))
            v->rule[t] = R_BYTE;
        if (Str8Match(cls, Str8Lit("FreeSpace"))) /* (where it has a name it is in bytes) */
            v->rule[t] = R_BYTES;
        if (Str8Match(cls, Str8Lit("BytecodeArray")))
            v->rule[t] = R_CODE;
        for (u32 k = 0; k < ArrayCount(kinds); k++)
            if (Str8Match(cls, Str8C(kinds[k].name)))
                v->type_has[t] = kinds[k].has, met[k] = b_true;
#define V8_TYPE(field, want)                                                                                           \
    if (Str8Match(tname, Str8Lit(want)))                                                                               \
        v->field = (i64)t;
        V8_TYPE(t_map, "MAP_TYPE")
        V8_TYPE(t_fixed, "FIXED_ARRAY_TYPE")
        V8_TYPE(t_fixed_double, "FIXED_DOUBLE_ARRAY_TYPE")
        V8_TYPE(t_byte_array, "BYTE_ARRAY_TYPE")
        V8_TYPE(t_heap_number, "HEAP_NUMBER_TYPE")
        V8_TYPE(t_oddball, "ODDBALL_TYPE")
        V8_TYPE(t_js_array, "JS_ARRAY_TYPE")
        V8_TYPE(t_scope_info, "SCOPE_INFO_TYPE")
        V8_TYPE(t_property_array, "PROPERTY_ARRAY_TYPE")
        V8_TYPE(t_symbol, "SYMBOL_TYPE")
        V8_TYPE(t_sfi, "SHARED_FUNCTION_INFO_TYPE")
        V8_TYPE(t_script, "SCRIPT_TYPE")
#undef V8_TYPE
    }
    for (u32 k = 0; k < ArrayCount(kinds); k++)
        if (!met[k] && !v->lacks)
            v->lacks = kinds[k].name;
#define V8_TYPE(field, want)                                                                                           \
    if (!v->field && !v->lacks)                                                                                        \
        v->lacks = want;
    V8_TYPE(t_map, "MAP_TYPE")
    V8_TYPE(t_fixed, "FIXED_ARRAY_TYPE")
    V8_TYPE(t_fixed_double, "FIXED_DOUBLE_ARRAY_TYPE")
    V8_TYPE(t_byte_array, "BYTE_ARRAY_TYPE")
    V8_TYPE(t_heap_number, "HEAP_NUMBER_TYPE")
    V8_TYPE(t_oddball, "ODDBALL_TYPE")
    V8_TYPE(t_js_array, "JS_ARRAY_TYPE")
    V8_TYPE(t_scope_info, "SCOPE_INFO_TYPE")
    V8_TYPE(t_property_array, "PROPERTY_ARRAY_TYPE")
    V8_TYPE(t_symbol, "SYMBOL_TYPE")
    V8_TYPE(t_sfi, "SHARED_FUNCTION_INFO_TYPE")
    V8_TYPE(t_script, "SCRIPT_TYPE")
#undef V8_TYPE
    if (v->lacks)
        return 0;
    v->md_page = v->md_size = v->md_start = v->md_end = v->md_owner = -1;
    v->walk_arena = ArenaAlloc(GB(4));
    v->ok = b_true;
    return v;
}

/* ---- pages and maps ---- */

/* the page an address is in, if it was read: its bytes there */
internal u32 v8_page_of(V8 const *v, u64 addr) {
    if (v->page_slots) {
        u64 key = addr >> 18;
        for (u32 at = (u32)(key * 0x9e3779b97f4a7c15ull >> 32) & (v->page_slots - 1); v->page_slot[at];
             at = (at + 1) & (v->page_slots - 1)) {
            u32 page = v->page_slot[at] - 1;
            if (key >= v->page_lo[page] >> 18 && key <= (v->page_hi[page] - 1) >> 18)
                return addr < v->page_hi[page] ? page : ~0u;
        }
        return ~0u;
    }
    u32 lo = 0, hi = v->page_count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (v->page_lo[mid] <= addr)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo && addr < v->page_hi[lo - 1] ? lo - 1 : ~0u;
}

internal u8 const *v8_at(V8 *v, u64 addr, u32 len) {
    u32 page = v8_page_of(v, addr);
    return page == ~0u || len > v->page_hi[page] - addr ? 0 : v->page_bytes[page] + (addr - v->page_lo[page]);
}

/* all pages are known: from now on one is found at once */
internal void v8_pages_index(V8 *v) {
    u64 parts = 0;
    for (u32 i = 0; i < v->page_count; i++)
        parts += ((v->page_hi[i] - 1) >> 18) - (v->page_lo[i] >> 18) + 1;
    u32 slots = 64;
    while (slots < parts * 2)
        slots *= 2;
    v->page_slot = PushArray(v->walk_arena, u32, slots);
    for (u32 i = 0; i < v->page_count; i++)
        for (u64 key = v->page_lo[i] >> 18; key <= (v->page_hi[i] - 1) >> 18; key++) {
            u32 at = (u32)(key * 0x9e3779b97f4a7c15ull >> 32) & (slots - 1);
            while (v->page_slot[at])
                at = (at + 1) & (slots - 1);
            v->page_slot[at] = i + 1;
        }
    v->page_slots = slots;
}

internal u64 v8_word(Proc *p, V8 *v, u64 addr, b32 *ok) {
    u8 const *b = v8_at(v, addr, 8);
    if (b) {
        *ok = b_true;
        return GetLE(b, 8);
    }
    return Rt_ReadWord(p, addr, ok);
}

/* what a map is: (type << 16 | words << 8 | 1); 0 if the word is not a map */
internal u64 v8_map(Proc *p, V8 *v, u64 word) {
    if ((word & 3) != 1 || !v->meta)
        return 0;
    u64 m = word - 1;
    u32 near = (u32)(m >> 3) & (V8_NEAR - 1);
    if (v->near_map[near] == m)
        return v->near_info[near];
    b32 found;
    u64 *slot = Rt_CacheSlot(&v->map_info, m, &found);
    if (found && slot) {
        v->near_map[near] = m;
        v->near_info[near] = *slot;
        return *slot;
    }
    b32 ok, ok2;
    /* its map a meta map: the read-only one, or a native context's (a JS object's map is its context's),
     * each a map whose map is itself */
    u64 mm = v8_word(p, v, m, &ok);
    b32 is_map = ok && (mm == v->meta + 1 || ((mm & 3) == 1 && v8_word(p, v, mm - 1, &ok2) == mm && ok2));
    u8 const *mb = is_map ? v8_at(v, m, 24) : 0;
    u8 local[24];
    if (is_map && !mb) {
        u8 *dst = local;
        u32 len = 24, got = 0;
        Proc_ReadMany(p, &m, &dst, &len, &got, 1);
        mb = got == 24 ? local : 0;
    }
    u64 type =
        mb ? GetLE(mb + v->m_type, 2) & 0xffff : V8_TYPES; /* (V8 has none beyond: written over as it was read) */
    u64 info = type < V8_TYPES ? type << 16 | (u64)mb[v->m_words] << 8 | 1 : 0;
    if (slot)
        *slot = info;
    return info;
}

internal i64 v8_smi(V8 *v, u64 w, b32 *ok) {
    *ok = (w & 1) == 0;
    return (i64)w >> v->smi_shift;
}

/* an object's size, from its map (info) and its words; 0 if not known (found by the next map) */
internal u64 v8_size(Proc *p, V8 *v, u64 at, u64 info, u64 end) {
    u32 type = (u32)(info >> 16), words = (u32)(info >> 8) & 0xff;
    if (words)
        return (u64)words * 8;
    b32 ok, isint;
    if (type < (u32)v->first_nonstring) {
        if ((type & (u32)v->rep_mask) != (u32)v->seq_tag)
            return 0;
        u64 hw = v8_word(p, v, at + 8, &ok); /* hash (4), length (4) */
        if (!ok)
            return 0;
        u64 len = (hw >> ((v->s_len - 8) * 8)) & 0xffffffff;
        b32 one = (type & (u32)v->enc_mask) == (u32)v->one_byte_tag;
        return (((one ? v->seq1_chars + len : v->seq2_chars + len * 2) + 7) & ~7ull);
    }
    i64 n = v8_smi(v, v8_word(p, v, at + 8, &ok), &isint);
    if (type == (u32)v->t_property_array)
        n &= 0x3ff; /* its length in its low 10 bits, a hash above */
    if (!ok || !isint || n < 0 || n > (1ll << 30))
        return 0;
    if (type == (u32)v->t_fixed || type == (u32)v->t_fixed_double)
        return 16 + (u64)n * 8;
    if (type == (u32)v->t_byte_array)
        return (16 + (u64)n + 7) & ~7ull;
    /* The others by the rule of their kind. Where it isn't known each is tried, and noted: v8_rules_learn says which it is */
    u64 sizes[R_NONE] = {
        0, (u64)n, (u64)n * 8, 16 + (u64)n * 8, (16 + (u64)n + 7) & ~7ull, ((u64)v->bytecode_data + (u64)n + 7) & ~7ull
    };
    if (v->rule[type] != R_UNKNOWN) { /* (what begins at no multiple of 8 is no object: such a size isn't one) */
        u64 size = v->rule[type] == R_NONE ? 0 : sizes[v->rule[type]];
        return size & 7 ? 0 : size;
    }
    u32 weight = 1;
    for (u32 r = R_BYTES; r <= R_BYTE; r++)
        if (sizes[r] >= V8_NO_LUCK && at + sizes[r] == end)
            weight = 8; /* (a long one that ends where the page does) */
    v->tally[type].tries += weight;
    for (u32 r = R_BYTES; r <= R_BYTE; r++) {
        u64 s = sizes[r];
        if (s >= 16 && !(s & 7) && at + s <= end && (at + s == end || v8_map(p, v, v8_word(p, v, at + s, &ok))))
            v->tally[type].fits[r] += at + s == end && s >= V8_NO_LUCK ? 8 : 1;
    }
    return 0; /* (one that fits once may do so by luck, and would cover what stands behind) */
}

/* The rule of a kind is the one that nearly always led to the next object: in a full page any number does at times. Of few it
 * has to be always. Is any known now that wasn't? */
internal b32 v8_rules_learn(V8 *v) {
    enum {
        FEW = 8,
        ENOUGH = 24
    };
    b32 learnt = b_false;
    for (u32 type = 0; type < V8_TYPES; type++) {
        u32 tries = v->tally[type].tries, best = R_BYTES;
        if (v->rule[type] != R_UNKNOWN || tries < FEW)
            continue;
        for (u32 r = R_BYTES; r <= R_BYTE; r++)
            if (v->tally[type].fits[r] > v->tally[type].fits[best])
                best = r;
        u32 fits = v->tally[type].fits[best];
        if (fits == tries || (tries >= ENOUGH && fits * 10 >= tries * 9))
            v->rule[type] = (u8)best, learnt = b_true;
        else if (tries >= ENOUGH)
            v->rule[type] = R_NONE;
    }
    return learnt;
}

internal b32 v8_free(V8 *v, u64 info) {
    u32 type = (u32)(info >> 16), words = (u32)(info >> 8) & 0xff;
    /* free space has no constant of its own in Node 24, nor have the fillers (a word or two) */
    if (v->type_name[type].size)
        return Str8Match(v->type_name[type], Str8Lit("FreeSpace"));
    return v->rule[type] == R_BYTES || v->rule[type] == R_WORDS || (words && words <= 2);
}

/* ---- the walk ---- */

internal int v8_u64_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = *(u64 const *)a, y = *(u64 const *)b;
    return x < y ? -1 : x > y;
}

/* The metadata's layout, by what most pages have: the word that is the page; the size after it; where its objects begin (the page
 * and a little) and end (the page and its size). By most, as one page alone can mislead: of one that was filled to its end
 * another word says the same, how far it was filled. Of two that fit as often the first */
internal void v8_layout(V8 *v, u64 const *pages, u8 *const *md, u32 const *got, u32 n, u32 len) {
    enum {
        WORDS = 16,
        SURE = 32 /* pages, and it isn't asked again */
    };
    u32 is_page[WORDS] = { 0 }, is_size[WORDS] = { 0 }, is_start[WORDS] = { 0 }, is_end[WORDS] = { 0 },
        words = Min(len / 8, (u32)WORDS);
#define V8_MOST(votes)                                                                                                 \
    __extension__({                                                                                                    \
        i32 most_ = -1;                                                                                                \
        for (u32 o_ = 0; o_ < words; o_++)                                                                             \
            if (votes[o_] && (most_ < 0 || votes[o_] > votes[most_]))                                                  \
                most_ = (i32)o_;                                                                                       \
        most_;                                                                                                         \
    })
    if (v->layout_pages >= SURE)
        return;
    for (u32 i = 0; i < n; i++)
        for (u32 o = 0; o < words && got[i] == len; o++)
            is_page[o] += GetLE(md[i] + o * 8, 8) == pages[i];
    i32 page = V8_MOST(is_page);
    if (page < 0)
        return;
    u32 known = 0;
#define V8_PAGES(i)                                                                                                    \
    for (u32 i = 0; i < n; i++)                                                                                        \
        if (got[i] == len && GetLE(md[i] + page * 8, 8) == pages[i])
    V8_PAGES(i)
    for (u32 o = (u32)page + 1; o < words; o++) {
        u64 size = GetLE(md[i] + o * 8, 8);
        b32 ends = b_false;
        for (u32 e = 0; e < words && size >= V8_PAGE_LEAST && size <= (1ull << 32) && !(size & 4095); e++)
            ends = ends || GetLE(md[i] + e * 8, 8) == pages[i] + size;
        is_size[o] += ends;
    }
    i32 size = V8_MOST(is_size);
    if (size < 0)
        return;
    V8_PAGES(i) {
        known++;
        for (u32 o = 0; o < words; o++) {
            u64 w = GetLE(md[i] + o * 8, 8);
            is_end[o] += w == pages[i] + GetLE(md[i] + size * 8, 8);
            is_start[o] += w > pages[i] && w < pages[i] + 16384;
        }
    }
#undef V8_PAGES
    i32 start = V8_MOST(is_start), end = V8_MOST(is_end);
#undef V8_MOST
    if (start < 0 || end < 0)
        return;
    v->md_page = page * 8, v->md_size = size * 8, v->md_start = start * 8, v->md_end = end * 8;
    v->layout_pages = known;
}

internal b32 v8_young_space(u32 cls) {
    return cls == 2 || cls == 8; /* the new space, and large objects that are new */
}

/* a space that owns pages, as the word of a page's metadata says: its number, and whose it is. Each thread that runs JavaScript
 * (a worker) has a heap of its own, with spaces of the same numbers */
typedef struct {
    u64 at, heap;
    u32 id; /* ~0: it is no space */
} V8Owner;

typedef struct {
    V8Owner *items;
    u32 count, cap, last; /* last: the one asked for just before, as those of one space are often side by side */
} V8Owners;

/* What is handed out from just now in one heap, a stretch of a young page and one of an old one: where it begins, how far it is
 * used, where it ends. What lies in the rest is what was there before the last collection, and looks like objects */
typedef struct {
    u64 heap;
    u64 at;                      /* where that is said; 0: not known */
    u64 young[3], old[3];        /* 0: none */
    u64 young_owner, young_page; /* the half of the young pages that is in use, by its owner; and the page it is in */
    b32 halves;                  /* there is another half */
} V8Area;

/* of each heap */
typedef struct {
    V8Area *items;
    u32 count;
} V8Areas;

/* the pages, by address, before their objects are read */
typedef struct {
    u64 const *lo;
    u8 *const *md;
    u32 const *got;
    u32 count, len;
} V8Heads;

/* the page such a stretch is in; V8_PAGES_MAX: it is none */
internal u32 v8_area_page(V8 const *v, V8Heads const *h, u64 const w[3]) {
    if (!w[0] || w[0] > w[1] || w[1] > w[2] || w[0] == w[2] || ((w[0] | w[1] | w[2]) & 7))
        return V8_PAGES_MAX;
    u32 lo = 0, hi = h->count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (h->lo[mid] <= w[0])
            lo = mid + 1;
        else
            hi = mid;
    }
    if (!lo || h->got[lo - 1] != h->len)
        return V8_PAGES_MAX;
    u8 const *md = h->md[lo - 1];
    b32 in = GetLE(md + v->md_page, 8) == h->lo[lo - 1] && w[0] >= GetLE(md + v->md_start, 8) &&
             w[2] <= GetLE(md + v->md_end, 8);
    return in ? lo - 1 : V8_PAGES_MAX;
}

internal V8Owner v8_owner(Proc *p, V8Owners *all, u64 at) {
    if (all->last < all->count && all->items[all->last].at == at)
        return all->items[all->last];
    for (u32 i = 0; i < all->count; i++)
        if (all->items[i].at == at) {
            all->last = i;
            return all->items[i];
        }
    V8Owner owner = { at, 0, ~0u };
    u8 b[24], *to = b;
    u32 len = sizeof(b), got = 0;
    if (at && !(at & 7))
        Proc_ReadMany(p, &at, &to, &len, &got, 1);
    if (got == sizeof(b) && (u32)GetLE(b + 16, 4) < 32)
        owner.heap = GetLE(b + 8, 8), owner.id = (u32)GetLE(b + 16, 4);
    if (all->count < all->cap) {
        all->last = all->count;
        all->items[all->count++] = owner;
    }
    return owner;
}

internal V8Owner v8_head_owner(Proc *p, V8 const *v, V8Heads const *h, V8Owners *owners, u32 i) {
    b32 page = v->md_owner >= 0 && h->got[i] == h->len && GetLE(h->md[i] + v->md_page, 8) == h->lo[i];
    return page ? v8_owner(p, owners, GetLE(h->md[i] + v->md_owner, 8)) : (V8Owner){ 0, 0, ~0u };
}

internal V8Area const *v8_area_of(V8Areas const *all, u64 heap) {
    for (u32 i = 0; i < all->count; i++)
        if (all->items[i].heap == heap)
            return &all->items[i];
    return 0;
}

/* V8 says it in two stretches side by side, the young one's and the old one's, a little before its heap: found by what they are,
 * once, and only if nothing else there looks so. From one heap to another it is the same way */
internal i64 v8_areas_find(Proc *p, V8 const *v, V8Heads const *h, V8Owners *owners, u64 heap, Arena *arena) {
    enum {
        BEFORE = 128 << 10,
        PIECE = 4096
    };
    i64 at_last = 0;
    u32 found = 0;
    if (heap < BEFORE)
        return 0;
    ArenaTemp aside = ScratchGet(&arena, 1);
    u8 *b = PushArray(aside.arena, u8, BEFORE);
    for (u32 at = 0; at < BEFORE; at += PIECE) {
        u8 *piece = Rt_ReadBytes(p, aside.arena, heap - BEFORE + at, PIECE);
        if (piece)
            MemCopy(b + at, piece, PIECE);
    }
    u64 w[6];
    for (u32 at = 0; at + sizeof(w) <= BEFORE; at += 8) {
        MemCopy(w, b + at, sizeof(w));
        u32 young = v8_area_page(v, h, w), old = young < V8_PAGES_MAX ? v8_area_page(v, h, w + 3) : V8_PAGES_MAX;
        if (old < V8_PAGES_MAX && v8_head_owner(p, v, h, owners, young).id == 1 &&
            v8_head_owner(p, v, h, owners, old).id == 2)
            found++, at_last = (i64)at - BEFORE;
    }
    ScratchRelease(aside);
    return found == 1 ? at_last : 0;
}

internal V8Areas v8_areas(Proc *p, V8 *v, V8Heads const *h, V8Owners *owners, Arena *arena) {
    enum {
        ASKED = 4 /* heaps, for where it is said */
    };
    V8Areas all = { 0 };
    for (u32 i = 0; i < h->count; i++)
        v8_head_owner(p, v, h, owners, i);
    all.items = PushArray(arena, V8Area, owners->count + 1);
    for (u32 i = 0; i < owners->count; i++)
        if (owners->items[i].heap && !v8_area_of(&all, owners->items[i].heap))
            all.items[all.count++].heap = owners->items[i].heap;
    for (u32 i = 0; i < Min(all.count, (u32)ASKED) && !v->areas; i++)
        v->areas = v8_areas_find(p, v, h, owners, all.items[i].heap, arena);
    for (u32 i = 0; i < all.count && v->areas; i++) {
        V8Area *a = &all.items[i];
        u64 w[6];
        u8 *said = Rt_ReadBytes(p, arena, a->heap + (u64)v->areas, sizeof(w));
        if (!said)
            continue;
        MemCopy(w, said, sizeof(w));
        a->at = a->heap + (u64)v->areas;
        u32 young = v8_area_page(v, h, w);
        if (v8_area_page(v, h, w + 3) < V8_PAGES_MAX)
            MemCopy(a->old, w + 3, sizeof(a->old));
        if (young == V8_PAGES_MAX)
            continue;
        MemCopy(a->young, w, sizeof(a->young));
        a->young_page = h->lo[young];
        a->young_owner = GetLE(h->md[young] + v->md_owner, 8);
    }
    for (u32 i = 0; i < h->count; i++) {
        V8Owner owner = v8_head_owner(p, v, h, owners, i);
        V8Area *a = owner.id == 1 ? (V8Area *)v8_area_of(&all, owner.heap) : 0;
        if (a && a->young[0] && owner.at != a->young_owner)
            a->halves = b_true;
    }
    return all;
}

/* Where nothing was handed out yet there is 0 then, and no object; a young page of two halves ends there. The program ran on
 * while its pages were read: what it was given since is left out, and what isn't used of the old stretch it has by now, too */
internal void v8_area_clear(Proc *p, V8 *v, V8Area const *a, Arena *arena) {
    u64 old[2][3] = { { 0 } };
    MemCopy(old[0], a->old, sizeof(a->old));
    u8 *now = a->at ? Rt_ReadBytes(p, arena, a->at + 24, 24) : 0;
    if (now)
        MemCopy(old[1], now, 24);
    for (u32 k = 0; k < v->page_count; k++) {
        u64 lo = v->page_lo[k], hi = v->page_hi[k];
        if (a->young[0] && lo == a->young_page) {
            if (a->halves)
                v->page_hi[k] = a->young[1];
            else
                MemZero(v->page_bytes[k] + (a->young[1] - lo), a->young[2] - a->young[1]);
            continue;
        }
        for (u32 i = 0; i < 2; i++) {
            u64 from = Max(old[i][1], lo), to = Min(old[i][2], hi);
            if (from < to)
                MemZero(v->page_bytes[k] + (from - lo), to - from);
        }
    }
}

/* (a few others are the program's own work: a field that was changed) */
internal b32 v8_nearly_same(u8 const *was, u8 const *is, u32 len) {
    u32 others = 0;
    for (u32 at = 0; is && at < len; at += 8)
        others += GetLE(was + at, 8) != GetLE(is + at, 8);
    return is && others * 8 <= len / 4;
}

/* Are the pages as they were when they were read? Each collection makes the young pages that were filled the empty ones, and
 * says so in their heads. Two of them put the heads back: then the young ones begin with other objects. Not every one: those
 * that wait to be filled are, as the program runs on. Where it is known which one is filled just now, that one tells */
internal b32 v8_pages_same(Proc *p, V8 *v, u16 const *space, V8Owners *owners, V8Areas const *areas, Arena *arena) {
    enum {
        LOOKED = 1024
    };
    u32 n = v->page_count;
    u64 *now = PushArray(arena, u64, 2 * n + 2), *from = PushArrayNoZero(arena, u64, 3 * n + 3);
    u8 **to = PushArrayNoZero(arena, u8 *, 3 * n + 3);
    u32 *len = PushArrayNoZero(arena, u32, 3 * n + 3), *got = PushArray(arena, u32, 3 * n + 3);
    for (u32 i = 0; i < n; i++) {
        from[3 * i] = v->page_lo[i];
        from[3 * i + 1] = v->page_md[i] + (u64)Max(v->md_owner, 0);
        from[3 * i + 2] = v->page_start[i];
        to[3 * i] = (u8 *)&now[2 * i], len[3 * i] = 8;
        to[3 * i + 1] = (u8 *)&now[2 * i + 1], len[3 * i + 1] = 8;
        V8Area const *a = v8_area_of(areas, v8_owner(p, owners, v->page_owner[i]).heap);
        u64 upto = !a || !a->young[0] ? v->page_hi[i] : v->page_lo[i] == a->young_page ? a->young[1] : 0;
        b32 asked = v8_young_space(space[i]) && upto > v->page_start[i];
        len[3 * i + 2] = asked ? (u32)Min((u64)LOOKED, upto - v->page_start[i]) & ~7u : 0;
        to[3 * i + 2] = PushArrayNoZero(arena, u8, len[3 * i + 2] + 8);
    }
    Proc_ReadMany(p, from, to, len, got, 3 * n);
    for (u32 i = 0; i < n; i++) {
        if (got[3 * i] != 8 || got[3 * i + 1] != 8 || now[2 * i] != v->page_flags[i] ||
            (v->md_owner >= 0 && now[2 * i + 1] != v->page_owner[i]) || got[3 * i + 2] != len[3 * i + 2])
            return b_false;
        u8 const *was = v->page_bytes[i] + (v->page_start[i] - v->page_lo[i]);
        if (!v8_nearly_same(was, to[3 * i + 2], len[3 * i + 2]))
            return b_false;
    }
    return b_true;
}

internal b32 v8_code_space(u32 cls) {
    return cls == 4 || cls == 10; /* and large code */
}

/* The map of an object that begins with this word; 0: none does. only: where code is there is nothing else (and what fills
 * gaps): numbers in it look like maps, as it names those of the objects it was made for */
internal u64 v8_begins(Proc *p, V8 *v, u64 word, u32 only) {
    u64 info = word ? v8_map(p, v, word) : 0;
    return !only || (u32)(info >> 16) == only || (info && v8_free(v, info)) ? info : 0;
}

/* one object. Small: there are millions, and a Chunk of each takes more than most of them do */
typedef struct {
    u64 addr;
    u32 size; /* (no page is as big as 4 GB) */
    u16 cls;  /* its page's space, as a Chunk's */
    u16 kind; /* V8's instance type */
} V8Object;

typedef struct {
    V8Object *items;
    u32 count, cap;
} V8Objects;

/* One more. The list grows where it is, as nothing else is put behind it meanwhile: of millions a copy each time it doubles took
 * more than the program itself */
internal void v8_object_add(V8Objects *list, Arena *arena, V8Object object) {
    enum {
        MORE = 4096
    };
    if (list->count == list->cap) {
        V8Object *more = PushArrayNoZero(arena, V8Object, MORE);
        if (list->cap && more != list->items + list->cap) { /* (something is) */
            V8Object *all = PushArrayNoZero(arena, V8Object, 2 * (usize)list->cap + MORE);
            MemCopy(all, list->items, (usize)list->count * sizeof(V8Object));
            list->items = all;
            list->cap += list->cap;
        }
        list->items = list->cap ? list->items : more;
        list->cap += MORE;
    }
    list->items[list->count++] = object;
}

/* A collection that clears a page leaves where each object was its new address, without the 1 a reference has, instead of its map;
 * the page may be there for a while yet. How much to pass over, 0: the word is none such. (Else the walk goes on inside of what
 * was there: a class's own word for the map of its objects was taken for the beginning of one) */
internal u64 v8_moved(Proc *p, V8 *v, u64 word, u32 only) {
    u32 page = word & 7 ? ~0u : v8_page_of(v, word);
    if (page == ~0u || word < v->page_start[page])
        return 0;
    u8 const *there = v8_at(v, word, 8);
    u64 info = there ? v8_begins(p, v, GetLE(there, 8), only) : 0;
    return info ? v8_size(p, v, word, info, v->page_hi[page]) : 0;
}

/* each page's objects, one after another */
internal V8Objects v8_objects(Proc *p, V8 *v, u16 const *space, Arena *arena) {
    enum {
        IN_STEP = 8
    };
    V8Objects out = { 0 };
    for (u32 k = 0; k < v->page_count; k++) {
        u64 at = v->page_start[k], end = v->page_hi[k];
        u8 const *pb = v->page_bytes[k];
        /* Behind what moved away is what was there before: in a page that was cleared, and in the part of one in use that isn't
         * handed out yet. Something in it looks like an object at times. What is one stands in a row with others, each where the
         * one before ends, up to the page's end: so a short row that ends before is none */
        u32 row = 0, row_at = 0; /* how many in it, and out.count before it */
        b32 past = b_false;      /* behind something that moved away, and no long row since */
        u32 only = v8_code_space(space[k]) ? (u32)(v8_map(p, v, GetLE(pb + (at - v->page_lo[k]), 8)) >> 16) : 0;
        while (at + 8 <= end) {
            u64 w = GetLE(pb + (at - v->page_lo[k]), 8);
            u64 info = v8_begins(p, v, w, only);
            if (!info) {
                /* not an object's start (moved away, unused, or what is not read): the next map. (Something is behind what moved,
                 * or was: else it was no such word) */
                u64 moved = v8_moved(p, v, w, only), next = moved && at + moved + 8 <= end ? at + moved : 0;
                u64 then = next ? GetLE(pb + (next - v->page_lo[k]), 8) : 0;
                b32 fits = moved && at + moved <= end &&
                           (!next || !then || v8_begins(p, v, then, only) || v8_moved(p, v, then, only));
                if (past && row && row < IN_STEP)
                    out.count = row_at;
                past = !v8_young_space(space[k]) && (moved || (past && row < IN_STEP));
                row = 0;
                at += fits ? moved : 8;
                continue;
            }
            u64 size = v8_size(p, v, at, info, end);
            /* a size its map does not give: right if the next object starts after it (else the next map) */
            u64 behind = size && at + size + 8 <= end ? GetLE(pb + (at + size - v->page_lo[k]), 8) : 0;
            if (!((info >> 8) & 0xff) && behind && !v8_begins(p, v, behind, only))
                size = 0; /* (0 behind it is fine: what isn't handed out yet) */
            if (!size) {
                size = 8;
                for (u64 next; at + size + 8 <= end; size += 8) {
                    next = GetLE(pb + (at + size - v->page_lo[k]), 8);
                    if (v8_begins(p, v, next, only) || v8_moved(p, v, next, only))
                        break;
                }
            }
            if (at + size > end)
                size = end - at;
            row_at = row ? row_at : out.count;
            row++;
            if (!v8_free(v, info))
                v8_object_add(&out, arena, (V8Object){ at, (u32)size, space[k], (u16)(info >> 16) });
            at += size;
        }
    }
    return out;
}

/* the bytes of the young pages, or of the others */
internal void v8_pages_read(Proc *p, V8 *v, u16 const *space, b32 young) {
    for (u32 k = 0; k < v->page_count; k++)
        if (v8_young_space(space[k]) == young)
            v->page_bytes[k] = Rt_ReadBytes(p, v->walk_arena, v->page_lo[k], (u32)(v->page_hi[k] - v->page_lo[k]));
}

/* those that couldn't be read are none */
internal void v8_pages_drop(V8 *v, u16 *space) {
    u32 n = 0;
    for (u32 k = 0; k < v->page_count; k++) {
        if (!v->page_bytes[k])
            continue;
        v->page_lo[n] = v->page_lo[k], v->page_hi[n] = v->page_hi[k], v->page_bytes[n] = v->page_bytes[k];
        v->page_flags[n] = v->page_flags[k], v->page_owner[n] = v->page_owner[k], v->page_md[n] = v->page_md[k];
        v->page_start[n] = v->page_start[k], space[n++] = space[k];
    }
    v->page_count = n;
}

/* what was read last is let go: its pages, and what was learnt of maps by them */
internal void v8_pages_forget(V8 *v) {
    ArenaClear(v->walk_arena);
    v->map_info = Rt_CacheMake(v->walk_arena, 1 << 17);
    MemZero(v->near_map, sizeof(v->near_map));
    v->near_info[0] = 0; /* (else no address, 0, is taken for the map that was here) */
    v->map_name = Rt_CacheMake(v->walk_arena, 1 << 15);
    v->functions = Rt_CacheMake(v->walk_arena, 1 << 17);
    v->scripts = Rt_CacheMake(v->walk_arena, 1 << 17);
    v->name_cap = 1 << 14;
    v->names = PushArray(v->walk_arena, String8, v->name_cap);
    v->name_count = 0;
    v->page_count = 0;
    v->page_slots = 0;
    MemZero(v->tally, sizeof(v->tally));
}

/* the pages, read, and the objects in them by address. only: the pages are found alone (v->page_lo, page_start, page_hi; their
 * spaces in *only), nothing in them is read */
internal V8Object *v8_read(Proc *p, V8 *v, Mappings maps, Arena *arena, u32 *count, u16 **only) {
    enum {
        PLACES_MAX = 1 << 20, /* where a page may be: 256 GB of memory that has no file */
        OWNERS = 1 << 12
    };
    *count = 0;
    v8_pages_forget(v);
    /* the pages: at each 256 KB of the anonymous mappings, a header (flags, metadata) */
    u32 ncand = 0, cap = 1;
    for (u32 i = 0; i < maps.count; i++)
        if (maps.maps[i].readable && !maps.maps[i].path.size)
            cap += (u32)Min((maps.maps[i].hi - maps.maps[i].lo) / V8_PAGE + 1,
                            (u64)PLACES_MAX - Min(cap, (u32)PLACES_MAX));
    u64 *cand = PushArrayNoZero(arena, u64, cap);
    for (u32 i = 0; i < maps.count; i++) {
        Mapping *m = &maps.maps[i];
        if (!m->readable || m->path.size)
            continue;
        for (u64 a = (m->lo + V8_PAGE - 1) & ~(u64)(V8_PAGE - 1); a + 4096 <= m->hi && ncand < cap; a += V8_PAGE)
            cand[ncand++] = a;
    }
    u8 *heads = PushArrayNoZero(arena, u8, (u64)ncand * 16 + 16);
    u8 **dst = PushArrayNoZero(arena, u8 *, ncand + 1);
    u32 *want = PushArrayNoZero(arena, u32, ncand + 1), *got = PushArray(arena, u32, ncand + 1);
    for (u32 i = 0; i < ncand; i++)
        dst[i] = heads + (u64)i * 16, want[i] = 16;
    Proc_ReadMany(p, cand, dst, want, got, ncand);
    /* their metadata */
    enum {
        MD = 128
    };
    u64 *mds = PushArrayNoZero(arena, u64, ncand + 1), *flags = PushArrayNoZero(arena, u64, ncand + 1);
    u8 *mdb = PushArrayNoZero(arena, u8, (u64)ncand * MD + 16);
    u32 nmd = 0;
    for (u32 i = 0; i < ncand; i++) {
        u64 md = got[i] == 16 ? GetLE(heads + i * 16 + 8, 8) : 0;
        /* its metadata: apart, or (V8 before 12.5: Node 22) the page's own start, which then says itself */
        if (md && !(md & 7) && (md <= cand[i] || md >= cand[i] + V8_PAGE)) {
            flags[nmd] = GetLE(heads + i * 16, 8);
            cand[nmd] = cand[i];
            mds[nmd++] = md;
        }
    }
    for (u32 i = 0; i < nmd; i++)
        dst[i] = mdb + (u64)i * MD, want[i] = MD, got[i] = 0;
    Proc_ReadMany(p, mds, dst, want, got, nmd);
    v8_layout(v, cand, dst, got, nmd, MD);
    if (v->md_page < 0)
        return 0;
    v->page_lo = PushArrayNoZero(v->walk_arena, u64, nmd + 1);
    v->page_hi = PushArrayNoZero(v->walk_arena, u64, nmd + 1);
    v->page_bytes = PushArrayNoZero(v->walk_arena, u8 *, nmd + 1);
    v->page_flags = PushArrayNoZero(v->walk_arena, u64, nmd + 1);
    v->page_owner = PushArrayNoZero(v->walk_arena, u64, nmd + 1);
    v->page_md = PushArrayNoZero(v->walk_arena, u64, nmd + 1);
    v->cut = v->torn = b_false;
    v->left_out = 0;
    u64 *starts = v->page_start = PushArrayNoZero(v->walk_arena, u64, nmd + 1);
    u16 *space = PushArrayNoZero(arena, u16, nmd + 1);
    /* the space that owns a page: a word of the metadata that points, in most pages, to one of a few
     * things that are alike: each says its heap 8 bytes in, the same in all of them, and a small number 16
     * bytes in, its own (its id). Most and not all: one page that does not fit (none's yet, or no more) had
     * every page told as the read-only space's. Each worker thread has a heap of its own: all of them together */
    if (v->md_owner < 0) {
        u32 best = 0;
        for (u32 o = 0; o + 8 <= MD; o += 8) {
            struct {
                u64 at, heap;
                u32 id, pages;
            } seen[256];
            u32 distinct = 0, owned = 0;
            for (u32 i = 0; i < nmd; i++) {
                u8 const *md = dst[i];
                if (got[i] != MD || GetLE(md + 8, 8) == 0 || (v->md_page >= 0 && GetLE(md + v->md_page, 8) != cand[i]))
                    continue; /* not a page's */

                u64 w = GetLE(md + o, 8), size = GetLE(md + v->md_size, 8);
                if (!w)
                    continue; /* a page of no space (the read-only one's) */
                owned++;
                if (w < 0x10000 || (w & 7) || (w >= cand[i] && w <= cand[i] + size))
                    continue; /* (its own start, its end) */
                u32 k = 0;
                while (k < distinct && seen[k].at != w)
                    k++;
                if (k == distinct) {
                    u8 b[24], *to = b;
                    u32 len = 24, n = 0;
                    if (distinct == ArrayCount(seen))
                        continue;
                    Proc_ReadMany(p, &w, &to, &len, &n, 1);
                    seen[distinct].at = w;
                    seen[distinct].heap = n == 24 ? GetLE(b + 8, 8) : 0;
                    seen[distinct].id = n == 24 ? (u32)GetLE(b + 16, 4) : ~0u;
                    seen[distinct++].pages = 0;
                }
                seen[k].pages++;
            }
            /* those of one heap, no number twice: the most pages that have such an owner */
            u32 fit = 0;
            for (u32 h = 0; h < distinct; h++) {
                u32 pages = 0, spaces = 0, ids = 0;
                b32 first = seen[h].heap != 0;
                for (u32 k = 0; k < h && first; k++)
                    first = seen[k].heap != seen[h].heap;
                for (u32 k = h; k < distinct && first; k++)
                    if (seen[k].heap == seen[h].heap && seen[k].id < 32 && !(ids >> seen[k].id & 1)) {
                        ids |= 1u << seen[k].id;
                        pages += seen[k].pages;
                        spaces++;
                    }
                fit += spaces >= 2 ? pages : 0;
            }
            if (fit * 2 > owned && fit > best) {
                best = fit;
                v->md_owner = (i32)o;
            }
        }
    }
    V8Owners owners = { PushArrayNoZero(arena, V8Owner, OWNERS), 0, OWNERS, 0 };
    V8Areas areas = v8_areas(p, v, &(V8Heads){ cand, dst, got, nmd, MD }, &owners, arena);
    u64 read = 0, skip_to = 0;
    for (u32 i = 0; i < nmd; i++) {
        u8 const *md = dst[i];
        if (got[i] != MD || cand[i] < skip_to)
            continue;

        u64 size = GetLE(md + v->md_size, 8), start = GetLE(md + v->md_start, 8), end = GetLE(md + v->md_end, 8);
        if (GetLE(md + v->md_page, 8) != cand[i] || size < V8_PAGE_LEAST || size > (1ull << 32) || start <= cand[i] ||
            start >= cand[i] + 16384 || end > cand[i] + size || end <= start)
            continue;
        u64 owner = v->md_owner >= 0 ? GetLE(md + v->md_owner, 8) : 0;
        V8Owner const its = v8_owner(p, &owners, owner);
        V8Area const *area = its.id == 1 ? v8_area_of(&areas, its.heap) : 0;
        if (area && area->halves && owner != area->young_owner)
            continue; /* the young pages that wait for the next collection: what is in them was moved away */
        if (v->page_count == V8_PAGES_MAX || read + (end - cand[i]) > WALK_READ_MAX) {
            v->cut = b_true;
            v->left_out += end - start;
            skip_to = cand[i] + size;
            continue;
        }
        /* its space: its owner's id (after the owner's table and heap), read-only if none */
        b32 ok;
        u64 id = owner && !(owner & 7) ? Rt_ReadWord(p, owner + 16, &ok) & 0xffffffff : 0;
        /* (where a page is its own metadata, Node 22, there is no shared trusted space yet, nor one for its large objects) */
        if (mds[i] == cand[i] && id >= 6 && id < 32)
            id += id >= 10 ? 2 : 1;
        u32 k = v->page_count++;
        v->page_lo[k] = cand[i];
        v->page_hi[k] = end;
        v->page_bytes[k] = 0;
        v->page_flags[k] = flags[i];
        v->page_owner[k] = owner;
        v->page_md[k] = mds[i];
        starts[k] = start;
        space[k] = (u16)(owner && ok && id < 32 ? id + 1 : 32);
        read += end - cand[i];
        skip_to = cand[i] + size;
    }
    if (only) {
        *only = space;
        return 0;
    }
    if (v->whole && v->cut)
        return 0; /* (before any of it is read: that would take twice as much as is said here) */
    /* The program runs on while it is read. What is old first, then how far all is used by now, then what is young: so what an
     * old object points to is there. The page that was filled as it began is kept in mind: it tells of a collection */
    V8Areas const before = areas;
    u8 const **was = PushArray(arena, u8 const *, before.count + 1);
#define V8_KEPT(a) ((u32)Min((a)->young[1] - (a)->young[0], 1024ull) & ~7u)
    for (u32 i = 0; i < before.count; i++) {
        u32 kept = V8_KEPT(&before.items[i]);
        was[i] = kept ? Rt_ReadBytes(p, arena, before.items[i].young[1] - kept, kept) : 0;
    }
    v8_pages_read(p, v, space, b_false);
    if (before.count) /* (the same heaps, in the same order) */
        areas = v8_areas(p, v, &(V8Heads){ cand, dst, got, nmd, MD }, &owners, arena);
    v->stack = 0;
    for (u32 i = 0; i < maps.count && v->at_once; i++) {
        Mapping const *m = &maps.maps[i];
        if (!Str8Match(m->path, Str8Lit("[stack]")) || m->hi - m->lo >= MB(64))
            continue;
        v->stack_bytes = m->hi - m->lo;
        v->stack = Rt_ReadBytes(p, v->walk_arena, m->lo, (u32)v->stack_bytes);
    }
    v8_pages_read(p, v, space, b_true);
    v8_pages_drop(v, space);
    if (!v->page_count)
        return 0;
    if (v->at_once) {
        for (u32 i = 0; i < before.count && !v->torn; i++) {
            V8Area const *a = &before.items[i];
            u32 kept = V8_KEPT(a);
            u8 const *is = was[i] ? Rt_ReadBytes(p, arena, a->young[1] - kept, kept) : 0;
            v->torn = (was[i] && !v8_nearly_same(was[i], is, kept)) ||
                      (a->young[0] && areas.items[i].young_owner != a->young_owner);
        }
#undef V8_KEPT
        v->torn = v->torn || !v8_pages_same(p, v, space, &owners, &areas, arena);
        if (v->torn)
            return 0;
    }
    for (u32 i = 0; i < areas.count; i++)
        v8_area_clear(p, v, &areas.items[i], arena);
    v8_pages_index(v);
    /* the meta map: a page's first object's map's map, whose map is itself */
    if (!v->meta)
        for (u32 k = 0; k < v->page_count && !v->meta; k++) {
            u64 first = GetLE(v->page_bytes[k] + (starts[k] - v->page_lo[k]), 8);
            b32 ok;
            u64 m1 = (first & 3) == 1 ? v8_word(p, v, first - 1, &ok) : 0;
            u64 m2 = m1 && (m1 & 3) == 1 ? v8_word(p, v, m1 - 1, &ok) : 0;
            if (m1 && m2 == m1)
                v->meta = m1 - 1;
            else if (m2 && (m2 & 3) == 1 && v8_word(p, v, m2 - 1, &ok) == m2)
                v->meta = m2 - 1;
        }
    if (!v->meta)
        return 0;
    usize const begun = arena->pos;
    V8Objects out = v8_objects(p, v, space, arena);
    if (v8_rules_learn(v)) { /* (once or twice in a program's life: what was taken for a gap has a size now) */
        ArenaPopTo(arena, begun);
        out = v8_objects(p, v, space, arena);
    }
    *count = out.count;
    return out.items;
}

internal Chunk *v8_walk(Proc *p, Mappings maps, u32 allocator, Arena *arena, u32 *count) {
    *count = 0;
    V8 *v = v8_ctx(p);
    if (!v)
        return 0;
    ArenaTemp aside = ScratchGet(&arena, 1);
    V8Object const *objects = v8_read(p, v, maps, aside.arena, count, 0);
    if (v->left_out)
        Rt_LeftOut(p, v->left_out); /* (said by the walk alone: who else reads the heap would count the same again) */
    Chunk *chunks = objects ? PushArrayNoZero(arena, Chunk, *count + 1) : 0;
    for (u32 i = 0; objects && i < *count; i++)
        chunks[i] = (Chunk){ objects[i].addr, objects[i].size, BORN_BEFORE, 0, (u16)allocator, objects[i].cls, 0 };
    ScratchRelease(aside);
    return chunks;
}

internal Chunk *v8_walk_pages(Proc *p, Mappings maps, u32 allocator, Arena *arena, u32 *count) {
    *count = 0;
    V8 *v = v8_ctx(p);
    if (!v)
        return 0;
    ArenaTemp aside = ScratchGet(&arena, 1);
    u16 *space = 0;
    v8_read(p, v, maps, aside.arena, count, &space);
    Chunk *chunks = PushArrayNoZero(arena, Chunk, v->page_count + 1);
    for (u32 k = 0; space && k < v->page_count; k++) /* (one that nothing is in yet is none) */
        if (v->page_hi[k] > v->page_start[k])
            chunks[(*count)++] = (Chunk){
                v->page_start[k], v->page_hi[k] - v->page_start[k], BORN_BEFORE, 0, (u16)allocator, space[k], 0
            };
    ScratchRelease(aside);
    v8_pages_forget(v); /* (their bytes aren't there) */
    return chunks;
}

internal String8 v8_region(u32 cls, Arena *arena, String8 *name) {
    static char const *const spaces[] = {
        "read-only space",      "new space (young)",     "old space",
        "code space",           "shared space",          "trusted space",
        "shared trusted space", "large objects (young)", "large objects",
        "large code objects",   "shared large objects",  "shared trusted large objects",
        "trusted large objects"
    };
    u32 id = cls >= 1 && cls <= 13 ? cls - 1 : 0;
    *name = Str8F(arena, "V8 heap: %s", spaces[id]);
    return Str8F(arena, "space%u", id);
}

/* ---- what objects are ---- */

typedef struct {
    Proc *p;
    V8 *v;
    Arena *arena;
} V8Say;

internal u32 v8_type_of(V8Say *s, u64 tagged) {
    b32 ok;
    u64 info = (tagged & 3) == 1 ? v8_map(s->p, s->v, v8_word(s->p, s->v, tagged - 1, &ok)) : 0;
    return info ? (u32)(info >> 16) : ~0u;
}

/* a string's length, in V8's letters: what UTF-16 has as one */
internal u64 v8_letters(V8Say *s, u64 str) {
    b32 ok;
    return (v8_word(s->p, s->v, str - 1 + 8, &ok) >> ((s->v->s_len - 8) * 8)) & 0xffffffff;
}

/* a string's text (a tagged pointer to it) from its letter `skip` on, at most *budget letters: less by those said, and 0
 * once some are left out */
internal void v8_text(V8Say *s, Out *o, u64 str, u64 skip, u32 depth, u32 *budget) {
    V8 *v = s->v;
    u32 type = v8_type_of(s, str);
    if (type >= (u32)v->first_nonstring || depth > 16 || !*budget)
        return;
    u64 at = str - 1;
    b32 ok;
    u32 rep = type & (u32)v->rep_mask;
    if (rep == (u32)v->cons_tag) {
        u64 first = v8_word(s->p, v, at + v->cons_first, &ok);
        u64 letters = ok && (first & 3) == 1 ? v8_letters(s, first) : 0;
        if (skip < letters)
            v8_text(s, o, first, skip, depth + 1, budget);
        v8_text(s, o, v8_word(s->p, v, at + v->cons_second, &ok), skip > letters ? skip - letters : 0, depth + 1,
                budget);
        return;
    }
    if (rep == (u32)v->thin_tag) {
        v8_text(s, o, v8_word(s->p, v, at + v->thin_actual, &ok), skip, depth + 1, budget);
        return;
    }
    if (rep == (u32)v->sliced_tag) {
        /* a slice of its parent: the parent's text, from its offset */
        b32 isint;
        i64 off = v8_smi(v, v8_word(s->p, v, at + v->sliced_offset, &ok), &isint);
        u64 len = v8_letters(s, str);
        if (!isint || off < 0 || skip >= len)
            return;
        u32 its = (u32)Min(len - skip, (u64)*budget);
        *budget = its < len - skip ? 0 : *budget - its;
        v8_text(s, o, v8_word(s->p, v, at + v->sliced_parent, &ok), (u64)off + skip, depth + 1, &its);
        return;
    }
    if (rep != (u32)v->seq_tag) {
        OutStr(o, Str8Lit("(external)"));
        *budget = 0;
        return;
    }
    u64 all = v8_letters(s, str), len = all - Min(skip, all);
    b32 one = (type & (u32)v->enc_mask) == (u32)v->one_byte_tag;
    u32 take = (u32)Min(len, (u64)*budget);
    u64 from = at + (u64)(one ? v->seq1_chars + (i64)skip : v->seq2_chars + (i64)skip * 2);
    u32 bytes = take * (one ? 1 : 2);
    u8 const *b = take ? v8_at(v, from, bytes) : 0;
    if (take && !b)
        b = Rt_ReadBytes(s->p, s->arena, from, bytes);
    for (u32 i = 0; b && i < take; i++) {
        u32 c = one ? b[i] : (u32)GetLE(b + i * 2, 2);
        if (c >= 32 && c < 127 && c != '"') {
            u8 ch = (u8)c;
            OutStr(o, Str8(&ch, 1));
        } else if (c >= 0x80 && c < 0x800) {
            u8 u[2] = { (u8)(0xc0 | (c >> 6)), (u8)(0x80 | (c & 63)) };
            OutStr(o, Str8(u, 2));
        } else if (c >= 0x800 && (c < 0xd800 || c > 0xdfff)) {
            u8 u[3] = { (u8)(0xe0 | (c >> 12)), (u8)(0x80 | ((c >> 6) & 63)), (u8)(0x80 | (c & 63)) };
            OutStr(o, Str8(u, 3));
        } else {
            OutStr(o, Str8Lit("."));
        }
    }
    *budget -= take;
    if (take < len)
        *budget = 0;
}

internal String8 v8_string(V8Say *s, u64 str, u32 max) {
    Out o = OutMake();
    u32 budget = max;
    v8_text(s, &o, str, 0, 0, &budget);
    String8 t = Str8Copy(s->arena, OutString(&o));
    OutRelease(&o);
    return t;
}

/* a function's name: its shared info's (a name, or its scope info's first name that reads as one) */
internal String8 v8_function_name(V8Say *s, u64 fn) {
    V8 *v = s->v;
    b32 ok;
    u64 sfi = v8_word(s->p, v, fn - 1 + v->f_shared, &ok);
    u64 name = ok && (sfi & 3) == 1 ? v8_word(s->p, v, sfi - 1 + v->sfi_name, &ok) : 0;
    u32 t = name ? v8_type_of(s, name) : ~0u;
    if (t < (u32)v->first_nonstring)
        return v8_string(s, name, 64);
    if (t == (u32)v->t_scope_info) {
        /* (its variables' names are first, a word each; of many they are in a table of their own, one word) */
        b32 isint;
        i64 locals = v8_smi(v, v8_word(s->p, v, name - 1 + 8 + v->scope_locals * 8, &ok), &isint);
        u32 from = ok && isint && locals > 0 && v->scope_first > 0
                       ? (u32)(1 + v->scope_first + (locals > 75 ? 1 : locals))
                       : 1;
        for (u32 i = from; i < from + 32 + (u32)Min(Max(locals, 0), 75); i++) {
            u64 w = v8_word(s->p, v, name - 1 + i * 8, &ok);
            if (!ok)
                break;
            if (v8_type_of(s, w) < (u32)v->first_nonstring) {
                String8 nm = v8_string(s, w, 64);
                b32 ident = nm.size > 0 && !(nm.str[0] >= '0' && nm.str[0] <= '9');
                for (u64 k = 0; k < nm.size && ident; k++)
                    ident = (nm.str[k] >= 'a' && nm.str[k] <= 'z') || (nm.str[k] >= 'A' && nm.str[k] <= 'Z') ||
                            (nm.str[k] >= '0' && nm.str[k] <= '9') || nm.str[k] == '_' || nm.str[k] == '$' ||
                            nm.str[k] >= 0x80; /* (a letter of another alphabet) */
                if (ident)
                    return nm;
            }
        }
    }
    return Str8(0, 0);
}

/* what objects of a map are called: its constructor's name (through its back pointers), else its type's */
internal String8 v8_map_name(V8Say *s, u64 map) {
    V8 *v = s->v;
    b32 found;
    u64 *slot = Rt_CacheSlot(&v->map_name, map, &found);
    if (found && slot && *slot)
        return v->names[*slot - 1];
    b32 ok;
    u64 info = v8_map(s->p, v, map + 1);
    u32 type = (u32)(info >> 16);
    String8 name = Str8(0, 0);
    u64 c = v8_word(s->p, v, map + v->m_ctor, &ok);
    for (u32 guard = 0; ok && guard < 32 && v8_type_of(s, c) == (u32)v->t_map; guard++)
        c = v8_word(s->p, v, c - 1 + v->m_ctor, &ok);
    u32 ct = ok ? v8_type_of(s, c) : ~0u;
    if (v->type_cat[type] == C_JS && ct != ~0u && v->t_first_fn >= 0 && ct >= (u32)v->t_first_fn &&
        ct <= (u32)v->t_last_fn)
        name = v8_function_name(s, c);
    if (!name.size)
        name = v->type_name[type].size ? v->type_name[type] : Str8F(s->arena, "type %u", type);
    name = Str8Copy(v->walk_arena, name);
    if (slot && v->name_count < v->name_cap) {
        v->names[v->name_count] = name;
        *slot = ++v->name_count;
    }
    return name;
}

/* a value (a tagged word) as said: 42, "text", 0.75, true, Person, Array(3) */
internal String8 v8_value(V8Say *s, u64 w) {
    V8 *v = s->v;
    Arena *a = s->arena;
    b32 ok;
    if (!(w & 1)) {
        i64 n = v8_smi(v, w, &ok);
        return Str8F(a, "%lld", (long long)n);
    }
    if ((w & 3) == 3)
        return Str8Lit("(a weak reference)");
    u32 type = v8_type_of(s, w);
    if (type == ~0u)
        return Str8F(a, "0x%llx", (unsigned long long)w);
    if (type < (u32)v->first_nonstring)
        return Str8F(a, "\"%.*s\"", Str8Expand(v8_string(s, w, 60)));
    if (type == (u32)v->t_heap_number) {
        u64 raw = v8_word(s->p, v, w - 1 + v->hn_value, &ok);
        f64 d;
        MemCopy(&d, &raw, 8);
        return Rt_Real(a, d, 8);
    }
    if (type == (u32)v->t_oddball) {
        i64 kind = v8_smi(v, v8_word(s->p, v, w - 1 + v->odd_kind, &ok), &ok);
        return kind == v->odd_true        ? Str8Lit("true")
               : kind == v->odd_false     ? Str8Lit("false")
               : kind == v->odd_null      ? Str8Lit("null")
               : kind == v->odd_undefined ? Str8Lit("undefined")
                                          : Str8Lit("(oddball)");
    }
    if (type == (u32)v->t_js_array) {
        i64 len = v8_smi(v, v8_word(s->p, v, w - 1 + v->o_elements + 8, &ok), &ok);
        return Str8F(a, "Array(%lld)", (long long)len);
    }
    if (v->t_first_fn >= 0 && type >= (u32)v->t_first_fn && type <= (u32)v->t_last_fn) {
        String8 nm = v8_function_name(s, w);
        return Str8F(a, "function %.*s", Str8Expand(nm.size ? nm : Str8Lit("(anonymous)")));
    }
    return Str8Copy(a, v8_map_name(s, v8_word(s->p, v, w - 1, &ok) - 1)); /* (the names go with the pages) */
}

internal void v8_describe(Proc *p, Chunk const *chunks, u8 *const *bytes, u32 const *got, u32 n, Arena *arena,
                          Described *out) {
    V8 *v = v8_ctx(p);
    if (!v || !v->meta)
        return;
    V8Say s = { p, v, arena };
    for (u32 i = 0; i < n; i++) {
        if (got[i] < 8)
            continue;
        u64 map = GetLE(bytes[i], 8);
        u64 info = v8_map(p, v, map);
        if (!info)
            continue;
        u32 type = (u32)(info >> 16);
        u64 self = chunks[i].addr + 1;
        if (type < (u32)v->first_nonstring) {
            out[i].kind = Str8F(arena, "\"%.*s\"", Str8Expand(v8_string(&s, self, 48)));
            out[i].no_bytes = b_true;
        } else if (type == (u32)v->t_map) {
            out[i].kind = Str8F(arena, "Map: %.*s", Str8Expand(v8_map_name(&s, chunks[i].addr)));
        } else if (type == (u32)v->t_fixed || type == (u32)v->t_fixed_double) {
            b32 ok;
            i64 len = got[i] >= 16 ? v8_smi(v, GetLE(bytes[i] + 8, 8), &ok) : 0;
            out[i].kind = Str8F(arena, "%.*s (%lld)", Str8Expand(v->type_name[type]), (long long)len);
        } else {
            out[i].kind = v8_value(&s, self);
        }
    }
}

/* ---- fields ---- */

internal u32 v8_fields(Proc *p, Chunk const *c, PageView const *page, Arena *arena, ChunkField **out) {
    u64 from = page->from, to = page->to;
    V8 *v = v8_ctx(p);
    if (!v || !v->meta)
        return 0;
    u8 *head = Rt_ReadBytes(p, arena, c->addr, (u32)Min(c->size, 64ull));
    u64 info = head ? v8_map(p, v, GetLE(head, 8)) : 0;
    if (!info)
        return 0;
    V8Say s = { p, v, arena };
    RtFields f = { 0 };
    u32 type = (u32)(info >> 16), words = (u32)(info >> 8) & 0xff;
    u64 map = GetLE(head, 8) - 1;
    String8 name = v8_map_name(&s, map);
#define V8_IN(o, l) Rt_PageHas(page, (u64)(o), (l))
#define V8_W(o)     GetLE(Rt_PageAt(page, (u64)(o)), 8)
    if (V8_IN(0, 8))
        Rt_FieldAdd(&f, arena, 0, 8, Str8F(arena, "map (%.*s's) ->", Str8Expand(name)), 0);
    b32 ok;
    if (type < (u32)v->first_nonstring) {
        if (V8_IN(8, 8)) {
            Rt_FieldAdd(&f, arena, 8, 4, Str8F(arena, "hash 0x%x", (u32)V8_W(8)), 0);
            Rt_FieldAdd(&f, arena, 12, 4, Str8F(arena, "length %u", (u32)(V8_W(8) >> 32)), 0);
        }
        u64 chars = (type & (u32)v->enc_mask) == (u32)v->one_byte_tag ? v->seq1_chars : v->seq2_chars;
        if ((type & (u32)v->rep_mask) == (u32)v->seq_tag && to > chars && from < c->size)
            Rt_FieldAdd(&f, arena, Max(chars, from), (u32)(Min(c->size, to) - Max(chars, from)),
                        Str8F(arena, "text \"%.*s\"", Str8Expand(v8_string(&s, c->addr + 1, 120))), 0);
        else if (V8_IN(16, 16))
            Rt_FieldAdd(&f, arena, 16, 16,
                        Str8F(arena, "its text: \"%.*s\"", Str8Expand(v8_string(&s, c->addr + 1, 80))), 0);
    } else if (type == (u32)v->t_heap_number) {
        if (V8_IN(v->hn_value, 8))
            Rt_FieldAdd(&f, arena, (u64)v->hn_value, 8,
                        Str8F(arena, "value %.*s", Str8Expand(v8_value(&s, c->addr + 1))), 0);
    } else if (type == (u32)v->t_fixed || v->rule[type] == R_TAGGED) {
        i64 len = v8_smi(v, GetLE(head + 8, 8), &ok);
        if (V8_IN(8, 8))
            Rt_FieldAdd(&f, arena, 8, 8, Str8F(arena, "length %lld", (long long)len), 0);
        for (u64 o = Max(16ull, from & ~7ull); o + 8 <= Min(to, c->size) && (i64)((o - 16) / 8) < len; o += 8)
            if (V8_IN(o, 8))
                Rt_FieldAdd(
                    &f, arena, o, 8,
                    Str8F(arena, "[%llu] = %.*s", (unsigned long long)(o - 16) / 8, Str8Expand(v8_value(&s, V8_W(o)))),
                    0);
    } else if (type == (u32)v->t_fixed_double) {
        for (u64 o = Max(16ull, from & ~7ull); o + 8 <= Min(to, c->size); o += 8)
            if (V8_IN(o, 8)) {
                u64 raw = V8_W(o);
                f64 d;
                MemCopy(&d, &raw, 8);
                Rt_FieldAdd(
                    &f, arena, o, 8,
                    Str8F(arena, "[%llu] = %.*s", (unsigned long long)(o - 16) / 8, Str8Expand(Rt_Real(arena, d, 8))),
                    0);
            }
    } else if (v->type_cat[type] == C_JS) {
        /* an object: its properties, its elements, then its fields in it, named by its map's descriptors */
        if (V8_IN(8, 8))
            Rt_FieldAdd(&f, arena, 8, 8, (V8_W(8) & 1) ? Str8Lit("properties (out of the object) ->") : Str8Lit("hash"),
                        0);
        if (words >= 3 && V8_IN(16, 8))
            Rt_FieldAdd(&f, arena, 16, 8, Str8Lit("elements ->"), 0);
        if (type == (u32)v->t_js_array && V8_IN(24, 8))
            Rt_FieldAdd(&f, arena, 24, 8, Str8F(arena, "length %.*s", Str8Expand(v8_value(&s, V8_W(24)))), 0);
        u8 *mb = Rt_ReadBytes(p, arena, map, 64);
        u32 inobj_start = mb ? mb[v->m_inobj_start] : 0;
        u32 bf3 = mb ? (u32)GetLE(mb + v->m_bf3, 4) : 0;
        b32 dict = v->bf3_dict_shift >= 0 && (bf3 >> v->bf3_dict_shift) & 1;
        u32 own = v->bf3_own_mask ? (bf3 & (u32)v->bf3_own_mask) >> v->bf3_own_shift : 0;
        u64 descs = mb && !dict ? GetLE(mb + v->m_descs, 8) : 0;
        for (u32 d = 0; d < own && (descs & 3) == 1 && d < 1024; d++) {
            u64 e = descs - 1 + (u64)v->d_header + (u64)d * (u64)v->d_size * 8;
            u64 key = v8_word(p, v, e + (u64)v->d_key * 8, &ok);
            i64 details = v8_smi(v, v8_word(p, v, e + (u64)v->d_details * 8, &ok), &ok);
            if (!ok || ((details >> v->p_loc_shift) & (v->p_loc_mask >> v->p_loc_shift)) != v->p_loc_field)
                continue; /* a constant (a method), not a field */
            i64 index = (details & v->p_index_mask) >> v->p_index_shift;
            u64 o = ((u64)inobj_start + (u64)index) * 8;
            if ((u64)index >= (u64)(words - inobj_start) || !V8_IN(o, 8))
                continue; /* out of the object: in its properties */
            Rt_FieldAdd(&f, arena, o, 8,
                        Str8F(arena, "%.*s.%.*s = %.*s", Str8Expand(name), Str8Expand(v8_string(&s, key, 40)),
                              Str8Expand(v8_value(&s, V8_W(o)))),
                        0);
        }
    } else if (type == (u32)v->t_map) {
        if (V8_IN(8, 8))
            Rt_FieldAdd(&f, arena, 8, 8,
                        Str8F(arena, "%u words; instance type %u (%.*s)", head[v->m_words],
                              (u32)GetLE(head + v->m_type, 2),
                              Str8Expand(v->type_name[GetLE(head + v->m_type, 2) & (V8_TYPES - 1)])),
                        0);
        if (V8_IN(v->m_ctor, 8))
            Rt_FieldAdd(&f, arena, (u64)v->m_ctor, 8,
                        Str8F(arena, "constructor (or back pointer): %.*s", Str8Expand(v8_value(&s, V8_W(v->m_ctor)))),
                        0);
        if (V8_IN(v->m_descs, 8))
            Rt_FieldAdd(&f, arena, (u64)v->m_descs, 8, Str8Lit("descriptors (its properties: names, where) ->"), 0);
    }
#undef V8_IN
#undef V8_W
    *out = f.items;
    return f.count;
}

/* ---- the heap by type ---- */

/*
 * All pages are read as the walk reads them, and taken for one moment if no page changed hands meanwhile: each collection makes
 * the young pages that were filled the empty ones, and says so in their heads.
 *
 * What a thing is. An object of a class: the function that made it, by its map; that one's script says the file, and the file
 * whose it is (`node:...` Node's own, node_modules/tills/... the package `tills`, else the program's). A plain object, `{...}`,
 * has no name: it is called by its fields, `{what, n}`. Whose such a one is, nothing in it says: it goes by who is nearer to it,
 * functions and objects of the program's or of others.
 *
 * What an object keeps apart (fields that came later, an array's items, a Map's table) is counted with it. All that V8 has for
 * itself (maps, code, what it learnt of functions) is the runtime's.
 *
 * What is young is in use if something old or a stack leads to it; what is old is, but for crowds that nobody holds (v8_use).
 */

typedef struct V8Census {
    Arena *arena;
    HeapType *types;
    u32 count, cap, shapes;
    RtCache by_key;
    RtCache not_own;      /* the same for what isn't the program's own, once by_key is full */
    RtCache shape;        /* the plain objects' shapes that have a type of their own; and some that found no room */
    RtCache many;         /* functions that have a type of their own */
    RtCache lost;         /* what led to nothing in a reading (v8_lost_one) */
    u8 *undecided;        /* by type: whose it is goes by who is nearer */
    String8 cwd, package; /* what was started, if it is in node_modules itself: a tool is its own program */
} V8Census;

/* one reading: its objects by address */
typedef struct {
    Proc *p;
    V8 *v;
    V8Census *c;
    Arena *arena; /* let go with it */
    V8Say say;
    V8Object const *objects;
    u32 count;
    /* Which object begins at an address: of each page a bit for each 8 bytes, and for each 64 of these how many objects are before
     * them. (A number for each 8 bytes took half as much as the heap) */
    u64 **starts;
    u32 **before;
    u32 *type; /* of each object, V8_NONE: none (a map that isn't read) */
    u32 *of;   /* the object it is kept by, and counted with; itself */
    u8 *used;
    u8 *closed; /* it leads to nearly everything, or holds what it leads to weakly: not gone through */
    u32 *queue;
} V8Heap;

#define V8_NONE 0xffffffffu

/* the object a tagged word points to; V8_NONE: none, or weakly */
internal u32 v8_object_of(V8Heap const *h, u64 word) {
    if ((word & 7) != 1)
        return V8_NONE;
    u32 page = v8_page_of(h->v, word - 1);
    if (page == V8_NONE)
        return V8_NONE;
    u64 at = (word - 1 - h->v->page_lo[page]) / 8, bits = h->starts[page][at / 64], bit = 1ull << at % 64;
    return bits & bit ? h->before[page][at / 64] + (u32)__builtin_popcountll(bits & (bit - 1)) : V8_NONE;
}

internal u8 const *v8_bytes(V8Heap const *h, u32 object) {
    u64 addr = h->objects[object].addr;
    u32 page = v8_page_of(h->v, addr);
    return h->v->page_bytes[page] + (addr - h->v->page_lo[page]);
}

/* (off is -1 for a field that this Node doesn't say the place of) */
internal u64 v8_own_word(V8Heap const *h, u32 object, u64 off) {
    u64 size = h->objects[object].size;
    return size >= 8 && off <= size - 8 ? GetLE(v8_bytes(h, object) + off, 8) : 0;
}

internal u32 v8_instance_type(V8Heap const *h, u32 object) {
    return object == V8_NONE ? ~0u : h->objects[object].kind;
}

internal b32 v8_is_function(V8 const *v, u32 type) {
    return v->t_first_fn >= 0 && type >= (u32)v->t_first_fn && type <= (u32)v->t_last_fn;
}

internal b32 v8_is_context(V8 const *v, u32 type) {
    return v->t_first_context >= 0 && type >= (u32)v->t_first_context && type <= (u32)v->t_last_context;
}

internal b32 v8_has(V8 const *v, u32 type, u8 what) {
    return type < V8_TYPES && (v->type_has[type] & what) != 0;
}

internal b32 v8_kind_is(V8 const *v, u32 type, char const *name) {
    return type < V8_TYPES && Str8Match(v->type_name[type], Str8C(name));
}

internal u32 v8_census_add(V8Census *c, HeapType type, b32 undecided) {
    b32 found;
    u64 *slot = Rt_CacheSlot(&c->by_key, Str8Hash(type.key) | 1, &found);
    /* (what isn't the program's own has room left when its classes have taken all: which is met first is chance) */
    if (!slot && type.whose != Whose_Own)
        slot = Rt_CacheSlot(&c->not_own, Str8Hash(type.key) | 1, &found);
    if (found && *slot)
        return (u32)*slot - 1;
    if (!slot)
        return 0; /* more types than are kept: the first has them (`others`) */
    if (c->count == c->cap) {
        u32 cap = c->cap * 2;
        HeapType *more = PushArrayNoZero(c->arena, HeapType, cap);
        u8 *which = PushArray(c->arena, u8, cap);
        MemCopy(more, c->types, c->count * sizeof(HeapType));
        MemCopy(which, c->undecided, c->count);
        c->types = more;
        c->undecided = which;
        c->cap = cap;
    }
    type.key = Str8Copy(c->arena, type.key);
    type.module = Str8Copy(c->arena, type.module);
    type.name = Str8Copy(c->arena, type.name);
    c->undecided[c->count] = (u8)undecided;
    c->types[c->count++] = type;
    *slot = c->count;
    return c->count - 1;
}

#define V8_PATTERNS   Str8Lit("patterns of literals")
#define V8_PROTOTYPES Str8Lit("prototypes of classes")

/* (V8's own `Map` is another thing than JavaScript's) */
internal u32 v8_census_named(V8Heap *h, u8 whose, u8 kind, String8 name) {
    b32 inner = whose == Whose_Runtime;
    return v8_census_add(h->c,
                         (HeapType){ .key = inner ? Str8Cat2(h->arena, Str8Lit("v8:"), name) : name,
                                     .module = inner ? Str8Lit("V8") : Str8(0, 0),
                                     .name = name,
                                     .whose = whose,
                                     .kind = kind },
                         b_false);
}

/* the file a function was read from, as its script calls it; empty: it is built in */
internal String8 v8_file_of(V8Heap *h, u64 function) {
    V8 *v = h->v;
    b32 ok;
    u64 sfi = v8_word(h->p, v, function - 1 + v->f_shared, &ok);
    u64 script = ok && (sfi & 3) == 1 && v->sfi_script >= 0 ? v8_word(h->p, v, sfi - 1 + v->sfi_script, &ok) : 0;
    if (!script || v8_type_of(&h->say, script) != (u32)v->t_script)
        return Str8(0, 0);
    u64 name = v8_word(h->p, v, script - 1 + v->script_name, &ok);
    return ok && v8_type_of(&h->say, name) < (u32)v->first_nonstring ? v8_string(&h->say, name, 400) : Str8Lit("?");
}

/* whose is what is in this file; module: as the map calls the file */
internal u8 v8_whose(V8Census const *c, String8 file, String8 *module) {
    *module = Str8(0, 0);
    if (!file.size || Str8Match(file, Str8Lit("?")) || Str8HasPrefix(file, Str8Lit("node:")))
        return Whose_Library;
    if (Str8HasPrefix(file, Str8Lit("file://")))
        file = Str8Skip(file, 7);
    String8 const in = Str8Lit("/node_modules/");
    b32 package = b_false;
    for (usize at; (at = Str8FindSubstr(file, in)) != STR8_NOT_FOUND; package = b_true)
        file = Str8Skip(file, at + in.size);
    if (package) { /* `tills/index.js`, `@shop/tills/index.js` */
        usize end = Str8FindByte(file, '/');
        if (end != STR8_NOT_FOUND && file.str[0] == '@') {
            usize more = Str8FindByte(Str8Skip(file, end + 1), '/');
            end = more == STR8_NOT_FOUND ? file.size : end + 1 + more;
        }
        *module = end == STR8_NOT_FOUND ? file : Str8Prefix(file, end);
        if (!c->package.size || !Str8Match(*module, c->package))
            return Whose_Library;
        *module = file;
        return Whose_Own;
    }
    if (c->cwd.size > 1 && Str8HasPrefix(file, c->cwd) && file.size > c->cwd.size && file.str[c->cwd.size] == '/')
        file = Str8Skip(file, c->cwd.size + 1);
    *module = file;
    return Whose_Own;
}

/* the names of a map's own fields, `what, n`; dict: its objects are tables, and each says its own */
internal String8 v8_shape(V8Heap *h, u64 map, b32 *dict) {
    V8 *v = h->v;
    Arena *a = h->arena;
    u8 const *mb = v8_at(v, map, 64);
    u32 bf3 = mb ? (u32)GetLE(mb + v->m_bf3, 4) : 0;
    *dict = !mb || (v->bf3_dict_shift >= 0 && (bf3 >> v->bf3_dict_shift & 1));
    u32 own = !*dict && v->bf3_own_mask ? (bf3 & (u32)v->bf3_own_mask) >> v->bf3_own_shift : 0;
    u64 descs = *dict ? 0 : GetLE(mb + v->m_descs, 8);
    Out o = OutMake();
    for (u32 d = 0; d < own && (descs & 3) == 1; d++) {
        b32 ok;
        u64 key = v8_word(h->p, v, descs - 1 + (u64)v->d_header + ((u64)d * (u64)v->d_size + (u64)v->d_key) * 8, &ok);
        String8 name =
            v8_type_of(&h->say, key) == (u32)v->t_symbol ? Str8Lit("[a symbol]") : v8_string(&h->say, key, 60);
        name = name.size ? name : Str8Lit("\"\"");
        OutF(&o, "%s%.*s", d ? ", " : "", Str8Expand(name));
        if (OutString(&o).size > 200) {
            OutStr(&o, Str8Lit(", ..."));
            break;
        }
    }
    String8 shape = Str8Copy(a, OutString(&o));
    OutRelease(&o);
    return shape;
}

/* an object's own property by its name, where it is a constant or in the object itself; 0: not found */
internal u64 v8_property(V8Heap *h, u64 object, String8 name) {
    V8 *v = h->v;
    b32 ok;
    u64 map = v8_word(h->p, v, object - 1, &ok);
    u8 const *mb = ok && (map & 3) == 1 ? v8_at(v, map - 1, 64) : 0;
    if (!mb)
        return 0;
    u32 bf3 = (u32)GetLE(mb + v->m_bf3, 4), start = mb[v->m_inobj_start], words = mb[v->m_words];
    if (v->bf3_dict_shift >= 0 && (bf3 >> v->bf3_dict_shift & 1)) {
        /* (a table of names: behind each its value) */
        u32 table = v8_object_of(h, v8_word(h->p, v, object - 1 + v->o_props, &ok));
        for (u64 off = 16; table != V8_NONE && off + 16 <= h->objects[table].size; off += 8) {
            u64 key = v8_own_word(h, table, off);
            if (v8_type_of(&h->say, key) < (u32)v->first_nonstring && Str8Match(v8_string(&h->say, key, 40), name))
                return v8_own_word(h, table, off + 8);
        }
        return 0;
    }
    u32 own = v->bf3_own_mask ? (bf3 & (u32)v->bf3_own_mask) >> v->bf3_own_shift : 0;
    u64 descs = GetLE(mb + v->m_descs, 8);
    for (u32 d = 0; d < own && (descs & 3) == 1; d++) {
        u64 e = descs - 1 + (u64)v->d_header + (u64)d * (u64)v->d_size * 8;
        u64 key = v8_word(h->p, v, e + (u64)v->d_key * 8, &ok);
        if (v8_type_of(&h->say, key) >= (u32)v->first_nonstring || !Str8Match(v8_string(&h->say, key, 40), name))
            continue;
        i64 details = v8_smi(v, v8_word(h->p, v, e + (u64)v->d_details * 8, &ok), &ok);
        if (((details >> v->p_loc_shift) & (v->p_loc_mask >> v->p_loc_shift)) != v->p_loc_field)
            return v8_word(h->p, v, e + (u64)v->d_value * 8, &ok);
        u64 index = (u64)(details & v->p_index_mask) >> v->p_index_shift;
        if (index < (u64)(words - start))
            return v8_word(h->p, v, object - 1 + (start + index) * 8, &ok);
        return v8_word(h->p, v, v8_word(h->p, v, object - 1 + v->o_props, &ok) - 1 + 16 + (index - (words - start)) * 8,
                       &ok);
    }
    return 0;
}

/* the function whose objects a map describes; 0: none. Of a class made of another V8 notes the one at the bottom: then the
 * prototype says it, by its `constructor` */
internal u64 v8_maker_of(V8Heap *h, u64 map) {
    V8 *v = h->v;
    b32 ok;
    u64 maker = v8_word(h->p, v, map + v->m_ctor, &ok);
    for (u32 guard = 0; ok && guard < 1000 && v8_type_of(&h->say, maker) == (u32)v->t_map; guard++)
        maker = v8_word(h->p, v, maker - 1 + v->m_ctor, &ok);
    if (ok && v8_kind_is(v, v8_type_of(&h->say, maker), "Tuple2")) /* (a constructor whose prototype is no object) */
        maker = v8_word(h->p, v, maker - 1 + 8, &ok);
    if (!ok || !v8_is_function(v, v8_type_of(&h->say, maker)))
        maker = 0;
    u64 proto = v8_word(h->p, v, map + v->m_proto, &ok), first = 0;
    if (!ok || (proto & 3) != 1 || v->f_initial < 0)
        return maker;
    if (maker) {
        first = v8_word(h->p, v, maker - 1 + v->f_initial, &ok);
        if (v8_type_of(&h->say, first) == (u32)v->t_map && v8_word(h->p, v, first - 1 + v->m_proto, &ok) == proto)
            return maker;
    }
    u32 kind = v8_type_of(&h->say, proto);
    if (kind >= V8_TYPES || v->type_cat[kind] != C_JS)
        return maker;
    u64 said = v8_property(h, proto, Str8Lit("constructor"));
    return said && v8_is_function(v, v8_type_of(&h->say, said)) ? said : maker;
}

/* the type of the objects of a map */
internal u32 v8_type_by_map(V8Heap *h, u64 map) {
    enum {
        SHAPES = 3000
    };
    V8 *v = h->v;
    V8Census *c = h->c;
    Arena *a = h->arena;
    u32 type = (u32)(v8_map(h->p, v, map + 1) >> 16);
    if (type < (u32)v->first_nonstring)
        return v8_census_named(h, Whose_Library, Type_Value, Str8Lit("string"));
    if (type == (u32)v->t_heap_number)
        return v8_census_named(h, Whose_Library, Type_Value, Str8Lit("number"));
    if (type == (u32)v->t_symbol)
        return v8_census_named(h, Whose_Library, Type_Value, Str8Lit("symbol"));
    if (v->t_symbol && type == (u32)v->t_symbol + 1 && !v->type_name[type].size) /* (between a symbol and a number) */
        return v8_census_named(h, Whose_Library, Type_Value, Str8Lit("bigint"));
    if (v8_is_context(v, type))
        return v8_census_named(h, Whose_Runtime, Type_Other, Str8Lit("variables of closures"));
    if (type >= V8_TYPES || v->type_cat[type] != C_JS)
        return v8_census_named(h, Whose_Runtime, Type_Other,
                               type < V8_TYPES && v->type_name[type].size ? v->type_name[type]
                                                                          : Str8F(a, "V8's kind %u", type));
    u64 maker = v8_maker_of(h, map);
    b32 made = maker != 0;
    String8 name = made ? v8_function_name(&h->say, maker) : Str8(0, 0);
    String8 file = made ? v8_file_of(h, maker) : Str8(0, 0), module;
    u8 whose = v8_whose(c, file, &module);
    if (!file.size && (!made || Str8Match(name, Str8Lit("Object")))) {
        b32 dict;
        String8 shape = v8_shape(h, map, &dict);
        String8 shown = Str8F(a, "{%.*s}", Str8Expand(shape));
        b32 found;
        /* (not in by_key: a program may have any number of shapes, and the classes have to find room there) */
        u64 *known =
            dict || !v8_kind_is(v, type, "JSObject") ? 0 : Rt_CacheSlot(&c->shape, Str8Hash(shown) | 1, &found);
        b32 met = known && found && *known; /* (in this look or one before: it is none more) */
        if (!known || (!met && c->shapes >= SHAPES))
            return v8_census_named(h, Whose_Library, Type_Value,
                                   v8_kind_is(v, type, "JSObject") ? Str8Lit("Object") : v->type_name[type]);
        c->shapes += !met;
        *known = 1;
        return v8_census_add(c, (HeapType){ .key = shown, .name = shown, .whose = Whose_Library, .kind = Type_Value },
                             b_true);
    }
    if (!name.size)
        name = made ? Str8Lit("(a class without a name)") : v->type_name[type];
    String8 key = module.size ? Str8F(a, "%.*s:%.*s", Str8Expand(module), Str8Expand(name)) : name;
    b32 array = type == (u32)v->t_js_array;
    return v8_census_add(
        c,
        (HeapType){
            .key = key, .module = module, .name = name, .whose = whose, .kind = array ? Type_Array : Type_Value },
        b_false);
}

/* a function's own type: of the program's each by its name, of others all that a package has */
internal u32 v8_type_of_function(V8Heap *h, u32 object, u32 many) {
    enum {
        MANY = 10 /* of one function: what a function makes each time it runs. Those there is one of are a file's */
    };
    V8 *v = h->v;
    u64 sfi = v8_own_word(h, object, (u64)v->f_shared);
    b32 found, ok;
    u64 *slot = Rt_CacheSlot(&v->functions, sfi, &found);
    if (found && slot && *slot)
        return (u32)*slot - 1;
    /* by its script first: of others' nothing more is asked */
    u64 script = (sfi & 3) == 1 && v->sfi_script >= 0 ? v8_word(h->p, v, sfi - 1 + v->sfi_script, &ok) : 0;
    u64 *by_script = script ? Rt_CacheSlot(&v->scripts, script + 2, &found) : 0;
    u32 type;
    if (by_script && found && *by_script > 1) {
        type = (u32)*by_script - 2;
    } else {
        u64 self = h->objects[object].addr + 1;
        String8 module, name = Str8Lit("functions");
        u8 whose = v8_whose(h->c, v8_file_of(h, self), &module);
        if (whose == Whose_Own) {
            String8 its = v8_function_name(&h->say, self);
            its = its.size ? its : Str8Lit("functions without a name");
            String8 own = Str8F(h->arena, "%.*s:%.*s()", Str8Expand(module), Str8Expand(its));
            u64 *had = Rt_CacheSlot(&h->c->many, Str8Hash(own) | 1, &found); /* (once it had one it keeps it) */
            if (had && many >= MANY)
                *had = 1;
            name = many >= MANY || (had && *had) ? its : name;
        }
        String8 key = Str8F(h->arena, "%.*s:%.*s()", Str8Expand(module), Str8Expand(name));
        type = v8_census_add(
            h->c, (HeapType){ .key = key, .module = module, .name = name, .whose = whose, .kind = Type_Function },
            b_false);
        if (by_script)
            *by_script = whose == Whose_Own ? 1 : type + 2;
    }
    if (slot)
        *slot = type + 1;
    return type;
}

/* what an object keeps apart, is counted with it: once, and not what all empty ones share */
internal void v8_keep(V8Heap *h, u32 owner, u64 word) {
    u32 part = v8_object_of(h, word);
    if (part == V8_NONE || part == owner || h->of[part] != part || h->objects[part].cls == 32)
        return;
    u32 type = v8_instance_type(h, part);
    if (type < (u32)h->v->first_nonstring || (type < V8_TYPES && h->v->type_cat[type] == C_JS))
        return;
    h->of[part] = owner;
}

/* the package of the script it was started with; empty: it is in none */
internal String8 v8_started_in(Proc *p, Arena *arena, V8Census *c) {
    char path[64], real[4096];
    snprintf(path, sizeof(path), "/proc/%d/cmdline", (int)Proc_Pid(p));
    FILE *f = fopen(path, "rb");
    u8 *b = PushArray(arena, u8, KB(64));
    usize n = f ? fread(b, 1, KB(64) - 1, f) : 0;
    if (f)
        fclose(f);
    String8 all = Str8(b, n);
    for (u32 i = 0; all.size; i++) {
        String8 arg = Str8Eat(&all, 0);
        if (!i || !arg.size || arg.str[0] == '-')
            continue;
        String8 file = arg.str[0] == '/' ? arg : Str8F(arena, "%.*s/%.*s", Str8Expand(c->cwd), Str8Expand(arg));
        if (!realpath((char *)Str8CStr(arena, file), real))
            continue; /* (the value of a switch before it) */
        String8 module;
        return Str8FindSubstr(Str8C(real), Str8Lit("/node_modules/")) != STR8_NOT_FOUND &&
                       v8_whose(c, Str8C(real), &module) == Whose_Library
                   ? Str8Copy(c->arena, module)
                   : Str8(0, 0);
    }
    return Str8(0, 0);
}

/* the heap as it is at one moment, held; false: not now */
internal b32 v8_heap_read(Proc *p, V8 *v, Arena *arena, u64 until, V8Heap *h) {
    MemZero(h, sizeof(*h));
    h->p = p, h->v = v, h->arena = arena;
    h->say = (V8Say){ p, v, arena };
    v->at_once = b_true;
    for (u32 i = 0; i < 12; i++) {
        h->objects = v8_read(p, v, Proc_Maps(p, arena), arena, &h->count, 0);
        if (!v->torn || (i && OS_NowMs() >= until))
            break;
    }
    v->at_once = b_false;
    if (v->torn || !h->objects || !h->count)
        return b_false;
    u64 heads = Str8Hash(Str8((u8 *)v->page_flags, v->page_count * 8)) ^
                Str8Hash(Str8((u8 *)v->page_lo, v->page_count * 8)) * 3;
    if (heads != v->seen_heads)
        v->when++;
    v->seen_heads = heads;
    if (!v->census) {
        Arena *a = Rt_KeptArena(p);
        V8Census *c = v->census = PushStruct(a, V8Census);
        c->arena = ArenaAlloc(GB(1));
        c->cap = 1024;
        c->types = PushArrayNoZero(c->arena, HeapType, c->cap);
        c->undecided = PushArray(c->arena, u8, c->cap);
        c->by_key = Rt_CacheMake(c->arena, 1 << 16);
        c->not_own = Rt_CacheMake(c->arena, 1 << 14);
        c->shape = Rt_CacheMake(c->arena, 1 << 13);
        c->many = Rt_CacheMake(c->arena, 1 << 16);
        c->lost = Rt_CacheMake(c->arena, 1 << 16);
        String8 others = Str8Lit("others, of too many types to tell apart");
        v8_census_add(c, (HeapType){ .key = others, .name = others, .whose = Whose_Library, .kind = Type_Value },
                      b_false);
        char path[64], cwd[4096];
        snprintf(path, sizeof(path), "/proc/%d/cwd", (int)Proc_Pid(p));
        ssize_t n = readlink(path, cwd, sizeof(cwd));
        c->cwd = n > 0 ? Str8Copy(c->arena, Str8((u8 *)cwd, (usize)n)) : Str8(0, 0);
        c->package = v8_started_in(p, arena, c);
    }
    h->c = v->census;
    if (h->c->count == 1) { /* (asked for when all others are there: they have their place however many those are) */
        v8_census_named(h, Whose_Runtime, Type_Other, V8_PATTERNS);
        v8_census_named(h, Whose_Runtime, Type_Other, V8_PROTOTYPES);
    }
    h->starts = PushArray(arena, u64 *, v->page_count + 1);
    h->before = PushArray(arena, u32 *, v->page_count + 1);
    for (u32 k = 0, i = 0; k < v->page_count; k++) {
        u64 words = (v->page_hi[k] - v->page_lo[k]) / 512 + 1;
        h->starts[k] = PushArray(arena, u64, words);
        h->before[k] = PushArrayNoZero(arena, u32, words);
        for (u64 w = 0, end = v->page_lo[k] + 512; w < words; w++, end += 512)
            for (h->before[k][w] = i; i < h->count && h->objects[i].addr < Min(end, v->page_hi[k]); i++)
                h->starts[k][w] |= 1ull << (h->objects[i].addr - v->page_lo[k]) / 8 % 64;
    }
    h->type = PushArrayNoZero(arena, u32, h->count + 1);
    h->of = PushArrayNoZero(arena, u32, h->count + 1);
    h->used = PushArray(arena, u8, h->count + 1);
    h->closed = PushArray(arena, u8, h->count + 1);
    h->queue = PushArrayNoZero(arena, u32, h->count + 1);
    for (u32 i = 0; i < h->count; i++)
        h->of[i] = i;
    return b_true;
}

/* each object's type; what is kept by which; a class's prototype is no object of it */
internal void v8_types_say(V8Heap *h) {
    V8 *v = h->v;
    RtCache by_map = Rt_CacheMake(h->arena, 1 << 17), by_code = Rt_CacheMake(h->arena, 1 << 17);
    for (u32 i = 0; i < h->count; i++)
        if (v8_is_function(v, h->objects[i].kind)) {
            b32 found;
            u64 *many = Rt_CacheSlot(&by_code, v8_own_word(h, i, (u64)v->f_shared), &found);
            if (many)
                *many = found ? *many + 1 : 1;
        }
    for (u32 i = 0; i < h->count; i++) {
        u64 map = v8_own_word(h, i, 0);
        u32 kind = (u32)(v8_map(h->p, v, map) >> 16);
        if (v8_is_function(v, kind)) {
            u64 *many = Rt_CacheSlot(&by_code, v8_own_word(h, i, (u64)v->f_shared), &(b32){ 0 });
            h->type[i] = v8_type_of_function(h, i, many ? (u32)*many : 0);
        } else {
            b32 found;
            u64 *slot = Rt_CacheSlot(&by_map, map, &found);
            h->type[i] = found && slot ? (u32)*slot : v8_type_by_map(h, map - 1);
            if (slot)
                *slot = h->type[i];
        }
        if (kind >= V8_TYPES)
            continue;
        b32 weak = v8_has(v, kind, K_WEAK_TABLE);
        h->closed[i] =
            v8_has(v, kind, K_CLOSED) ||
            (v8_is_context(v, kind) && h->objects[i].size > 1000); /* (a native one, with all that is built in) */
        if (v->type_cat[kind] != C_JS)
            continue;
        v8_keep(h, i, v8_own_word(h, i, (u64)v->o_props));
        if (v8_is_function(v, kind))
            continue;
        v8_keep(h, i, v8_own_word(h, i, (u64)v->o_elements));
        if (weak || v8_has(v, kind, K_TABLE)) {
            u64 table = v8_own_word(h, i, (u64)v->o_elements + 8);
            v8_keep(h, i, table);
            if (weak && v8_object_of(h, table) != V8_NONE)
                h->closed[v8_object_of(h, table)] = b_true;
        }
    }
    /* (what V8 copies for each time a literal is come by is no object of the program's) */
    u32 patterns = v8_census_named(h, Whose_Runtime, Type_Other, V8_PATTERNS);
    for (u32 i = 0; i < h->count; i++) {
        if (!v8_has(v, v8_instance_type(h, i), K_SITE))
            continue;
        u32 to = v8_object_of(h, v8_own_word(h, i, 8)), kind = v8_instance_type(h, to);
        HeapType const *is = to == V8_NONE ? 0 : &h->c->types[h->type[to]];
        /* (what is dead in the old space still points to where others are now: a pattern is no object of a class) */
        if (kind < V8_TYPES && v->type_cat[kind] == C_JS &&
            !(is->whose == Whose_Own && !h->c->undecided[h->type[to]] && is->module.size))
            h->type[to] = patterns;
    }
    u32 prototypes = v8_census_named(h, Whose_Runtime, Type_Other, V8_PROTOTYPES);
    for (u32 i = 0; i < h->count && v->f_initial >= 0; i++) {
        if (!v8_is_function(v, v8_instance_type(h, i)))
            continue;
        u32 to = v8_object_of(h, v8_own_word(h, i, (u64)v->f_initial));
        if (to != V8_NONE && v8_instance_type(h, to) == (u32)v->t_map)
            to = v8_object_of(h, v8_own_word(h, to, (u64)v->m_proto));
        u32 kind = v8_instance_type(h, to);
        if (kind >= V8_TYPES || v->type_cat[kind] != C_JS || v8_is_function(v, kind))
            continue;
        if (h->c->types[h->type[to]].whose == Whose_Own &&
            v8_property(h, h->objects[to].addr + 1, Str8Lit("constructor")) != h->objects[i].addr + 1)
            continue; /* (a dead function's: another object is there now) */
        h->type[to] = prototypes;
    }
}

/* an object's references, one after another; those of numbers and letters are none */
typedef struct {
    u8 const *b;
    u64 at, end;
} V8Refs;

internal V8Refs v8_refs(V8Heap const *h, u32 object) {
    V8 const *v = h->v;
    V8Object const *c = &h->objects[object];
    u32 kind = v8_instance_type(h, object);
    b32 raw = (kind < (u32)v->first_nonstring &&
               ((kind & (u32)v->rep_mask) == (u32)v->seq_tag || (kind & (u32)v->rep_mask) == (u32)v->ext_tag)) ||
              v8_has(v, kind, K_RAW) || kind == (u32)v->t_symbol + 1;
    return (V8Refs){ v8_bytes(h, object), 8, raw ? 0 : c->size };
}

internal b32 v8_next(V8Heap const *h, V8Refs *r, u32 *to) {
    while (r->b && r->at + 8 <= r->end) {
        *to = v8_object_of(h, GetLE(r->b + r->at, 8));
        r->at += 8;
        if (*to != V8_NONE)
            return b_true;
    }
    return b_false;
}

internal b32 v8_young(V8Object const *c) {
    return v8_young_space(c->cls);
}

/* what those in the queue from head on lead to is marked, too; tail: how many are in it */
internal u32 v8_reach(V8Heap *h, u8 *marked, u32 head, u32 tail) {
    while (head < tail) {
        V8Refs refs = v8_refs(h, h->queue[head++]);
        for (u32 to; v8_next(h, &refs, &to);)
            if (!marked[to]) {
                marked[to] = 1;
                h->queue[tail++] = to;
            }
    }
    return tail;
}

/* May it be garbage, if nothing leads to it? The program's things, not V8's nor what native code holds as a rule. kept: the kinds
 * of what objects keep apart, tables and lists of items: one that is no object's any more is what it had before it grew */
internal b32 v8_may_be_dead(V8Heap const *h, u8 const *kept, u32 object) {
    static char const *const kinds[] = { "JSObject", "JSArray", "JSMap", "JSSet", "JSDate", "HeapNumber" };
    V8 const *v = h->v;
    u32 kind = v8_instance_type(h, h->of[object]);
    if (kind >= V8_TYPES || h->closed[h->of[object]])
        return b_false;
    if (kept[kind])
        return b_true;
    if (kind < (u32)v->first_nonstring)
        return !Str8Match(v->type_name[kind], Str8Lit("InternalizedString"));
    for (u32 k = 0; k < ArrayCount(kinds); k++)
        if (v8_kind_is(v, kind, kinds[k]))
            return b_true;
    return b_false;
}

/* what led to nothing is remembered: is this one met for the first time? Full, it goes on in one of twice the room, and at the
 * most (a program that ran for days) from the beginning */
internal b32 v8_lost_new(V8Census *c, u64 key) {
    enum {
        MOST = 1 << 20
    };
    b32 found;
    u64 *met = Rt_CacheSlot(&c->lost, key, &found);
    if (!met) {
        RtCache old = c->lost;
        if (old.cap < MOST) {
            c->lost = Rt_CacheMake(c->arena, old.cap * 2);
            for (u32 i = 0; i < old.cap; i++)
                if (old.keys[i])
                    Rt_CacheSlot(&c->lost, old.keys[i], &found);
        } else {
            MemZero(c->lost.keys, (usize)old.cap * sizeof(u64));
            c->lost.count = 0;
        }
        Rt_CacheSlot(&c->lost, key, &found);
    }
    return !found;
}

/* Has something in use lost its own table, or its list of items? Then the program changed it while it was read, and all that is
 * held by it would look dead. What is so in one reading as in one before isn't being changed: it is dead itself, and others are
 * in its table's place; or it is what all empty ones share, in a page that isn't read */
internal b32 v8_lost_one(V8Heap *h) {
    V8 *v = h->v;
    b32 lost = b_false;
    for (u32 i = 0; i < h->count; i++) {
        u32 kind = h->objects[i].kind;
        if (!h->used[i] || kind >= V8_TYPES || v->type_cat[kind] != C_JS || v8_is_function(v, kind) || h->closed[i])
            continue;
        u64 its[3] = { v8_own_word(h, i, (u64)v->o_props), v8_own_word(h, i, (u64)v->o_elements),
                       v8_has(v, kind, K_TABLE) ? v8_own_word(h, i, (u64)v->o_elements + 8) : 0 };
        for (u32 k = 0; k < ArrayCount(its); k++) {
            if ((its[k] & 7) != 1 || v8_object_of(h, its[k]) != V8_NONE)
                continue;
            b32 in_page = v8_page_of(v, its[k] - 1) != V8_NONE;
            lost |= v8_lost_new(h->c, in_page ? its[k] ^ h->objects[i].addr << 20 : its[k]);
        }
    }
    return lost;
}

/* What is in use, as far as can be told. What is young is, if something old or a stack leads to it. Of what is old some is dead
 * since the last big collection: a cache's entries that were thrown out. Those nobody holds are taken for it where there is a
 * crowd of them of one type, and what they alone lead to. A few of a type are not: native code holds such, and that isn't
 * seen here; nor is a ring that holds itself. any: all that is old is taken for used if something is lost; else false then */
internal b32 v8_use(V8Heap *h, b32 any) {
    enum {
        CROWD = 20
    };
    u32 tail = 0;
    u8 *kept = PushArray(h->arena, u8, V8_TYPES);
    for (u32 i = 0; i < h->count; i++)
        if (h->of[i] != i && h->objects[i].kind < V8_TYPES && h->v->type_cat[h->objects[i].kind] != C_JS)
            kept[h->objects[i].kind] = 1;
    /* (nor does anybody miss a map's iterator: it holds the table it began with, and that leads to all that came after it. Such a
     * one has no name in Node 24: it is none of the maps and sets, and has a table where they have theirs) */
    u8 *table = PushArray(h->arena, u8, V8_TYPES);
    u64 const slot = (u64)h->v->o_elements + 8;
    for (u32 turn = 0; turn < 2; turn++)
        for (u32 i = 0; i < h->count; i++) {
            u32 kind = h->objects[i].kind;
            b32 has = v8_has(h->v, kind, K_TABLE);
            if (kind >= V8_TYPES || has != !turn || (turn && h->v->type_name[kind].size))
                continue;
            u32 its = v8_object_of(h, v8_own_word(h, i, slot)), of = v8_instance_type(h, its);
            if (of < V8_TYPES && has && h->of[its] == i)
                table[of] = 1;
            else if (of < V8_TYPES && !has && table[of] && !table[kind])
                kept[kind] = 1;
        }
    for (u32 i = 0; i < h->count; i++)
        if (!v8_young(&h->objects[i]) && !v8_may_be_dead(h, kept, i)) {
            h->used[i] = 1;
            h->queue[tail++] = i;
        }
    for (u64 at = 0; h->v->stack && at + 8 <= h->v->stack_bytes; at += 8) {
        u32 to = v8_object_of(h, GetLE(h->v->stack + at, 8));
        if (to != V8_NONE && !h->used[to]) {
            h->used[to] = 1;
            h->queue[tail++] = to;
        }
    }
    v8_reach(h, h->used, 0, tail);
    b32 lost = v8_lost_one(h);
    if (lost && !any)
        return b_false;
    /* the old ones that nothing led to: which are held by none of the others? */
    ArenaTemp aside = ArenaTempBegin(h->arena);
    u8 *held = PushArray(h->arena, u8, h->count + 1), *dead = PushArray(h->arena, u8, h->count + 1);
    u32 *unheld = PushArray(h->arena, u32, h->c->count + 1);
    for (u32 i = 0; i < h->count; i++) {
        if (h->used[i])
            continue;
        /* (a new one may be in use though that wasn't seen, but for a table that is nobody's) */
        if (v8_young(&h->objects[i]) && h->of[i] == i && h->objects[i].kind < V8_TYPES && kept[h->objects[i].kind])
            continue;
        V8Refs refs = v8_refs(h, i);
        for (u32 to; v8_next(h, &refs, &to);)
            held[to] |= to != i;
    }
#define V8_UNHELD(i) (!h->used[i] && !v8_young(&h->objects[i]) && !held[i])
    for (u32 i = 0; i < h->count; i++)
        unheld[h->type[i]] += V8_UNHELD(i);
    tail = 0;
    for (u32 i = 0; i < h->count; i++)
        if (!lost && V8_UNHELD(i) &&
            (unheld[h->type[i]] >= CROWD || (h->objects[i].kind < V8_TYPES && kept[h->objects[i].kind]))) {
            dead[i] = 1;
            h->queue[tail++] = i;
        }
#undef V8_UNHELD
    v8_reach(h, dead, 0, tail);
    tail = 0;
    for (u32 i = 0; i < h->count; i++)
        if (!h->used[i] && !dead[i] && !v8_young(&h->objects[i])) {
            h->used[i] = 1;
            h->queue[tail++] = i;
        }
    v8_reach(h, h->used, 0, tail);
    ArenaTempEnd(aside);
    return b_true;
}

/* From many objects at once, by the shortest way, each to what nobody was at before: whose[object] is then that of the one it
 * was reached from. (0: not reached.) Functions are reached, and not gone through, unless they are where it begins */
internal void v8_spread(V8Heap *h, u32 *whose, u32 tail) {
    for (u32 head = 0; head < tail; head++) {
        u32 object = h->queue[head];
        if (h->closed[object])
            continue;
        V8Refs refs = v8_refs(h, object);
        for (u32 to; v8_next(h, &refs, &to);) {
            if (whose[to] || !h->used[to])
                continue;
            u32 kind = v8_instance_type(h, to);
            if (kind == (u32)h->v->t_map || kind == (u32)h->v->t_sfi || kind == (u32)h->v->t_script)
                continue;
            whose[to] = whose[object];
            if (!v8_is_function(h->v, kind))
                h->queue[tail++] = to;
        }
    }
}

/* is a script one of the program's files? */
internal b32 v8_script_is_own(V8Heap *h, u64 script) {
    V8 *v = h->v;
    b32 found, ok;
    u64 *slot = Rt_CacheSlot(&v->scripts, script, &found);
    if (slot && found)
        return *slot == 1;
    u64 name = v8_word(h->p, v, script - 1 + v->script_name, &ok);
    String8 module,
        file = v8_type_of(&h->say, name) < (u32)v->first_nonstring ? v8_string(&h->say, name, 400) : Str8Lit("?");
    b32 own = v8_whose(h->c, file, &module) == Whose_Own;
    if (slot)
        *slot = own ? 1 : 2;
    return own;
}

/* A literal `{ what: x, n: 1 }` is kept with the function it stands in, as a list of its names: whose that function is, by the
 * shape's own name. *own, *others: sets of them */
internal void v8_literals(V8Heap *h, RtCache *own, RtCache *others) {
    V8 *v = h->v;
    u8 *from = PushArray(h->arena, u8, h->count + 1);
    u32 head = 0, tail = 0;
    for (u32 i = 0; i < h->count; i++) {
        if (v8_instance_type(h, i) != (u32)v->t_sfi || v->sfi_script < 0)
            continue;
        u64 script = v8_own_word(h, i, (u64)v->sfi_script);
        if (v8_type_of(&h->say, script) != (u32)v->t_script)
            continue;
        from[i] = v8_script_is_own(h, script) ? 1 : 2;
        h->queue[tail++] = i;
    }
    while (head < tail) {
        u32 object = h->queue[head++];
        u32 kind = v8_instance_type(h, object);
        if (v8_has(v, kind, K_LITERAL)) {
            Out o = OutMake();
            b32 names = b_false;
            for (u64 off = 16; off + 8 <= h->objects[object].size;) {
                u64 key = v8_own_word(h, object, off);
                b32 text = v8_type_of(&h->say, key) < (u32)v->first_nonstring;
                if (names && !text)
                    break;
                if (text)
                    OutF(&o, "%s%.*s", names ? ", " : "{", Str8Expand(v8_string(&h->say, key, 60)));
                names = names || text;
                off += text ? 16 : 8; /* (each name's value behind it) */
            }
            b32 found;
            u64 *slot = names ? Rt_CacheSlot(from[object] == 1 ? own : others, Str8Hash(OutString(&o)) | 1, &found) : 0;
            if (slot)
                *slot = 1;
            OutRelease(&o);
        }
        V8Refs refs = v8_refs(h, object);
        for (u32 to; v8_next(h, &refs, &to);) {
            u32 k = v8_instance_type(h, to);
            if (from[to] || k >= V8_TYPES)
                continue;
            if (!v8_has(v, k, K_OF_FUNCTION))
                continue;
            from[to] = from[object];
            h->queue[tail++] = to;
        }
    }
}

/* `{a, b, c}`: is it, or how it begins (more came later), one of these? */
internal b32 v8_literal_in(RtCache *set, String8 shape) {
    for (usize n = shape.size; n > 1; n--) {
        if (n < shape.size - 1 && shape.str[n] != ',')
            continue;
        b32 found;
        String8 part = Str8Prefix(shape, n == shape.size ? n - 1 : n);
        u64 *slot = Rt_CacheSlot(set, Str8Hash(part) | 1, &found);
        if (found && slot && *slot)
            return b_true;
    }
    return b_false;
}

/* plain objects: the program's, if they are written in a function of its; or else if more of them are nearer to the program's
 * functions and objects than to others' */
internal void v8_decide(V8Heap *h) {
    enum {
        OWN = 1,
        OTHERS = 2
    };
    V8Census *c = h->c;
    b32 any = b_false; /* (one that there are some of now) */
    for (u32 i = 0; i < h->count && !any; i++)
        any = c->undecided[h->type[i]] && h->used[i];
    if (!any)
        return;
    ArenaTemp aside = ArenaTempBegin(h->arena);
    u32 *near = PushArray(h->arena, u32, h->count + 1), tail = 0;
    for (u32 i = 0; i < h->count; i++) {
        HeapType const *t = &c->types[h->type[i]];
        b32 function = t->kind == Type_Function;
        if (h->used[i] && ((t->whose == Whose_Own && !c->undecided[h->type[i]]) || (function && t->key.size))) {
            near[i] = t->whose == Whose_Own ? OWN : OTHERS;
            h->queue[tail++] = i;
        }
    }
    v8_spread(h, near, tail);
    u32 *own = PushArray(h->arena, u32, c->count + 1), *others = PushArray(h->arena, u32, c->count + 1);
    RtCache in_own = Rt_CacheMake(h->arena, 1 << 16), in_others = Rt_CacheMake(h->arena, 1 << 16);
    v8_literals(h, &in_own, &in_others);
    for (u32 i = 0; i < h->count; i++)
        if (c->undecided[h->type[i]] && h->used[i])
            (near[i] == OWN ? own : others)[h->type[i]]++;
    for (u32 i = 0; i < c->count; i++)
        if (c->undecided[i] && own[i] + others[i]) {
            b32 mine = v8_literal_in(&in_own, c->types[i].key), theirs = v8_literal_in(&in_others, c->types[i].key);
            c->types[i].whose = (mine != theirs ? mine : own[i] >= others[i]) ? Whose_Own : Whose_Library;
            c->undecided[i] = b_false;
        }
    ArenaTempEnd(aside);
}

/* one reading, with what each object is and whether it is in use; false: none can be had now */
internal b32 v8_heap_seen(Proc *p, V8 *v, Arena *arena, V8Heap *h) {
    enum {
        TRIES = 5,
        PATIENCE = 400 /* ms: a program that collects faster than it can be read isn't asked for longer in one look */
    };
    u64 const until = OS_NowMs() + PATIENCE;
    for (u32 i = 1; i <= TRIES; i++) {
        ArenaClear(arena);
        if (!v8_heap_read(p, v, arena, until, h))
            return b_false;
        v8_types_say(h);
        if (v8_use(h, i == TRIES || OS_NowMs() >= until)) {
            v8_decide(h);
            return b_true;
        }
    }
    return b_false;
}

/* ---- single objects ---- */

#define V8_SAID 60 /* letters of a text in a table */

internal usize v8_letter(u8 *to, u32 ch) {
    if (ch < 0x80) {
        to[0] = (u8)ch;
        return 1;
    }
    u32 more = ch < 0x800 ? 1 : ch < 0x10000 ? 2 : 3;
    static u8 const heads[] = { 0, 0xc0, 0xe0, 0xf0 };
    to[0] = (u8)(heads[more] | ch >> (6 * more));
    for (u32 i = 1; i <= more; i++)
        to[i] = (u8)(0x80 | (ch >> (6 * (more - i)) & 63));
    return more + 1;
}

internal u64 v8_length(V8Heap const *h, u32 text) {
    return GetLE(v8_bytes(h, text) + h->v->s_len, 4);
}

/* A text's letters, at most `most`; lines: its line ends as they are. One that was put together is a tree, as deep as it has
 * parts: gone through without calling itself */
internal String8 v8_text_whole(V8Heap *h, u32 text, u64 most, b32 lines, b32 *whole) {
    typedef struct {
        u32 text;
        u64 from, len;
    } Part;
    V8 *v = h->v;
    Arena *a = h->say.arena;
    u64 all = v8_length(h, text), left = Min(all, most);
    *whole = left == all;
    u8 *to = PushArrayNoZero(a, u8, left * 3 + 4);
    usize size = 0;
    u32 cap = 64, n = 0, high = 0;
    Part *todo = PushArrayNoZero(a, Part, cap);
    todo[n++] = (Part){ text, 0, left };
    /* (each has two parts at the most: after more steps than that without a letter, one leads back to itself, as it was written
     * while it was read) */
    for (u64 idle = 0; n && left && idle <= 2ull * h->count + 2; idle++) {
        Part at = todo[--n];
        if (at.text == V8_NONE || !at.len || h->objects[at.text].kind >= (u32)v->first_nonstring)
            continue;
        u32 kind = h->objects[at.text].kind, rep = kind & (u32)v->rep_mask;
        u64 has = v8_length(h, at.text);
        if (at.from >= has)
            continue;
        at.len = Min(at.len, has - at.from);
        if (n + 2 > cap) {
            Part *more = PushArrayNoZero(a, Part, cap * 2);
            MemCopy(more, todo, n * sizeof(Part));
            todo = more;
            cap *= 2;
        }
        if (rep == (u32)v->cons_tag) {
            u32 first = v8_object_of(h, v8_own_word(h, at.text, (u64)v->cons_first)),
                second = v8_object_of(h, v8_own_word(h, at.text, (u64)v->cons_second));
            u64 cut = first == V8_NONE || h->objects[first].kind >= (u32)v->first_nonstring ? 0 : v8_length(h, first);
            if (at.from + at.len > cut)
                todo[n++] = (Part){ second, at.from > cut ? at.from - cut : 0, at.from + at.len - Max(cut, at.from) };
            if (at.from < cut)
                todo[n++] = (Part){ first, at.from, Min(at.len, cut - at.from) };
            continue;
        }
        if (rep == (u32)v->thin_tag) {
            todo[n++] = (Part){ v8_object_of(h, v8_own_word(h, at.text, (u64)v->thin_actual)), at.from, at.len };
            continue;
        }
        if (rep == (u32)v->sliced_tag) {
            b32 ok;
            i64 off = v8_smi(v, v8_own_word(h, at.text, (u64)v->sliced_offset), &ok);
            todo[n++] = (Part){ v8_object_of(h, v8_own_word(h, at.text, (u64)v->sliced_parent)),
                                at.from + (u64)Max(off, 0), at.len };
            continue;
        }
        u32 wide = (kind & (u32)v->enc_mask) == (u32)v->one_byte_tag ? 1 : 2;
        u64 take = Min(at.len, left);
        u8 const *b;
        if (rep == (u32)v->ext_tag) { /* its letters are outside of the heap, and where is behind what has them */
            b = Rt_ReadBytes(h->p, a, v8_own_word(h, at.text, 24) + at.from * wide, (u32)(take * wide));
        } else {
            u64 off = (u64)(wide == 1 ? v->seq1_chars : v->seq2_chars) + at.from * wide;
            b = off + take * wide <= h->objects[at.text].size ? v8_bytes(h, at.text) + off : 0;
        }
        for (u64 i = 0; b && i < take; i++) {
            u32 ch = (u32)GetLE(b + i * wide, wide);
            if (ch >= 0xd800 && ch < 0xdc00) { /* a letter in two halves */
                high = ch;
                continue;
            }
            if (ch >= 0xdc00 && ch < 0xe000) {
                size += v8_letter(to + size, high ? 0x10000 + ((high - 0xd800) << 10) + (ch - 0xdc00) : '.');
                high = 0;
                continue;
            }
            if (!(lines && (ch == '\n' || ch == '\t')) && (ch < 32 || (ch >= 127 && ch < 160)))
                ch = '.';
            size += v8_letter(to + size, ch);
        }
        left -= take;
        idle = 0;
    }
    return Str8(to, size);
}

/* an object's own fields, or a table's entries: how each is called, its value, where in the object */
typedef struct {
    String8 name;
    u64 word;
    u32 off;  /* 0: it isn't in the object itself */
    b32 real; /* the word is a double */
} V8Prop;

typedef struct {
    V8Prop *items;
    u32 count, cap;
} V8Props;

internal void v8_prop(V8Props *l, V8Prop x) {
    if (l->count < l->cap)
        l->items[l->count++] = x;
}

/* what a word points to, V8's instance type; its commonest texts, `true` and the like are in a part that isn't among the pages */
internal u32 v8_kind_at(V8Heap const *h, u64 word) {
    u32 at = v8_object_of(h, word);
    return at != V8_NONE ? h->objects[at].kind : (word & 3) == 1 ? v8_type_of((V8Say *)&h->say, word) : ~0u;
}

internal String8 v8_key_says(V8Heap *h, u64 key) {
    V8 *v = h->v;
    b32 ok, whole;
    if (!(key & 1))
        return Str8F(h->say.arena, "%lld", (long long)v8_smi(v, key, &ok));
    u32 at = v8_object_of(h, key), kind = v8_kind_at(h, key);
    if (kind < (u32)v->first_nonstring && at == V8_NONE)
        return v8_string(&h->say, key, 80);
    if (kind < (u32)v->first_nonstring)
        return v8_text_whole(h, at, 80, b_false, &whole);
    if (kind == (u32)v->t_symbol) {
        u64 name = v8_word(h->p, v, key - 1 + v->symbol_name, &ok);
        String8 says = v8_kind_at(h, name) < (u32)v->first_nonstring ? v8_key_says(h, name) : Str8(0, 0);
        /* (`#points` is a name of the program's own, in one class alone) */
        return says.size && says.str[0] == '#' ? says : Str8F(h->say.arena, "Symbol(%.*s)", Str8Expand(says));
    }
    return Str8(0, 0);
}

/* is a word one that says "nothing is here": what stands in an array's gaps, and in a table's empty places */
internal b32 v8_hole(V8Heap const *h, u64 word) {
    V8 *v = h->v;
    u32 kind = (word & 1) ? v8_kind_at(h, word) : ~0u;
    if (v8_kind_is(v, kind, "Hole"))
        return b_true;
    /* (Node 26 doesn't name its kind. Then it is what has none and lies, as its map does, where V8 keeps what never changes, apart
     * from the pages that are read: of the program's own only a large number has no name either) */
    b32 ok;
    if (kind < V8_TYPES && !v->type_name[kind].size && kind != (u32)v->t_symbol + 1 && v8_page_of(v, word - 1) == ~0u)
        return v8_page_of(v, v8_word(h->p, v, word - 1, &ok) - 1) == ~0u;
    if (kind != (u32)v->t_oddball)
        return b_false;
    i64 is = v8_smi(v, v8_word(h->p, v, word - 1 + v->odd_kind, &ok), &ok);
    return is != v->odd_true && is != v->odd_false && is != v->odd_null && is != v->odd_undefined;
}

internal i64 v8_number_at(V8Heap const *h, u32 object, u64 off) {
    b32 ok;
    i64 n = object == V8_NONE ? -1 : v8_smi(h->v, v8_own_word(h, object, off), &ok);
    return object != V8_NONE && ok ? n : -1;
}

/* what an array has, and what an object has by number */
internal void v8_elements(V8Heap *h, u32 object, u64 n, u32 most, V8Props *to) {
    V8 *v = h->v;
    Arena *a = h->say.arena;
    u32 part = v8_object_of(h, v8_own_word(h, object, (u64)v->o_elements)), kind = v8_instance_type(h, part);
    b32 real = kind == (u32)v->t_fixed_double;
    if (part == V8_NONE)
        return;
    if (kind != (u32)v->t_fixed && !real) { /* so few of so many that they are in a table */
        for (u64 at = 16 + (u64)v->num_start * 8; at + 24 <= h->objects[part].size && most;
             at += (u64)v->num_entry * 8) {
            u64 key = v8_own_word(h, part, at);
            if (key & 1)
                continue;
            v8_prop(to, (V8Prop){ .name = Str8F(a, "[%.*s]", Str8Expand(v8_key_says(h, key))),
                                  .word = v8_own_word(h, part, at + 8) });
            most--;
        }
        return;
    }
    for (u64 i = 0; i < n && 16 + (i + 1) * 8 <= h->objects[part].size && most; i++) {
        u64 word = v8_own_word(h, part, 16 + i * 8);
        if (real ? word >> 32 == 0xfff7ffff || word >> 32 == 0xfffeffff : v8_hole(h, word))
            continue;
        v8_prop(to, (V8Prop){ .name = Str8F(a, "[%llu]", (unsigned long long)i), .word = word, .real = real });
        most--;
    }
}

/* the names a map's objects have, and what this one has there */
internal void v8_named(V8Heap *h, u32 object, u32 most, V8Props *to) {
    V8 *v = h->v;
    u64 map = v8_own_word(h, object, 0) - 1;
    u8 const *mb = v8_at(v, map, 64);
    if (!mb)
        return;
    u32 bf3 = (u32)GetLE(mb + v->m_bf3, 4), start = mb[v->m_inobj_start], words = mb[v->m_words];
    u32 apart = v8_object_of(h, v8_own_word(h, object, (u64)v->o_props));
    if (v->bf3_dict_shift >= 0 && (bf3 >> v->bf3_dict_shift & 1)) {
        for (u64 at = 16 + (u64)v->nd_start * 8; apart != V8_NONE && at + 24 <= h->objects[apart].size && most;
             at += (u64)v->nd_entry * 8) {
            String8 name = v8_key_says(h, v8_own_word(h, apart, at) | ((v8_own_word(h, apart, at) & 1) ? 0 : 1));
            if (!name.size)
                continue;
            v8_prop(to, (V8Prop){ .name = name, .word = v8_own_word(h, apart, at + 8) });
            most--;
        }
        return;
    }
    u32 own = v->bf3_own_mask ? (bf3 & (u32)v->bf3_own_mask) >> v->bf3_own_shift : 0;
    u32 descs = v8_object_of(h, GetLE(mb + v->m_descs, 8));
    for (u32 d = 0; d < own && descs != V8_NONE && most; d++) {
        u64 e = (u64)v->d_header + (u64)d * (u64)v->d_size * 8;
        b32 ok;
        i64 details = v8_smi(v, v8_own_word(h, descs, e + (u64)v->d_details * 8), &ok);
        if (!ok || ((details >> v->p_loc_shift) & (v->p_loc_mask >> v->p_loc_shift)) != v->p_loc_field)
            continue; /* a method: every object of this kind has the same */
        u64 index = (u64)(details & v->p_index_mask) >> v->p_index_shift, in = (u64)(words - start);
        V8Prop x = { .name = v8_key_says(h, v8_own_word(h, descs, e + (u64)v->d_key * 8)) };
        if (index < in)
            x.off = (u32)((start + index) * 8), x.word = v8_own_word(h, object, x.off);
        else if (apart != V8_NONE)
            x.word = v8_own_word(h, apart, 16 + (index - in) * 8);
        v8_prop(to, x);
        most--;
    }
}

/* a Map's or a Set's table: where its entries begin, how many words each has; how many there are */
internal i64 v8_table(V8Heap *h, u32 object, u32 *table, u64 *from, u32 *entry, u64 *all) {
    V8 *v = h->v;
    u32 kind = v8_instance_type(h, object);
    if (!v8_has(v, kind, K_TABLE))
        return -1;
    *table = v8_object_of(h, v8_own_word(h, object, (u64)v->o_elements + 8));
    i64 n = v8_number_at(h, *table, 16), gone = v8_number_at(h, *table, 24), buckets = v8_number_at(h, *table, 32);
    if (n < 0 || gone < 0 || buckets < 0)
        return -1;
    *entry = v8_kind_is(v, kind, "JSMap") ? 3 : 2;
    *from = 16 + (3 + (u64)buckets) * 8;
    *all = (u64)(n + gone);
    return n;
}

internal String8 v8_says(V8Heap *h, u64 word);

internal void v8_entries(V8Heap *h, u32 object, u32 most, V8Props *to) {
    u32 table, entry;
    u64 from, all;
    if (v8_table(h, object, &table, &from, &entry, &all) < 0)
        return;
    u64 size = h->objects[table].size; /* (the numbers in it may be any, written while they are read) */
    all = size > from ? Min(all, (size - from) / (entry * 8)) : 0;
    for (u64 i = 0, k = 0; i < all && k < most; i++) {
        u64 key = v8_own_word(h, table, from + i * entry * 8);
        if (!key || v8_hole(h, key))
            continue; /* taken out again */
        String8 name = entry == 2 ? Str8F(h->say.arena, "[%llu]", (unsigned long long)k) : v8_says(h, key);
        v8_prop(to, (V8Prop){ .name = name.size ? name : Str8Lit("(an object)"),
                              .word = entry == 2 ? key : v8_own_word(h, table, from + i * entry * 8 + 8) });
        k++;
    }
}

/* the variables a function found where it was made, with their names */
internal void v8_variables(V8Heap *h, u32 context, u32 most, V8Props *to) {
    V8 *v = h->v;
    u32 scope = v8_object_of(h, v8_own_word(h, context, 16));
    if (v8_instance_type(h, scope) != (u32)v->t_scope_info)
        return;
    i64 n = v8_number_at(h, scope, 8 + (u64)v->scope_locals * 8 - 0);
    u64 slots = (h->objects[context].size - 16) / 8;
    if (n <= 0 || (u64)n > slots || n > 75) /* (of more the names are in a table) */
        return;
    /* the values are the last in it, the names stand together in the scope's */
    for (u64 at = 8 + (u64)v->scope_first * 8; at + (u64)n * 8 <= h->objects[scope].size; at += 8) {
        b32 names = b_true;
        for (i64 i = 0; i < n && names; i++)
            names = v8_kind_at(h, v8_own_word(h, scope, at + (u64)i * 8)) < (u32)v->first_nonstring;
        if (!names)
            continue;
        for (i64 i = 0; i < n && most; i++, most--) {
            u32 off = (u32)(16 + (slots - (u64)n + (u64)i) * 8);
            v8_prop(to, (V8Prop){ .name = v8_key_says(h, v8_own_word(h, scope, at + (u64)i * 8)),
                                  .word = v8_own_word(h, context, off),
                                  .off = off });
        }
        return;
    }
}

/* the bytes of a buffer or of an array of numbers; its length in bytes */
internal u64 v8_data(V8Heap const *h, u32 object, u64 *at) {
    V8 const *v = h->v;
    u32 kind = v8_instance_type(h, object);
    *at = 0;
    if (v8_kind_is(v, kind, "JSTypedArray") && v->typed_external >= 0 && v->view_bytes >= 0) {
        u64 base = v8_own_word(h, object, (u64)v->typed_base);
        *at = v8_own_word(h, object, (u64)v->typed_external) + ((base & 1) ? base : 0);
        return v8_own_word(h, object, (u64)v->view_bytes);
    }
    if (v8_kind_is(v, kind, "JSArrayBuffer") && v->buffer_store >= 0 && v->buffer_bytes >= 0) {
        *at = v8_own_word(h, object, (u64)v->buffer_store);
        return v8_own_word(h, object, (u64)v->buffer_bytes);
    }
    return 0;
}

/* how long what a word is, is: a text in letters, an array or a map in items, a buffer in bytes; ~0: it is no such thing */
internal u64 v8_long(V8Heap *h, u64 word) {
    V8 *v = h->v;
    u32 at = v8_object_of(h, word), kind = v8_instance_type(h, at), table, entry;
    u64 from, all;
    if (at == V8_NONE)
        return ~0ull;
    if (kind < (u32)v->first_nonstring)
        return v8_length(h, at);
    i64 n = kind == (u32)v->t_js_array ? v8_number_at(h, at, (u64)v->o_elements + 8)
                                       : v8_table(h, at, &table, &from, &entry, &all);
    if (n >= 0)
        return (u64)n;
    if (v8_kind_is(v, kind, "JSTypedArray") || v8_kind_is(v, kind, "JSArrayBuffer"))
        return v8_data(h, at, &from);
    return ~0ull;
}

internal String8 v8_day(Arena *a, f64 ms) {
    if (!(ms > -8.7e15 && ms < 8.7e15))
        return Str8Lit("no day");
    i64 t = (i64)ms, days = t / 86400000 - (t % 86400000 < 0), rest = t - days * 86400000;
    /* the day in years that begin with March, of 400 at a time */
    i64 z = days + 719468, era = (z >= 0 ? z : z - 146096) / 146097, doe = z - era * 146097;
    i64 yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    i64 mp = (5 * doy + 2) / 153, month = mp < 10 ? mp + 3 : mp - 9, year = yoe + era * 400 + (month <= 2);
    return Str8F(a, "%04lld-%02lld-%02lldT%02lld:%02lld:%02lld.%03lldZ", (long long)year, (long long)month,
                 (long long)(doy - (153 * mp + 2) / 5 + 1), (long long)(rest / 3600000), (long long)(rest / 60000 % 60),
                 (long long)(rest / 1000 % 60), (long long)(rest % 1000));
}

internal String8 v8_real(Arena *a, f64 d) {
    if (d != d)
        return Str8Lit("NaN");
    if (d - d != 0)
        return d > 0 ? Str8Lit("Infinity") : Str8Lit("-Infinity");
    String8 s = Rt_Real(a, d, 8);
    return Str8FindSubstr(s, Str8Lit("e")) == STR8_NOT_FOUND && s.size > 2 && s.str[s.size - 1] == '0' &&
                   s.str[s.size - 2] == '.'
               ? Str8Chop(s, 2) /* (a number is a number here: 1099511627776) */
               : s;
}

/* a BigInt: a sign and how many words of 64 bits, then those, the smallest first */
internal String8 v8_big(V8Heap const *h, u32 object) {
    enum {
        MOST = 16
    };
    Arena *a = h->say.arena;
    u32 field = (u32)v8_own_word(h, object, 8), n = field >> 1 & 0x3fffffff;
    if (!n)
        return Str8Lit("0n");
    if (n > MOST || 16 + (u64)n * 8 > h->objects[object].size)
        return Str8F(a, "a number of %u bits", n * 64);
    u32 words[MOST * 2];
    for (u32 i = 0; i < n * 2; i++)
        words[i] = (u32)GetLE(v8_bytes(h, object) + 16 + (n * 2 - 1 - i) * 4, 4);
    u32 cap = MOST * 20 + 3, at = cap;
    u8 *to = PushArrayNoZero(a, u8, cap);
    to[--at] = 'n';
    for (b32 left = b_true; left;) {
        u64 rest = 0;
        left = b_false;
        for (u32 i = 0; i < n * 2; i++) {
            rest = rest << 32 | words[i];
            words[i] = (u32)(rest / 10);
            rest %= 10;
            left = left || words[i];
        }
        to[--at] = (u8)('0' + rest);
    }
    if (field & 1)
        to[--at] = '-';
    return Str8(to + at, cap - at);
}

/* one of an object's own fields, by its name */
internal u64 v8_field(V8Heap *h, u32 object, char const *name) {
    V8Prop items[32];
    V8Props l = { items, 0, ArrayCount(items) };
    v8_named(h, object, ArrayCount(items), &l);
    for (u32 i = 0; i < l.count; i++)
        if (Str8Match(items[i].name, Str8C(name)))
            return items[i].word;
    return 0;
}

/* a value in a few words; empty: it is an object that says nothing of itself */
internal String8 v8_says(V8Heap *h, u64 word) {
    V8 *v = h->v;
    Arena *a = h->say.arena;
    b32 ok, whole;
    if (!(word & 1))
        return Str8F(a, "%lld", (long long)v8_smi(v, word, &ok));
    u32 at = v8_object_of(h, word), kind = v8_instance_type(h, at);
    if (at == V8_NONE) {
        kind = v8_kind_at(h, word);
        b32 known = kind < (u32)v->first_nonstring || kind == (u32)v->t_oddball || kind == (u32)v->t_heap_number;
        return kind == (u32)v->t_symbol ? v8_key_says(h, word) : known ? v8_value(&h->say, word) : Str8(0, 0);
    }
    if (kind < (u32)v->first_nonstring) {
        String8 text = v8_text_whole(h, at, V8_SAID, b_false, &whole);
        return Str8F(a, "\"%.*s\"%s", Str8Expand(text), whole ? "" : "...");
    }
    if (kind == (u32)v->t_heap_number) {
        f64 d;
        MemCopy(&d, v8_bytes(h, at) + v->hn_value, 8);
        return v8_real(a, d);
    }
    if (kind == (u32)v->t_symbol)
        return v8_key_says(h, word);
    if (h->type[at] < h->c->count && Str8Match(h->c->types[h->type[at]].key, Str8Lit("bigint")))
        return v8_big(h, at);
    if (kind == (u32)v->t_oddball)
        return v8_value(&h->say, word);
    if (kind >= V8_TYPES || v->type_cat[kind] != C_JS)
        return Str8(0, 0);
    if (v8_is_function(v, kind)) {
        String8 name = v8_function_name(&h->say, word);
        return Str8F(a, "%.*s()", Str8Expand(name.size ? name : Str8Lit("a function")));
    }
    if (v8_kind_is(v, kind, "JSDate") && v->date_value >= 0) {
        u64 w = v8_own_word(h, at, (u64)v->date_value);
        f64 d = (f64)v8_smi(v, w, &ok);
        u32 number = v8_object_of(h, w);
        if (number != V8_NONE && h->objects[number].kind == (u32)v->t_heap_number)
            MemCopy(&d, v8_bytes(h, number) + v->hn_value, 8);
        f64 real; /* Node 24 has the number itself there: no small one looks like a day's as that */
        MemCopy(&real, &w, 8);
        if ((real >= 1 || real <= -1) && real > -8.7e15 && real < 8.7e15)
            d = real;
        return v8_day(a, real != real && number == V8_NONE ? real : d);
    }
    if (v8_kind_is(v, kind, "JSRegExp") && v->regexp_source >= 0) {
        u32 source = v8_object_of(h, v8_own_word(h, at, (u64)v->regexp_source));
        if (v8_instance_type(h, source) < (u32)v->first_nonstring) {
            String8 text = v8_text_whole(h, source, V8_SAID, b_false, &whole);
            return Str8F(a, "/%.*s%s/", Str8Expand(text), whole ? "" : "...");
        }
    }
    u64 n = v8_long(h, word);
    if (n != ~0ull)
        return Str8F(a,
                     v8_kind_is(v, kind, "JSArrayBuffer") || v8_kind_is(v, kind, "JSTypedArray") ? "%llu bytes"
                                                                                                 : "%llu of them",
                     (unsigned long long)n);
    /* one that has a name says it, after what it is */
    static char const *const names[] = { "name", "title", "message" };
    for (u32 i = 0; i < ArrayCount(names); i++) {
        u32 text = v8_object_of(h, v8_field(h, at, names[i]));
        if (v8_instance_type(h, text) >= (u32)v->first_nonstring)
            continue;
        String8 says = v8_text_whole(h, text, 40, b_false, &whole), is = h->c->types[h->type[at]].name;
        b32 plain = is.size && is.str[0] == '{';
        return Str8F(a, "%.*s%s\"%.*s\"%s", Str8Expand(plain ? Str8(0, 0) : is), plain ? "" : " ", Str8Expand(says),
                     whole ? "" : "...");
    }
    return Str8(0, 0);
}

internal u64 v8_full(V8Heap *h, u64 word) {
    u64 n = v8_long(h, word);
    b32 text = v8_instance_type(h, v8_object_of(h, word)) < (u32)h->v->first_nonstring;
    return n == ~0ull || (text && n <= V8_SAID) ? 0 : n;
}

/* what an object is known again by: its type, what it says, and its fields' own words, by value */
internal u64 v8_mark(V8Heap *h, u32 object) {
    Arena *kept = h->say.arena;
    ArenaTemp scratch = ScratchGet(&kept, 1);
    Arena *before = h->say.arena;
    h->say.arena = scratch.arena;
    u64 word = h->objects[object].addr + 1;
    Out o = OutMake();
    OutF(&o, "%.*s\t%.*s\t%llu", Str8Expand(h->c->types[h->type[object]].key), Str8Expand(v8_says(h, word)),
         (unsigned long long)v8_long(h, word));
    u32 kind = v8_instance_type(h, object);
    if (kind < V8_TYPES && h->v->type_cat[kind] == C_JS && !v8_is_function(h->v, kind)) {
        V8Prop items[40];
        V8Props l = { items, 0, ArrayCount(items) };
        if (kind == (u32)h->v->t_js_array)
            v8_elements(h, object, v8_long(h, word), 8, &l);
        v8_named(h, object, 32, &l);
        for (u32 i = 0; i < l.count; i++) {
            String8 says = items[i].real ? Str8((u8 *)&items[i].word, 8) : v8_says(h, items[i].word);
            u32 to = items[i].real ? V8_NONE : v8_object_of(h, items[i].word);
            OutF(&o, "\t%.*s=%.*s", Str8Expand(items[i].name), Str8Expand(says));
            if (to != V8_NONE && !says.size)
                OutStr(&o, h->c->types[h->type[to]].key);
        }
    }
    u64 mark = Str8Hash(OutString(&o)) | 1;
    OutRelease(&o);
    h->say.arena = before;
    ScratchRelease(scratch);
    return mark;
}

internal ObjectField v8_tell_field(V8Heap *h, V8Prop const *x) {
    ObjectField f = { .name = x->name, .off = x->off, .len = x->off ? 8 : 0 };
    if (x->real) {
        f64 d;
        MemCopy(&d, &x->word, 8);
        f.says = v8_real(h->say.arena, d);
        return f;
    }
    if (v8_hole(h, x->word)) {
        f.says = Str8Lit("(nothing yet)");
        return f;
    }
    f.says = v8_says(h, x->word);
    u32 to = v8_object_of(h, x->word);
    if (to == V8_NONE || h->c->types[h->type[to]].whose == Whose_Runtime)
        return f;
    f.to = h->objects[to].addr;
    f.to_key = h->c->types[h->type[to]].key;
    f.to_mark = v8_mark(h, to);
    f.full = v8_full(h, x->word);
    return f;
}

internal V8Props v8_items(V8Heap *h, u32 object, u32 most) {
    V8 *v = h->v;
    u32 kind = v8_instance_type(h, object);
    V8Props l = { PushArrayNoZero(h->say.arena, V8Prop, most + 1), 0, most };
    if (kind >= V8_TYPES || v->type_cat[kind] != C_JS)
        return l;
    if (v8_is_function(v, kind)) {
        /* what it found where it was made, and where that was made: not what is common to a whole file */
        u32 context = v8_object_of(h, v8_own_word(h, object, (u64)v->f_context));
        if (v8_is_context(v, v8_instance_type(h, context)) && h->objects[context].size < 1000)
            v8_variables(h, context, most, &l);
        for (u32 i = 0; i < l.count; i++)
            l.items[i].off = 0; /* (in another object) */
        return l;
    }
    v8_entries(h, object, most, &l);
    if (!v8_kind_is(v, kind, "JSTypedArray"))
        v8_elements(h, object, kind == (u32)v->t_js_array ? v8_long(h, h->objects[object].addr + 1) : ~0ull >> 8, most,
                    &l);
    return l;
}

internal HeapObject v8_tell(V8Heap *h, u32 object, b32 fields) {
    enum {
        ITEMS = 32,
        NAMES = 200
    };
    u64 word = h->objects[object].addr + 1;
    HeapObject x = { .addr = word - 1,
                     .size = (u32)Min(h->objects[object].size, 0xffffffffull),
                     .when = h->v->when,
                     .key = h->c->types[h->type[object]].key,
                     .says = v8_says(h, word),
                     .full = v8_full(h, word),
                     .mark = v8_mark(h, object) };
    x.data_len = v8_data(h, object, &x.data);
    if (!fields)
        return x;
    V8Props items = v8_items(h, object, ITEMS), names = { PushArrayNoZero(h->say.arena, V8Prop, NAMES), 0, NAMES };
    u32 kind = v8_instance_type(h, object);
    if (kind < V8_TYPES && h->v->type_cat[kind] == C_JS && !v8_is_function(h->v, kind))
        v8_named(h, object, NAMES, &names);
    x.fields = PushArray(h->say.arena, ObjectField, items.count + names.count + 1);
    for (u32 i = 0; i < items.count; i++)
        x.fields[x.field_count++] = v8_tell_field(h, &items.items[i]);
    for (u32 i = 0; i < names.count; i++)
        x.fields[x.field_count++] = v8_tell_field(h, &names.items[i]);
    return x;
}

/* the heap held for a question about single objects; what is told goes into `arena`. 0: it can't be now */
internal Arena *v8_open(Proc *p, Arena *arena, V8Heap *h) {
    V8 *v = v8_ctx(p);
    if (!v)
        return 0;
    Arena *aside = ArenaAlloc(GB(64));
    if (!v8_heap_seen(p, v, aside, h)) {
        v8_pages_forget(v);
        ArenaRelease(aside);
        return 0;
    }
    h->say.arena = arena;
    return aside;
}

/* All is told in the arena of who asked: the pages, as big as the heap, are let go */
internal void v8_close(V8Heap const *h, Arena *aside) {
    if (!aside)
        return;
    v8_pages_forget(h->v);
    ArenaRelease(aside);
}

internal b32 v8_is_of(V8Heap const *h, u32 object, String8 key) {
    return h->used[object] && h->of[object] == object && Str8Match(h->c->types[h->type[object]].key, key);
}

internal u32 v8_values(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, u64 skip, u32 max,
                       HeapObject *out) {
    Unused(chunks), Unused(n);
    V8Heap h;
    Arena *aside = v8_open(p, arena, &h);
    u32 told = 0;
    for (u32 i = 0; aside && i < h.count && told < max; i++)
        if (v8_is_of(&h, i, key) && !(skip && skip--))
            out[told++] = v8_tell(&h, i, b_true);
    v8_close(&h, aside);
    return told;
}

/* The object again. Nothing moved since: what is at its address, if it is old (a young one's place may have been given twice);
 * else the one that has its mark, if only one has */
internal u32 v8_again(V8Heap *h, String8 key, u64 addr, u64 mark, u64 when) {
    u32 at = v8_object_of(h, addr + 1);
    if (when == h->v->when && at != V8_NONE && v8_is_of(h, at, key) &&
        (!v8_young(&h->objects[at]) || !mark || v8_mark(h, at) == mark))
        return at;
    u32 found = V8_NONE;
    for (u32 i = 0; mark && i < h->count; i++)
        if (v8_is_of(h, i, key) && v8_mark(h, i) == mark) {
            if (found != V8_NONE)
                return V8_NONE;
            found = i;
        }
    return found;
}

internal b32 v8_value_at(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, u64 addr, u64 mark, u64 when,
                         HeapObject *out) {
    Unused(chunks), Unused(n);
    V8Heap h;
    Arena *aside = v8_open(p, arena, &h);
    u32 at = aside ? v8_again(&h, key, addr, mark, when) : V8_NONE;
    if (at != V8_NONE)
        *out = v8_tell(&h, at, b_true);
    v8_close(&h, aside);
    return at != V8_NONE;
}

/* the object an address is in, wherever in it: the last one of its page that begins before */
internal u32 v8_object_in(V8Heap const *h, u64 addr) {
    u32 page = v8_page_of(h->v, addr);
    if (page == V8_NONE)
        return V8_NONE;
    u64 at = (addr - h->v->page_lo[page]) / 8, word = at / 64;
    u64 bits = h->starts[page][word] & (~0ull >> (63 - at % 64));
    while (!bits && word)
        bits = h->starts[page][--word];
    if (!bits)
        return V8_NONE;
    u32 bit = 63 - (u32)__builtin_clzll(bits);
    u32 object = h->before[page][word] + (u32)__builtin_popcountll(h->starts[page][word] & ((1ull << bit) - 1));
    return addr - h->objects[object].addr < h->objects[object].size ? object : V8_NONE;
}

/* Whose the addresses are. An array's elements, a Map's table are blocks that belong to one object (V8Heap.of): that is the one
 * meant, and the address isn't in it */
internal b32 v8_objects_at(Proc *p, Chunk const *chunks, u32 n, Arena *arena, u64 const *addrs, u32 count, Object *out,
                           Field *field_of, ObjectLife *life) {
    Unused(chunks), Unused(n), Unused(life);
    V8Heap h;
    Arena *aside = v8_open(p, arena, &h);
    for (u32 i = 0; aside && i < count; i++) {
        u32 at = v8_object_in(&h, addrs[i]);
        at = at != V8_NONE ? h.of[at] : V8_NONE;
        if (at == V8_NONE || !h.used[at])
            continue;
        Object of = v8_tell(&h, at, b_true);
        Rt_ObjectOf(&of, addrs[i], &out[i], &field_of[i]);
    }
    v8_close(&h, aside);
    return aside != 0;
}

internal String8 v8_value_whole(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, u64 addr, u64 mark,
                                u64 when, u32 field, u64 most, u64 *all) {
    Unused(chunks), Unused(n);
    V8Heap h;
    Arena *aside = v8_open(p, arena, &h);
    String8 text = { 0 };
    u32 at = aside ? v8_again(&h, key, addr, mark, when) : V8_NONE;
    if (at != V8_NONE && field != ~0u) {
        HeapObject x = v8_tell(&h, at, b_true);
        at = field < x.field_count && x.fields[field].to ? v8_object_of(&h, x.fields[field].to + 1) : V8_NONE;
    }
    if (at != V8_NONE) {
        u32 kind = v8_instance_type(&h, at), table, entry;
        u64 word = h.objects[at].addr + 1, from, many;
        b32 whole;
        *all = v8_long(&h, word) == ~0ull ? 0 : v8_long(&h, word);
        if (kind < (u32)h.v->first_nonstring) {
            text = v8_text_whole(&h, at, most, b_true, &whole);
        } else if (kind == (u32)h.v->t_js_array || v8_table(&h, at, &table, &from, &entry, &many) >= 0) {
            V8Props items = v8_items(&h, at, 300);
            Out o = OutMake();
            for (u32 i = 0; i < items.count && OutString(&o).size < most; i++) {
                ObjectField f = v8_tell_field(&h, &items.items[i]);
                b32 named = f.name.size && f.name.str[0] != '[';
                u32 is = v8_object_of(&h, items.items[i].word);
                /* (of none that is known: it was written while it was read) */
                String8 says = f.says.size     ? f.says
                               : is != V8_NONE ? h.c->types[h.type[is]].name
                                               : Str8Lit("(not read)");
                OutF(&o, "%s%.*s%s%.*s", i ? ", " : "", named ? (int)f.name.size : 0, (char const *)f.name.str,
                     named ? ": " : "", Str8Expand(says));
            }
            text = Str8Copy(arena, OutString(&o));
            OutRelease(&o);
        }
    }
    v8_close(&h, aside);
    return text;
}

/* what points to it: an object by which of its fields; a function by its variable */
internal u32 v8_held_by(Proc *p, Chunk const *chunks, u32 n, Arena *arena, u64 addr, u32 max, HeapObject *out,
                        ObjectField *field_of) {
    Unused(chunks), Unused(n);
    V8Heap h;
    Arena *aside = v8_open(p, arena, &h);
    if (!aside)
        return 0;
    u32 found = 0, target = v8_object_of(&h, addr + 1), last = V8_NONE;
    for (u32 i = 0; i < h.count && target != V8_NONE; i++) {
        u32 of = h.of[i];
        if (!h.used[of] || i == target || h.of[target] == of || h.closed[i])
            continue;
        V8Refs refs = v8_refs(&h, i);
        b32 holds = b_false;
        for (u32 to; !holds && v8_next(&h, &refs, &to);)
            holds = to == target;
        if (!holds || of == last)
            continue;
        u32 kind = v8_instance_type(&h, i);
        b32 variables = v8_is_context(h.v, kind);
        if (h.c->types[h.type[of]].whose == Whose_Runtime && !variables)
            continue; /* (V8's own notes of it) */
        last = of;
        if (found < max) {
            MemZero(&field_of[found], sizeof(ObjectField));
            V8Props l = { PushArrayNoZero(aside, V8Prop, 5000), 0, 5000 };
            if (variables) {
                out[found] = (HeapObject){ .says = Str8Lit("a variable that functions share") };
                v8_variables(&h, i, 75, &l);
            } else {
                out[found] = v8_tell(&h, of, b_false);
                v8_entries(&h, of, 2000, &l);
                if (!v8_is_function(h.v, v8_instance_type(&h, of))) {
                    v8_elements(&h, of, ~0ull >> 8, 2000, &l);
                    v8_named(&h, of, 900, &l);
                }
            }
            for (u32 k = 0; k < l.count; k++)
                if (!l.items[k].real && v8_object_of(&h, l.items[k].word) == target) {
                    field_of[found].name = Str8Copy(arena, l.items[k].name);
                    field_of[found].off = l.items[k].off;
                    field_of[found].len = l.items[k].off ? 8 : 0;
                    if (variables)
                        out[found].says = Str8F(arena, "the variable %.*s of functions", Str8Expand(l.items[k].name));
                    break;
                }
        }
        found++;
    }
    v8_close(&h, aside);
    return found;
}

internal b32 v8_never(Proc *p, HeapTypes *out) {
    V8 *v = Rt_Kept(p, "node", sizeof(V8), &(b32){ 0 });
    if (!v->settled && v->consts)
        return b_false; /* not now */
    out->never = v->const_count && !v->lacks && v->tagged != 8
                     ? Str8Lit("this V8 keeps its pointers in 4 bytes (as Electron does), and that is not read")
                 : v->lacks
                     ? Str8F(Rt_KeptArena(p),
                             "this version of Node isn't read: its V8 doesn't say %s; Node 22, 24 and 26 are", v->lacks)
                     : Str8Lit("this Node says nothing of how V8 lays out its heap; Node 22, 24 and 26 do");
    return b_false;
}

internal b32 v8_types(Proc *p, Chunk const *chunks, u32 n, Arena *arena, HeapTypes *out) {
    enum {
        LINKS = HEAP_LINKS_MOST
    };
    Unused(chunks), Unused(n);
    MemZero(out, sizeof(*out));
    V8 *v = v8_ctx(p);
    if (!v)
        return v8_never(p, out);
    Arena *aside = ArenaAlloc(GB(64));
    V8Heap h;
    v->whole = b_true;
    b32 seen = v8_heap_seen(p, v, aside, &h);
    v->whole = b_false;
    if (!seen) {
        if (v->cut)
            out->never = Str8Lit("its heap has more than 1 GB, and that is not read by type yet");
        v8_pages_forget(v);
        ArenaRelease(aside);
        return b_false;
    }
    V8Census *c = h.c;
    for (u32 i = 0; i < c->count; i++) {
        HeapType *t = &c->types[i];
        t->count = t->bytes = t->young_count = t->young_bytes = t->holds = t->held = 0;
    }
    RtCache by_pair = Rt_CacheMake(aside, 2 * LINKS);
    HeapTypeLink *links = PushArrayNoZero(arena, HeapTypeLink, LINKS);
    u32 *near = PushArray(aside, u32, h.count + 1), tail = 0;
    u64 taken = 0, pages = 0;
    for (u32 i = 0; i < h.count; i++) {
        u32 of = h.of[i], type = h.type[of];
        HeapType *t = &c->types[type];
        u64 size = h.objects[i].size;
        taken += size;
        if (h.used[of])
            t->count += of == i, t->bytes += size;
        else
            t->young_count += of == i, t->young_bytes += size;
        if (!h.used[of])
            continue;
        if (of == i && t->whose == Whose_Own && t->kind != Type_Function) {
            near[i] = type + 1;
            h.queue[tail++] = i;
        }
        if (c->types[type].whose == Whose_Runtime)
            continue; /* (what V8's own things point to nobody asks) */
        V8Refs refs = v8_refs(&h, i);
        for (u32 to; v8_next(&h, &refs, &to);) {
            u32 other = h.type[h.of[to]];
            if (h.of[to] == of || c->types[other].whose == Whose_Runtime)
                continue;
            b32 found;
            u64 *slot = Rt_CacheSlot(&by_pair, ((u64)type << 32 | other) + 1, &found);
            if (!slot || (!found && out->link_count == LINKS))
                continue;
            if (!found) {
                links[out->link_count++] = (HeapTypeLink){ type, other, 0 };
                *slot = out->link_count;
            }
            links[*slot - 1].count++;
        }
    }
    v8_spread(&h, near, tail);
    for (u32 i = 0; i < h.count; i++) {
        u32 of = h.of[i], type = h.type[of];
        if (!near[of] || near[of] == type + 1 || c->types[type].whose == Whose_Own)
            continue;
        c->types[near[of] - 1].holds += h.objects[i].size;
        c->types[type].held += h.objects[i].size;
    }
    for (u32 i = 0; i < v->page_count; i++)
        pages += v->page_hi[i] - v->page_start[i];
    out->types = PushArrayNoZero(arena, HeapType, c->count + 1);
    MemCopy(out->types, c->types, c->count * sizeof(HeapType));
    out->count = c->count;
    out->links = links;
    out->rooms = PushStruct(arena, HeapRoom);
    out->rooms[0] = (HeapRoom){ Str8Lit("free in V8's pages"), Str8Lit("kept for what comes next"), pages - taken };
    out->room_count = pages > taken;
    out->holds_known = b_true;
    out->told =
        Str8Lit("Yours is what is made by a class or a function in a file outside of node_modules. A plain object is "
                "called by its fields, and is yours if your functions and objects are nearer to it than others'.");
    v8_pages_forget(v); /* (as big as the heap: whoever asks next reads for itself) */
    ArenaRelease(aside);
    return b_true;
}

internal Runtime const Runtime_Node = {
    .name = "node",
    .language = "JavaScript",
    .moves = b_true,
    .read_max = 256,
    .walk = v8_walk,
    .walk_pages = v8_walk_pages,
    .describe = v8_describe,
    .region = v8_region,
    .fields = v8_fields,
    .types = v8_types,
    .values = v8_values,
    .value_at = v8_value_at,
    .objects_at = v8_objects_at,
    .held_by = v8_held_by,
    .value_whole = v8_value_whole,
};

HEAP_RUNTIME_EXPORT(Runtime_Node);
