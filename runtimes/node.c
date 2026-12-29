#define _GNU_SOURCE
#include "heap_rt.h"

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
    V8_TYPES = 4096,
    V8_PAGES_MAX = 1 << 14,
};

#ifndef WALK_READ_MAX              /* (tests/run.sh builds it with less) */
#define WALK_READ_MAX (1ull << 30) /* bytes of pages read at most each look */
#endif

/* how an object whose map says no size is sized, learnt for its kind */
enum {
    R_UNKNOWN,
    R_BYTES,  /* the small integer at 8 is its size in bytes (free space) */
    R_TAGGED, /* ... its length, in words after a header of two (arrays) */
    R_BYTE,   /* ... its length in bytes after a header of two (byte arrays) */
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

typedef struct {
    String8 name;
    u64 addr;
} V8Const;

typedef struct {
    b32 ok;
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
    u8 type_cat[V8_TYPES];
    u8 rule[V8_TYPES], votes[V8_TYPES];
    /* the pages' metadata, its layout */
    i32 md_page, md_size, md_start, md_end, md_owner;
    u64 meta; /* the meta map */
    /* the last walk's: maps' types and sizes, their names; the pages */
    Arena *walk_arena;
    RtCache map_info; /* a map's address -> (type << 16 | words << 8 | 1), 0 not a map */
    RtCache map_name; /* a map's address -> index + 1 in names */
    String8 *names;
    u32 name_count, name_cap;
    u64 *page_lo, *page_hi;
    u8 **page_bytes;
    u32 page_count;
} V8;

/* a constant's value (v8dbg_NAME: an int), or def if the program has none */
internal i64 v8k(Proc *p, V8 *v, char const *name, i64 def) {
    String8 want = Str8C(name);
    for (u32 i = 0; i < v->const_count; i++)
        if (v->consts[i].name.size == want.size + 6 && Str8Match(Str8Skip(v->consts[i].name, 6), want)) {
            b32 ok;
            u64 w = Rt_ReadWord(p, v->consts[i].addr, &ok);
            return ok ? (i64)(i32)(u32)w : def;
        }
    return def;
}
/* one that says how far to shift, or where in the bytes of a map: it has to be from lo to hi */
internal i64 v8k_in(Proc *p, V8 *v, char const *name, i64 def, i64 lo, i64 hi) {
    i64 k = v8k(p, v, name, def);
    return lo <= k && k <= hi ? k : def;
}

internal V8 *v8_ctx(Proc *p) {
    b32 fresh;
    V8 *v = Rt_Kept(p, "node", sizeof(V8), &fresh);
    if (!fresh)
        return v->ok ? v : 0;
    Arena *a = Rt_KeptArena(p);
    String8 *names = PushArrayNoZero(a, String8, 2048);
    u64 *addrs = PushArrayNoZero(a, u64, 2048);
    u32 n = Proc_SymbolsStarting(p, Str8Lit("v8dbg_"), names, addrs, 2048);
    if (!n)
        return 0;
    v->consts = PushArrayNoZero(a, V8Const, n);
    for (u32 i = 0; i < n; i++)
        v->consts[i] = (V8Const){ names[i], addrs[i] };
    v->const_count = n;
    v->tagged = v8k(p, v, "TaggedSize", 8);
    if (v->tagged != 8)
        return 0; /* pointer compression: not read */
    v->smi_shift = v8k_in(p, v, "SmiShiftSize", 31, 0, 62) + 1;
    v->first_nonstring = v8k(p, v, "FirstNonstringType", 128);
    v->rep_mask = v8k(p, v, "StringRepresentationMask", 7);
    v->enc_mask = v8k(p, v, "StringEncodingMask", 8);
    v->seq_tag = v8k(p, v, "SeqStringTag", 0);
    v->cons_tag = v8k(p, v, "ConsStringTag", 1);
    v->ext_tag = v8k(p, v, "ExternalStringTag", 2);
    v->sliced_tag = v8k(p, v, "SlicedStringTag", 3);
    v->thin_tag = v8k(p, v, "ThinStringTag", 5);
    v->one_byte_tag = v8k(p, v, "OneByteStringTag", 8);
    v->m_type = v8k_in(p, v, "class_Map__instance_type__uint16_t", 12, 0, 22);
    v->m_words = v8k_in(p, v, "class_Map__instance_size_in_words__char", 8, 0, 23);
    v->m_inobj_start =
        v8k_in(p, v, "class_Map__inobject_properties_start_or_constructor_function_index__char", 9, 0, 63);
    v->m_bf3 = v8k_in(p, v, "class_Map__bit_field3__int", 16, 0, 60);
    v->m_descs = v8k_in(p, v, "class_Map__instance_descriptors_offset", 40, 0, 56);
    v->m_ctor = v8k(p, v, "class_Map__constructor_or_back_pointer__Tagged_Object_", 32);
    v->s_len = v8k_in(p, v, "class_String__length__int32_t", 12, 8, 12);
    v->s_hash = 8;
    v->seq1_chars = v8k_in(p, v, "class_SeqOneByteString__chars__char", 16, 0, 64);
    v->seq2_chars = v8k_in(p, v, "class_SeqTwoByteString__chars__char", 16, 0, 64);
    v->cons_first = v8k(p, v, "class_ConsString__first__String", 16);
    v->cons_second = v8k(p, v, "class_ConsString__second__String", 24);
    v->sliced_parent = v8k(p, v, "class_SlicedString__parent__String", 16);
    v->sliced_offset = v8k(p, v, "class_SlicedString__offset__SMI", 24);
    v->thin_actual = v8k(p, v, "class_ThinString__actual__String", 16);
    v->fa_len = v8k(p, v, "class_FixedArrayBase__length__SMI", 8);
    v->hn_value = v8k(p, v, "class_HeapNumber__value__double", 8);
    v->odd_kind = v8k(p, v, "class_Oddball__kind__int", 40);
    v->o_props = v8k(p, v, "class_JSReceiver__raw_properties_or_hash__Tagged_Object_", 8);
    v->o_elements = v8k(p, v, "class_JSObject__elements__Object", 16);
    v->f_shared = v8k(p, v, "class_JSFunction__shared__SharedFunctionInfo", 24);
    v->sfi_name = v8k(p, v, "class_SharedFunctionInfo__name_or_scope_info__Tagged_NameOrScopeInfoT_", 16);
    v->d_header = v8k(p, v, "class_DescriptorArray__header_size__uintptr_t", 24);
    v->d_size = v8k(p, v, "prop_desc_size", 3);
    v->d_key = v8k(p, v, "prop_desc_key", 0);
    v->d_details = v8k(p, v, "prop_desc_details", 1);
    v->d_value = v8k(p, v, "prop_desc_value", 2);
    v->p_index_mask = v8k(p, v, "prop_index_mask", 0);
    v->p_index_shift = v8k_in(p, v, "prop_index_shift", 0, 0, 63);
    v->p_loc_mask = v8k(p, v, "prop_location_mask", 0);
    v->p_loc_shift = v8k_in(p, v, "prop_location_shift", 0, 0, 63);
    v->p_loc_field = v8k(p, v, "prop_location_Field", 0);
    v->bf3_own_mask = v8k(p, v, "bit_field3_number_of_own_descriptors_mask", 0);
    v->bf3_own_shift = v8k_in(p, v, "bit_field3_number_of_own_descriptors_shift", 0, 0, 31);
    v->bf3_dict_shift = v8k_in(p, v, "bit_field3_is_dictionary_map_shift", -1, -1, 31);
    v->odd_true = v8k(p, v, "OddballTrue", 3);
    v->odd_false = v8k(p, v, "OddballFalse", 0);
    v->odd_null = v8k(p, v, "OddballNull", 3);
    v->odd_undefined = v8k(p, v, "OddballUndefined", 4);
    v->t_first_fn = v8k(p, v, "FirstJSFunctionType", -1);
    v->t_last_fn = v8k(p, v, "LastJSFunctionType", -1);
    /* the instance types by name: v8dbg_type_CLASS__TYPE */
    for (u32 i = 0; i < n; i++) {
        String8 nm = v->consts[i].name;
        if (!Str8HasPrefix(nm, Str8Lit("v8dbg_type_")))
            continue;
        String8 rest = Str8Skip(nm, 11);
        usize sep = Str8FindSubstr(rest, Str8Lit("__"));
        b32 ok;
        u64 t = Rt_ReadWord(p, v->consts[i].addr, &ok) & 0xffffffff;
        if (sep == STR8_NOT_FOUND || !ok || t >= V8_TYPES)
            continue;
        String8 cls = Str8Prefix(rest, sep), tname = Str8Skip(rest, sep + 2);
        v->type_name[t] = cls;
        v->type_cat[t] = t < (u64)v->first_nonstring                               ? C_STRING
                         : Str8HasPrefix(cls, Str8Lit("JS"))                       ? C_JS
                         : Str8Match(cls, Str8Lit("HeapNumber"))                   ? C_NUMBER
                         : Str8FindSubstr(cls, Str8Lit("Array")) != STR8_NOT_FOUND ? C_ARRAY
                                                                                   : C_OTHER;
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
#undef V8_TYPE
    }
    if (!v->t_map)
        return 0;
    v->md_page = v->md_size = v->md_start = v->md_end = v->md_owner = -1;
    v->walk_arena = ArenaAlloc(GB(4));
    v->ok = b_true;
    return v;
}

/* ---- pages and maps ---- */

/* the page an address is in, if it was read: its bytes there */
internal u8 const *v8_at(V8 *v, u64 addr, u32 len) {
    u32 lo = 0, hi = v->page_count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (v->page_lo[mid] <= addr)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (!lo || addr > v->page_hi[lo - 1] || len > v->page_hi[lo - 1] - addr)
        return 0;
    return v->page_bytes[lo - 1] + (addr - v->page_lo[lo - 1]);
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
    b32 found;
    u64 *slot = Rt_CacheSlot(&v->map_info, m, &found);
    if (found && slot)
        return *slot;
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
    /* the others: by the rule learnt for their kind, else each rule tried: the one that lands on a map */
    u64 sizes[R_NONE] = { 0, (u64)n, 16 + (u64)n * 8, (16 + (u64)n + 7) & ~7ull };
    if (v->rule[type] == R_NONE)
        return 0;
    if (v->rule[type] != R_UNKNOWN && v->votes[type] >= 3)
        return sizes[v->rule[type]];
    u32 fits = 0, which = R_UNKNOWN;
    for (u32 r = R_BYTES; r < R_NONE; r++) {
        u64 s = sizes[r];
        if (s < 16 || (s & 7) || at + s > end)
            continue;
        if (at + s == end || v8_map(p, v, v8_word(p, v, at + s, &ok))) {
            fits++;
            which = r;
        }
    }
    if (fits == 1) {
        if (v->rule[type] == which)
            v->votes[type]++;
        else if (v->rule[type] == R_UNKNOWN || !v->votes[type]--)
            v->rule[type] = (u8)which, v->votes[type] = 1;
        return sizes[which];
    }
    if (!fits && v->rule[type] == R_UNKNOWN && ++v->votes[type] >= 8)
        v->rule[type] = R_NONE; /* never one of them */
    return fits ? sizes[which] : 0;
}

internal b32 v8_free(V8 *v, u64 info) {
    u32 type = (u32)(info >> 16), words = (u32)(info >> 8) & 0xff;
    /* free space (sized in bytes) and the fillers (a word or two) have no constant of their own */
    return !v->type_name[type].size && (v->rule[type] == R_BYTES || (words && words <= 2));
}

/* ---- the walk ---- */

internal int v8_u64_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = *(u64 const *)a, y = *(u64 const *)b;
    return x < y ? -1 : x > y;
}

