#define _GNU_SOURCE
#include "heap_rt.h"
#include "arch.h"

/* ================================================================== */
/* PHP (the Zend engine)                                               */
/* ================================================================== */

/*
 * Zend's memory manager keeps its heap in chunks of 2 MB (a list of them from the heap's main chunk),
 * each of 512 pages, each page's use in the chunk's map: the chunk's own header, a run of pages given
 * out whole (a large block), or a run cut into slots of one size (one of 30 bins). A slot is free if it
 * is on its bin's free list (from the heap's free_slot[bin], each free slot holding the next); every
 * other slot, every large block, and every huge block (a mapping of its own, on the heap's huge list)
 * is a chunk. The heap is alloc_globals' (in the program's symbols), or found by its main chunk when the
 * program has none, so it is walked each look, without probes.
 *
 * What a chunk is, the engine's own values say: each starts with a header (a refcount and a type) if it
 * is a string, an array, an object or a reference; an object's class (zend_class_entry) has its name and
 * its declared properties' names (properties_info: each zend_property_info with its slot's offset); an
 * array's data (its hash and its buckets: key, value) is found from the array, during the walk.
 *
 * The layouts the engine does not say are found by their values, once: in the heap, where its free
 * lists start (after a key, in 8.4 on) and where its main chunk is said (the chunk it is in); in a
 * chunk, its map (after a bitmap of its pages in use, which agrees with it); in a class, its table of
 * properties (whose first bucket points to an info that says a slot's offset, and has a name).
 */

enum {
    PHP_CHUNK = 2 << 20,
    PHP_PAGE = 4096,
    PHP_PAGES = 512,
    PHP_BINS = 30,
    PHP_CHUNKS_MAX = 4096, /* 8 GB of heap */
    PHP_CLASSES_MAX = 1 << 13,
};

#ifndef WALK_READ_MAX              /* (tests/run.sh builds it with less) */
#define WALK_READ_MAX (512u << 20) /* bytes of chunks read at most each look */
#endif

internal u32 const php_bin_size[PHP_BINS] = { 8,   16,  24,  32,   40,   48,   56,   64,   80,   96,
                                              112, 128, 160, 192,  224,  256,  320,  384,  448,  512,
                                              640, 768, 896, 1024, 1280, 1536, 1792, 2048, 2560, 3072 };
internal u32 const php_bin_count[PHP_BINS] = { 512, 256, 170, 128, 102, 85, 73, 64, 51, 42, 36, 32, 25, 21, 18,
                                               16,  64,  32,  9,   8,   32, 16, 9,  8,  16, 8,  16, 8,  8,  4 };

/* the engine's types (a zval's, a header's low bits) */
enum {
    Z_UNDEF,
    Z_NULL,
    Z_FALSE,
    Z_TRUE,
    Z_LONG,
    Z_DOUBLE,
    Z_STRING,
    Z_ARRAY,
    Z_OBJECT,
    Z_RESOURCE,
    Z_REFERENCE,
    Z_AST,
    Z_INDIRECT,
    Z_PTR,
};

#define PHP_PACKED    (1u << 2) /* HASH_FLAG_PACKED: values without keys (zvals, not buckets) */
#define PHP_OBJ_PROPS 40        /* where an object's property slots start */

typedef struct {
    String8 name;
    String8 *props; /* each declared property's name, by slot */
    u32 prop_count;
} PhpClass;

typedef struct {
    b32 ok;
    u64 globals;             /* alloc_globals: the heap's address */
    u64 found;               /* the heap, found by its main chunk (a php without its symbols) */
    u32 free_off, chunk_off; /* in the heap: free_slot[], main_chunk */
    u32 map_off;             /* in a chunk: its pages' map */
    i32 props_off;           /* in a class: properties_info_table (-1 not found yet, -2 none found) */
    RtCache class_at;        /* a class's address -> index + 1 in classes */
    PhpClass *classes;
    u32 class_count;
    /* the arrays' data of the last walk: where each starts (in order), and its array */
    Arena *walk_arena;
    u64 *data_at, *data_of;
    u32 data_count;
} Php;

