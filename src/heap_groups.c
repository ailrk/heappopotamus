/*
 * The chunks in groups (a region's, a call site's), the rest of the memory in its own, and a group's chunks cut into buckets by
 * address, halved until each is small, the way they were cut before where that still does.
 */

#include "heap_build.h"

void Groups_BucketRange(String8 id, u64 *lo, u64 *end) {
    usize slash = Str8FindByteRev(id, '/');
    String8 range = slash == STR8_NOT_FOUND ? Str8(0, 0) : Str8Skip(id, slash + 1);
    *lo = Str8ToU64(Str8Eat(&range, '+'), 16);
    *end = *lo + Str8ToU64(range, 16);
}

u32 Groups_ChunkFrom(Chunk const *chunks, u32 n, u64 addr) {
    u32 lo = SortedFrom(chunks, n, addr, addr);
    return lo;
}

String8 Groups_RegionKey(Arena *arena, Mappings maps, Chunk const *c, String8 *name) {
    if (c->allocator) {
        /* another allocator's: its heap is one region, whatever mappings it is in; or in parts, by
         * what its runtime says its chunks are (GHC's generations) */
        Allocator const *a = Alloc_Get(c->allocator);
        Runtime const *rt = Runtime_Of(c->allocator);
        if (rt && rt->region && c->cls) {
            String8 part = rt->region(c->cls, arena, name);
            return Str8F(arena, "alloc-%.*s-%.*s", Str8Expand(a->name), Str8Expand(part));
        }
        *name = a->title;
        return Str8F(arena, "alloc-%.*s", Str8Expand(a->name));
    }
    Mapping *m = Maps_Find(maps, c->addr);
    if (!m) {
        *name = Str8Lit("unmapped");
        return Str8Lit("unmapped");
    }
    if (Str8Match(m->path, Str8Lit("[heap]"))) {
        *name = Str8Lit("[heap]");
        return Str8Lit("heap");
    }
    if (m->anonymous) {
        if (c->size >= KB(128)) {
            *name = Str8Lit("mmapped chunks");
            return Str8Lit("mmapped");
        }
        *name = Str8F(arena, "arena %llx", (unsigned long long)m->lo);
        return Str8F(arena, "arena-%llx", (unsigned long long)m->lo);
    }
    *name = Str8Lit("elsewhere");
    return Str8Lit("elsewhere");
}

String8 Groups_RegionShort(Arena *arena, String8 key, String8 name, ViewKind view) {
    if (view == View_Site)
        return Str8PrefixUtf8(name, 12);
    if (Str8Match(key, Str8Lit("heap")))
        return Str8Lit("[heap]");
    if (Str8HasPrefix(key, Str8Lit("arena-")))
        return Str8F(arena, "arena %.*s", Str8Expand(Str8Prefix(Str8Skip(key, 6), 6)));
    if (Str8HasPrefix(key, Str8Lit("alloc-"))) {
        String8 rest = Str8Skip(key, 6);
        usize dash = Str8FindByte(rest, '-');
        if (dash == STR8_NOT_FOUND)
            return rest.size > 12 ? Str8Prefix(rest, 12) : rest;
        String8 part = Str8Skip(rest, dash + 1);
        if (Str8HasPrefix(part, Str8Lit("gen")))
            return Str8F(arena, "gen %.*s", Str8Expand(Str8Skip(part, 3)));
        if (Str8HasPrefix(part, Str8Lit("thread"))) /* (whole: cut, two would be one) */
            return Str8FindSubstr(name, Str8Lit("main thread")) != STR8_NOT_FOUND
                       ? Str8Lit("main thread")
                       : Str8F(arena, "thread %.*s", Str8Expand(Str8Skip(part, 6)));
        return part.size > 12 ? Str8Prefix(part, 12) : part;
    }
    return key.size > 12 ? Str8Prefix(key, 12) : key;
}

/* ---- the rest of the memory: mappings without chunks ---- */

/* rwx of a mapping, as /proc says it */
internal String8 perms_text(Arena *arena, Mapping const *m) {
    return Str8F(arena, "%c%c%c", m->readable ? 'r' : '-', m->writable ? 'w' : '-', m->executable ? 'x' : '-');
}