/* the metadata's layout, from a page's: the word that is the page, the size after it, its objects' start
 * (the page and a little) and end (the page and its size), the space that owns it after that */
internal b32 v8_layout(V8 *v, u64 page, u8 const *md, u32 len) {
    i32 pg = -1, size = -1, start = -1, end = -1;
    for (u32 o = 0; o + 8 <= len; o += 8)
        if (GetLE(md + o, 8) == page) {
            pg = (i32)o;
            break;
        }
    for (u32 o = (u32)pg + 8; pg >= 0 && o + 8 <= len && size < 0; o += 8) {
        u64 s = GetLE(md + o, 8);
        if (s >= (64 << 10) && s <= (1ull << 32) && !(s & 4095))
            for (u32 e = 0; e + 8 <= len; e += 8)
                if (GetLE(md + e, 8) == page + s)
                    size = (i32)o, end = (i32)e;
    }
    for (u32 o = 0; size >= 0 && o + 8 <= len && start < 0; o += 8) {
        u64 s = GetLE(md + o, 8);
        if (s > page && s < page + 16384)
            start = (i32)o;
    }
    if (pg < 0 || size < 0 || start < 0)
        return b_false;
    v->md_page = pg, v->md_size = size, v->md_start = start, v->md_end = end;
    return b_true;
}