internal Php *php_ctx(Proc *p) {
    b32 fresh;
    Php *z = Rt_Kept(p, "php", sizeof(Php), &fresh);
    if (!fresh)
        return z->ok ? z : 0;
    z->globals = Proc_SymbolAddress(p, Str8Lit("alloc_globals")); /* 0 in a php without its symbols */
    Arena *a = Rt_KeptArena(p);
    z->props_off = -1;
    z->class_at = Rt_CacheMake(a, PHP_CLASSES_MAX * 2);
    z->classes = PushArray(a, PhpClass, PHP_CLASSES_MAX);
    z->walk_arena = ArenaAlloc(GB(1));
    z->ok = b_true;
    return z;
}

/* ---- the walk ---- */

typedef struct {
    u64 addr;
    u8 *bytes; /* the whole chunk, as read */
    u8 *freed; /* a bit for each 8 bytes: a free slot starts there */
} PhpChunk;

internal i64 php_chunk_of(PhpChunk const *cs, u32 n, u64 addr) {
    u64 base = addr & ~(u64)(PHP_CHUNK - 1);
    u32 lo = 0, hi = n;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (cs[mid].addr < base)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < n && cs[lo].addr == base ? (i64)lo : -1;
}

internal int php_chunk_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = ((PhpChunk const *)a)->addr, y = ((PhpChunk const *)b)->addr;
    return x < y ? -1 : x > y;
}

/* the map's place in a chunk: the first word that says the header's page (one page, a large run) right
 * after a bitmap of the pages in use that agrees with the map, run by run (a large run's pages after its
 * first are 0 in the map, in use in the bitmap; a small run's are its bin's) */
internal u32 php_find_map(u8 const *c) {
    for (u32 off = 128; off + 64 + PHP_PAGES * 4 <= PHP_PAGE; off += 8) {
        u8 const *bits = c + off, *map = c + off + 64;
        if (GetLE(map, 4) != 0x40000001)
            continue;
        b32 agree = b_true;
        for (u32 i = 0; i < PHP_PAGES && agree;) {
            u32 info = (u32)GetLE(map + i * 4, 4), run = 1;
            b32 used = info != 0;
            if (info >> 30 == 1)
                run = info & 0x3ff;
            else if (info >> 30 == 2 && (info & 0x1f) < PHP_BINS)
                run = (php_bin_count[info & 0x1f] * php_bin_size[info & 0x1f] + PHP_PAGE - 1) / PHP_PAGE;
            else if (info >> 30 != 0)
                agree = b_false; /* a small run's later page, where a run should start */
            for (u32 k = i; k < i + run && k < PHP_PAGES && agree; k++)
                agree = (b32)(bits[k / 8] >> (k % 8) & 1) == used;
            i += run ? run : 1;
        }
        if (agree)
            return off + 64;
    }
    return 0;
}

/* where the heap's free lists start and where it says its main chunk: found by their values once */
internal b32 php_calibrate(Php *z, u8 const *h, u64 heap) {
    u64 main_chunk = heap - 64; /* the heap is in its main chunk, after the chunk's header */
    for (u32 off = 8; off + 8 <= 1024; off += 8)
        if (GetLE(h + off, 8) == main_chunk) {
            z->chunk_off = off;
            break;
        }
    if (!z->chunk_off)
        return b_false;
    Arch const *here = Arch_Here();
    /* the free lists: 30 words, each 0 or into a chunk of the heap (the heap's own chunk at least). Not
     * under 4 GB: the heap's size and peak, right before them, are multiples of 8 too, and were taken for
     * the first two */
    for (u32 off = 8; off + PHP_BINS * 8 <= z->chunk_off; off += 8) {
        b32 all = b_true, any = b_false;
        for (u32 b = 0; b < PHP_BINS && all; b++) {
            u64 v = GetLE(h + off + b * 8, 8);
            all = !v || ((v & 7) == 0 && v >= (1ull << 32) && Arch_IsAddress(here, v));
            any |= (v & ~(u64)(PHP_CHUNK - 1)) == main_chunk;
        }
        if (all && any) {
            z->free_off = off;
            return b_true;
        }
    }
    return b_false;
}

/* the heap without alloc_globals to say it (a php as distributions ship it has no symbols): by its main
 * chunk, which holds it: at 2 MB of an anonymous mapping, a chunk whose first word (its heap) points 64
 * bytes into itself, its next and previous chunks at 2 MB too, its number 0. Kept while it still says so */