void Groups_OfMappings(Arena *arena, Look const *look, Group *groups, u32 *count) {
    Mappings maps = look->maps;
    for (u32 i = 0; i < maps.count;) {
        Mapping *mp = &maps.maps[i];
        if (!mp->readable && !mp->writable && !mp->executable) {
            i++;
            continue;
        }
        /* a file's mappings together (skipping its guard gaps), as one */
        u64 lo = mp->lo, hi;
        u32 j = Look_MappingRun(maps, i, &hi);
        String8 perms = perms_text(arena, mp);
        for (u32 k = i + 1; k < j; k++) {
            Mapping *q = &maps.maps[k];
            if (!q->readable && !q->writable && !q->executable)
                continue;
            String8 more = perms_text(arena, q);
            if (Str8FindSubstr(perms, more) == STR8_NOT_FOUND)
                perms = Str8F(arena, "%.*s %.*s", Str8Expand(perms), Str8Expand(more));
        }
        if (Look_HoldsChunk(look->chunks, look->count, lo, hi)) {
            i = j;
            continue;
        }
        MappingSeen const *seen = &look->seen[i];
        String8 what = Str8(0, 0);
        for (u32 k = 0; k < look->says.region_count && !what.size; k++)
            if (lo >= look->says.regions[k].lo && lo < look->says.regions[k].hi)
                what = look->says.regions[k].name; /* a helper's name for it */
        if (!what.size)
            what = seen->runtime_name;
        if (what.size)
            ;
        else if (Str8Match(mp->path, Str8Lit("[stack]")))
            what = Str8Lit("[stack]  the main thread's stack");
        else if (Str8HasPrefix(mp->path, Str8Lit("[anon:")) && Str8Match(Str8Suffix(mp->path, 1), Str8Lit("]")))
            what = Str8Trim(Str8Prefix(Str8Skip(mp->path, 6), mp->path.size - 7)); /* named by the program (prctl) */
        else if (Str8HasPrefix(mp->path, Str8Lit("[")))
            what = mp->path; /* [heap] without chunks, [vdso], [vvar]... */
        else if (Str8FindSubstr(mp->path, Str8Lit("heappopotamus-ring")) != STR8_NOT_FOUND)
            what = Str8Lit("heappopotamus's ring");
        else if (mp->path.size)
            what = Str8PathBase(mp->path);
        else {
            /* anonymous: who mapped it, if the program was seen doing it; or a thread's stack */
            u32 sites = seen->mmaps, best = seen->mmap_site;
            b32 stack = seen->stack;
            /* right after a file's writable part: its zeroed data (.bss), past what the file holds */
            Mapping *before = i > 0 ? &maps.maps[i - 1] : 0;
            b32 bss = before && before->hi == lo && before->writable && before->path.size && before->path.str[0] != '[';
            if (stack)
                what = Str8Lit("a thread's stack");
            else if (bss && !sites)
                what = Str8F(arena, "%.*s's zeroed data (.bss)", Str8Expand(Str8PathBase(before->path)));
            else if (sites)
                what = sites == 1 ? Str8F(arena, "mapped by %.*s", Str8Expand(look->sites[best].name))
                                  : Str8F(arena, "mapped by %.*s, %u mmaps", Str8Expand(look->sites[best].name), sites);
            else
                what = Str8Lit("anonymous");
        }
        Group *g = &groups[(*count)++];
        MemZero(g, sizeof(*g));
        g->key = Str8F(arena, "map-%llx", (unsigned long long)lo);
        g->name = Str8F(arena, "%.*s  %.*s  %.*s", Str8Expand(what), Str8Expand(Map_SizeText(arena, hi - lo)),
                        Str8Expand(perms));
        g->bytes = hi - lo;
        g->first_addr = lo;
        g->mapping = b_true;
        i = j;
    }
}

/* room for one more bucket: a group has far fewer buckets than chunks, so their lists grow as they come
 * and are not made for a bucket a chunk (a million chunks, some thirty thousand buckets) */