internal Chunk *v8_walk(Proc *p, Mappings maps, u32 allocator, Arena *arena, u32 *count) {
    *count = 0;
    V8 *v = v8_ctx(p);
    if (!v)
        return 0;
    ArenaClear(v->walk_arena);
    v->map_info = Rt_CacheMake(v->walk_arena, 1 << 17);
    v->map_name = Rt_CacheMake(v->walk_arena, 1 << 15);
    v->name_cap = 1 << 14;
    v->names = PushArray(v->walk_arena, String8, v->name_cap);
    v->name_count = 0;
    v->page_count = 0;
    /* the pages: at each 256 KB of the anonymous mappings, a header (flags, metadata) */
    u32 ncand = 0, cap = 1 << 16;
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
    u64 *mds = PushArrayNoZero(arena, u64, ncand + 1);
    u8 *mdb = PushArrayNoZero(arena, u8, (u64)ncand * MD + 16);
    u32 nmd = 0;
    for (u32 i = 0; i < ncand; i++) {
        u64 md = got[i] == 16 ? GetLE(heads + i * 16 + 8, 8) : 0;
        /* its metadata: apart, or (V8 before 12.5: Node 22) the page's own start, which then says itself */
        if (md && !(md & 7) && (md <= cand[i] || md >= cand[i] + V8_PAGE)) {
            cand[nmd] = cand[i];
            mds[nmd++] = md;
        }
    }
    for (u32 i = 0; i < nmd; i++)
        dst[i] = mdb + (u64)i * MD, want[i] = MD, got[i] = 0;
    Proc_ReadMany(p, mds, dst, want, got, nmd);
    v->page_lo = PushArrayNoZero(v->walk_arena, u64, nmd + 1);
    v->page_hi = PushArrayNoZero(v->walk_arena, u64, nmd + 1);
    v->page_bytes = PushArrayNoZero(v->walk_arena, u8 *, nmd + 1);
    u64 *starts = PushArrayNoZero(arena, u64, nmd + 1);
    u16 *space = PushArrayNoZero(arena, u16, nmd + 1);
    /* the space that owns a page: a word of the metadata that points, in most pages, to one of a few
     * things that are alike: each says its heap 8 bytes in, the same in all of them, and a small number 16
     * bytes in, its own (its id). Most and not all: one page that does not fit (none's yet, or no more) had
     * every page told as the read-only space's */
    if (v->md_owner < 0) {
        u32 best = 0;
        for (u32 o = 0; o + 8 <= MD; o += 8) {
            struct {
                u64 at, heap;
                u32 id, pages;
            } seen[16];
            u32 distinct = 0, owned = 0;
            for (u32 i = 0; i < nmd; i++) {
                u8 const *md = dst[i];
                if (got[i] != MD || GetLE(md + 8, 8) == 0 || (v->md_page >= 0 && GetLE(md + v->md_page, 8) != cand[i]))
                    continue; /* not a page's */
                if (v->md_page < 0 && !v8_layout(v, cand[i], md, MD))
                    continue;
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
            for (u32 h = 0; h < distinct; h++) {
                u32 pages = 0, spaces = 0, ids = 0;
                for (u32 k = 0; k < distinct && seen[h].heap; k++)
                    if (seen[k].heap == seen[h].heap && seen[k].id < 32 && !(ids >> seen[k].id & 1)) {
                        ids |= 1u << seen[k].id;
                        pages += seen[k].pages;
                        spaces++;
                    }
                if (spaces >= 2 && pages * 2 > owned && pages > best) {
                    best = pages;
                    v->md_owner = (i32)o;
                }
            }
        }
    }
    u64 read = 0, skip_to = 0;
    for (u32 i = 0; i < nmd; i++) {
        u8 const *md = dst[i];
        if (got[i] != MD || cand[i] < skip_to)
            continue;
        if (v->md_page < 0 && !v8_layout(v, cand[i], md, MD))
            continue;
        u64 size = GetLE(md + v->md_size, 8), start = GetLE(md + v->md_start, 8), end = GetLE(md + v->md_end, 8);
        if (GetLE(md + v->md_page, 8) != cand[i] || size < (64 << 10) || size > (1ull << 32) || start <= cand[i] ||
            start >= cand[i] + 16384 || end > cand[i] + size || end <= start)
            continue;
        if (v->page_count == V8_PAGES_MAX || read + (end - cand[i]) > WALK_READ_MAX) {
            Rt_LeftOut(p, end - start);
            skip_to = cand[i] + size;
            continue;
        }
        u8 *bytes = Rt_ReadBytes(p, v->walk_arena, cand[i], (u32)(end - cand[i]));
        if (!bytes)
            continue;
        /* its space: its owner's id (after the owner's table and heap), read-only if none */
        u64 owner = v->md_owner >= 0 ? GetLE(md + v->md_owner, 8) : 0;
        b32 ok;
        u64 id = owner && !(owner & 7) ? Rt_ReadWord(p, owner + 16, &ok) & 0xffffffff : 0;
        u32 k = v->page_count++;
        v->page_lo[k] = cand[i];
        v->page_hi[k] = end;
        v->page_bytes[k] = bytes;
        starts[k] = start;
        space[k] = (u16)(owner && ok && id < 32 ? id + 1 : 32);
        read += end - cand[i];
        skip_to = cand[i] + size;
    }
    if (!v->page_count)
        return 0;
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
    /* each page's objects, one after another */
    RtChunks out = { 0 };
    for (u32 k = 0; k < v->page_count; k++) {
        u64 at = starts[k], end = v->page_hi[k];
        u8 const *pb = v->page_bytes[k];
        while (at + 8 <= end) {
            u64 w = GetLE(pb + (at - v->page_lo[k]), 8);
            u64 info = w ? v8_map(p, v, w) : 0;
            if (!info) {
                at += 8; /* not an object's start (unused, or what is not read): the next map */
                continue;
            }
            u64 size = v8_size(p, v, at, info, end);
            /* a size its map does not give: right if the next object starts after it (else the next map) */
            if (size && !((info >> 8) & 0xff) && at + size < end &&
                !v8_map(p, v, GetLE(pb + (at + size - v->page_lo[k]), 8)))
                size = 0;
            if (!size) {
                size = 8;
                while (at + size + 8 <= end && !v8_map(p, v, GetLE(pb + (at + size - v->page_lo[k]), 8)))
                    size += 8;
            }
            if (at + size > end)
                size = end - at;
            if (!v8_free(v, info))
                Rt_ChunkAdd(&out, arena, (Chunk){ at, size, BORN_BEFORE, 0, (u16)allocator, space[k], 0 });
            at += size;
        }
    }
    *count = out.count;
    return out.items;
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
    u8 *b = take ? Rt_ReadBytes(s->p, s->arena, from, take * (one ? 1 : 2)) : 0;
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
    if (t == (u32)v->t_scope_info)
        for (u32 i = 1; i < 32; i++) {
            u64 w = v8_word(s->p, v, name - 1 + i * 8, &ok);
            if (!ok)
                break;
            if (v8_type_of(s, w) < (u32)v->first_nonstring) {
                String8 nm = v8_string(s, w, 64);
                b32 ident = nm.size > 0 && !(nm.str[0] >= '0' && nm.str[0] <= '9');
                for (u64 k = 0; k < nm.size && ident; k++)
                    ident = (nm.str[k] >= 'a' && nm.str[k] <= 'z') || (nm.str[k] >= 'A' && nm.str[k] <= 'Z') ||
                            (nm.str[k] >= '0' && nm.str[k] <= '9') || nm.str[k] == '_' || nm.str[k] == '$';
                if (ident)
                    return nm;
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
    return v8_map_name(s, v8_word(s->p, v, w - 1, &ok) - 1);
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

internal Runtime const Runtime_Node = {
    .name = "node",
    .language = "JavaScript",
    .moves = b_true,
    .read_max = 256,
    .walk = v8_walk,
    .describe = v8_describe,
    .region = v8_region,
    .fields = v8_fields,
};

HEAP_RUNTIME_EXPORT(Runtime_Node);