internal u64 php_find_heap(Proc *p, Php *z, Mappings maps, Arena *arena) {
    b32 ok;
    if (z->found && Rt_ReadWord(p, z->found - 64, &ok) == z->found && ok)
        return z->found;
    z->found = 0;
    for (u32 i = 0; i < maps.count && !z->found; i++) {
        Mapping *m = &maps.maps[i];
        if (!m->readable || !m->writable || !m->anonymous)
            continue; /* (PHP names its own "zend_alloc": anonymous still) */
        for (u64 a = (m->lo + PHP_CHUNK - 1) & ~(u64)(PHP_CHUNK - 1); a + PHP_CHUNK <= m->hi && !z->found;
             a += PHP_CHUNK) {
            u8 *c = Rt_ReadBytes(p, arena, a, 40);
            if (!c || GetLE(c, 8) != a + 64)
                continue;
            u64 next = GetLE(c + 8, 8), prev = GetLE(c + 16, 8);
            if (next && prev && !((next | prev) & (PHP_CHUNK - 1)) && !GetLE(c + 32, 4))
                z->found = a + 64;
        }
    }
    return z->found;
}

typedef struct {
    u64 at, of; /* where an array's data starts, the array */
} PhpData;

internal int php_data_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = ((PhpData const *)a)->at, y = ((PhpData const *)b)->at;
    return x < y ? -1 : x > y;
}

internal Chunk *php_walk(Proc *p, Mappings maps, u32 allocator, Arena *arena, u32 *count) {
    *count = 0;
    Php *z = php_ctx(p);
    if (!z)
        return 0;
    ArenaClear(z->walk_arena);
    z->data_count = 0;
    b32 ok = b_true;
    u64 heap = z->globals ? Rt_ReadWord(p, z->globals, &ok) : php_find_heap(p, z, maps, arena);
    u8 *h = ok && heap ? Rt_ReadBytes(p, arena, heap, 1024) : 0;
    if (!h || (!z->chunk_off && !php_calibrate(z, h, heap)))
        return 0;
    /* the chunks, each read whole */
    u64 main_chunk = GetLE(h + z->chunk_off, 8);
    PhpChunk *cs = PushArrayNoZero(arena, PhpChunk, PHP_CHUNKS_MAX);
    u32 nc = 0, passed = 0;
    u64 at = main_chunk, left = 0;
    do {
        /* (past the limit only who is next and how many of its pages are free, to say how much is left out) */
        b32 whole = (u64)(nc + 1) * PHP_CHUNK <= WALK_READ_MAX;
        u8 *c = Rt_ReadBytes(p, arena, at, whole ? PHP_CHUNK : 32);
        if (!c || GetLE(c, 8) != heap)
            break; /* each chunk says its heap */
        if (whole)
            cs[nc++] = (PhpChunk){ at, c, PushArray(arena, u8, PHP_CHUNK / 64) };
        else
            passed++, left += (u64)(PHP_PAGES - Min((u32)GetLE(c + 24, 4), (u32)PHP_PAGES)) * PHP_PAGE;
        at = GetLE(c + 8, 8);
    } while (at && at != main_chunk && nc + passed < PHP_CHUNKS_MAX && !(at & (PHP_CHUNK - 1)));
    if (left)
        Rt_LeftOut(p, left);
    if (!nc)
        return 0;
    if (!z->map_off && !(z->map_off = php_find_map(cs[0].bytes)))
        return 0;
    Sort(cs, nc, sizeof(PhpChunk), php_chunk_cmp, 0);
    /* the free slots: each bin's list, as far as it stays in the chunks read */
    for (u32 b = 0; b < PHP_BINS; b++) {
        u64 slot = GetLE(h + z->free_off + b * 8, 8);
        for (u32 guard = 0; slot && guard < (1u << 24); guard++) {
            i64 ci = php_chunk_of(cs, nc, slot);
            u64 off = ci >= 0 ? slot - cs[ci].addr : 0;
            if (ci < 0 || (slot & 7) || off + 8 > PHP_CHUNK)
                break;
            u8 *bit = &cs[ci].freed[off / 64];
            if (*bit >> (off / 8 % 8) & 1)
                break; /* seen: a list changing under us */
            *bit |= (u8)(1 << (off / 8 % 8));
            slot = GetLE(cs[ci].bytes + off, 8);
        }
    }
    /* each chunk's pages: large runs whole, small runs slot by slot; arrays' data noted */
    RtChunks out = { 0 };
    u32 dcap = 1024, dn = 0;
    PhpData *data = PushArrayNoZero(arena, PhpData, dcap);
#define PHP_ADD(a_, s_) Rt_ChunkAdd(&out, arena, (Chunk){ (a_), (s_), BORN_BEFORE, 0, (u16)allocator, 0, 0 })
    for (u32 ci = 0; ci < nc; ci++) {
        u8 const *c = cs[ci].bytes;
        for (u32 pg = 1; pg < PHP_PAGES;) {
            u32 info = (u32)GetLE(c + z->map_off + pg * 4, 4);
            u32 kind = info >> 30;
            if (kind == 1) { /* a large run: its pages */
                u32 pages = info & 0x3ff;
                if (!pages || pg + pages > PHP_PAGES)
                    break;
                PHP_ADD(cs[ci].addr + (u64)pg * PHP_PAGE, (u64)pages * PHP_PAGE);
                pg += pages;
                continue;
            }
            if (kind == 2) { /* a small run: its bin's slots */
                u32 b = info & 0x1f;
                if (b >= PHP_BINS)
                    break;
                u32 size = php_bin_size[b];
                for (u32 k = 0; k < php_bin_count[b]; k++) {
                    u64 off = (u64)pg * PHP_PAGE + (u64)k * size;
                    if (off + size > PHP_CHUNK || (cs[ci].freed[off / 64] >> (off / 8 % 8) & 1))
                        continue;
                    PHP_ADD(cs[ci].addr + off, size);
                    /* an array: where its data is (its hash before its buckets) */
                    if (size == 56 && (c[off + 4] & 0x0f) == Z_ARRAY) {
                        u32 mask = (u32)GetLE(c + off + 12, 4);
                        u64 data_addr = GetLE(c + off + 16, 8), hash = (u64)(u32)(-(i32)mask) * 4;
                        if (data_addr > hash && hash <= (1u << 28)) {
                            if (dn == dcap) {
                                PhpData *more = PushArrayNoZero(arena, PhpData, dcap * 2);
                                MemCopy(more, data, dn * sizeof(PhpData));
                                data = more, dcap *= 2;
                            }
                            data[dn++] = (PhpData){ data_addr - hash, cs[ci].addr + off };
                        }
                    }
                }
                pg += (php_bin_count[b] * size + PHP_PAGE - 1) / PHP_PAGE;
                continue;
            }
            pg++; /* free, or the rest of a small run */
        }
    }
    /* the huge blocks: a mapping each, on the heap's list (ptr, size, next) */
    u64 huge = GetLE(h + z->chunk_off - 8, 8);
    for (u32 guard = 0; huge && guard < 65536; guard++) {
        u8 *hl = Rt_ReadBytes(p, arena, huge, 24);
        if (!hl)
            break;
        u64 ptr = GetLE(hl, 8), size = GetLE(hl + 8, 8);
        if (ptr && size && size < (1ull << 40))
            PHP_ADD(ptr, size);
        huge = GetLE(hl + 16, 8);
    }
#undef PHP_ADD
    /* the arrays' data, by where each starts: kept for what is asked of the chunks after */
    Sort(data, dn, sizeof(PhpData), php_data_cmp, 0);
    z->data_at = PushArrayNoZero(z->walk_arena, u64, dn + 1);
    z->data_of = PushArrayNoZero(z->walk_arena, u64, dn + 1);
    for (u32 i = 0; i < dn; i++)
        z->data_at[i] = data[i].at, z->data_of[i] = data[i].of;
    z->data_count = dn;
    *count = out.count;
    return out.items;
}