internal u32 split_add(Arena *arena, Split *s) {
    if (s->count == s->cap) {
        u32 cap = s->cap ? s->cap * 2 : 16;
        String8 *ids = PushArrayNoZero(arena, String8, cap);
        u32 *first = PushArrayNoZero(arena, u32, cap), *n = PushArrayNoZero(arena, u32, cap);
        Range *ranges = PushArray(arena, Range, cap);
        if (s->count) {
            MemCopy(ranges, s->ranges, (usize)s->count * sizeof(Range));
            MemCopy(ids, s->ids, (usize)s->count * sizeof(String8));
            MemCopy(first, s->first, (usize)s->count * sizeof(u32));
            MemCopy(n, s->n, (usize)s->count * sizeof(u32));
        }
        s->ids = ids;
        s->first = first;
        s->n = n;
        s->ranges = ranges;
        s->cap = cap;
    }
    return s->count++;
}

/* The addresses a bucket is of: a range halved from a bigger one, so its span is a power of two and it begins at
 * a multiple of that. Of two such, one holds the other or they have nothing in common */
internal b32 range_holds(Range outer, Range inner) {
    return outer.span >= inner.span && (inner.lo & ~(outer.span - 1)) == outer.lo;
}

/* What a group is cut by: its chunks, and how it was cut in the build before. Cut by the chunks' number alone, a
 * bucket went, and two others came, with one chunk more, and whoever had it selected or was reading it lost it. So
 * one that was there stays: until it has SPLIT_AT chunks, twice what a new one may have; and what was cut is one
 * again only once it has no more than JOIN_AT. What the reader holds (`held`) is not cut or joined at all */
typedef struct {
    Arena *arena;
    Chunk const *chunks;
    Group *group;
    String8 key;
    Range const *was; /* the buckets it had, by address */
    u32 was_count;
    Range held[HELD_MAX];
    u32 held_count;
    Split *out;
} Cut;

/* the first of the buckets it had that begins at `at` or after */
internal u32 cut_was_from(Cut const *cut, u64 at) {
    return SortedFrom(cut->was, cut->was_count, lo, at);
}

/* is this range, with n chunks in it, to be one bucket? */
internal b32 cut_is_one(Cut const *cut, Range range, u32 n) {
    if (range.span <= 16)
        return b_true;
    for (u32 h = 0; h < cut->held_count; h++) {
        if (cut->held[h].lo == range.lo && cut->held[h].span == range.span)
            return n <= HELD_CHUNKS;
        if (range_holds(range, cut->held[h]))
            return b_false; /* down to it */
    }
    u32 from = cut_was_from(cut, range.lo), count = 0;
    b32 itself = b_false;
    for (u32 k = from; k < cut->was_count && count < 2 && range_holds(range, cut->was[k]); k++, count++)
        itself = cut->was[k].span == range.span;
    if (itself)
        return n <= SPLIT_AT;
    return n <= (count > 1 ? JOIN_AT : BUCKET_MAX);
}

internal void split_range(Cut *cut, u32 i0, u32 i1, Range range) {
    Group const *g = cut->group;
    if (cut_is_one(cut, range, i1 - i0)) {
        u32 b = split_add(cut->arena, cut->out);
        cut->out->ids[b] = Str8F(cut->arena, "%.*s/%llx+%llx", Str8Expand(cut->key), (unsigned long long)range.lo,
                                 (unsigned long long)range.span);
        cut->out->ranges[b] = range;
        cut->out->first[b] = i0;
        cut->out->n[b] = i1 - i0;
        return;
    }
    u64 half = range.span / 2, mid = range.lo + half;
    u32 at = i0, z = i1;
    while (at < z) {
        u32 k = (at + z) / 2;
        if (cut->chunks[g->chunks[k]].addr < mid)
            at = k + 1;
        else
            z = k;
    }
    if (at > i0)
        split_range(cut, i0, at, (Range){ range.lo, half });
    if (i1 > at)
        split_range(cut, at, i1, (Range){ mid, half });
}

/* the bucket with an id in a build: its range, if it is of the group `key`; false if none */
internal b32 held_range(Build *was, String8 id, String8 key, Range *range) {
    if (!was->made || !id.size)
        return b_false;
    if (Str8HasPrefix(id, Str8Lit("0x"))) {
        /* a chunk: the bucket it was in */
        i64 at = Look_ChunkAt(was->look->chunks, was->look->count, Str8ToU64(Str8Skip(id, 2), 16));
        if (at < 0)
            return b_false;
        id = was->buckets[was->bucket_of[at]].id;
    }
    BuiltBucket *bucket = Groups_BuiltFind(was, id);
    if (!bucket || !bucket->range.span || bucket->id.size <= key.size || !Str8HasPrefix(bucket->id, key) ||
        bucket->id.str[key.size] != '/')
        return b_false;
    *range = bucket->range;
    return b_true;
}