/* the array whose data starts at addr; 0 if none */
internal u64 php_data_owner(Php *z, u64 addr) {
    u32 i = Rt_LowerBound(z->data_at, z->data_count, addr);
    return i < z->data_count && z->data_at[i] == addr ? z->data_of[i] : 0;
}

/* ---- values ---- */

/* a zend_string's text (gc 8, h 8, len 8, val), at most max bytes; *len its length. Empty if not one */
internal b32 php_string(Proc *p, Arena *arena, u64 at, u32 max, String8 *text, u64 *len) {
    u8 *s = at && !(at & 7) ? Rt_ReadBytes(p, arena, at, 24 + max) : 0;
    if (!s && at && !(at & 7))
        s = Rt_ReadBytes(p, arena, at, 24);
    if (!s || (s[4] & 0x0f) != Z_STRING)
        return b_false;
    *len = GetLE(s + 16, 8);
    if (*len > (1ull << 40))
        return b_false;
    u32 shown = (u32)Min(*len, (u64)max);
    u8 *t = Rt_ReadBytes(p, arena, at + 24, shown);
    *text = Str8F(arena, "%.*s%s", Str8Expand(t ? Rt_Text(arena, t, shown, shown) : Str8Lit("")),
                  *len > shown ? "..." : "");
    return b_true;
}

/* a class: its name, its declared properties' names, by slot */
internal PhpClass *php_class(Proc *p, Php *z, u64 ce) {
    if (!ce || (ce & 7))
        return 0;
    b32 found;
    u64 *slot = Rt_CacheSlot(&z->class_at, ce, &found);
    if (found && slot)
        return *slot ? &z->classes[*slot - 1] : 0;
    if (!slot || z->class_count >= PHP_CLASSES_MAX)
        return 0;
    *slot = 0;
    Arena *a = Rt_KeptArena(p);
    ArenaTemp t = ScratchGet(&a, 1);
    u8 *cb = Rt_ReadBytes(p, t.arena, ce, 1024);
    String8 name;
    u64 len;
    if (!cb || cb[0] < 1 || cb[0] > 2 || !php_string(p, t.arena, GetLE(cb + 8, 8), 120, &name, &len)) {
        ScratchRelease(t);
        return 0; /* a class's type (internal 1, user 2), then its name */
    }
    PhpClass *k = &z->classes[z->class_count];
    k->name = Str8Copy(a, name);
    /* its properties (properties_info, a hash table in the class: buckets of (its info, hash, name), each
     * info its slot's offset, its flags, its name): where in a class found once, by a table whose first
     * bucket holds a pointer (IS_PTR) to an info that says a slot's offset and has a name */
    for (u32 off = 16; off + 16 <= 1024 && z->props_off != -2; off += 8) {
        if (z->props_off >= 0 && off != (u32)z->props_off)
            continue;
        u64 table = GetLE(cb + off, 8);
        u32 used = (u32)GetLE(cb + off + 8, 4);
        u8 *bucket = table && !(table & 7) && used && used <= 4096 ? Rt_ReadBytes(p, t.arena, table, 32) : 0;
        u8 *info = bucket && bucket[8] == Z_PTR ? Rt_ReadBytes(p, t.arena, GetLE(bucket, 8), 16) : 0;
        String8 pname;
        u32 first = info ? (u32)GetLE(info, 4) : 0;
        if (!info || first < PHP_OBJ_PROPS || (first - PHP_OBJ_PROPS) % 16 || first > PHP_OBJ_PROPS + 16 * 4096 ||
            !php_string(p, t.arena, GetLE(info + 8, 8), 64, &pname, &len)) {
            if (z->props_off >= 0)
                break;
            continue;
        }
        z->props_off = (i32)off;
        u8 *buckets = Rt_ReadBytes(p, t.arena, table, used * 32);
        String8 names[256] = { 0 };
        u32 count = 0;
        for (u32 i = 0; buckets && i < used; i++) {
            u8 const *bk = buckets + i * 32;
            if (bk[8] != Z_PTR)
                continue; /* deleted */
            u8 *pi = Rt_ReadBytes(p, t.arena, GetLE(bk, 8), 16);
            u32 poff = pi ? (u32)GetLE(pi, 4) : 0, flags = pi ? (u32)GetLE(pi + 4, 4) : 0;
            if (!pi || (flags & (1u << 4)) || poff < PHP_OBJ_PROPS || (poff - PHP_OBJ_PROPS) % 16)
                continue; /* static (ZEND_ACC_STATIC): not in the object */
            u32 slot_no = (poff - PHP_OBJ_PROPS) / 16;
            if (slot_no < ArrayCount(names) && php_string(p, t.arena, GetLE(pi + 8, 8), 64, &pname, &len)) {
                names[slot_no] = Str8Copy(a, pname);
                count = Max(count, slot_no + 1);
            }
        }
        k->props = PushArrayNoZero(a, String8, count + 1);
        MemCopy(k->props, names, count * sizeof(String8));
        k->prop_count = count;
        break;
    }
    ScratchRelease(t);
    *slot = ++z->class_count;
    return k;
}