void Groups_Split(Arena *arena, Chunk const *chunks, Group *g, String8 key, Build *was, Visible const *vis,
                  u32 *cut_next, Split *out) {
    Cut cut = { .arena = arena, .chunks = chunks, .group = g, .key = key, .out = out };
    /* (looked for from where the last one was found: there are thousands of call sites, and they come in the same
     * order as before, but for a new one) */
    for (u32 i = 0; i < was->cut_count; i++) {
        u32 k = (*cut_next + i) % was->cut_count;
        if (Str8Match(was->cuts[k].key, key)) {
            cut.was = was->cuts[k].ranges;
            cut.was_count = was->cuts[k].count;
            *cut_next = k + 1;
            break;
        }
    }
    String8 looked_at[HELD_MAX] = { vis ? vis->sel : Str8(0, 0), vis ? vis->read : Str8(0, 0) };
    for (u32 k = 0; k < HELD_MAX && cut.was_count; k++)
        if (held_range(was, looked_at[k], key, &cut.held[cut.held_count]))
            cut.held_count++;

    /* from the smallest range that all of them are in; or from the bucket that was there and holds that, though
     * they have become fewer */
    u64 first = chunks[g->chunks[0]].addr, last = chunks[g->chunks[g->n - 1]].addr, span = 16;
    while (span && (first ^ last) >= span)
        span <<= 1;
    if (!span)
        span = 1ull << 63;
    Range all = { first & ~(span - 1), span };
    u32 after = SortedAfter(cut.was, cut.was_count, lo, all.lo);
    if (after && range_holds(cut.was[after - 1], all))
        all = cut.was[after - 1];
    split_range(&cut, 0, g->n, all);
}

/* A group's buckets when the look has an order of its own (a shape's): its chunks in that order, a
 * bucket a run of them in one row. Where a run is cut is the chunks' own to say (by their addresses, one
 * in sixteen may begin a bucket, once the one before has sixteen), not their count from the first: a list that grows at its head would
 * else have other chunks in every bucket at every look. A bucket is named by its first chunk */
internal int rank_cmp(void const *a, void const *b, void *ctx) {
    u32 const *rank = (u32 const *)ctx;
    u32 x = rank[*(u32 const *)a], y = rank[*(u32 const *)b];
    return x < y ? -1 : x > y;
}

void Groups_SplitInOrder(Arena *arena, Look const *look, Order const *ord, Group *g, String8 key, Split *s) {
    Sort(g->chunks, g->n, sizeof(u32), rank_cmp, ord->rank);
    for (u32 i = 0; i < g->n;) {
        u32 end = i + 1;
        for (; end < g->n && (end - i < 2 * BUCKET_MAX || ord->beside[g->chunks[i]]); end++) {
            u32 ci = g->chunks[end];
            u32 c0 = g->chunks[i];
            /* a tree's piece is a bucket, whole; else a run in one row, cut where an address says */
            if (ord->beside[c0] || ord->beside[ci]
                    ? ord->piece[ci] != ord->piece[c0] || !ord->beside[c0] || !ord->beside[ci]
                    : ord->row[ci] != ord->row[c0] ||
                          (end - i >= BUCKET_MAX / 2 &&
                           ((look->chunks[ci].addr >> 4) * 0x9E3779B97F4A7C15ull >> 40) % 16 == 0))
                break;
        }
        u32 b = split_add(arena, s);
        s->ids[b] = Str8F(arena, "%.*s/%llx+0", Str8Expand(key), (unsigned long long)look->chunks[g->chunks[i]].addr);
        s->first[b] = i;
        s->n[b] = end - i;
        i = end;
    }
}

BuiltBucket *Groups_BuiltFind(Build *b, String8 id) {
    if (!b->table_cap)
        return 0;
    u32 mask = b->table_cap - 1;
    for (u32 s = (u32)Str8Hash(id) & mask; b->table[s]; s = (s + 1) & mask)
        if (Str8Match(b->buckets[b->table[s] - 1].id, id))
            return &b->buckets[b->table[s] - 1];
    return 0;
}