/* a zval (value 8, type 4, extra 4) as said: "int 38", "string \"x\"", "object Person", "array (3)" */
internal String8 php_zval(Proc *p, Php *z, Arena *arena, u8 const *zv, u32 depth) {
    u64 v = GetLE(zv, 8);
    switch (zv[8]) {
    case Z_UNDEF:
        return Str8Lit("undef");
    case Z_NULL:
        return Str8Lit("null");
    case Z_FALSE:
        return Str8Lit("false");
    case Z_TRUE:
        return Str8Lit("true");
    case Z_LONG:
        return Str8F(arena, "int %lld", (long long)v);
    case Z_DOUBLE: {
        f64 d;
        MemCopy(&d, &v, 8);
        return Str8F(arena, "float %.*s", Str8Expand(Rt_Real(arena, d, 8)));
    }
    case Z_STRING: {
        String8 text;
        u64 len;
        return php_string(p, arena, v, 60, &text, &len) ? Str8F(arena, "string \"%.*s\"", Str8Expand(text))
                                                        : Str8Lit("string");
    }
    case Z_ARRAY: {
        u8 *ar = Rt_ReadBytes(p, arena, v, 56);
        return ar ? Str8F(arena, "array (%u)", (u32)GetLE(ar + 28, 4)) : Str8Lit("array");
    }
    case Z_OBJECT: {
        u8 *ob = Rt_ReadBytes(p, arena, v, 24);
        PhpClass *k = ob ? php_class(p, z, GetLE(ob + 16, 8)) : 0;
        return k ? Str8F(arena, "object %.*s #%u", Str8Expand(k->name), (u32)GetLE(ob + 8, 4)) : Str8Lit("object");
    }
    case Z_RESOURCE:
        return Str8Lit("resource");
    case Z_REFERENCE: {
        u8 *ref = depth < 2 ? Rt_ReadBytes(p, arena, v, 24) : 0;
        return ref ? Str8F(arena, "reference: %.*s", Str8Expand(php_zval(p, z, arena, ref + 8, depth + 1)))
                   : Str8Lit("reference");
    }
    case Z_INDIRECT:
        return Str8Lit("indirect");
    case Z_PTR:
        return Str8Lit("pointer");
    }
    return Str8(0, 0);
}

/* what a chunk is, by its header: its type, if it is one of the engine's values; 0 if not */
internal u32 php_kind(u8 const *b, u32 got, u64 size) {
    if (got < 16)
        return 0;
    u32 refcount = (u32)GetLE(b, 4), type = b[4] & 0x0f;
    if (!refcount || refcount > (1u << 28))
        return 0;
    switch (type) {
    case Z_STRING: {
        u64 len = got >= 24 ? GetLE(b + 16, 8) : ~0ull;
        if (len > size || 24 + len + 1 > size)
            return 0;
        return 24 + len < got && b[24 + len] ? 0 : Z_STRING; /* its text ends in a 0 */
    }
    case Z_ARRAY:
        return size == 56 && got >= 56 ? Z_ARRAY : 0;
    case Z_OBJECT:
        return size >= PHP_OBJ_PROPS && got >= 40 && GetLE(b + 16, 8) && !(GetLE(b + 16, 8) & 7) ? Z_OBJECT : 0;
    case Z_REFERENCE:
        return size == 32 ? Z_REFERENCE : 0;
    }
    return 0;
}

internal void php_describe(Proc *p, Chunk const *chunks, u8 *const *bytes, u32 const *got, u32 n, Arena *arena,
                           Described *out) {
    Php *z = php_ctx(p);
    if (!z)
        return;
    for (u32 i = 0; i < n; i++) {
        Chunk const *c = &chunks[i];
        u8 const *b = bytes[i];
        u64 owner = php_data_owner(z, c->addr);
        if (owner) {
            u8 *ar = Rt_ReadBytes(p, arena, owner, 56);
            u32 flags = ar ? (u32)GetLE(ar + 8, 4) : 0;
            out[i].kind =
                ar ? Str8F(arena, "%s data (%u)", flags & PHP_PACKED ? "packed array" : "array", (u32)GetLE(ar + 28, 4))
                   : Str8Lit("array data");
            continue;
        }
        switch (php_kind(b, got[i], c->size)) {
        case Z_STRING: {
            String8 text;
            u64 len;
            out[i].kind = php_string(p, arena, c->addr, 40, &text, &len) ? Str8F(arena, "\"%.*s\"", Str8Expand(text))
                                                                         : Str8Lit("string");
            out[i].no_bytes = b_true;
            break;
        }
        case Z_ARRAY:
            out[i].kind =
                Str8F(arena, "%s (%u)", GetLE(b + 8, 4) & PHP_PACKED ? "packed array" : "array", (u32)GetLE(b + 28, 4));
            break;
        case Z_OBJECT: {
            PhpClass *k = php_class(p, z, GetLE(b + 16, 8));
            if (k)
                out[i].kind = k->name;
            break;
        }
        case Z_REFERENCE:
            out[i].kind = Str8Lit("reference");
            break;
        }
    }
}

/* ---- fields ---- */

#define PHP_AT(o)    Rt_PageAt(page, (o))
#define PHP_IN(o, l) Rt_PageHas(page, (o), (l))

internal u32 php_fields(Proc *p, Chunk const *c, PageView const *page, Arena *arena, ChunkField **out) {
    u64 base = page->base, from = page->from, to = page->to;
    u32 got = page->got;
    u8 const *bytes = page->bytes;
    Php *z = php_ctx(p);
    if (!z)
        return 0;
    RtFields f = { 0 };
    u64 owner = php_data_owner(z, c->addr);
    if (owner) {
        /* an array's data: its hash (a slot per bucket, twice over), then its buckets (value, hash, key),
         * or a packed one's values alone */
        u8 *ar = Rt_ReadBytes(p, arena, owner, 56);
        if (!ar)
            return 0;
        u32 flags = (u32)GetLE(ar + 8, 4), mask = (u32)GetLE(ar + 12, 4), used = (u32)GetLE(ar + 24, 4);
        u64 hash = (u64)(u32)(-(i32)mask) * 4;
        b32 packed = flags & PHP_PACKED;
        u32 each = packed ? 16 : 32;
        if (hash && PHP_IN(0, 4) && !packed)
            Rt_FieldAdd(&f, arena, 0, (u32)Min(hash, (u64)got),
                        Str8F(arena, "hash: %llu slots", (unsigned long long)hash / 4), 0);
        u64 first = from > hash ? (from - hash) / each : 0;
        for (u64 k = first; k < used && hash + k * each < to; k++) {
            u64 o = hash + k * each;
            if (!PHP_IN(o, each))
                continue;
            String8 key = Str8F(arena, "[%llu]", (unsigned long long)k);
            if (!packed) {
                u64 kstr = GetLE(PHP_AT(o) + 24, 8);
                String8 text;
                u64 len;
                key = kstr && php_string(p, arena, kstr, 40, &text, &len)
                          ? Str8F(arena, "[\"%.*s\"]", Str8Expand(text))
                          : Str8F(arena, "[%lld]", (long long)GetLE(PHP_AT(o) + 16, 8));
            }
            if (PHP_AT(o)[8] == Z_UNDEF) {
                Rt_FieldAdd(&f, arena, o, each, Str8F(arena, "%.*s: deleted", Str8Expand(key)), 0);
                continue;
            }
            Rt_FieldAdd(&f, arena, o, 16,
                        Str8F(arena, "%.*s => %.*s", Str8Expand(key), Str8Expand(php_zval(p, z, arena, PHP_AT(o), 0))),
                        0);
            if (!packed) {
                Rt_FieldAdd(&f, arena, o + 16, 8,
                            Str8F(arena, "%.*s: its hash 0x%llx", Str8Expand(key),
                                  (unsigned long long)GetLE(PHP_AT(o) + 16, 8)),
                            0);
                Rt_FieldAdd(&f, arena, o + 24, 8, Str8F(arena, "%.*s: its key ->", Str8Expand(key)), 0);
            }
        }
        *out = f.items;
        return f.count;
    }
    u8 const *head = base == 0 ? bytes : Rt_ReadBytes(p, arena, c->addr, 56);
    u32 kind = head ? php_kind(head, base == 0 ? got : 56, c->size) : 0;
    if (!kind)
        return 0;
    if (PHP_IN(0, 8)) {
        u32 type_info = (u32)GetLE(PHP_AT(0) + 4, 4);
        Rt_FieldAdd(&f, arena, 0, 4, Str8F(arena, "refcount %u", (u32)GetLE(PHP_AT(0), 4)), 0);
        Rt_FieldAdd(&f, arena, 4, 4,
                    Str8F(arena, "type %s, flags 0x%x",
                          kind == Z_STRING   ? "string"
                          : kind == Z_ARRAY  ? "array"
                          : kind == Z_OBJECT ? "object"
                                             : "reference",
                          (type_info >> 4) & 0x3f),
                    0);
    }
    switch (kind) {
    case Z_STRING: {
        u64 len = GetLE(head + 16, 8);
        if (PHP_IN(8, 8))
            Rt_FieldAdd(&f, arena, 8, 8, Str8F(arena, "its hash 0x%llx", (unsigned long long)GetLE(PHP_AT(8), 8)), 0);
        if (PHP_IN(16, 8))
            Rt_FieldAdd(&f, arena, 16, 8, Str8F(arena, "length %llu", (unsigned long long)len), 0);
        u64 lo = Max(from, 24ull), hi = Min(Min(to, 24 + len), base + got);
        if (lo < hi && lo >= base) {
            Rt_FieldAdd(&f, arena, lo, (u32)(hi - lo),
                        Str8F(arena, "text \"%.*s\"", Str8Expand(Rt_Text(arena, PHP_AT(lo), hi - lo, 80))), 0);
        }
        break;
    }
    case Z_ARRAY: {
        u32 flags = (u32)GetLE(head + 8, 4);
        if (PHP_IN(8, 4))
            Rt_FieldAdd(&f, arena, 8, 4, Str8F(arena, "flags 0x%x%s", flags, flags & PHP_PACKED ? " (packed)" : ""), 0);
        if (PHP_IN(12, 4))
            Rt_FieldAdd(&f, arena, 12, 4, Str8F(arena, "table mask 0x%x", (u32)GetLE(head + 12, 4)), 0);
        if (PHP_IN(16, 8))
            Rt_FieldAdd(&f, arena, 16, 8, Str8Lit("its data (after its hash) ->"), 0);
        if (PHP_IN(24, 8))
            Rt_FieldAdd(&f, arena, 24, 8,
                        Str8F(arena, "%u used, %u elements", (u32)GetLE(head + 24, 4), (u32)GetLE(head + 28, 4)), 0);
        if (PHP_IN(32, 8))
            Rt_FieldAdd(&f, arena, 32, 4,
                        PHP_IN(24, 8)
                            ? Str8F(arena, "%u used of %u", (u32)GetLE(head + 24, 4), (u32)GetLE(head + 32, 4))
                            : Str8F(arena, "%u places", (u32)GetLE(head + 32, 4)),
                        0);
        if (PHP_IN(40, 8))
            Rt_FieldAdd(&f, arena, 40, 8, Str8F(arena, "next index %lld", (long long)GetLE(head + 40, 8)), 0);
        if (PHP_IN(48, 8))
            Rt_FieldAdd(&f, arena, 48, 8, Str8Lit("destructor ->"), 0);
        break;
    }
    case Z_OBJECT: {
        PhpClass *k = php_class(p, z, GetLE(head + 16, 8));
        String8 cname = k ? k->name : Str8Lit("object");
        if (PHP_IN(8, 4))
            Rt_FieldAdd(&f, arena, 8, 4, Str8F(arena, "handle #%u", (u32)GetLE(head + 8, 4)), 0);
        if (PHP_IN(16, 8))
            Rt_FieldAdd(&f, arena, 16, 8, Str8F(arena, "class %.*s ->", Str8Expand(cname)), 0);
        if (PHP_IN(24, 8))
            Rt_FieldAdd(&f, arena, 24, 8, Str8Lit("handlers ->"), 0);
        if (PHP_IN(32, 8))
            Rt_FieldAdd(&f, arena, 32, 8, Str8Lit("dynamic properties ->"), 0);
        u32 slots = k ? k->prop_count : 0;
        for (u32 s = 0; s < slots; s++) {
            u64 o = PHP_OBJ_PROPS + (u64)s * 16;
            if (o + 16 > c->size || !PHP_IN(o, 16) || !k->props[s].size)
                continue;
            Rt_FieldAdd(&f, arena, o, 16,
                        Str8F(arena, "%.*s.%.*s = %.*s", Str8Expand(cname), Str8Expand(k->props[s]),
                              Str8Expand(php_zval(p, z, arena, PHP_AT(o), 0))),
                        0);
        }
        break;
    }
    case Z_REFERENCE:
        if (PHP_IN(8, 16))
            Rt_FieldAdd(&f, arena, 8, 16, Str8F(arena, "value: %.*s", Str8Expand(php_zval(p, z, arena, PHP_AT(8), 0))),
                        0);
        break;
    }
    *out = f.items;
    return f.count;
}

#undef PHP_AT
#undef PHP_IN

internal Runtime const Runtime_Php = {
    .name = "php",
    .language = "PHP",
    .read_max = 4096,
    .walk = php_walk,
    .describe = php_describe,
    .fields = php_fields,
};

HEAP_RUNTIME_EXPORT(Runtime_Php);
