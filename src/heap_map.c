/*
 * The map: the live chunks as lopan's index (lopan docs/format.md), laid
 * out here, so lopan draws the boxes as given (`layout-given`) and runs no
 * layout of its own.
 *
 *   the program                       dir
 *     regions, or call sites          dir    (the view says which)
 *       buckets of addresses          file   its text: its chunks, one after another
 *         chunks                      chunk  a header, the first bytes, the pointers in it
 *     mappings                        file   (by region only) the rest of its memory: each
 *                                            mapping without chunks, as a box with its name
 *
 * A bucket is a range of addresses, aligned on its size, a power of two:
 * a region's range is halved until no half holds more than BUCKET_MAX
 * chunks. So a bucket keeps its name while what is around it changes.
 *
 * Pointers: every aligned word of a chunk (its first SCAN_MAX bytes) that
 * falls inside a live chunk is a pointer to it, as far as anyone can tell
 * from outside: an edge between the two chunks, and in the text a line
 * with the address, a mention lopan links to the chunk it points to. A
 * number that happens to look like an address is a pointer too, so the
 * mentions are marked as guesses.
 *
 * Boxes, in lopan's units (a character 1 wide, a line 2 high): a chunk is
 * a text leaf, CHUNK_COLS wide; a container has a title strip (HEAD) and
 * its children in columns, in address order, top to bottom and then
 * left to right, as many columns as make it about as wide as a screen.
 */

#define _GNU_SOURCE
#include "heap.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "heap_halts.h"
#include "heap_map.h"
#include "heap_spread.h"
#include "heap_rt.h"

global char const *g_kind_words[] = { "", "grew", "shrank", "new", "removed", "written", "busy" };

int Mark_Cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = ((Mark const *)a)->key, y = ((Mark const *)b)->key;
    return x < y ? -1 : x > y;
}

Mark *Mark_Find(Mark *marks, u32 n, u64 key) {
    u32 lo = SortedFrom(marks, n, key, key);
    return lo < n && marks[lo].key == key ? &marks[lo] : 0;
}

Map *Map_Make(void) {
    Arena *keep = ArenaAlloc(GB(4));
    Map *map = PushStruct(keep, Map);
    map->keep = keep;
    map->builds[0].arena = ArenaAlloc(GB(16));
    map->builds[1].arena = ArenaAlloc(GB(16));
    return map;
}

void Build_LetIndexGo(Build *b) {
    if (b->said.arena)
        OutRelease(&b->said);
    b->index = Str8(0, 0);
}

void Build_Say(Build *b, Out o) {
    b->said = o;
    b->index = OutString(&b->said);
    b->made = b->index.size != 0;
}

void Build_LetGo(Build *b) {
    Arena *arena = b->arena;
    Build_LetIndexGo(b);
    Look_Release(b->look);
    ArenaClear(arena);
    MemZero(b, sizeof(*b));
    b->arena = arena;
}

void Map_Forget(Map *map) {
    for (u32 i = 0; i < 2; i++)
        Build_LetGo(&map->builds[i]);
    MemZero(&map->last, sizeof(map->last));
}

void Map_Release(Map *map) {
    Types_Release(map);
    for (u32 i = 0; i < 2; i++) {
        Build_LetGo(&map->builds[i]);
        ArenaRelease(map->builds[i].arena);
    }
    ArenaRelease(map->keep);
}

/* ---- the tree being built (its nodes: heap_map.h) ---- */

/* of every chunk: where it is on the map. Small, as there is one for each chunk of the heap */
typedef struct {
    u32 group; /* its region or site */
    u32 bucket;
    u32 node;
    u32 shown; /* its Shown + 1; 0 while its bucket stands for it */
} ChunkInfo;

/* of a chunk shown (a node of its own): what was read of it, and what it is. Only those in sight are
 * shown, some thousands of a heap of any size, so this is not kept for every chunk */
typedef struct {
    u32 got; /* bytes read */
    u8 *bytes;
    ChunkRefs refs; /* which of its words may be pointers (Look_Refs); no bits: any */
    b32 late;       /* paused, and read after the pause began (not kept from before it) */
    Described desc; /* what its runtime says it is (heap_runtime.c) */
    String8 where;  /* the name its text was made with (its node's may be what it is, later) */
} Shown;

typedef struct {
    String8 key, name;
    String8 brief; /* a few letters of its name, where its first ones wouldn't do; else empty */
    u64 bytes;
    u64 used; /* how much of them is filled, where their runtime says it (Chunk.used); 0: it doesn't */
    u32 count;
    u64 first_addr;
    u32 *chunks; /* in address order */
    u32 n;
    u32 site;    /* by site: its site (the first found, if two have its name); else ~0 */
    b32 mapping; /* no chunks: a mapping of the program's other memory (N_Mapping) */
    b32 front;   /* before the others, whatever its address (its runtime says so: the stacks) */
} Group;

String8 Map_SizeText(Arena *arena, u64 n) {
    return Rt_SizeText(arena, n);
}

/* the addresses a bucket is of, from its id (`…/LO+SPAN`, in hex): LO and the first past them */
internal void bucket_range(String8 id, u64 *lo, u64 *end) {
    usize slash = Str8FindByteRev(id, '/');
    String8 range = slash == STR8_NOT_FOUND ? Str8(0, 0) : Str8Skip(id, slash + 1);
    *lo = Str8ToU64(Str8Eat(&range, '+'), 16);
    *end = *lo + Str8ToU64(range, 16);
}

/* the first chunk at or after addr (n if none): chunks sorted by address */
internal u32 chunk_from(Chunk const *chunks, u32 n, u64 addr) {
    u32 lo = SortedFrom(chunks, n, addr, addr);
    return lo;
}

/* the region a chunk is in: the main heap, a mapping of its own (a big
 * chunk, mmapped by malloc), a thread's arena, or somewhere else */
internal String8 region_key(Arena *arena, Mappings maps, Chunk const *c, String8 *name) {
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

/* a region's name in a few letters, the same from one build to the next (the window's stats key their
 * charts by it): "[heap]", "arena 7fffd0", "mmapped", "gen 0", "jemalloc"; a site's, cut */
internal String8 region_short(Arena *arena, String8 key, String8 name, ViewKind view) {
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

/* Each mapping of the program that holds no chunk, as a group of its own (Group.mapping): a
 * library (its mappings one, the file's), a stack, what the program mapped itself (with where
 * from, when it was seen doing it: Model_Mapped). Mappings with no access at all (guard pages,
 * room kept for an arena to grow into) are left out. Into groups[*count...]. */
internal void mapping_groups(Arena *arena, Look const *look, Group *groups, u32 *count) {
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

/* ---- buckets: a group's chunks halved by address until each is small ---- */

typedef struct {
    String8 *ids;
    u32 count, cap;
    u32 *first, *n; /* per bucket: position of its first chunk in the group, how many */
    Range *ranges;  /* and the addresses it is of; span 0: of none (a shape's) */
} Split;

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

internal BuiltBucket *built_find(Build *b, String8 id);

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
    BuiltBucket *bucket = built_find(was, id);
    if (!bucket || !bucket->range.span || bucket->id.size <= key.size || !Str8HasPrefix(bucket->id, key) ||
        bucket->id.str[key.size] != '/')
        return b_false;
    *range = bucket->range;
    return b_true;
}

/* a group's chunks, cut into buckets */
internal void split_group(Arena *arena, Chunk const *chunks, Group *g, String8 key, Build *was, Visible const *vis,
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

internal void split_order(Arena *arena, Look const *look, Order const *ord, Group *g, String8 key, Split *s) {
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

/* ---- the text of a chunk ---- */

typedef struct {
    u64 off, target;
    i64 to; /* the chunk */
} Ptr;

internal int ptr_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    i64 x = ((Ptr const *)a)->to, y = ((Ptr const *)b)->to;
    return x < y ? -1 : x > y;
}

/* a chunk's first line, into t: where it was allocated, its size, when, where it is
 * (a summary of a bucket is these lines alone) */
internal void head_line(Arena *arena, TextOut *t, Chunk const *c, String8 site) {
    String8 site_shown = Str8PrefixUtf8(site, 28);
    String8 born =
        c->born_ns == BORN_BEFORE ? Str8Lit("born before") : Str8F(arena, "born %.3fs", (f64)c->born_ns / 1e9);
    String8 head = Str8F(arena, "%.*s  %.*s  %.*s  0x%llx", Str8Expand(site_shown),
                         Str8Expand(Map_SizeText(arena, c->size)), Str8Expand(born), (unsigned long long)c->addr);
    t->line++;
    OutStr(&t->text, head);
    OutStr(&t->text, Str8Lit("\n"));
    Text_Paint(t, 1, (u32)site_shown.size, Paint_Keyword);
    usize addr_at = Str8FindByteRev(head, ' ') + 1;
    Text_Paint(t, (u32)addr_at + 1, (u32)(head.size - addr_at), Paint_Number);
}

/* The chunk's lines into t (t->line moves on), its mentions and edges; its node's id is `id`. A box
 * sized for more lines than it has (`fill`: its runtime's most) is filled: more of its bytes, then more
 * of its pointers, as much as was read and fits */
internal void chunk_text(Arena *arena, TextOut *t, Chunk const *chunks, u32 n, ChunkInfo *info, Shown *shown_of,
                         TNode *nodes, u32 ci, String8 site, u32 fill) {
    Chunk const *c = &chunks[ci];
    Shown *in = &shown_of[info[ci].shown - 1];
    String8 id = nodes[info[ci].node].id;
    ArenaTemp tmp = ScratchGet(&arena, 1);

    /* the header: site, size, when, where (what it is first, if its runtime says) */
    Described *d = &in->desc;
    /* read after a pause began (the program has gone on since): said on its first line, which adds no
     * line, so the box keeps its size as it opens */
    if (in->late)
        site = Str8F(tmp.arena, "%.*s (read in the pause)", Str8Expand(site));
    if (d->kind.size) {
        String8 kind = Str8PrefixUtf8(d->kind, 40);
        /* found by walking its runtime, no call site: what the runtime says it is, alone */
        b32 found = Look_Walked(site);
        String8 rest = found ? Str8Skip(site, Str8FindByte(site, ')') + 1) : site;
        String8 both = Str8F(tmp.arena, "%.*s%s%.*s", Str8Expand(kind), found ? "" : "  ", Str8Expand(rest));
        head_line(tmp.arena, t, c, both);
    } else {
        head_line(tmp.arena, t, c, site);
    }
    for (String8 rest = d->lines; rest.size;) {
        String8 line = Str8Eat(&rest, '\n');
        line = Str8PrefixUtf8(line, CHUNK_COLS);
        t->line++;
        OutStr(&t->text, line);
        OutStr(&t->text, Str8Lit("\n"));
        if (line.size && line.str[0] == '+')
            Text_Paint(t, 1, 5, Paint_Comment);
        else
            Text_Paint(t, 1, (u32)line.size, Paint_Comment);
    }

    /* the pointers in it */
    u32 words = in->got / 8;
    Ptr *ptrs = PushArrayNoZero(tmp.arena, Ptr, words + 1);
    u32 nptr = 0;
    for (u32 w = 0; w < words; w++) {
        u64 v = GetLE(in->bytes + w * 8, 8);
        if (v < chunks[0].addr || !Refs_May(in->refs.bits ? &in->refs : 0, 0, w * 8))
            continue;
        i64 to = Look_ChunkAt(chunks, n, v);
        if (to < 0 || (u32)to == ci)
            continue;
        ptrs[nptr++] = (Ptr){ (u64)w * 8, v, to };
    }

    /* how much is shown: the first bytes and pointers, and in a box with room for more, more */
    u32 shown = d->no_bytes ? 0 : Min(in->got, (u32)Min(c->size, (u64)HEX_BYTES));
    u32 ptr_lines = Min(nptr, (u32)PTR_LINES);
    if (fill) {
        u32 has = 1;
        for (String8 rest = d->lines; rest.size; has++)
            Str8Eat(&rest, '\n');
        has += (c->size && !in->got) + (shown + 15) / 16 + (c->size > shown && in->got && !d->no_bytes) + ptr_lines +
               (nptr > ptr_lines);
        u32 spare = fill > has ? fill - has : 0;
        u32 readable = d->no_bytes ? 0 : (u32)Min((u64)in->got, c->size);
        u32 more_rows = (readable - shown + 15) / 16, more_ptrs = nptr - ptr_lines;
        u32 to_ptrs = Min(more_ptrs, spare / 2);
        u32 to_rows = Min(more_rows, spare - to_ptrs);
        to_ptrs = Min(more_ptrs, spare - to_rows);
        shown = Min(readable, shown + to_rows * 16);
        ptr_lines += to_ptrs;
    }
    u8 *is_ptr = PushArray(tmp.arena, u8, shown / 8 + 1);
    for (u32 k = 0; k < nptr && ptrs[k].off < shown; k++)
        is_ptr[ptrs[k].off / 8] = 1;
    /* offsets as wide as the last shown needs (3 digits at least): the rows' columns move with it */
    u32 ow = 3;
    while (ow < 8 && shown > (1u << (4 * ow)))
        ow++;
    u32 hex0 = ow + 3, asc0 = ow + 53;

    /* the first bytes */
    if (c->size && !in->got) {
        t->line++;
        OutStr(&t->text, Str8Lit("(not readable)\n"));
        Text_Paint(t, 1, 14, Paint_Comment);
    }
    for (u32 off = 0; off < shown; off += 16) {
        char line[CHUNK_COLS + 16];
        MemSet(line, ' ', sizeof(line));
        snprintf(line, ow + 2, "+%0*x", (int)ow, off);
        line[ow + 1] = ' ';
        u32 row = Min(16u, shown - off);
        t->line++;
        for (u32 k = 0; k < row; k++) {
            u8 byte = in->bytes[off + k];
            u32 col = hex0 + k * 3 + (k >= 8);
            char hex[3];
            snprintf(hex, 3, "%02x", byte);
            line[col] = hex[0];
            line[col + 1] = hex[1];
            line[asc0 + k] = (byte >= 32 && byte < 127) ? (char)byte : '.';
        }
        u32 len = asc0 + row;
        OutStr(&t->text, Str8(line, len));
        OutStr(&t->text, Str8Lit("\n"));
        Text_Paint(t, 1, ow + 1, Paint_Comment);
        for (u32 k = 0; k < row; k++) {
            u32 col = hex0 + k * 3 + (k >= 8) + 1;
            if (is_ptr[(off + k) / 8])
                Text_Paint(t, col, 2, Paint_Type);
            else if (in->bytes[off + k] == 0)
                Text_Paint(t, col, 2, Paint_Comment);
        }
        Text_Paint(t, asc0 + 1, row, Paint_String);
    }
    if (c->size > shown && in->got && !d->no_bytes) {
        String8 more = Str8F(tmp.arena, "... %llu more bytes", (unsigned long long)(c->size - shown));
        t->line++;
        OutStr(&t->text, more);
        OutStr(&t->text, Str8Lit("\n"));
        Text_Paint(t, 1, (u32)more.size, Paint_Comment);
    }

    /* a line for each of the first pointers: the address is a mention of the chunk it points to */
    for (u32 k = 0; k < ptr_lines; k++) {
        Ptr *pt = &ptrs[k];
        Chunk const *to = &chunks[pt->to];
        String8 addr = Str8F(tmp.arena, "0x%llx", (unsigned long long)pt->target);
        String8 where = pt->target == to->addr
                            ? Str8Lit("")
                            : Str8F(tmp.arena, " (+%llu)", (unsigned long long)(pt->target - to->addr));
        String8 off = Str8F(tmp.arena, "+%03llx -> ", (unsigned long long)pt->off);
        String8 line = Str8F(tmp.arena, "%.*s%.*s%.*s", Str8Expand(off), Str8Expand(addr), Str8Expand(where));
        t->line++;
        OutStr(&t->text, line);
        OutStr(&t->text, Str8Lit("\n"));
        Text_Paint(t, 1, (u32)off.size - 4, Paint_Comment);
        String8 dst = nodes[info[pt->to].node].id;
        OutStr(&t->refs, Str8Lit("r\tuse\t"));
        OutField(&t->refs, id);
        OutF(&t->refs, "\t%u\t%u\t", t->line, (u32)off.size + 1);
        OutField(&t->refs, addr);
        OutStr(&t->refs, Str8Lit("\t"));
        OutField(&t->refs, dst);
        OutStr(&t->refs, Str8Lit("\tg\n"));
    }
    if (nptr > ptr_lines) {
        String8 more = Str8F(tmp.arena, "... %u more pointers", nptr - ptr_lines);
        t->line++;
        OutStr(&t->text, more);
        OutStr(&t->text, Str8Lit("\n"));
        Text_Paint(t, 1, (u32)more.size, Paint_Comment);
    }

    /* the edges: one per chunk pointed to, with how many times */
    Sort(ptrs, nptr, sizeof(Ptr), ptr_cmp, 0);
    for (u32 k = 0; k < nptr;) {
        u32 same = k;
        while (same < nptr && ptrs[same].to == ptrs[k].to)
            same++;
        OutStr(&t->edges, Str8Lit("e\tuse\t"));
        OutField(&t->edges, id);
        OutStr(&t->edges, Str8Lit("\t"));
        OutField(&t->edges, nodes[info[ptrs[k].to].node].id);
        OutF(&t->edges, "\t%u\tscan\n", same - k);
        k = same;
    }
    ScratchRelease(tmp);
}

/* ---- boxes ---- */

/* Boxes that stay put. A node is given a slot in its parent, as big as it
 * is or as it was: a box that shrinks keeps its room (unless it shrank to
 * less than SHRINK of it), one that grows takes GROW more than it needs.
 * A container keeps how tall its columns are and its gap while they still
 * fit. So a chunk coming or going moves nothing but its bucket, and lopan
 * gets only what changed (index-delta): positions are absolute, and one box
 * moving would move everything inside it. */
#define GROW   1.15
#define SHRINK 0.6

internal Place *place_find(Build *b, u64 key) {
    if (!key)
        return 0;
    u32 lo = SortedFrom(b->places, b->place_count, key, key);
    return lo < b->place_count && b->places[lo].key == key ? &b->places[lo] : 0;
}

internal f64 sticky(f64 was, f64 now) {
    if (was <= 0 || now < was * SHRINK)
        return now;
    if (now > was)
        return ceil(now * GROW);
    return was;
}

/* the children of node i in columns; its size from their slots (sizes first, for every node below).
 * The gap between children grows with the container, as lopan's own
 * layout makes it (lopan_layout.c, pack_gap), and the title strip with it:
 * a big region gets a title that can be read from far away. */
void Flow_Size(TNode *nodes, u32 i, Build *prev, u32 const *lines, Order const *ord) {
    TNode *p = &nodes[i];
    /* a bucket not shown has no nodes for its chunks (a chunk has one only once shown): they are counted */
    b32 counted = p->kind == N_Bucket && !p->promoted;
    Place *was = place_find(prev, p->key);
    if (p->kind == N_Chunk) {
        p->w = CHUNK_COLS + 4;
        p->h = 2.0 * p->lines + 2;
    } else if (p->kind == N_Type) {
        /* (as it was made) */
    } else if (p->kind == N_Mapping) {
        /* as wide as a chunk, taller the bigger it is: a line for each doubling from a page */
        f64 rows =
            Clamp(3.0, floor(log2(Max((f64)p->bytes, 4096.0) / 4096.0)) + 3, 24.0); /* tall enough for its name */
        p->w = CHUNK_COLS + 4;
        p->h = 2.0 * rows + 2;
    } else {
        /* its children: nodes, or for a bucket not shown its chunks as they would be (each as tall as
         * its lines), which have no nodes: a million of them cost more than all the rest */
        TNode few[BUCKET_MAX * 2];
        TNode *kids = &nodes[p->first];
        u32 count = p->count;
        ArenaTemp scratch = { 0 };
        if (p->kind == N_Bucket && !p->promoted) {
            count = p->nmembers;
            kids = few;
            if (count > ArrayCount(few)) {
                scratch = ScratchGet(0, 0);
                kids = PushArrayNoZero(scratch.arena, TNode, count);
            }
            for (u32 c = 0; c < count; c++) {
                kids[c].key = 0;
                kids[c].slot_w = CHUNK_COLS + 4;
                kids[c].slot_h = 2.0 * lines[p->members[c]] + 2;
            }
        }
        /* A site's (or a region's) box is at the least half as wide and a quarter as tall as the
         * biggest of them: a box is as big as its chunks are many, so a site of one chunk of 2 MB was a sliver with
         * no room for its name or a layer's colour, though it holds the most. Its chunks stay where they
         * are, in its corner; the rest of it is empty */
        if (p->kind == N_Root && !p->by_content) {
            f64 most_w = 0, most_h = 0;
            for (u32 c = 0; c < count; c++)
                if (kids[c].kind == N_Group) {
                    most_w = Max(most_w, kids[c].w);
                    most_h = Max(most_h, kids[c].h);
                }
            /* The least is kept from the build before while it is still between a third and three
             * quarters of the biggest's width (a sixth and three eighths of its height): taken anew at
             * every look, each step the biggest site grew by moved every other box, just when one
             * watches a leak. So all move once as the biggest grows by a half */
            if (!(p->least_w >= most_w / 3 && p->least_w <= most_w * 0.75))
                p->least_w = ceil(most_w / 2); /* (wider than tall: for its name) */
            if (!(p->least_h >= most_h / 6 && p->least_h <= most_h * 0.375))
                p->least_h = ceil(most_h / SITE_LEAST);
            for (u32 c = 0; c < count; c++)
                if (kids[c].kind == N_Group) {
                    kids[c].w = Max(kids[c].w, p->least_w);
                    kids[c].h = Max(kids[c].h, p->least_h);
                    kids[c].slot_w = Max(kids[c].slot_w, kids[c].w);
                    kids[c].slot_h = Max(kids[c].slot_h, kids[c].h);
                }
        }
        if (p->by_content) {
            /* (none so small beside the biggest that its name can't be read) */
            f64 most_w = 0, most_h = 0;
            for (u32 c = 0; c < count; c++) {
                most_w = Max(most_w, kids[c].w);
                most_h = Max(most_h, kids[c].h);
            }
            for (u32 c = 0; c < count; c++) {
                kids[c].w = Max(kids[c].w, ceil(most_w / 5));
                kids[c].h = Max(kids[c].h, ceil(most_h / 10));
                kids[c].slot_w = Max(kids[c].slot_w, kids[c].w);
                kids[c].slot_h = Max(kids[c].slot_h, kids[c].h);
            }
        }
        f64 area = 0, tallest = 0, lowest = 1e30;
        for (u32 c = 0; c < count; c++) {
            area += kids[c].slot_w * kids[c].slot_h;
            tallest = Max(tallest, kids[c].slot_h);
            lowest = Min(lowest, kids[c].slot_h);
        }
        /* by the area, no more than twice the smallest child; kept while near the area's, or while only
         * the smallest child holds it down: one small child coming or going (a bucket of one chunk)
         * moved every box in a region by the change */
        f64 by_area = Max((f64)GAP, floor(0.03 * sqrt(area) * 4 + 0.5) / 4), gap = by_area;
        if (count)
            gap = Max((f64)GAP, Min(gap, floor(2 * lowest * 4 + 0.5) / 4));
        if (was && was->gap < by_area * 1.5 && (gap < by_area || (gap < was->gap * 1.5 && gap > was->gap / 1.5)))
            gap = was->gap;
        /* columns about 1.5 times as wide as they are tall, all together */
        f64 column = Max(tallest, sqrt((area + count * gap * gap * 4) / 1.5));
        if (was && was->column >= tallest && column < was->column * 1.25 && column > was->column * 0.8)
            column = was->column;
        p->gap = gap;
        p->column = column;
        p->head = 2 * gap;
        f64 top = p->head + gap;
        if (p->across && count) {
            /* a piece of a tree: each chunk where the look has it, over the middle of what is under it
             * and a level under what it is under. Its box is from its leftmost chunk to its rightmost,
             * and as many levels tall as it has */
            p->gap = gap = GAP;
            p->head = 2 * gap;
            top = p->head + gap;
            f64 right = 0, bottom = 0;
            for (u32 c = 0; c < count; c++) {
                TNode *k = &kids[c];
                u32 ci = p->members[c];
                k->x = k->rx = gap + (ord->slot[ci] - p->at) * TREE_PITCH;
                k->y = k->ry = top + (ord->row[ci] - p->row) * p->pitch;
                k->col = c;
                right = Max(right, k->x + k->slot_w);
                bottom = Max(bottom, k->y + k->slot_h);
            }
            p->w = p->slot_w = right + gap;
            p->h = p->slot_h = bottom + gap;
            if (scratch.arena)
                ScratchRelease(scratch);
            return;
        }
        if (p->rows && count) {
            /* A tree's pieces: each where its chunks' slots and levels put it, so a piece is under the
             * one it hangs from, and beside those that hang with it */
            f64 right = 0, low = 0;
            for (u32 c = 0; c < count && kids[0].across; c++) {
                TNode *k = &kids[c];
                k->col = 0;
                k->x = k->rx = gap + k->at * TREE_PITCH;
                k->y = k->ry = top + k->row * p->pitch;
                right = Max(right, k->x + k->slot_w + gap);
                low = Max(low, k->y + k->slot_h + gap);
            }
            /* A chain's buckets: in cells all of one size, left to right and a line under the one
             * before, read as lines are. So many in a line as make it about as wide as tall, in steps
             * (2, 4, 8...) that change seldom. Filled from the end the chain does not grow at: a list
             * pushed at its head has its new nodes in the first line, filling it from the right, and
             * no bucket moves until a line is full; placed one after another from the head, every
             * bucket moved at every look */
            if (!kids[0].across) {
                f64 cell_w = 0, cell_h = 0;
                for (u32 c = 0; c < count; c++) {
                    cell_w = Max(cell_w, kids[c].slot_w);
                    cell_h = Max(cell_h, kids[c].slot_h);
                }
                /* in steps of a half more: the biggest bucket a chunk bigger or smaller moves none */
                f64 step_w = CHUNK_COLS + 4 + 2 * GAP, step_h = 16;
                while (step_w < cell_w)
                    step_w = ceil(step_w * 1.5);
                while (step_h < cell_h)
                    step_h = ceil(step_h * 1.5);
                cell_w = step_w;
                cell_h = step_h;
                u32 in_line = 1;
                while ((f64)in_line * in_line * cell_w < count * cell_h * 1.5 && in_line < count)
                    in_line *= 2;
                u32 lines_ = (count + in_line - 1) / in_line;
                for (u32 c = 0; c < count; c++) {
                    TNode *k = &kids[c];
                    u32 from_end = count - 1 - c;
                    u32 col = p->grows_first ? in_line - 1 - from_end % in_line : c % in_line;
                    u32 line = p->grows_first ? lines_ - 1 - from_end / in_line : c / in_line;
                    k->col = 0;
                    k->x = k->rx = gap + col * (cell_w + gap);
                    k->y = k->ry = top + line * (cell_h + gap);
                }
                right = gap + Min(in_line, count) * (cell_w + gap);
                low = top + lines_ * (cell_h + gap);
                if (p->grows_first && count > in_line)
                    right = gap + in_line * (cell_w + gap);
            }
            p->w = right;
            p->h = low;
            p->slot_w = was ? sticky(was->slot_w, p->w) : p->w;
            p->slot_h = was ? sticky(was->slot_h, p->h) : p->h;
            return;
        }

        /* each child in the column it was in (a new one in its neighbour's before it), the
         * columns as tall as they come; laid out afresh only when they grow too uneven */
        b32 keep = was != 0 && count > 0 && !counted;
        if (keep) {
            u32 col = 0;
            for (u32 c = 0; c < count; c++) {
                Place *kw = place_find(prev, kids[c].key);
                if (kw)
                    col = Max(col, kw->col);
                kids[c].col = col;
            }
            f64 y = top, tallest_col = 0, widest = 0, across = 0;
            for (u32 c = 0; c < count; c++) {
                if (c > 0 && kids[c].col != kids[c - 1].col) {
                    y = top;
                    across += widest + gap;
                    widest = 0;
                }
                y += kids[c].slot_h + gap;
                tallest_col = Max(tallest_col, y - top);
                widest = Max(widest, kids[c].slot_w);
            }
            across += widest;
            keep = tallest_col <= column * 1.5 + tallest;
            /* (by type a box may come to be a hundred times what it was: kept in their columns then, the others stand
             * in a strip beside it) */
            if (p->by_content)
                keep = keep && tallest_col < across && across < tallest_col * 4;
        }
        /* laid out afresh with a place kept (a bucket opening, its chunks taller than guessed): in
         * the room it had, the columns made taller before another is added. Wider, it would move all
         * to its right across the map; taller, only what is under it in its own column. But by type a map is
         * often opened as the program starts, with three boxes in it: in their room all that come later were a strip one
         * box wide. So there the columns become twice as tall at the most, and those of the whole map, which has nothing
         * to its right, hardly taller */
        f64 fair = column;
        b32 in_room = was != 0;
        for (u32 tries = 0; !keep && tries < 24; tries++) {
            f64 y = top, x = gap, colw = 0;
            u32 col = 0;
            for (u32 c = 0; c < count; c++) {
                if (y > top && y + kids[c].slot_h > top + column) {
                    col++;
                    y = top;
                    x += colw + gap;
                    colw = 0;
                }
                kids[c].col = col;
                y += kids[c].slot_h + gap;
                colw = Max(colw, kids[c].slot_w);
            }
            if (!in_room || x + colw + gap <= was->slot_w || col == 0)
                break;
            column *= 1.12;
            if (!lines && column > fair * (p->by_content ? 1.3 : 2)) {
                column = fair;
                in_room = b_false;
            }
            p->column = column;
        }
        f64 x = gap, y = top, colw = 0, bottom = y;
        for (u32 c = 0; c < count; c++) {
            TNode *k = &kids[c];
            if (c > 0 && k->col != kids[c - 1].col) {
                x += colw + gap;
                y = top;
                colw = 0;
            }
            k->x = k->rx = x; /* relative to the parent, until Flow_Place */
            k->y = k->ry = y;
            y += k->slot_h + gap;
            colw = Max(colw, k->slot_w);
            bottom = Max(bottom, y);
        }
        p->w = count ? x + colw + gap : 30;
        p->h = count ? bottom : 12;
        if (scratch.arena)
            ScratchRelease(scratch);
    }
    /* a bucket shown as a summary, placed the first time: room to open in (its chunks' lines are a
     * guess until read), so when it opens nothing around it moves */
    f64 room = !was && p->kind == N_Bucket && !p->promoted ? 1.2 : 1.0;
    p->slot_w = was ? sticky(was->slot_w, p->w) : ceil(p->w * room);
    p->slot_h = was ? sticky(was->slot_h, p->h) : ceil(p->h * room);
}

internal int place_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = ((Place const *)a)->key, y = ((Place const *)b)->key;
    return x < y ? -1 : x > y;
}

void Flow_Place(TNode *nodes, u32 i) {
    TNode *p = &nodes[i];
    for (u32 c = p->first; c < p->first + p->count; c++) {
        nodes[c].x += p->x;
        nodes[c].y += p->y;
        Flow_Place(nodes, c);
    }
}

void Flow_Keep(Build *b, TNode const *nodes, u32 node_count) {
    b->places = PushArrayNoZero(b->arena, Place, node_count);
    for (u32 i = 0; i < node_count; i++)
        if (nodes[i].key)
            b->places[b->place_count++] =
                (Place){ nodes[i].key, nodes[i].slot_w, nodes[i].slot_h, nodes[i].column, nodes[i].gap, nodes[i].col };
    Sort(b->places, b->place_count, sizeof(Place), place_cmp, 0);
}

/* ---- the build ---- */

internal String8 hash_hex(Arena *arena, String8 s) {
    return HashToHex(arena, HashBytes(s));
}

u64 Map_Clock(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64)ts.tv_sec * 1000 + (u64)ts.tv_nsec / 1000000;
}

internal int memo_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = ((Memo const *)a)->addr, y = ((Memo const *)b)->addr;
    return x < y ? -1 : x > y;
}

internal Memo *memo_find(Build *b, u64 addr) {
    u32 lo = SortedFrom(b->memos, b->memo_count, addr, addr);
    return lo < b->memo_count && b->memos[lo].addr == addr ? &b->memos[lo] : 0;
}

/* line i (0-based) of a text; empty past its end */
internal String8 line_of(String8 text, u32 i) {
    for (u32 k = 0; k < i && text.size; k++)
        Str8Eat(&text, '\n');
    usize nl = Str8FindByte(text, '\n');
    return nl == STR8_NOT_FOUND ? text : Str8Prefix(text, nl);
}

internal u32 line_count(String8 text) {
    u32 n = 0;
    for (usize i = 0; i < text.size; i++)
        n += text.str[i] == '\n';
    return n;
}

/* what changed in a chunk lately, as hunks of its bucket's lines: line by line when it has as many lines as before */
internal void chunk_hunks(Out *o, Memo *memo, u32 line0, u64 now) {
    if (!memo || now - memo->changed_ms > CHANGE_KEEP)
        return;
    u32 n_new = line_count(memo->text), n_old = line_count(memo->prev);
    if (!memo->prev.size) {
        OutF(o, "%u\t%u\t0\t\n", line0, line0 + n_new - 1); /* new */
        return;
    }
    if (n_new != n_old) {
        OutF(o, "%u\t%u\t0\t", line0, line0 + n_new - 1);
        OutField(o, memo->prev);
        OutStr(o, Str8Lit("\n"));
        return;
    }
    for (u32 i = 0; i < n_new; i++) {
        String8 a = line_of(memo->text, i), b = line_of(memo->prev, i);
        if (Str8Match(a, b))
            continue;
        OutF(o, "%u\t%u\t0\t", line0 + i, line0 + i);
        OutField(o, b);
        OutStr(o, Str8Lit("\n"));
    }
}

internal int group_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    Group const *x = (Group const *)a, *y = (Group const *)b;
    if (x->front != y->front)
        return x->front ? -1 : 1;
    if (x->first_addr != y->first_addr)
        return x->first_addr < y->first_addr ? -1 : 1;
    return Str8Cmp(x->key, y->key);
}

internal int group_name_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    return Str8Cmp(((Group const *)a)->key, ((Group const *)b)->key);
}

/* ---- what a view shows ---- */

internal int key_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = *(u64 const *)a, y = *(u64 const *)b;
    return x < y ? -1 : x > y;
}

internal b32 view_reads(Visible const *vis);

/* a bucket this big on screen shows its chunks, when the window does not say how big an open
 * box is (OPEN in its view): lopan opens one at 150 px times its interface scale (1 to 2) */
#define OPEN_PX     120.0
#define PROMOTE_MAX 40000 /* chunks shown at most: the buckets nearest the middle of the view first */
#define MARGIN      0.33  /* around the view, this much of it again on each side: shown ahead of a pan */
#define PROMOTE_AT                                                                                                     \
    2.5 /* a bucket shows its chunks once this many times as big as lopan opens a box: smaller, its
                           chunks are too small for lopan to draw, and it is better seen as a box with its name */
#define READ_PX                                                                                                        \
    4.0                  /* chunks get their text (lopan draws it, as bars at first) when a line is this high:
                           smaller, they are boxes with names, and lopan fetches no text to draw them */
#define MARGIN_STEP 8    /* buckets in the margin newly shown per build: the rest at the next ones */
#define PIECE_PX    24.0 /* a tree's pieces show their chunks once a chunk's place is this wide on screen */

/* the lines a chunk will have, before its memory is read: as if it held no pointer */
internal u32 est_lines(Chunk const *c) {
    u64 shown = Min(c->size, (u64)HEX_BYTES);
    /* pointers: about one in two words is (a guess on the high side: a box a little smaller than
     * guessed keeps its place, one bigger moves its neighbours) */
    u64 words = Min(c->size, (u64)SCAN_MAX) / 8, ptrs = (words + 1) / 2;
    u32 ptr_lines = (u32)Min(ptrs, (u64)PTR_LINES) + (ptrs > PTR_LINES ? 1 : 0);
    return 1 + (u32)((shown + 15) / 16) + (c->size > HEX_BYTES ? 1 : 0) + ptr_lines;
}

/* ---- how many lines a chunk's text has: as last made, else as its runtime guesses, else from its size ---- */

internal u32 *lines_slot(Map *map, u64 addr, b32 make) {
    if (!map->seen_cap) {
        if (!make)
            return 0;
        map->seen_cap = 1 << 12;
        map->seen_addr = PushArray(map->keep, u64, map->seen_cap);
        map->seen_lines = PushArray(map->keep, u32, map->seen_cap);
    }
    if (make && (map->seen_count + 1) * 2 > map->seen_cap) {
        /* grown: in the map's arena, which only grows (a few MB at most for a large heap) */
        u32 cap = map->seen_cap * 2;
        u64 *addrs = PushArray(map->keep, u64, cap);
        u32 *lines = PushArray(map->keep, u32, cap);
        for (u32 i = 0; i < map->seen_cap; i++) {
            if (!map->seen_addr[i])
                continue;
            u32 k = (u32)((map->seen_addr[i] * 0x9e3779b97f4a7c15ull) >> 32) & (cap - 1);
            while (addrs[k])
                k = (k + 1) & (cap - 1);
            addrs[k] = map->seen_addr[i];
            lines[k] = map->seen_lines[i];
        }
        map->seen_addr = addrs;
        map->seen_lines = lines;
        map->seen_cap = cap;
    }
    u32 mask = map->seen_cap - 1;
    for (u32 k = (u32)((addr * 0x9e3779b97f4a7c15ull) >> 32) & mask;; k = (k + 1) & mask) {
        if (map->seen_addr[k] == addr)
            return &map->seen_lines[k];
        if (!map->seen_addr[k]) {
            if (!make || map->seen_count >= (1u << 22))
                return 0;
            map->seen_addr[k] = addr;
            map->seen_count++;
            return &map->seen_lines[k];
        }
    }
}

internal void lines_keep(Map *map, u64 addr, u32 lines) {
    u32 *slot = lines_slot(map, addr, b_true);
    if (slot)
        *slot = lines;
}

/* the most lines its runtime says such a chunk of its own has (0: it does not say): its box is never smaller,
 * so a block that fills and empties (GHC's nursery) keeps its size and moves nothing */
internal u32 lines_most(Look const *look, Chunk const *c) {
    if (!c->allocator)
        return 0; /* one of malloc's, a runtime's or not: as tall as its text */
    Runtime const *rt = Look_RuntimeOf(look, c->allocator);
    return rt && rt->lines_hint ? rt->lines_hint(c) : 0;
}

internal u32 lines_known(Map *map, Look const *look, Chunk const *c) {
    u32 *slot = lines_slot(map, c->addr, b_false);
    u32 most = lines_most(look, c);
    if (slot && *slot)
        return Max(*slot, most);
    return most ? most : est_lines(c);
}

typedef struct {
    f64 x, y, w, h;
    u32 count;
    b32 selected;
    b32 was;   /* shown in the build before */
    b32 piece; /* a piece of a tree */
} BucketBox;

typedef struct {
    f64 distance;
    u32 bucket;
} Near;

internal int near_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    f64 x = ((Near const *)a)->distance, y = ((Near const *)b)->distance;
    return x < y ? -1 : x > y;
}

/* Which buckets show their chunks, given what is in view:
 *   the selection's, always (lopan keeps nothing of a node dropped, so a demoted selection is lost)
 *   those in view and big enough there to be open, all at once
 *   those in a margin around the view (MARGIN of it), to have them when it pans: those already
 *   shown stay, and MARGIN_STEP more each build, nearest first, so a zoom does not bring in a
 *   screenful of buckets around it in one go (each a text lopan must fetch)
 * nearest the middle first, up to PROMOTE_MAX chunks. *pending: margin buckets still to come.
 * No view: all of them. */
internal void decide(Arena *arena, BucketBox const *bx, u32 n, Visible const *vis, u8 *shown, b32 *pending) {
    *pending = b_false;
    if (!vis) {
        for (u32 i = 0; i < n; i++)
            shown[i] = 1;
        return;
    }
    f64 mx = (vis->x1 - vis->x0) * MARGIN, my = (vis->y1 - vis->y0) * MARGIN;
    f64 cx = (vis->x0 + vis->x1) / 2, cy = (vis->y0 + vis->y1) / 2;
    f64 open = vis->open > 0 ? vis->open : OPEN_PX;
    ArenaTemp t = ScratchGet(&arena, 1);
    Near *near = PushArrayNoZero(t.arena, Near, n + 1);
    u32 count = 0, budget = PROMOTE_MAX;
    for (u32 i = 0; i < n; i++) {
        BucketBox const *b = &bx[i];
        shown[i] = 0;
        if (b->selected) {
            shown[i] = 1;
            budget = budget > b->count ? budget - b->count : 0;
            continue;
        }
        /* (a tree's pieces also all at once, by how big a chunk is on screen: by its own size a piece
         * of three opened long after one of thirty) */
        if (sqrt(b->w * b->h) * vis->scale < open * PROMOTE_AT && !(b->piece && TREE_PITCH * vis->scale >= PIECE_PX))
            continue;
        b32 in_view = b->x < vis->x1 && b->x + b->w > vis->x0 && b->y < vis->y1 && b->y + b->h > vis->y0;
        b32 in_margin =
            b->x < vis->x1 + mx && b->x + b->w > vis->x0 - mx && b->y < vis->y1 + my && b->y + b->h > vis->y0 - my;
        if (!in_margin)
            continue;
        /* in view, or kept: first (class 0); new in the margin: after (class 1), a few a build */
        f64 dx = b->x + b->w / 2 - cx, dy = b->y + b->h / 2 - cy;
        f64 cls = in_view || b->was ? 0 : 1e300;
        near[count++] = (Near){ cls + dx * dx + dy * dy, i };
    }
    Sort(near, count, sizeof(Near), near_cmp, 0);
    u32 step = MARGIN_STEP;
    for (u32 k = 0; k < count && bx[near[k].bucket].count <= budget; k++) {
        if (near[k].distance >= 1e300) {
            if (!step) {
                *pending = b_true;
                break;
            }
            step--;
        }
        shown[near[k].bucket] = 1;
        budget -= bx[near[k].bucket].count;
    }
    ScratchRelease(t);
}

b32 Map_ViewChanges(Map *map, Visible const *vis) {
    Build *b = &map->builds[map->cur];
    if (b->by_type)
        return Types_ViewChanges(b, vis);
    if (!b->bucket_count)
        return b_false;
    ArenaTemp t = ScratchGet(0, 0);
    BucketBox *bx = PushArrayNoZero(t.arena, BucketBox, b->bucket_count);
    i64 sel = -1;
    u64 sel_addr = 0;
    if (vis && vis->sel.size && Str8HasPrefix(vis->sel, Str8Lit("0x"))) {
        i64 ci = Look_ChunkAt(b->look->chunks, b->look->count, Str8ToU64(Str8Skip(vis->sel, 2), 16));
        if (ci >= 0) {
            sel = b->bucket_of[ci];
            sel_addr = b->look->chunks[ci].addr;
        }
    }
    if (sel_addr != b->sel_addr) {
        /* another chunk selected: what it points to is to be shown, and that is known by reading it */
        ScratchRelease(t);
        return b_true;
    }
    b32 other_picked = b_false; /* another bucket selected: who holds it is to be said */
    for (u32 i = 0; i < b->bucket_count; i++) {
        BuiltBucket *bk = &b->buckets[i];
        b32 picked = vis && Str8Match(bk->id, vis->sel);
        other_picked |= picked && b->look->held_by && b->sel_bucket != Str8Hash(bk->id);
        b32 selected = sel == (i64)i || picked || b->linked[i];
        bx[i] = (BucketBox){ bk->x, bk->y, bk->w, bk->h, bk->count, selected, bk->promoted, bk->piece };
    }
    u8 *shown = PushArray(t.arena, u8, b->bucket_count);
    b32 pending = b_false;
    decide(t.arena, bx, b->bucket_count, vis, shown, &pending);
    b32 differs = other_picked || (view_reads(vis) != b->texts && b->promoted > 0);
    for (u32 i = 0; i < b->bucket_count && !differs; i++)
        differs = (b32)shown[i] != b->buckets[i].promoted;
    ScratchRelease(t);
    return differs;
}

/* Close enough for chunks to be read: a line of text (2 map units) at least READ_PX high, times
 * lopan's interface scale (its OPEN is 150 px times that). Farther, a chunk is a box with its name:
 * lopan draws a text leaf's lines even far away, as grey bars, and fetches its text to know them,
 * a round trip for every bucket on screen. No view: always. */
internal b32 view_reads(Visible const *vis) {
    if (!vis)
        return b_true;
    f64 ui = vis->open > 0 ? vis->open / 150.0 : 1.0;
    return vis->scale * 2 >= READ_PX * ui;
}

void Map_SetRelative(Map *map, b32 relative) {
    map->relative = relative;
}

/* The buckets the chunk `ci` points into, marked in `linked` (by bucket, from `first`), LINKS_MAX at
 * most and those of its first words first: the selected chunk's. They are shown with it, so that its
 * links are to chunks and can be followed one after another, however far apart memory has them; a link
 * into a bucket not shown is to the bucket, and the chain is lost there. Its bytes are read for this
 * (the same the map reads of a chunk shown: its first kilobyte) */
internal void links_of(Look const *look, Memory *memory, Chunk const *chunks, u32 n, ChunkInfo const *info, u32 ci,
                       u32 first, u8 *linked) {
    ArenaTemp t = ScratchGet(0, 0);
    u64 addr = chunks[ci].addr;
    u32 len = (u32)Min(chunks[ci].size, (u64)SCAN_MAX), got = 0, links = 0;
    u8 *bytes = PushArrayNoZero(t.arena, u8, len + 8);
    b32 late = b_false;
    memory->read(memory, &addr, &bytes, &len, &got, &late, 1);
    ChunkRefs *refs = Look_Refs(look, memory->live, t.arena, 0, ci, &bytes, &got, 1);
    for (u32 off = 0; off + 8 <= got && links < LINKS_MAX; off += 8) {
        i64 to = Refs_May(refs, 0, off) ? Look_ChunkAt(chunks, n, GetLE(bytes + off, 8)) : -1;
        if (to < 0 || info[to].bucket == info[ci].bucket || linked[info[to].bucket - first])
            continue;
        linked[info[to].bucket - first] = 1;
        links++;
    }
    ScratchRelease(t);
}

/* ---- the layers ---- */

/* the middle one of n numbers (v is put in disorder) */
internal u64 middle_of(u64 *v, u32 n) {
    u32 lo = 0, hi = n - 1, want = n / 2;
    while (lo < hi) {
        u64 pivot = v[lo + (hi - lo) / 2];
        u32 i = lo, j = hi;
        while (i <= j) {
            while (v[i] < pivot)
                i++;
            while (v[j] > pivot)
                j--;
            if (i <= j) {
                u64 swap = v[i];
                v[i] = v[j];
                v[j] = swap;
                i++;
                if (!j)
                    break;
                j--;
            }
        }
        if (want <= j)
            hi = j;
        else if (want >= i)
            lo = i;
        else
            break;
    }
    return v[want];
}

/* the first `digits` digits of a number and noughts after. A tint goes by the rank of a value among the
 * different values there are: with few different ones, a site of 60 KB and one of 2 MB are far apart,
 * where among a thousand buckets' exact sizes they would be the two darkest and look the same. And a
 * value that creeps does not change at every look */
u64 Map_Rounded(u64 v, u32 digits) {
    u64 unit = 1, top = digits == 1 ? 10 : 100;
    while (v / unit >= top)
        unit *= 10;
    return v / unit * unit;
}

internal GrowRow *grow_row(Map *map, u64 key, b32 make) {
    /* (looked for from where the last one was found: they are asked for in the order they came) */
    for (u32 i = 0; i < map->grow_count; i++) {
        u32 at = (map->grow_next + i) % map->grow_count;
        if (map->grow[at].key == key) {
            map->grow_next = at + 1;
            return &map->grow[at];
        }
    }
    if (!make || map->grow_count >= 4096)
        return 0; /* (thousands of regions: those past them have no growth told) */
    if (map->grow_count == map->grow_cap) {
        u32 cap = map->grow_cap ? map->grow_cap * 2 : 64;
        GrowRow *more = PushArray(map->keep, GrowRow, cap);
        if (map->grow_count)
            MemCopy(more, map->grow, (usize)map->grow_count * sizeof(GrowRow));
        map->grow = more;
        map->grow_cap = cap;
    }
    GrowRow *row = &map->grow[map->grow_count++];
    MemZero(row, sizeof(*row));
    row->key = key;
    return row;
}

GrowNow Grow_Begin(Map *map, u64 serial) {
    /* (one look built again, as in a pause, is said as at the moment it was first built: its values are
     * of then, and the clock going on changes none of them) */
    b32 fresh = serial + 1 != map->grow_serial;
    u64 now = fresh || !map->grow_now ? Map_Clock() : map->grow_now;
    if (fresh)
        map->grow_now = now;
    b32 tick = fresh && (!map->grow_ticks || now - map->grow_ms[map->grow_ticks - 1] >= GROW_STEP);
    if (tick) {
        if (map->grow_ticks == GROW_TICKS) {
            MemMove(map->grow_ms, map->grow_ms + 1, (GROW_TICKS - 1) * sizeof(u64));
            for (u32 i = 0; i < map->grow_count; i++) {
                MemMove(map->grow[i].low, map->grow[i].low + 1, (GROW_TICKS - 1) * sizeof(u64));
                MemMove(map->grow[i].high, map->grow[i].high + 1, (GROW_TICKS - 1) * sizeof(u64));
            }
            map->grow_ticks--;
        }
        for (u32 i = 0; i < map->grow_count; i++)
            map->grow[i].low[map->grow_ticks] = map->grow[i].high[map->grow_ticks] = 0;
        map->grow_ms[map->grow_ticks++] = now;
    }
    if (fresh)
        map->grow_serial = serial + 1;
    /* over how long: from the oldest moment kept; under one step of it, nothing is known yet */
    u64 over_ms = map->grow_ticks ? now - map->grow_ms[0] : 0;
    return (GrowNow){ fresh && map->grow_ticks, tick, over_ms >= GROW_STEP, over_ms };
}

void Grow_Hold(Map *map, GrowNow const *now, u64 key, u64 bytes) {
    GrowRow *row = now->fresh ? grow_row(map, key, b_true) : 0;
    if (!row)
        return;
    u32 at = map->grow_ticks - 1;
    row->low[at] = now->tick ? bytes : Min(row->low[at], bytes);
    row->high[at] = now->tick ? bytes : Max(row->high[at], bytes);
}

u64 Grow_Gained(Map *map, u64 key) {
    GrowRow *row = grow_row(map, key, b_false);
    if (!row)
        return 0;
    u32 ends = Min(3u, (map->grow_ticks + 1) / 2);
    u64 was = ~0ull, is = ~0ull, fall = 0, top = 0;
    for (u32 k = 0; k < map->grow_ticks; k++) {
        if (k < ends)
            was = Min(was, row->low[k]);
        if (k + ends >= map->grow_ticks)
            is = Min(is, row->low[k]);
        /* (from the most of a step before to the least of this one: within one step it is not
         * known which came first, and a step up would be taken for a fall) */
        if (top > row->low[k])
            fall = Max(fall, top - row->low[k]);
        top = Max(top, row->high[k]);
    }
    /* and a four-hundredth of what it holds, or 64 KB, at the least: less is a chunk or two more in a
     * site of hundreds, and among few values a little is shaded as much (a hundredth hid a site of
     * 5,000 chunks that takes one more every second) */
    return is > was && is - was > fall && ((is - was) * 400 >= is || is - was >= KB(64)) ? is - was : 0;
}

/* what a box is, in people's words (lopan's attribute `what`): its kind (`dir`, `file`) only says how it is
 * drawn. A chunk's kind says it already */
internal String8 what_it_is(TNode const *nd) {
    switch (nd->kind) {
    case N_Root:
        return Str8Lit("program");
    case N_Group:
        if (Str8Match(nd->id, Str8Lit("site-" SITE_STACKS)))
            return Str8Lit("stacks");
        if (Str8Match(nd->id, Str8Lit("site-(found)")))
            return Str8Lit("chunks"); /* who allocated them is not known */
        return Str8HasPrefix(nd->id, Str8Lit("site-")) ? Str8Lit("call site") : Str8Lit("region");
    case N_Bucket:
        return Str8Lit("block");
    case N_Mapping:
        return Str8Lit("mapping");
    default:
        return Str8(0, 0);
    }
}

u32 Map_TextsPages(Map const *map) {
    return map->texts_pages;
}

u32 Map_FoundPages(Map const *map) {
    return map->found_pages;
}

void Map_SetFoundPages(Map *map, u32 pages) {
    map->found_pages = pages;
}

void Map_SetHalts(Map *map, b32 can) {
    map->halts = can;
}

void Map_SetTextsPages(Map *map, u32 pages) {
    map->texts_pages = pages;
}

void Map_SetLit(Map *map, MapLit lit) {
    map->lit = lit;
}

u8 *Map_LitChunks(Map const *map, Arena *arena, Look const *look) {
    u8 *is = map->lit.count ? PushArray(arena, u8, look->count + 1) : 0;
    /* (both by address: once through) */
    for (u32 i = 0, at = 0; is && i < look->count && at < map->lit.count; i++) {
        while (at < map->lit.count && map->lit.addrs[at] < look->chunks[i].addr)
            at++;
        is[i] = at < map->lit.count && map->lit.addrs[at] == look->chunks[i].addr &&
                map->lit.borns[at] == look->chunks[i].born_ns;
    }
    return is;
}

void Lit_Say(Out *o, String8 id, u64 lit, u64 bytes) {
    if (!lit || !bytes)
        return;
    OutStr(o, Str8Lit("a\t"));
    OutField(o, id);
    OutF(o, "\tlit\t%.4g\n", Clamp(0.001, (f64)lit / (f64)bytes, 1.0));
}

void Map_RootTabs(Map const *map, Out *o) {
    if (!map->texts_pages)
        return;
    OutStr(o, Str8Lit("a\t.\ttabs\t"));
    if (map->found_pages) /* (first: who has just looked for something opens on it) */
        OutF(o, TAB_FOUND "\\t%u\\t\\tpanel parts\\n", map->found_pages);
    OutF(o, TAB_TEXTS "\\t%u\\t\\tpanel parts%s\n", map->texts_pages,
         map->halts ? "\\n" TAB_HALT "\\t1\\t\\ttint" : "");
}

/* a node's bytes can be read a page at a time: in a tab of the editor's, with a panel beside it; and as
 * `pages`, for a lopan from before there were tabs. A box of chunks has their values, too */
internal void pages_say(Out *o, String8 id, u64 bytes, u32 chunks, b32 halts) {
    unsigned long long pages = (bytes + PAGE_BYTES - 1) / PAGE_BYTES;
    OutStr(o, Str8Lit("a\t"));
    OutField(o, id);
    OutF(o, "\tpages\t%llu\n", pages);
    /* a tab's NAME PAGES SAYS FLAGS, escaped once more as one field */
    OutStr(o, Str8Lit("a\t"));
    OutField(o, id);
    OutF(o, "\ttabs\t" TAB_BYTES "\\t%llu\\t\\tpanel tint parts aside", pages);
    if (chunks)
        OutF(o, "\\n" TAB_VALUES "\\t%u\\t\\tpanel tint parts", (chunks + VALUES_ROWS - 1) / VALUES_ROWS);
    if (halts)
        OutStr(o, Str8Lit("\\n" TAB_HALT "\\t1\\t\\ttint"));
    OutStr(o, Str8Lit("\n"));
}

/* `a ID LAYER VALUE` */
void Layer_Value(Out *o, String8 id, char const *layer, u64 value) {
    OutStr(o, Str8Lit("a\t"));
    OutField(o, id);
    OutF(o, "\t%s\t%llu\n", layer, (unsigned long long)value);
}

#define DOTS_BLOCKS 1000 /* a site of more blocks: how tight they are and what is a copy each says only from near */

/* of some chunks: how many are copies of another one, zeros, or could not be counted (heap_copies.c) */
typedef struct {
    u32 count, copies, zeros, not_counted, before; /* before: they were there before heappopotamus looked */
    u64 bytes, copy_bytes, zero_bytes;
} CopySums;

internal CopySums copies_sum(Look const *look, u8 const *copy_of, u32 const *of, u32 count) {
    CopySums s = { .count = count };
    for (u32 k = 0; k < count; k++) {
        Chunk const *c = &look->chunks[of[k]];
        u8 is = copy_of[of[k]];
        s.bytes += c->size;
        s.copies += is == COPY_YES;
        s.copy_bytes += is == COPY_YES ? c->size : 0;
        s.zeros += is == COPY_ZERO;
        s.zero_bytes += is == COPY_ZERO ? c->size : 0;
        s.not_counted += is == COPY_NOT;
        s.before += c->born_ns == BORN_BEFORE && !c->allocator;
    }
    return s;
}

/* of a hundred of their bytes, those of copies: 1 for the least, and 100 for all of them alone */
internal u64 copies_share(CopySums s) {
    u64 share = (s.copy_bytes * 100 + s.bytes / 2) / Max(s.bytes, 1ull);
    return s.copy_bytes == s.bytes ? 100 : Clamp(1ull, share, 99ull);
}

/* On a site's card. Of chunks that were there before, malloc's size is known and not what was asked for: what stands behind a
 * text there keeps two that say the same from being alike */
internal String8 copies_say(Arena *arena, Look const *look, CopySums s) {
    if (!s.copies && s.zeros < 2)
        return Str8(0, 0);
    ArenaTemp t = ScratchGet(&arena, 1);
    Out o = OutMake();
    if (s.copies && s.count == 1)
        OutStr(&o, Str8Lit("A copy of another chunk"));
    else if (s.copies == s.count)
        OutF(&o, "All of its %.*s chunks are copies of another: %.*s", Str8Expand(Types_Number(t.arena, s.count)),
             Str8Expand(Map_SizeText(t.arena, s.bytes)));
    else if (s.copies)
        OutF(&o, "%.*s of its %.*s chunks %s of another: %.*s of %.*s, %llu %%",
             Str8Expand(Types_Number(t.arena, s.copies)), Str8Expand(Types_Number(t.arena, s.count)),
             s.copies == 1 ? "is a copy" : "are copies", Str8Expand(Map_SizeText(t.arena, s.copy_bytes)),
             Str8Expand(Map_SizeText(t.arena, s.bytes)), (unsigned long long)copies_share(s));
    if (s.zeros > 1 && s.zeros == s.count)
        OutF(&o, "All of its %.*s chunks are zeros: %.*s", Str8Expand(Types_Number(t.arena, s.zeros)),
             Str8Expand(Map_SizeText(t.arena, s.zero_bytes)));
    else if (s.zeros > 1)
        OutF(&o, "%s%.*s%s all zeros: %.*s", s.copies ? "; " : "", Str8Expand(Types_Number(t.arena, s.zeros)),
             s.copies ? " are" : " of its chunks are", Str8Expand(Map_SizeText(t.arena, s.zero_bytes)));
    if (look->unheld_age_ms >= 2000)
        OutF(&o, ", %llu s ago", (unsigned long long)(look->unheld_age_ms / 1000));
    OutStr(&o, Str8Lit("."));
    if (s.before)
        OutStr(&o,
               Str8Lit(" There may be more: what was there before heappopotamus looked is known only as big as malloc "
                       "made it."));
    if (s.not_counted)
        OutF(&o, " %.*s could not be counted.", Str8Expand(Types_Number(t.arena, s.not_counted)));
    String8 says = Str8Copy(arena, OutString(&o));
    OutRelease(&o);
    ScratchRelease(t);
    return says;
}

/* how tight these chunks lie, given by address; *moves: a collector moves some of them */
internal Spread chunks_tight(SpreadUnits units, Look const *look, u32 const *of, u32 count, b32 *moves) {
    SpreadCount c = { 0 };
    u32 asked = 0;
    *moves = b_false;
    for (u32 k = 0; k < count; k++) {
        Chunk const *chunk = &look->chunks[of[k]];
        Spread_Add(&c, units, chunk->addr, chunk->size);
        if (chunk->allocator && chunk->allocator != asked) {
            asked = chunk->allocator;
            Runtime const *rt = Look_RuntimeOf(look, asked);
            *moves = *moves || (rt && rt->moves);
        }
    }
    return Spread_Told(&c, units);
}

/* the steps along a structure that lead to one of these chunks, and how many of them come from another page */
typedef struct {
    u32 all, far;
} Steps;
internal Steps steps_to(SpreadUnits units, Look const *look, u32 const *of, u32 count) {
    Steps s = { 0 };
    for (u32 k = 0; k < count; k++) {
        u32 i = of[k], from = look->from ? look->from[i] : ~0u;
        if (from >= look->count)
            continue;
        s.all++;
        s.far += Spread_Far(units, look->chunks[from].addr + (look->via ? look->via[i] : 0), look->chunks[i].addr);
    }
    return s;
}

internal String8 steps_say(Arena *arena, Steps s) {
    if (s.far)
        return Str8F(arena, "%.*s step%s, %.*s of them to another page.", Str8Expand(Types_Number(arena, s.all)),
                     s.all == 1 ? "" : "s", Str8Expand(Types_Number(arena, s.far)));
    return s.all > 1 ? Str8F(arena, "%.*s steps, none to another page.", Str8Expand(Types_Number(arena, s.all)))
                     : Str8(0, 0);
}

/* The layers of its own the map has (lopan's docs/layers.md: attributes of the root say what there is,
 * each node's its value). A box's value is its own, not the strongest of what is in it.
 *   memory   a tint: the bytes a box holds. A box is as big as its chunks are many, so its size cannot
 *            say this: a buffer of 2 MB is one small box.
 *   age      a fade (the lowest the strongest): when its memory was allocated, in seconds from when it
 *            began to be watched; of a box of several chunks, the middle one's. The birth and not the age,
 *            so that time passing changes no value. 0: found, not seen allocated. It tells what has been
 *            there longest; it cannot tell a leak from what is kept on purpose.
 *   growing  a tint: of a call site or a region, the bytes gained over the last minute (or over what was
 *            watched, if less) and not given back. What stood still, shrank or breathes has no value. Inside one that
 *            grew, a bucket and a chunk have the bytes allocated in that time and still there: where it
 *            grows. Inside one that did not, nothing: what is new there is no growth (the change marks
 *            tell it)
 *   copies   a tint: of a hundred bytes, how many are in chunks that are copies of another (heap_copies.c), as counted when
 *            the whole heap was read last. Not there where it wasn't, as in a shape
 *   spread   a tint: how loose a box's chunks lie, on how many of the processor's cache lines for each that would do
 *            if they lay side by side, in hundredths; in a shape, how many of a hundred steps along it lead to another
 *            page. Where things lie, and not whether that hurts */
internal void layers_say(Map *map, Build *b, Out *o, TNode const *nodes, u32 node_count, Group const *groups,
                         u32 group_count) {
    Look const *look = b->look;
    Chunk const *chunks = look->chunks;
    u32 n = look->count;
    ArenaTemp t = ScratchGet(0, 0);

    /* The bytes of each site (or region) now: the least and the most of the looks of this step are kept
     * (a step is GROW_STEP long), so a site that goes up and down between two steps is seen to */
    GrowNow now = Grow_Begin(map, look->serial);
    for (u32 i = 1; i < 1 + group_count && now.fresh; i++) {
        Mark *m = Mark_Find(b->marks, b->mark_count, nodes[i].key);
        if (nodes[i].kind != N_Mapping)
            Grow_Hold(map, &now, nodes[i].key, m ? m->bytes : 0);
    }
    /* (a site with no chunk at this look has no node: it held nothing) */
    for (u32 i = 0; i < map->grow_count && now.fresh && !now.tick; i++) {
        b32 here = b_false;
        for (u32 g = 1; g < 1 + group_count && !here; g++)
            here = nodes[g].key == map->grow[i].key;
        if (!here)
            map->grow[i].low[map->grow_ticks - 1] = 0;
    }
    u64 over_ms = now.over_ms;
    b32 known = now.known;
    u64 youngest = 0;
    for (u32 i = 0; i < n; i++)
        if (chunks[i].born_ns != BORN_BEFORE)
            youngest = Max(youngest, chunks[i].born_ns);
    u64 since = youngest > over_ms * 1000000ull ? youngest - over_ms * 1000000ull : 0; /* born from here on: new */

    OutStr(o, Str8Lit("a\t.\tlayer:memory\ttint\n"
                      "a\t.\tlayer-about:memory\tThe bytes each box holds. A box's size says how many chunks, not "
                      "how many bytes.\n"
                      "a\t.\tlayer-low:memory\tfew bytes\n"
                      "a\t.\tlayer-high:memory\tthe most\n"
                      "a\t.\tlayer:age\tfade\n"
                      "a\t.\tlayer-about:age\tWhat has been there longest. It cannot tell a leak from what is kept on "
                      "purpose.\n"
                      "a\t.\tlayer-low:age\tthere longest\n"
                      "a\t.\tlayer-high:age\tjust allocated\n"
                      "a\t.\tlayer:growing\ttint\n"
                      "a\t.\tlayer-low:growing\tgrew a little\n"
                      "a\t.\tlayer-high:growing\tgrew the most\n"));
    OutStr(o, look->reach ? Str8Lit("a\t.\tlayer:spread\ttint\n"
                                    "a\t.\tlayer-about:spread\tOf a hundred steps along a structure, how many lead to "
                                    "another page of memory.\n"
                                    "a\t.\tlayer-low:spread\tfewer lead far\n"
                                    "a\t.\tlayer-high:spread\tmore lead far\n")
                          : Str8Lit(LAYER_SPREAD));
    if (known)
        OutF(o,
             "a\t.\tlayer-about:growing\tWhat gained bytes over the last %llu s and kept them. Inside it, where "
             "the new ones are.\n",
             (unsigned long long)(Min(over_ms, (u64)60000) / GROW_STEP * GROW_STEP / 1000));
    else
        OutStr(o, Str8Lit("a\t.\tlayer-about:growing\tWhat gained bytes and kept them. Not known yet: watched "
                          "for under five seconds.\n"));

    if (look->copies)
        OutStr(o, Str8Lit("a\t.\tlayer:copies\ttint\n"
                          "a\t.\tlayer-about:copies\tOf a hundred bytes, how many are in chunks that are copies of "
                          "another, byte for byte. The first of each content is no copy, "
                          "and chunks of zeros don't count.\n"
                          "a\t.\tlayer-low:copies\tfewer copies\n"
                          "a\t.\tlayer-high:copies\tmore copies\n"));

    /* how many values each layer has, as its `layer-ran` says: of the sites (or regions) alone, not of
     * the buckets and chunks, which come and go with the view: the program's record would change at every
     * move of the window, and in a pause nothing may */
    u32 said_memory = 0, said_age = 0, said_growing = 0, said_spread = 0;
    SpreadUnits units = Spread_Units();
    u64 *births = PushArrayNoZero(t.arena, u64, n + 1);
    u8 const *lit = Map_LitChunks(map, t.arena, look);
    u8 *grew = PushArray(t.arena, u8, node_count + 1); /* by node: it is, or is in, a site that grew */
    u8 const *copy_of = look->copies ? Copies_Of(t.arena, look->copies, chunks, n, 0) : 0;
    u32 said_copies = 0;
    for (u32 i = 0; i < node_count; i++) {
        TNode const *nd = &nodes[i];
        /* (not the program itself: all the map is in its box, and its colour would be all one saw) */
        if (nd->kind == N_Mapping || nd->kind == N_Root || !nd->key)
            continue;
        Mark *m = Mark_Find(b->marks, b->mark_count, nd->key);
        if (m && m->bytes) {
            Layer_Value(o, nd->id, "memory", Map_Rounded(m->bytes, 1));
            said_memory += nd->kind == N_Group;
        }
        /* its chunks: all of them (the program), a site's, a bucket's, or itself */
        u32 const *of = 0;
        u32 count = 0, one = nd->chunk;
        if (nd->kind == N_Group) {
            of = groups[i - 1].chunks;
            count = groups[i - 1].n;
        } else if (nd->kind == N_Bucket) {
            of = nd->members;
            count = nd->nmembers;
        } else {
            of = &one;
            count = 1;
        }
        if (!count)
            continue;
        u64 fresh = 0, lit_bytes = 0, all_bytes = 0;
        for (u32 k = 0; k < count; k++) {
            Chunk const *c = &chunks[of ? of[k] : k];
            /* (a chunk of no bytes is one all the same) */
            all_bytes += Max(c->size, 1ull);
            lit_bytes += lit && lit[of ? of[k] : k] ? Max(c->size, 1ull) : 0;
            births[k] = c->born_ns == BORN_BEFORE ? 0 : 1 + c->born_ns / 1000000000ull;
            if (c->born_ns != BORN_BEFORE && c->born_ns >= since)
                fresh += c->size;
        }
        Lit_Say(o, nd->id, lit_bytes, all_bytes);
        /* (a site of thousands of blocks: from afar each is a dot, and so many values cost a tenth of a look; there a
         * block has its value once it is gone into) */
        b32 dot = nd->kind == N_Bucket && !nd->promoted && nodes[nd->parent].count > DOTS_BLOCKS;
        /* what a site's card says beside its layers' values, in one record; of a block its page says it (there are thousands) */
        b32 card = nd->kind == N_Group;
        String8 lies = Str8(0, 0), same = Str8(0, 0);
        if (copy_of && !dot) {
            CopySums sums = copies_sum(look, copy_of, of, count);
            if (sums.copy_bytes) {
                Layer_Value(o, nd->id, "copies", copies_share(sums));
                said_copies += nd->kind == N_Group;
            }
            if (card)
                same = copies_say(t.arena, look, sums);
        }
        Layer_Value(o, nd->id, "age", middle_of(births, count));
        said_age += nd->kind == N_Group;
        if (count > 1 && !dot) {
            u64 value;
            if (look->reach) {
                Steps s = steps_to(units, look, of, count);
                value = s.all ? Max((u64)s.far * 100 / s.all, 1ull) : 0; /* (a layer's value is never 0) */
                if (card)
                    lies = steps_say(t.arena, s);
            } else {
                b32 moves;
                Spread s = chunks_tight(units, look, of, count, &moves);
                value = Spread_Layer(&s);
                if (card)
                    lies = Types_Tight(t.arena, &s, moves);
            }
            if (value) {
                Layer_Value(o, nd->id, "spread", value);
                said_spread += nd->kind == N_Group;
            }
        }
        if (lies.size || same.size) {
            OutStr(o, Str8Lit("l\t"));
            OutField(o, nd->id);
            OutF(o, "\t%.*s\t", Str8Expand(nd->hash));
            OutField(o, lies.size && same.size ? Str8Cat3(t.arena, lies, Str8Lit(" "), same) : lies.size ? lies : same);
            OutStr(o, Str8Lit("\n"));
        }
        if (!known)
            continue;
        if (nd->kind == N_Group) {
            /* What it gained and did not give back: its least in the first steps against its least in
             * the last (three of each, fifteen seconds; fewer while there are few). And more than it
             * ever fell by in the minute: a site that goes up and down gains between two of its lows
             * only what it loses again, however its swing lies in the minute. (Now against a minute ago
             * called it growing whenever it was up now and had been down then.) Its price: growth
             * smaller than the swing it is under is not seen */
            u64 gained = Grow_Gained(map, nd->key);
            if (gained) {
                Layer_Value(o, nd->id, "growing", Map_Rounded(gained, 1));
                said_growing++;
                grew[i] = 1;
            }
        } else {
            grew[i] = grew[nd->parent];
            if (grew[i] && fresh) {
                Layer_Value(o, nd->id, "growing", Map_Rounded(fresh, 1));
            }
        }
    }
    Map_RootTabs(map, o);
    OutF(o,
         "a\t.\tlayer-ran:memory\t%u\na\t.\tlayer-ran:age\t%u\na\t.\tlayer-ran:growing\t%u\na\t.\tlayer-ran:spread\t%"
         "u\n",
         said_memory, said_age, said_growing, said_spread);
    if (copy_of)
        OutF(o, "a\t.\tlayer-ran:copies\t%u\n", said_copies);
    ScratchRelease(t);
}

/* where a build's time goes, on stderr, if HEAPPOPOTAMUS_PROF is set: the ms since the mark before */
internal void prof(char const *what) {
    static int on = -1;
    static u64 last;
    if (on < 0)
        on = getenv("HEAPPOPOTAMUS_PROF") != 0;
    if (!on)
        return;
    u64 now = Map_Clock();
    if (what)
        OS_EPrintF("  %-28s %5llu ms\n", what, (unsigned long long)(now - last));
    last = now;
}

/* The texts of the buckets (nodes[first...first + count)), with what they mention (*refs) and point to
 * (*edges): a bucket shown, its chunks' texts one after another, each chunk's lines and hash set, and what
 * changed in it since the build before marked for a while; a bucket not shown, a summary made when asked
 * for. Left in the build: its buckets and each shown chunk's text (memos). */
internal void texts_make(Map *map, Build *b, Build *prev, TNode *nodes, u32 first, u32 count, ChunkInfo *info,
                         Shown *shown_of, Out *refs_out, Out *edges_out) {
    Arena *arena = b->arena;
    Look const *look = b->look;
    Chunk const *chunks = look->chunks;
    u32 n = look->count;
    u32 const *site = look->site;
    u64 now = Map_Clock();
    b->buckets = PushArray(arena, BuiltBucket, count + 1);
    b->memos = PushArray(arena, Memo, map->out ? 1 : b->promoted + 1);
    Out refs = OutMake(), edges = OutMake();
    for (u32 bi = first; bi < first + count; bi++) {
        TNode *bn = &nodes[bi];
        {
            HashCtx ctx;
            HashBegin(&ctx);
            for (u32 j = 0; j < bn->nmembers; j++) {
                u32 ci = bn->members[j];
                HashUpdate(&ctx, Str8((u8 *)&chunks[ci], sizeof(Chunk)));
                HashUpdate(&ctx, look->sites[site[ci]].name);
            }
            bn->set = HashToHex(arena, HashEnd(&ctx));
        }
        if (!bn->promoted) {
            /* a summary: a line per chunk, made when asked for; its hash, of its chunks */
            BuiltBucket *bk = &b->buckets[b->bucket_count++];
            bk->id = bn->id;
            bk->range = bn->range;
            bk->summary = b_true;
            bk->count = bn->nmembers;
            bk->chunk_of = bn->members;
            bn->hash = bn->set;
            /* no lines: lopan draws it as a box with its name and asks nothing for it. With lines
             * it would draw them as grey bars, and to know their lengths fetch its text: three round
             * trips for every summary on screen, which over a slow link is what makes zooming lag */
            bn->line0 = 0;
            bn->line1 = 0;
            bn->lines = 0;
            continue;
        }
        TextOut t = { 0 };
        t.text = OutMake();
        t.paint = OutMake();
        t.refs = refs;
        t.edges = edges;
        Out hunks = OutMake();
        usize refs_from = ArenaPos(refs.arena);
        for (u32 c = bn->first; c < bn->first + bn->count; c++) {
            TNode *cn = &nodes[c];
            usize text_from = OutString(&t.text).size;
            cn->line0 = t.line + 1;
            Shown *sh = &shown_of[info[cn->chunk].shown - 1];
            sh->where = cn->name;
            chunk_text(arena, &t, chunks, n, info, shown_of, nodes, cn->chunk, cn->name,
                       lines_most(look, &chunks[cn->chunk]));
            if (sh->desc.kind.size)
                cn->name = sh->desc.kind; /* what it is, more than where it was made */
            cn->line1 = t.line;
            cn->lines = cn->line1 - cn->line0 + 1;
            lines_keep(map, chunks[cn->chunk].addr, cn->lines);
            cn->lines = Max(cn->lines, lines_most(look, &chunks[cn->chunk]));
            if (!b->texts)
                cn->line0 = cn->line1 = 0; /* far: a box with its name; its size as if it had its lines */
            String8 text = Str8Skip(OutString(&t.text), text_from);
            cn->hash = hash_hex(arena, text);

            /* what it was: kept, and what changed shown for a while */
            Memo *memo =
                &b->memos[map->out ? 0 : b->memo_count++]; /* (written out, there is no next build to keep it for) */
            memo->addr = chunks[cn->chunk].addr;
            memo->text = map->out ? Str8(0, 0) : Str8Copy(arena, text);
            memo->late = sh->late;
            Memo *was = memo_find(prev, memo->addr);
            if (was && was->late)
                was = 0; /* read during a pause: nothing to compare with */
            if (was && !Str8Match(was->text, memo->text)) {
                memo->prev = Str8Copy(arena, was->text);
                memo->changed_ms = now;
            } else if (was) {
                memo->prev = Str8Copy(arena, was->prev);
                memo->changed_ms = was->changed_ms;
            } else if (prev->made && chunks[cn->chunk].born_ns != BORN_BEFORE &&
                       chunks[cn->chunk].born_ns > prev->latest_born) {
                memo->changed_ms = now; /* new since the last look (not one shown again) */
            }
            if (memo->changed_ms)
                chunk_hunks(&hunks, memo, cn->line0, now);
        }
        refs = t.refs;
        edges = t.edges;
        bn->line0 = b->texts ? 1 : 0;
        bn->line1 = b->texts ? t.line : 0;
        bn->lines = t.line;
        if (!b->texts)
            ArenaPopTo(refs.arena, refs_from); /* mentions are of lines, and far there are none */
        BuiltBucket *bk = &b->buckets[b->bucket_count++];
        bk->id = bn->id;
        bk->range = bn->range;
        bk->hunks = Str8Copy(arena, OutString(&hunks));
        if (!map->out) { /* (else made again when it is written: text_again) */
            bk->text = Str8Copy(arena, OutString(&t.text));
            bk->paint = Str8Copy(arena, OutString(&t.paint));
        }
        /* of its text and of what is shown as changed in it: lopan keeps both until the hash
         * changes, so marks that have had their time go when they do */
        {
            HashCtx ctx;
            HashBegin(&ctx);
            HashUpdate(&ctx, OutString(&t.text));
            HashUpdate(&ctx, bk->hunks);
            bn->hash = HashToHex(arena, HashEnd(&ctx));
        }
        OutRelease(&t.text);
        OutRelease(&t.paint);
        OutRelease(&hunks);
    }
    Sort(b->memos, b->memo_count, sizeof(Memo), memo_cmp, 0);
    *refs_out = refs;
    *edges_out = edges;
}

/* a shown bucket's text and paint once more, as they were made: of what was read then */
internal void text_again(Build *b, TNode *nodes, u32 bucket, ChunkInfo *info, Shown *shown_of, TextOut *t) {
    ArenaTemp tmp = ScratchGet(&b->arena, 1);
    TNode *bn = &nodes[bucket];
    usize refs = ArenaPos(t->refs.arena), edges = ArenaPos(t->edges.arena);
    ArenaPopTo(t->text.arena, t->text.from);
    ArenaPopTo(t->paint.arena, t->paint.from);
    t->line = 0;
    for (u32 c = bn->first; c < bn->first + bn->count; c++) {
        u32 ci = nodes[c].chunk;
        chunk_text(tmp.arena, t, b->look->chunks, b->look->count, info, shown_of, nodes, ci,
                   shown_of[info[ci].shown - 1].where, lines_most(b->look, &b->look->chunks[ci]));
    }
    ArenaPopTo(t->refs.arena, refs); /* (said already) */
    ArenaPopTo(t->edges.arena, edges);
    ScratchRelease(tmp);
}

/* the index so far, written out and let go of (Map_Out): once there is some of it, or all */
internal void index_flush(Map *map, Out *o, b32 all) {
    if (!map->out || (!all && OutString(o).size < MB(1)))
        return;
    OS_WriteAll(map->out, OutString(o));
    ArenaPopTo(o->arena, o->from);
}

/* a long part of it that is there already */
internal void index_add(Map *map, Out *o, String8 part) {
    index_flush(map, o, b_true);
    if (map->out)
        OS_WriteAll(map->out, part);
    else
        OutStr(o, part);
}

/* What kind of change each node had since the build before (none of one look built again: the view only
 * moved, as in a pause), from the two looks and the texts of the chunks shown: left in the build's marks,
 * with each node's bytes */
internal void kinds_mark(Build *b, Build *prev, ViewKind view, TNode *nodes, u32 node_count, u32 group_count,
                         u32 bucket_total, ChunkInfo const *info) {
    Arena *arena = b->arena;
    Look const *look = b->look;
    Chunk const *chunks = look->chunks;
    u32 n = look->count;
    u32 const *site = look->site;
    b->marks = PushArray(arena, Mark, node_count + 1);
    b->mark_count = node_count;
    b32 compare = prev->made && prev->look != look;
    Chunk const *was = prev->look ? prev->look->chunks : 0;
    u32 nwas = prev->look ? prev->look->count : 0;
    u8 *kind = PushArray(arena, u8, node_count + 1);
    u64 *bytes = PushArray(arena, u64, node_count + 1);
    /* each chunk in the build before, if it was there (both by address: one pass over the two). For
     * the time of the marking only: not kept with the build */
    ArenaTemp aside = ScratchGet(&arena, 1);
    u32 *was_at = PushArrayNoZero(aside.arena, u32, n + 1);
    for (u32 i = 0, k = 0; compare && i < n; i++) {
        while (k < nwas && was[k].addr < chunks[i].addr)
            k++;
        was_at[i] = k < nwas && was[k].addr == chunks[i].addr ? k : ~0u;
    }
    /* by site, how many chunks each bucket had in the build before: sites share their addresses, so
     * each bucket counting through its own range would pass every site's chunks there. One pass
     * over the chunks before instead: each to its site's group, and to the bucket there it is in */
    u32 *before_of = 0;
    if (compare && view == View_Site) {
        before_of = PushArray(arena, u32, node_count + 1);
        u64 *lo_of = PushArray(arena, u64, node_count + 1), *end_of = PushArray(arena, u64, node_count + 1);
        for (u32 i = 1 + group_count; i < 1 + group_count + bucket_total; i++)
            bucket_range(nodes[i].id, &lo_of[i], &end_of[i]);
        u32 *group_of = PushArrayNoZero(arena, u32, look->site_count + 1);
        for (u32 k = 0; k < look->site_count; k++)
            group_of[k] = ~0u;
        for (u32 i = 0; i < n; i++)
            group_of[site[i]] = info[i].group;
        /* in the look's own order a bucket is no range of addresses: none is told to have lost chunks */
        for (u32 k = 0; k < nwas && !look->reach; k++) {
            u32 g = prev->look->site[k] < look->site_count ? group_of[prev->look->site[k]] : ~0u;
            if (g == ~0u)
                continue; /* its site has no chunk now: no bucket to be missed from */
            TNode *gn = &nodes[1 + g];
            u32 lo = gn->first + SortedAfterKeys(end_of + gn->first, gn->count, was[k].addr);
            if (lo < gn->first + gn->count && lo_of[lo] <= was[k].addr && nodes[lo].nmembers &&
                chunks[nodes[lo].members[0]].allocator == was[k].allocator)
                before_of[lo]++;
        }
    }
    /* buckets: their chunks born since, filled or emptied, written (a chunk shown has a node, and its
     * own kind); then chunks come or gone (against the build before, in its range of addresses),
     * else as their chunks */
    for (u32 i = 1 + group_count; i < 1 + group_count + bucket_total; i++) {
        TNode *bn = &nodes[i];
        u32 kept = 0, busy = 0, written = 0;
        for (u32 j = 0; j < bn->nmembers; j++) {
            u32 ci = bn->members[j];
            Chunk const *c = &chunks[ci];
            u8 k = Kind_None;
            bytes[i] += c->size;
            if (compare) {
                Chunk const *w = was_at[ci] != ~0u ? &was[was_at[ci]] : 0;
                /* freed and given out again at the same address since: a chunk of its own, as new */
                if (!w || w->size != c->size || w->allocator != c->allocator || w->born_ns != c->born_ns)
                    k = Kind_New;
                else if (w->used != c->used)
                    k = Kind_Busy;
                else if (bn->promoted) {
                    Memo *mw = memo_find(prev, c->addr), *mn = memo_find(b, c->addr);
                    if (mw && mn && !mw->late && !Str8Match(mw->text, mn->text))
                        k = Kind_Written;
                }
            }
            if (bn->promoted) {
                kind[bn->first + j] = k;
                bytes[bn->first + j] = c->size;
            }
            kept += k != Kind_New;
            busy += k == Kind_Busy;
            written += k == Kind_Written;
        }
        if (!compare)
            continue;
        u32 before = before_of ? before_of[i] : 0;
        if (!before_of) {
            u64 lo, end;
            bucket_range(bn->id, &lo, &end);
            u16 alloc0 = bn->nmembers ? chunks[bn->members[0]].allocator : 0;
            for (u32 k = chunk_from(was, nwas, lo); k < nwas && was[k].addr < end; k++)
                before += was[k].allocator == alloc0;
        }
        u32 added = bn->nmembers - kept, gone = before > kept ? before - kept : 0;
        if (added || gone)
            kind[i] = added >= gone ? Kind_New : Kind_Removed;
        else if (written)
            kind[i] = Kind_Written;
        else if (busy)
            kind[i] = Kind_Busy;
    }
    /* regions and the program: grew or shrank by a step (5%), else their most telling child's */
    for (i64 i = 1 + group_count - 1; i >= 0; i--) {
        TNode *pn = &nodes[i];
        if (pn->kind == N_Mapping)
            bytes[i] = pn->bytes;
        u8 best = Kind_None;
        for (u32 c = pn->first; c < pn->first + pn->count; c++) {
            if (pn->kind != N_Mapping)
                bytes[i] += bytes[c];
            if (kind[c] && (!best || kind[c] < best) && kind[c] != Kind_Grew && kind[c] != Kind_Shrank)
                best = kind[c];
            else if ((kind[c] == Kind_Grew || kind[c] == Kind_Shrank) && (!best || best == Kind_Busy))
                best = Kind_Written; /* a region inside that grew: here, something changed */
        }
        if (!compare)
            continue;
        Mark *mw = Mark_Find(prev->marks, prev->mark_count, pn->key);
        u64 then = mw ? mw->bytes : 0, now_b = bytes[i];
        if (then && now_b * 20 >= then * 21)
            kind[i] = Kind_Grew;
        else if (then && now_b * 20 <= then * 19)
            kind[i] = Kind_Shrank;
        else
            kind[i] = best;
    }
    /* kept for the nodes that can be asked for (those with a key: a chunk has one once it is shown) */
    b->mark_count = 0;
    for (u32 i = 0; i < node_count; i++)
        if (nodes[i].key)
            b->marks[b->mark_count++] = (Mark){ nodes[i].key, bytes[i], kind[i] };
    Sort(b->marks, b->mark_count, sizeof(Mark), Mark_Cmp, 0);
    ScratchRelease(aside);
}

internal int site_link_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    SiteLink const *x = a, *y = b;
    return x->from != y->from ? (x->from < y->from ? -1 : 1) : x->to < y->to ? -1 : x->to > y->to;
}

/* Which sites hold what is picked, a chunk or a bucket's: the pointers of each site into it (by site), as last asked of
 * all there is. Those of a site with a chunk shown that points into it are left out: it says so itself */
internal u64 *holders_of(Arena *arena, Look const *look, TNode const *picked, ChunkInfo const *info,
                         Shown const *shown_of) {
    u64 *of = PushArray(arena, u64, look->site_count + 1);
    HeldBy const *by = look->held_by;
    Chunk const *chunks = look->chunks;
    u32 const *members = picked->kind == N_Chunk ? &picked->chunk : picked->members;
    u32 count = picked->kind == N_Chunk ? 1 : picked->nmembers;
    u8 *is_picked = PushArray(arena, u8, look->count + 1);
    for (u32 j = 0; j < count; j++) {
        Chunk const *c = &chunks[members[j]];
        is_picked[members[j]] = 1;
        if (c->born_ns != BORN_BEFORE && c->born_ns > by->latest_born)
            continue; /* (its address was another's as it was asked) */
        for (u32 k = SortedFrom(by->links, by->count, to, c->addr); k < by->count && by->links[k].to == c->addr; k++)
            if (by->links[k].from < look->site_count)
                of[by->links[k].from] += by->links[k].count;
    }
    for (u32 i = 0; i < look->count; i++) {
        if (!info[i].shown || !of[look->site[i]])
            continue;
        Shown const *in = &shown_of[info[i].shown - 1];
        for (u32 off = 0; off + 8 <= in->got; off += 8) {
            u64 word = GetLE(in->bytes + off, 8);
            if (word < chunks[0].addr || !Refs_May(in->refs.bits ? &in->refs : 0, 0, off))
                continue;
            i64 to = Look_ChunkAt(chunks, look->count, word);
            if (to >= 0 && is_picked[to])
                of[look->site[i]] = 0;
        }
    }
    return of;
}

b32 Map_Build(Map *map, Look *look, Memory *memory, ViewKind view, Visible const *vis) {
    b32 by_line = view == View_Site && Types_SitesToo(map, look, memory);
    if (view == View_Type || by_line)
        return Types_Build(map, look, memory, vis, by_line);
    u64 t0 = Map_Clock();
    prof(0);
    Build *prev = &map->builds[map->cur];
    map->cur ^= 1;
    Build *b = &map->builds[map->cur];
    Arena *arena = b->arena; /* (empty: let go at the end of the build before) */
    b->look = Look_Keep(look);
    Build_LetIndexGo(prev); /* (whoever was told it has what it needs of it) */

    u32 n = look->count;
    Chunk const *chunks = look->chunks;
    ModelStats stats = look->stats;
    Mappings maps = look->maps;
    u32 const *site = look->site;
    /* What is said of every chunk only while the map is built (where it is on the map, how many lines it
     * has) is made aside and given back when the build is done, which itself is kept until after the next */
    ArenaTemp aside = ScratchGet(&arena, 1);
    ChunkInfo *info = PushArray(aside.arena, ChunkInfo, n + 1);
    u32 *lines = PushArrayNoZero(aside.arena, u32, n + 1); /* each chunk's, as known */
    /* where a shape's chunks are drawn (heap_order.c): of a look that has one */
    Order ord = look->reach ? Order_Make(aside.arena, look, prev->tree_whole, prev->tree_whole_count) : (Order){ 0 };
    b->tree_whole = PushArrayNoZero(arena, u64, ord.whole_count + 1);
    if (ord.whole_count) /* (none, if the map is of no shape) */
        MemCopy(b->tree_whole, ord.whole, (usize)ord.whole_count * sizeof(u64));
    b->tree_whole_count = ord.whole_count;

    prof("info");
    /* groups: regions or sites */
    /* (room for those there may be at first, doubled when it is not enough: there are few, though each
     * chunk could be one of its own) */
    u32 group_cap = Max(look->site_count, 1u) + maps.count + 64;
    Group *groups = PushArray(arena, Group, group_cap);
    u32 group_count = 0;
    {
        /* keys to groups: few of them, so a list looked through is enough, once for each thing that has a
         * key and not for every chunk: a site's group is looked for by name once (two sites may have one
         * name) and by its number after; a runtime's chunk's region is by its allocator and kind alone
         * (a million strings else, for a million objects) */
        enum {
            MEMO = 64
        };
        u32 memo_of[MEMO], memo_group[MEMO], memo_count = 0;
        u32 *site_group = PushArrayNoZero(arena, u32, look->site_count + 1);
        for (u32 k = 0; k < look->site_count; k++)
            site_group[k] = ~0u;
        for (u32 i = 0; i < n; i++) {
            String8 name, key;
            u32 g = 0, of = (u32)chunks[i].allocator << 16 | chunks[i].cls, slot = MEMO;
            if (view == View_Address && chunks[i].allocator) {
                for (slot = 0; slot < memo_count && memo_of[slot] != of; slot++) {
                }
                if (slot < memo_count) {
                    g = memo_group[slot];
                    info[i].group = g;
                    groups[g].count++;
                    groups[g].bytes += chunks[i].size;
                    continue;
                }
            }
            if (view == View_Site) {
                if (site_group[site[i]] != ~0u) {
                    g = site_group[site[i]];
                    info[i].group = g;
                    groups[g].count++;
                    groups[g].bytes += chunks[i].size;
                    continue;
                }
                key = look->sites[site[i]].name;
                name = key;
            } else {
                key = region_key(arena, maps, &chunks[i], &name);
            }
            for (; g < group_count; g++)
                if (Str8Match(groups[g].key, key))
                    break;
            if (slot == memo_count && memo_count < MEMO) {
                memo_of[memo_count] = of;
                memo_group[memo_count++] = g;
            }
            if (view == View_Site)
                site_group[site[i]] = g;
            if (g == group_count) {
                if (group_count + maps.count + 1 >= group_cap) { /* (and the mappings', added after) */
                    Group *more = PushArray(arena, Group, (usize)group_cap * 2);
                    MemCopy(more, groups, (usize)group_count * sizeof(Group));
                    groups = more;
                    group_cap *= 2;
                }
                groups[g].site = view == View_Site ? site[i] : ~0u;
                groups[g].key = key;
                groups[g].name = name;
                groups[g].first_addr = chunks[i].addr;
                Runtime const *its = chunks[i].allocator ? Look_RuntimeOf(look, chunks[i].allocator) : 0;
                groups[g].front = its && its->regions_first;
                group_count++;
            }
            info[i].group = g;
            groups[g].count++;
            groups[g].bytes += chunks[i].size;
        }
        for (u32 g = 0; g < group_count; g++)
            groups[g].chunks = PushArrayNoZero(arena, u32, groups[g].count);
        for (u32 i = 0; i < n; i++) {
            Group *g = &groups[info[i].group];
            g->chunks[g->n++] = i;
            g->used += Min(chunks[i].used, chunks[i].size);
        }
        if (view == View_Address)
            mapping_groups(arena, look, groups, &group_count);
        Sort(groups, group_count, sizeof(Group), view == View_Site ? group_name_cmp : group_cmp, 0);
        for (u32 g = 0; g < group_count; g++)
            for (u32 k = 0; k < groups[g].n; k++)
                info[groups[g].chunks[k]].group = g;
    }

    prof("groups");
    /* buckets in each group */
    Split *splits = PushArray(arena, Split, group_count + 1);
    b->cuts = PushArray(arena, BuiltCut, group_count + 1);
    u32 bucket_total = 0, cut_next = 0;
    for (u32 g = 0; g < group_count; g++) {
        Group *gr = &groups[g];
        Split *s = &splits[g];
        if (!gr->n)
            continue; /* a mapping: no buckets */
        if (look->reach) {
            split_order(arena, look, &ord, gr, Str8F(arena, "site-%.*s", Str8Expand(gr->key)), s);
            bucket_total += s->count;
            continue;
        }
        String8 key = view == View_Site ? Str8F(arena, "site-%.*s", Str8Expand(gr->key)) : gr->key;
        split_group(arena, chunks, gr, key, prev, vis, &cut_next, s);
        b->cuts[b->cut_count++] = (BuiltCut){ key, s->ranges, s->count };
        bucket_total += s->count;
    }

    prof("buckets");
    /* the root, the groups, the buckets; a chunk has a node only once its bucket is shown (below) */
    u32 node_count = 1 + group_count + bucket_total;
    Arena *node_arena =
        ArenaAlloc(GB(64)); /* (nothing else is in it: they are added to in place, and go with the build done) */
    TNode *nodes = PushArray(node_arena, TNode, node_count + 1);
    nodes[0].kind = N_Root;
    nodes[0].id = Str8Lit(".");
    nodes[0].key = Str8Hash(nodes[0].id);
    nodes[0].parent = ~0u;
    {
        String8 how = look->held ? Str8Lit(", ended") : look->alive ? Str8Lit("") : Str8Lit(", gone");
        /* the tap not loaded is trouble, but not for a runtime with no malloc to tap (Go): said otherwise */
        Runtime const *bare = Runtime_NoMalloc(look->runtimes);
        if (bare)
            how = Str8F(arena, "%.*s, %s", Str8Expand(how), bare->language);
        else if (look->tap_trouble)
            how = Str8Cat2(arena, how, Str8Lit(", the tap did not load"));
        /* a runtime of the program's whose plugin would not load: its heap is read as anyone's */
        for (u32 id = 1; id < Alloc_Count() && id < 64; id++)
            if (look->runtimes >> id & 1 && Alloc_Get(id)->describe.size && !Runtime_Of(id))
                how = Str8F(arena, "%.*s, its %.*s runtime did not load (heappopotamus runtimes)", Str8Expand(how),
                            Str8Expand(Alloc_Get(id)->describe));
        nodes[0].name =
            Str8F(arena, "%.*s (pid %d%.*s)  %.*s, %u %s", Str8Expand(look->name), look->pid, Str8Expand(how),
                  Str8Expand(Map_SizeText(arena, stats.live_bytes)), n, n == 1 ? "chunk" : "chunks");
        /* (a language whose objects are no chunks here: it isn't that there are none, nor are these all there is. Asked of
         * the look a shape was made of. The shape of what one chunk reaches is of that alone, and says nothing of it) */
        Look const *whole = look->of ? look->of : look;
        u32 allocator = 0, of_c = 0;
        Runtime const *types = look->reach && !look->all ? 0 : Look_TypesOf(whole, &allocator);
        b32 walked = !types || types->also_malloc;
        for (u32 i = 0; i < whole->count && !walked; i++) {
            walked = whole->chunks[i].allocator == allocator;
            of_c += !whole->chunks[i].allocator;
        }
        if (!walked && n) {
            String8 never = Types_Unwalked(map, whole, memory);
            nodes[0].name =
                Str8F(arena, "%.*s of %s; ", Str8Expand(nodes[0].name), of_c ? "C code and stacks" : "stacks");
            if (never.size)
                nodes[0].name = Str8Cat2(arena, nodes[0].name, never);
            else if (types->language)
                nodes[0].name =
                    Str8F(arena, "%.*swhat %s made is told by type (g)", Str8Expand(nodes[0].name), types->language);
        }
        if (walked && types && types->part)
            nodes[0].name =
                Str8F(arena, "%.*s; of what %s made only %s", Str8Expand(nodes[0].name), types->language, types->part);
        if (whole->left_out.size)
            nodes[0].name = Str8F(arena, "%.*s; %.*s", Str8Expand(nodes[0].name), Str8Expand(whole->left_out));
        if (look->note.size)
            nodes[0].name = Str8F(arena, "%.*s  %.*s", Str8Expand(nodes[0].name), Str8Expand(look->note));
    }
    nodes[0].first = 1;
    nodes[0].count = group_count;
    u32 next_bucket = 1 + group_count;
    for (u32 g = 0; g < group_count; g++) {
        TNode *gn = &nodes[1 + g];
        Group *gr = &groups[g];
        gn->kind = gr->mapping ? N_Mapping : N_Group;
        gn->id = view == View_Site ? Str8F(arena, "site-%.*s", Str8Expand(gr->key)) : gr->key;
        gn->key = Str8Hash(gn->id);
        gn->bytes = gr->bytes;
        /* how far, in tenths: a nursery fills all the time, and exact it would be another name at every look */
        u64 tenths = view == View_Address && gr->used ? (gr->used * 10 + gr->bytes / 2) / gr->bytes : 0;
        String8 filled = tenths >= 10 ? Str8Lit(", full")
                         : tenths     ? Str8F(arena, ", about %llu0%% filled", (unsigned long long)tenths)
                         : view == View_Address && gr->used ? Str8Lit(", hardly filled")
                                                            : Str8(0, 0);
        gn->name = gr->mapping ? gr->name
                               /* (the size first: a small box cuts its name, and the size says the most) */
                               : Str8F(arena, "%.*s  %.*s%.*s, %u %s", Str8Expand(gr->name),
                                       Str8Expand(Map_SizeText(arena, gr->bytes)), Str8Expand(filled), gr->count,
                                       gr->count == 1 ? "chunk" : "chunks");
        if (look->site_note && !gr->mapping && gr->site != ~0u && look->site_note[gr->site].size)
            gn->name = Str8F(arena, "%.*s  %.*s", Str8Expand(gn->name), Str8Expand(look->site_note[gr->site]));
        /* the chunks no call site is known of: said what they are, the half that matters first (a small
         * box cuts its name at the end) */
        if (view == View_Site && !gr->mapping && Str8Match(gr->key, Str8Lit(SITE_FOUND))) {
            /* (all of it a language's: then that is what it is, and where it is told apart) */
            Runtime const *its = gr->n ? Look_RuntimeOf(look, chunks[gr->chunks[0]].allocator) : 0;
            for (u32 k = 0; k < gr->n && its; k++)
                if (chunks[gr->chunks[k]].allocator != chunks[gr->chunks[0]].allocator ||
                    !chunks[gr->chunks[k]].allocator)
                    its = 0;
            String8 rest = Str8Trim(Str8Skip(gn->name, gr->name.size));
            gr->name = its && its->language
                           ? Str8F(arena, "%swhat %s made", its->part ? "a part of " : "", its->language)
                           : Str8Lit("not seen being allocated");
            gr->brief = its && its->language ? Str8F(arena, "%s's", its->language) : Str8Lit("not seen");
            gn->name = its && its->language && its->part
                           ? Str8F(arena, "%.*s  %.*s: %s", Str8Expand(gr->name), Str8Expand(rest), its->part)
                       : its && its->language
                           ? Str8F(arena, "%.*s  %.*s, by which calls is not known; %s", Str8Expand(gr->name),
                                   Str8Expand(rest),
                                   its->types ? "by type (g) says what it is" : "by address (g) tells it apart")
                           : Str8F(arena, "%.*s  %.*s, there before heappopotamus looked, or a runtime's own",
                                   Str8Expand(gr->name), Str8Expand(rest));
        }
        if (view == View_Site && !gr->mapping && Str8Match(gr->key, Str8Lit(SITE_STACKS))) {
            String8 rest = Str8Trim(Str8Skip(gn->name, gr->name.size));
            gr->name = Str8Lit("the threads' stacks");
            gr->brief = Str8Lit("stacks");
            gn->name = Str8F(arena, "%.*s  %.*s, a frame each", Str8Expand(gr->name), Str8Expand(rest));
        }
        /* What nothing was found to point to, of the site's chunks (the sites of its name together): said
         * shortly, as a small box cuts its name. Not "leaked": a pointer is a guess, a register is not
         * read (README). If not all memory could be read, nothing is said of any site but that */
        if (look->unheld_chunks && view == View_Site && !gr->mapping) {
            u32 lost = 0;
            u64 lost_bytes = 0;
            for (u32 k = 0; k < look->site_count; k++)
                if (Str8Match(look->sites[k].name, gr->key)) {
                    lost += look->unheld_chunks[k];
                    lost_bytes += look->unheld_bytes[k];
                }
            String8 ago = look->unheld_age_ms >= 2000
                              ? Str8F(arena, ", %llu s ago", (unsigned long long)(look->unheld_age_ms / 1000))
                              : Str8(0, 0);
            if (lost && look->unheld_swap)
                gn->name = Str8F(
                    arena, "%.*s  (what points to it: not known, %.*s of the memory is in swap and was left there)",
                    Str8Expand(gn->name), Str8Expand(Map_SizeText(arena, look->unheld_swap)));
            else if (lost && look->unheld_partial)
                gn->name =
                    Str8F(arena, "%.*s  (what points to it: not known, not all memory was read)", Str8Expand(gn->name));
            else if (lost && lost == gr->count)
                gn->name = Str8F(arena, "%.*s  none pointed to%.*s", Str8Expand(gn->name), Str8Expand(ago));
            else if (lost)
                gn->name = Str8F(arena, "%.*s  %u not pointed to (%.*s)%.*s", Str8Expand(gn->name), lost,
                                 Str8Expand(Map_SizeText(arena, lost_bytes)), Str8Expand(ago));
        }
        if (Str8Match(gr->key, Str8Lit("heap")) && stats.brks)
            gn->name = Str8F(arena, "%.*s  (its end moved by %.*s too, %llu times)", Str8Expand(gn->name),
                             Str8Expand(look->sites[look->brk_site].name), (unsigned long long)stats.brks);
        gn->parent = 0;
        gn->rows = look->reach != 0 && !gr->mapping;
        if (gn->rows && gr->n > 1) {
            Chunk const *head = &chunks[gr->chunks[0]], *tail = &chunks[gr->chunks[gr->n - 1]];
            gn->grows_first =
                head->born_ns != BORN_BEFORE && tail->born_ns != BORN_BEFORE && head->born_ns > tail->born_ns;
        }
        if (gn->rows) {
            /* a tree's levels: far enough apart for the tallest chunk it may have and its bucket's frame,
             * and for the whole to be about twice as wide as it is tall: its lines have room */
            f64 across = 0, tallest = 0;
            u32 levels = 0;
            for (u32 k = 0; k < gr->n; k++) {
                u32 ci = gr->chunks[k];
                if (!ord.beside[ci])
                    continue;
                across = Max(across, (f64)ord.slot[ci] + 1);
                levels = Max(levels, ord.row[ci] + 1);
                tallest = Max(tallest, 2.0 * Max(lines_known(map, look, &chunks[ci]), est_lines(&chunks[ci])) + 2);
            }
            gn->pitch = levels ? Max(tallest + 6 * GAP, floor(across * TREE_PITCH / (2.0 * levels))) : 0;
        }
        gn->first = next_bucket;
        gn->count = splits[g].count;
        for (u32 k = 0; k < splits[g].count; k++) {
            TNode *bn = &nodes[next_bucket++];
            bn->kind = N_Bucket;
            bn->id = splits[g].ids[k];
            bn->range = splits[g].ranges[k];
            bn->key = Str8Hash(bn->id);
            u64 lo = chunks[gr->chunks[splits[g].first[k]]].addr;
            /* its name says what is in it: the site most of its chunks come from, how many, and where */
            u32 best = 0, best_n = 0;
            for (u32 j = 0; j < splits[g].n[k]; j++) {
                u32 sj = site[gr->chunks[splits[g].first[k] + j]], same = 0;
                for (u32 q = 0; q < splits[g].n[k]; q++)
                    same += site[gr->chunks[splits[g].first[k] + q]] == sj;
                if (same > best_n) {
                    best_n = same;
                    best = sj;
                }
                if (best_n * 2 > splits[g].n[k])
                    break;
            }
            String8 most = look->sites[best].name;
            if (Look_Walked(most) && splits[g].n[k]) {
                /* found by walking (no call site): named by what they are, their region's few letters */
                Chunk const *c0 = &chunks[gr->chunks[splits[g].first[k]]];
                String8 rname;
                String8 rkey = region_key(arena, maps, c0, &rname);
                most = region_short(arena, rkey, rname, View_Address);
            }
            /* (in the box of that very site its name would say nothing, but be read as another of the same) */
            if (view == View_Site && best_n == splits[g].n[k] && Str8Match(most, gr->name))
                bn->name =
                    Str8F(arena, "%u %s  %llx", best_n, best_n == 1 ? "chunk" : "chunks", (unsigned long long)lo);
            else
                bn->name = best_n == splits[g].n[k]
                               ? Str8F(arena, "%.*s  x%u  %llx", Str8Expand(most), best_n, (unsigned long long)lo)
                               : Str8F(arena, "%.*s  x%u +%u  %llx", Str8Expand(most), best_n, splits[g].n[k] - best_n,
                                       (unsigned long long)lo);
            /* where a structure begins is said from far too */
            for (u32 j = 0; look->head && j < splits[g].n[k]; j++) {
                u32 ci = gr->chunks[splits[g].first[k] + j];
                if (look->head[ci]) { /* (a tree's is its root) */
                    bn->name = Str8F(arena, "%.*s  (%s)", Str8Expand(bn->name), ord.beside[ci] ? "root" : "head");
                    break;
                }
            }
            bn->parent = 1 + g;
            bn->members = &gr->chunks[splits[g].first[k]];
            bn->nmembers = splits[g].n[k];
            if (look->reach && bn->nmembers) {
                bn->row = ord.row[bn->members[0]];
                bn->across = ord.beside[bn->members[0]];
                bn->pitch = gn->pitch;
                bn->at = bn->across ? ord.slot[bn->members[0]] : 0;
                for (u32 j = 0; j < bn->nmembers && bn->across; j++) {
                    bn->at = Min(bn->at, (f64)ord.slot[bn->members[j]]);
                    bn->row = Min(bn->row, ord.row[bn->members[j]]);
                }
            }
            for (u32 j = 0; j < bn->nmembers; j++) {
                u32 ci = bn->members[j];
                lines[ci] = lines_known(map, look, &chunks[ci]);
                info[ci].bucket = info[ci].node = (u32)(bn - nodes); /* its bucket stands for it until shown */
            }
        }
    }

    prof("nodes");
    /* where the buckets would be, their chunks as they will look (pass 1): which the view shows */
    u32 bucket_first = 1 + group_count, shown_count = 0;
    nodes[0].least_w = prev->least_w;
    nodes[0].least_h = prev->least_h;
    for (i64 i = node_count - 1; i >= 0; i--)
        Flow_Size(nodes, (u32)i, prev, lines, &ord);
    nodes[0].x = nodes[0].y = 0;
    Flow_Place(nodes, 0);
    {
        BucketBox *bx = PushArray(arena, BucketBox, bucket_total + 1);
        i64 sel_bucket = -1;
        b->linked = PushArray(arena, u8, bucket_total + 1);
        if (vis && vis->sel.size) {
            if (Str8HasPrefix(vis->sel, Str8Lit("0x"))) {
                i64 ci = Look_ChunkAt(chunks, n, Str8ToU64(Str8Skip(vis->sel, 2), 16));
                if (ci >= 0) {
                    sel_bucket = info[ci].bucket;
                    b->sel_addr = chunks[ci].addr;
                    links_of(look, memory, chunks, n, info, (u32)ci, bucket_first, b->linked);
                }
            }
            for (u32 bi = 0; bi < bucket_total && sel_bucket < 0; bi++)
                if (Str8Match(nodes[bucket_first + bi].id, vis->sel)) {
                    sel_bucket = bucket_first + bi;
                    b->sel_bucket = nodes[sel_bucket].key;
                }
        }
        for (u32 bi = 0; bi < bucket_total; bi++) {
            TNode *bn = &nodes[bucket_first + bi];
            BuiltBucket *was = prev->made ? built_find(prev, bn->id) : 0;
            bx[bi] = (BucketBox){ bn->x,
                                  bn->y,
                                  bn->w,
                                  bn->h,
                                  bn->nmembers,
                                  (i64)(bucket_first + bi) == sel_bucket || b->linked[bi],
                                  was && was->promoted,
                                  bn->across };
        }
        u8 *shown = PushArray(arena, u8, bucket_total + 1);
        decide(arena, bx, bucket_total, vis, shown, &b->pending);
        /* the chunks of the buckets shown: nodes now, after the buckets' (each with an id, its address,
         * and a place it keeps) */
        for (u32 bi = 0; bi < bucket_total; bi++)
            if (shown[bi])
                b->promoted += nodes[bucket_first + bi].nmembers;
        PushArray(node_arena, TNode, b->promoted);
        for (u32 bi = 0; bi < bucket_total; bi++) {
            TNode *bn = &nodes[bucket_first + bi];
            bn->promoted = shown[bi];
            if (!shown[bi])
                continue;
            bn->first = node_count;
            bn->count = bn->nmembers;
            for (u32 j = 0; j < bn->nmembers; j++) {
                u32 ci = bn->members[j];
                TNode *cn = &nodes[node_count];
                cn->kind = N_Chunk;
                cn->name = look->sites[site[ci]].name;
                if (look->head && look->head[ci])
                    cn->name = Str8F(arena, "%.*s  (%s)", Str8Expand(cn->name), ord.beside[ci] ? "root" : "head");
                cn->parent = bucket_first + bi;
                cn->chunk = ci;
                cn->lines = lines[ci];
                cn->promoted = b_true;
                cn->id = Str8F(arena, "0x%llx", (unsigned long long)chunks[ci].addr);
                cn->key = Str8Hash(cn->id);
                info[ci].node = node_count++;
                info[ci].shown = ++shown_count;
            }
        }
    }
    Shown *shown_of = PushArray(arena, Shown, shown_count + 1);

    b->texts = view_reads(vis);

    prof("layout 1, promote");
    /* the first bytes of the chunks shown: the only memory read */
    {
        u32 want = b->promoted;
        u64 *src = PushArrayNoZero(arena, u64, want + 1);
        u8 **dst = PushArrayNoZero(arena, u8 *, want + 1);
        u32 *len = PushArrayNoZero(arena, u32, want + 1);
        u32 *got = PushArray(arena, u32, want + 1);
        u32 *which = PushArrayNoZero(arena, u32, want + 1);
        u32 reads = 0;
        for (u32 i = 0; i < n; i++) {
            if (nodes[info[i].node].kind != N_Chunk)
                continue; /* not shown: its bucket stands for it */
            which[reads] = i;
            src[reads] = chunks[i].addr;
            Runtime const *rt = Look_RuntimeOf(look, chunks[i].allocator);
            len[reads] = (u32)Min(chunks[i].size, (u64)Max((u32)SCAN_MAX, rt ? rt->read_max : 0));
            dst[reads] = PushArrayNoZero(arena, u8, len[reads] + 8);
            reads++;
        }
        b32 *late = PushArrayNoZero(arena, b32, reads + 1);
        memory->read(memory, src, dst, len, got, late, reads);
        /* kept, for a pause */
        b->read_addr = src;
        b->read_bytes = dst;
        b->read_got = got;
        b->read_count = reads;
        ChunkRefs *refs = Look_Refs(look, memory->live, arena, which, 0, dst, got, reads);
        for (u32 i = 0; i < reads; i++) {
            Shown *sh = &shown_of[info[which[i]].shown - 1];
            if (refs)
                sh->refs = refs[i];
            sh->bytes = dst[i];
            sh->got = got[i];
            sh->late = late[i];
        }
        /* what their runtimes say they are: each runtime its chunks, all at once */
        b32 *done = PushArray(arena, b32, reads + 1);
        for (u32 i = 0; i < reads; i++) {
            Runtime const *rt = Look_RuntimeOf(look, chunks[which[i]].allocator);
            if (done[i] || !rt || !rt->describe || !memory->live)
                continue;
            u32 cnt = 0;
            u32 *mine = PushArrayNoZero(arena, u32, reads - i + 1);
            for (u32 j = i; j < reads; j++)
                if (!done[j] && Look_RuntimeOf(look, chunks[which[j]].allocator) == rt) {
                    mine[cnt++] = j;
                    done[j] = b_true;
                }
            Chunk *cs = PushArrayNoZero(arena, Chunk, cnt + 1);
            u8 **bs = PushArrayNoZero(arena, u8 *, cnt + 1);
            u32 *gs = PushArrayNoZero(arena, u32, cnt + 1);
            Described *ds = PushArray(arena, Described, cnt + 1);
            for (u32 j = 0; j < cnt; j++) {
                cs[j] = chunks[which[mine[j]]];
                bs[j] = dst[mine[j]];
                gs[j] = got[mine[j]];
            }
            rt->describe(memory->live, cs, bs, gs, cnt, arena, ds);
            for (u32 j = 0; j < cnt; j++)
                shown_of[info[which[mine[j]]].shown - 1].desc = ds[j];
        }
        /* what helpers call a chunk, where its runtime said nothing */
        for (u32 h = 0; h < look->says.chunk_count; h++) {
            HelperChunk *hc = &look->says.chunks[h];
            i64 at = Look_ChunkAt(chunks, n, hc->addr);
            if (at < 0 || chunks[at].addr != hc->addr || !hc->name.size || !info[at].shown ||
                shown_of[info[at].shown - 1].desc.kind.size)
                continue; /* (a chunk not shown has no name to be called by) */
            shown_of[info[at].shown - 1].desc.kind = hc->name;
        }
    }

    prof("read");
    Out refs, edges;
    texts_make(map, b, prev, nodes, 1 + group_count, bucket_total, info, shown_of, &refs, &edges);

    prof("texts");
    /* hashes of the groups and the root: of their children's (a bucket's of its chunks, open or not:
     * zooming into one changes nothing above it) */
    for (i64 i = 1 + group_count - 1; i >= 0; i--) {
        TNode *pn = &nodes[i];
        HashCtx ctx;
        HashBegin(&ctx);
        for (u32 c = pn->first; c < pn->first + pn->count; c++) {
            HashUpdate(&ctx, nodes[c].kind == N_Bucket ? nodes[c].set : nodes[c].hash);
            HashUpdate(&ctx, nodes[c].name);
        }
        pn->hash = pn->kind == N_Mapping ? hash_hex(arena, pn->name) : HashToHex(arena, HashEnd(&ctx));
    }

    kinds_mark(b, prev, view, nodes, node_count, group_count, bucket_total, info);

    prof("hashes, kinds");
    /* boxes again, the chunks shown as they are (pass 2): sizes from the chunks up, then places from the root down */
    for (i64 i = node_count - 1; i >= 0; i--)
        Flow_Size(nodes, (u32)i, prev, lines, &ord);
    b->least_w = nodes[0].least_w;
    b->least_h = nodes[0].least_h;
    nodes[0].x = 0;
    nodes[0].y = 0;
    Flow_Place(nodes, 0);
    Flow_Keep(b, nodes, node_count);

    prof("layout 2, places");
    /* the index */
    Out o = OutMake();
    OutStr(&o, Str8Lit("lopan\t1\n"));
    char const *kinds[] = { "dir", "dir", "file", "chunk", "file" };
    for (u32 i = 0; i < node_count; i++) {
        TNode *nd = &nodes[i];
        OutStr(&o, Str8Lit("n\t"));
        OutField(&o, nd->id);
        OutStr(&o, Str8Lit("\t"));
        if (nd->parent != ~0u)
            OutField(&o, nodes[nd->parent].id);
        OutF(&o, "\t%s\t%.*s\t%u\t%u\t", kinds[nd->kind], Str8Expand(nd->hash), nd->line0, nd->line1);
        OutField(&o, nd->name);
        OutStr(&o, Str8Lit("\n"));
        index_flush(map, &o, b_false);
    }
    u32 emitted = 0;
    b->span_lo = PushArrayNoZero(arena, u64, node_count + 1);
    b->span_hi = PushArrayNoZero(arena, u64, node_count + 1);
    b->span_name = PushArrayNoZero(arena, String8, node_count + 1);
    b->span_count = 0;
    /* the bytes of the chunks in each bucket, and in each group: how many pages they have */
    u64 *held = PushArray(arena, u64, node_count + 1);
    u32 *held_chunks = PushArray(arena, u32, node_count + 1);
    for (u32 i = 0; i < node_count; i++) {
        if (nodes[i].kind != N_Bucket)
            continue;
        for (u32 j = 0; j < nodes[i].nmembers; j++)
            held[i] += Max(chunks[nodes[i].members[j]].size, 1ull);
        held_chunks[i] = nodes[i].nmembers;
        if (nodes[i].parent != ~0u) {
            held[nodes[i].parent] += held[i];
            held_chunks[nodes[i].parent] += held_chunks[i];
        }
    }
    for (u32 i = 0; i < node_count; i++) {
        TNode *nd = &nodes[i];
        emitted++;
        String8 what = what_it_is(nd);
        if (what.size) {
            OutStr(&o, Str8Lit("a\t"));
            OutField(&o, nd->id);
            OutF(&o, "\twhat\t%.*s\n", Str8Expand(what));
        }
        if (nd->kind == N_Mapping && Str8HasPrefix(nd->id, Str8Lit("map-"))) {
            u64 lo = Str8ToU64(Str8Skip(nd->id, 4), 16);
            b->span_lo[b->span_count] = lo;
            b->span_hi[b->span_count] = lo + nd->bytes;
            usize cut = Str8FindSubstr(nd->name, Str8Lit("  ")); /* its name, less its size and permissions */
            b->span_name[b->span_count++] = cut == STR8_NOT_FOUND ? nd->name : Str8Prefix(nd->name, cut);
        }
        if (nd->kind == N_Chunk) {
            OutStr(&o, Str8Lit("a\t"));
            OutField(&o, nd->id);
            OutF(&o, "\tcols\t%u\n", CHUNK_COLS);
            OutStr(&o, Str8Lit("a\t"));
            OutField(&o, nd->id);
            OutF(&o, "\tbytes\t%llu\n", (unsigned long long)chunks[nd->chunk].size);
            /* all its bytes, a page at a time, for lopan's pager: what each is said there (its cells), so a
             * small chunk has its page too, though its box shows all of it */
            u64 size = chunks[nd->chunk].size;
            if (size) {
                pages_say(&o, nd->id, size, 0, map->halts && !chunks[nd->chunk].allocator);
            }
        }
        /* a block's or a region's: its chunks' bytes, one after another (a chunk of none takes one: Block) */
        if ((nd->kind == N_Bucket || nd->kind == N_Group) && held[i])
            pages_say(&o, nd->id, held[i], held_chunks[i], map->halts && nd->kind == N_Group && Halts_For(nd->id));
        if (nd->kind == N_Mapping && nd->bytes) {
            pages_say(&o, nd->id, nd->bytes, 0, b_false);
        }
        b32 leaf = nd->kind == N_Chunk || nd->kind == N_Mapping || (nd->kind == N_Bucket && !nd->promoted);
        /* a summary is a leaf without text, a box with its name; so is a chunk while too far to read */
        b32 text = nd->kind == N_Chunk && b->texts;
        f64 x = map->relative ? nd->rx : nd->x, y = map->relative ? nd->ry : nd->y;
        if (i == 0)
            x = y = 0;
        OutStr(&o, Str8Lit("b\t"));
        OutField(&o, nd->id);
        OutF(&o, "\t%.2f\t%.2f\t%.2f\t%.2f\t%.2f\t%u\t%u\n", x, y, nd->w, nd->h, leaf ? 0 : nd->head, text ? 1 : 0,
             text ? CHUNK_COLS : 0);
        index_flush(map, &o, b_false);
    }
    layers_say(map, b, &o, nodes, node_count, groups, group_count);
    index_add(map, &o, OutString(&edges));
    /* Which site's chunks point to which other's, of all there are: the chunks shown say their own pointers alone, and
     * of a site whose holders are not in sight the window would say that nothing holds it. Not beside what is said chunk
     * by chunk. And of what is picked, a bucket or a chunk, which sites hold that very one; what is said there is
     * not said of its site again */
    if (view == View_Site && look->site_link_count && !look->reach) {
        u8 *shows = PushArray(aside.arena, u8, group_count + 1);           /* the site has chunks that say their own */
        u32 *group_of = PushArray(aside.arena, u32, look->site_count + 1); /* + 1 */
        for (u32 i = 0; i < n; i++) {
            group_of[site[i]] = info[i].group + 1;
            shows[info[i].group] |= info[i].shown != 0;
        }
        TNode const *picked = 0;
        for (u32 i = bucket_first; i < node_count && look->held_by && vis && vis->sel.size && !picked; i++)
            if (((nodes[i].kind == N_Bucket && nodes[i].nmembers) || nodes[i].kind == N_Chunk) &&
                Str8Match(nodes[i].id, vis->sel))
                picked = &nodes[i];
        u64 *holds = 0; /* by site: its pointers into what is picked */
        u32 picked_group = 0;
        if (picked) {
            holds = holders_of(aside.arena, look, picked, info, shown_of);
            picked_group = info[picked->kind == N_Chunk ? picked->chunk : picked->members[0]].group + 1;
        }
        u32 said = 0;
        SiteLink *holders = PushArray(aside.arena, SiteLink, look->site_link_count + look->site_count + 1);
        for (u32 i = 0; i < look->site_count && holds; i++)
            if (holds[i] && group_of[i] && group_of[i] != picked_group)
                holders[said++] = (SiteLink){ group_of[i], (u32)(picked - nodes), holds[i] };
        for (u32 i = 0; i < look->site_link_count; i++) {
            SiteLink l = look->site_links[i];
            u32 from = l.from < look->site_count ? group_of[l.from] : 0,
                to = l.to < look->site_count ? group_of[l.to] : 0;
            if (!from || !to || from == to || shows[from - 1])
                continue;
            if (holds && to == picked_group) { /* (a site's name can be two sites' of one box: from each what it has) */
                u64 there = Min(holds[l.from], l.count);
                holds[l.from] -= there;
                l.count -= there;
            }
            if (l.count)
                holders[said++] = (SiteLink){ from, to, l.count };
        }
        Sort(holders, said, sizeof(SiteLink), site_link_cmp, 0);
        for (u32 i = 0; i < said;) {
            SiteLink sum = holders[i++];
            for (; i < said && holders[i].from == sum.from && holders[i].to == sum.to; i++)
                sum.count += holders[i].count;
            OutStr(&o, Str8Lit("e\tuse\t"));
            OutField(&o, nodes[sum.from].id);
            OutStr(&o, Str8Lit("\t"));
            OutField(&o, nodes[sum.to].id);
            OutF(&o, "\t%llu\tscan\n", (unsigned long long)Map_Rounded(sum.count, 1));
        }
    }
    /* the look's own links (a shape's), between the nodes that stand for their chunks now: the chunk if
     * shown, else its bucket; those between the same two nodes are one, none from a node to itself */
    if (look->link_count) {
        u64 *pair = PushArrayNoZero(arena, u64, look->link_count + 1);
        u32 pairs = 0;
        /* (two kinds, by how far the pointer leads: a reader can turn one off, and each says how many it is. The kind is the
         * lowest bit) */
        static char const *const kind[2] = { "to the same page", "to another page" };
        b32 any[2] = { 0 };
        SpreadUnits units = Spread_Units();
        for (u32 i = 0; i < look->link_count; i++) {
            u32 a = look->link_from[i], z = look->link_to[i], from = info[a].node, to = info[z].node;
            if (from == to)
                continue;
            b32 far = Spread_Far(units, chunks[a].addr + look->link_off[i], chunks[z].addr);
            any[far] = b_true;
            pair[pairs++] = (u64)from << 33 | (u64)to << 1 | far;
        }
        Sort(pair, pairs, sizeof(u64), key_cmp, 0);
        /* and all of them are to be drawn, not the selection's alone (lopan's all-links: an attribute of
         * the root, so it comes and goes with the grain; not said when there is no such link to draw) */
        for (u32 k = 0; k < 2; k++)
            if (any[k])
                OutF(&o, "a\t.\tall-links:%s\t1\n", kind[k]);
        for (u32 i = 0; i < pairs;) {
            u32 same = i;
            while (same < pairs && pair[same] == pair[i])
                same++;
            OutF(&o, "e\t%s\t", kind[pair[i] & 1]);
            OutField(&o, nodes[pair[i] >> 33].id);
            OutStr(&o, Str8Lit("\t"));
            OutField(&o, nodes[(u32)(pair[i] >> 1)].id);
            OutF(&o, "\t%u\tscan\n", same - i);
            i = same;
            index_flush(map, &o, b_false);
        }
    }
    index_add(map, &o, OutString(&refs));
    /* the texts of the buckets whose chunks can be read, sent along (t records): lopan keeps them as if it
     * had asked, so it asks nothing for them, a round trip each saved. In a delta a bucket's t goes only
     * when the bucket changed (it is one of its records) */
    if (b->texts) {
        TextOut again = { 0 };
        if (map->out)
            again = (TextOut){ .text = OutMake(), .paint = OutMake(), .refs = refs, .edges = edges };
        for (u32 bi = 0; bi < b->bucket_count; bi++) {
            BuiltBucket *bk = &b->buckets[bi];
            if (bk->summary)
                continue;
            if (map->out)
                text_again(b, nodes, bucket_first + bi, info, shown_of, &again);
            OutStr(&o, Str8Lit("t\t"));
            OutField(&o, bk->id);
            OutStr(&o, Str8Lit("\t"));
            OutField(&o, map->out ? OutString(&again.text) : bk->text);
            OutStr(&o, Str8Lit("\t"));
            OutField(&o, map->out ? OutString(&again.paint) : bk->paint);
            OutStr(&o, Str8Lit("\t"));
            OutField(&o, bk->hunks);
            OutStr(&o, Str8Lit("\n"));
            index_flush(map, &o, b_false);
        }
        if (map->out) {
            OutRelease(&again.text);
            OutRelease(&again.paint);
        }
    }
    index_flush(map, &o, b_true);
    Build_Say(b, o);
    OutRelease(&refs);
    OutRelease(&edges);
    b->live_bytes = stats.live_bytes;
    prof("index");
    /* the regions (or sites) with chunks, biggest first */
    b->regions = PushArrayNoZero(arena, MapRegion, group_count + 1);
    for (u32 g = 0; g < group_count; g++) {
        if (groups[g].mapping)
            continue;
        MapRegion *rg = &b->regions[b->region_count++];
        rg->id = nodes[1 + g].id;
        rg->name = groups[g].name;
        rg->short_name =
            groups[g].brief.size ? groups[g].brief : region_short(arena, groups[g].key, groups[g].name, view);
        rg->bytes = groups[g].bytes;
        rg->chunks = groups[g].count;
    }
    for (u32 a = 1; a < b->region_count; a++)
        for (u32 k = a; k > 0 && b->regions[k].bytes > b->regions[k - 1].bytes; k--) {
            MapRegion sw = b->regions[k];
            b->regions[k] = b->regions[k - 1];
            b->regions[k - 1] = sw;
        }
    b->nodes = emitted;
    b->bucket_of = PushArrayNoZero(arena, u32, n + 1);
    for (u32 i = 0; i < n; i++) {
        b->bucket_of[i] = info[i].bucket - bucket_first;
        if (chunks[i].born_ns != BORN_BEFORE)
            b->latest_born = Max(b->latest_born, chunks[i].born_ns);
    }
    /* where each bucket ended up, and whether it was shown: for the next view */
    for (u32 bi = 0; bi < b->bucket_count; bi++) {
        TNode *bn = &nodes[bucket_first + bi];
        BuiltBucket *bk = &b->buckets[bi];
        bk->x = bn->x;
        bk->y = bn->y;
        bk->w = bn->w;
        bk->h = bn->h;
        bk->promoted = bn->promoted;
        bk->piece = bn->across;
        bk->count = bn->nmembers;
    }

    /* buckets by id */
    b->table_cap = 16;
    while (b->table_cap < b->bucket_count * 2)
        b->table_cap *= 2;
    b->table = PushArray(arena, u32, b->table_cap);
    for (u32 i = 0; i < b->bucket_count; i++) {
        u32 mask = b->table_cap - 1;
        u32 s = (u32)Str8Hash(b->buckets[i].id) & mask;
        while (b->table[s])
            s = (s + 1) & mask;
        b->table[s] = i + 1;
    }

    /* what only came into or went out of sight since the last build: a bucket opened or closed by
     * the view, a chunk shown that was alive before (or no longer shown, though still alive). lopan
     * shows these without calling them changes (index-delta's shown and hidden) */
    if (prev->made) {
        ArenaTemp t = ScratchGet(&arena, 1);
        u64 *sight = PushArrayNoZero(arena, u64, b->bucket_count + 3 * b->promoted + prev->memo_count + 1);
        u32 ns = 0;
        b32 reading = b->texts != prev->texts; /* zoomed close enough to read, or out again: lines come or go */
        for (u32 bi = 0; bi < b->bucket_count; bi++) {
            BuiltBucket *was = built_find(prev, b->buckets[bi].id);
            if (was && (was->promoted != b->buckets[bi].promoted || (reading && was->promoted)))
                sight[ns++] = Str8Hash(b->buckets[bi].id);
        }
        for (u32 i = 0; i < node_count; i++) {
            if (nodes[i].kind != N_Chunk)
                continue;
            u64 addr = chunks[nodes[i].chunk].addr;
            i64 before = prev->look ? Look_ChunkAt(prev->look->chunks, prev->look->count, addr) : -1;
            b32 was_shown = memo_find(prev, addr) != 0;
            if (before >= 0 && prev->look->chunks[before].addr == addr && (!was_shown || reading))
                sight[ns++] = nodes[i].key;
        }
        /* read during the pause, and now again as it is: no change of its own (its note went), unless its
         * kind says (and its bucket's text changed with it) */
        for (u32 i = 0; i < node_count; i++) {
            if (nodes[i].kind != N_Chunk)
                continue;
            Memo *mw = memo_find(prev, chunks[nodes[i].chunk].addr);
            Mark *mk = Mark_Find(b->marks, b->mark_count, nodes[i].key);
            if (mw && mw->late && (!mk || !mk->kind)) {
                sight[ns++] = nodes[i].key;
                sight[ns++] = nodes[nodes[i].parent].key;
            }
        }
        for (u32 mi = 0; mi < prev->memo_count; mi++) {
            u64 addr = prev->memos[mi].addr;
            i64 now_at = Look_ChunkAt(chunks, n, addr);
            if (!memo_find(b, addr) && now_at >= 0 && chunks[now_at].addr == addr)
                sight[ns++] = Str8Hash(Str8F(t.arena, "0x%llx", (unsigned long long)addr));
        }
        Sort(sight, ns, sizeof(u64), key_cmp, 0);
        b->sight = sight;
        b->sight_count = ns;
        ScratchRelease(t);
    }

    prof("regions, tables");
    Hash h = HashBytes(b->index);
    b32 changed = !MemMatch(h.b, map->last.b, sizeof(h.b));
    map->last = h;
    prof("hash, rest");
    ArenaRelease(node_arena);
    ScratchRelease(aside);
    Build_LetGo(prev);
    map->last_ms = Map_Clock() - t0;
    return changed;
}

internal BuiltBucket *built_find(Build *b, String8 id) {
    if (!b->table_cap)
        return 0;
    u32 mask = b->table_cap - 1;
    for (u32 s = (u32)Str8Hash(id) & mask; b->table[s]; s = (s + 1) & mask)
        if (Str8Match(b->buckets[b->table[s] - 1].id, id))
            return &b->buckets[b->table[s] - 1];
    return 0;
}

internal BuiltBucket *bucket_find(Map *map, String8 id) {
    return built_find(&map->builds[map->cur], id);
}

/* paused: where addr is (or would be) among the bytes kept */
u32 Map_Reads(Map *map, u64 const **addr, u8 *const **bytes, u32 const **got) {
    Build *b = &map->builds[map->cur];
    *addr = b->read_addr;
    *bytes = b->read_bytes;
    *got = b->read_got;
    return b->read_count;
}

String8 Map_Kind(Map *map, String8 id) {
    Build *b = &map->builds[map->cur];
    Mark *m = Mark_Find(b->marks, b->mark_count, Str8Hash(id));
    return m ? Str8C(g_kind_words[m->kind]) : Str8(0, 0);
}

b32 Map_InSight(Map *map, String8 id) {
    Build *b = &map->builds[map->cur];
    u64 key = Str8Hash(id);
    u32 lo = SortedFromKeys(b->sight, b->sight_count, key);
    return lo < b->sight_count && b->sight[lo] == key;
}

String8 Map_Index(Map *map) {
    return map->builds[map->cur].index;
}
void Map_Out(Map *map, i32 fd) {
    map->out = fd;
}
/* a summary's lines, made now that they are asked for: each chunk's first line */
internal void summary_make(Map *map, BuiltBucket *bk) {
    if (!bk->summary || bk->text.size)
        return;
    Build *b = &map->builds[map->cur];
    TextOut t = { 0 };
    t.text = OutMake();
    t.paint = OutMake();
    ArenaTemp tmp = ScratchGet(&b->arena, 1);
    for (u32 k = 0; k < bk->count; k++) {
        u32 ci = bk->chunk_of[k];
        head_line(tmp.arena, &t, &b->look->chunks[ci], b->look->sites[b->look->site[ci]].name);
    }
    ScratchRelease(tmp);
    bk->text = Str8Copy(b->arena, OutString(&t.text));
    bk->paint = Str8Copy(b->arena, OutString(&t.paint));
    OutRelease(&t.text);
    OutRelease(&t.paint);
}

String8 Map_Text(Map *map, String8 id) {
    BuiltBucket *bk = bucket_find(map, id);
    if (bk)
        summary_make(map, bk);
    return bk ? bk->text : Str8(0, 0);
}
String8 Map_Paint(Map *map, String8 id) {
    BuiltBucket *bk = bucket_find(map, id);
    if (bk)
        summary_make(map, bk);
    return bk ? bk->paint : Str8(0, 0);
}
String8 Map_Hunks(Map *map, String8 id) {
    BuiltBucket *bk = bucket_find(map, id);
    return bk ? bk->hunks : Str8(0, 0);
}
u64 *Map_Under(Map *map, Arena *arena, String8 id, u32 *count) {
    Build *b = &map->builds[map->cur];
    *count = 0;
    if (!b->look || !b->bucket_of)
        return 0;
    u64 *addrs = PushArrayNoZero(arena, u64, b->look->count + 1);
    b32 all = Str8Match(id, Str8Lit("."));
    for (u32 i = 0; i < b->look->count; i++) {
        /* a bucket's id is its group's, `/`, and where it is */
        String8 in = b->buckets[b->bucket_of[i]].id;
        if (all || Str8Match(in, id) || (in.size > id.size && Str8HasPrefix(in, id) && in.str[id.size] == '/'))
            addrs[(*count)++] = b->look->chunks[i].addr;
    }
    return addrs;
}

u32 Map_Tops(Map *map, Arena *arena, String8 **ids, String8 **names, String8 **kinds) {
    Build *b = &map->builds[map->cur];
    String8 index = b->index;
    u32 lines = 1, count = 0;
    if (b->by_type) {
        /* those further in, too, and in closed boxes: a type is found by its name wherever it is */
        *ids = PushArray(arena, String8, b->tree_count + 1);
        *names = PushArray(arena, String8, b->tree_count + 1);
        *kinds = PushArray(arena, String8, b->tree_count + 1);
        for (u32 i = 1; i < b->tree_count; i++, count++) {
            (*ids)[count] = b->tree[i].id;
            (*names)[count] = b->tree[i].name;
            (*kinds)[count] = b->tree[i].kind == N_Type ? Str8Lit("file") : Str8Lit("dir");
        }
        return count;
    }
    for (usize i = 0; i < index.size; i++)
        lines += index.str[i] == '\n';
    *ids = PushArray(arena, String8, lines);
    *names = PushArray(arena, String8, lines);
    *kinds = PushArray(arena, String8, lines);
    while (index.size) {
        /* n ID PARENT KIND HASH . . NAME */
        String8 line = Str8Eat(&index, '\n'), f[8];
        for (u32 i = 0; i < 8; i++)
            f[i] = Str8Eat(&line, '\t');
        if (!Str8Match(f[0], Str8Lit("n")) || !Str8Match(f[2], Str8Lit(".")))
            continue;
        (*ids)[count] = Str8Unescape(arena, f[1]);
        (*kinds)[count] = f[3];
        (*names)[count++] = Str8Unescape(arena, f[7]);
    }
    return count;
}

MapRegion const *Map_Parts(Map *map, u32 *count, u64 *resident) {
    Build *b = &map->builds[map->cur];
    *count = b->part_count;
    *resident = b->resident;
    return b->parts;
}

u64 Map_LastMs(Map *map) {
    return map->last_ms;
}
u32 Map_Chunks(Map *map) {
    Look const *look = map->builds[map->cur].look;
    return look ? look->count : 0;
}
String8 const *Map_HelperStats(Map *map, u32 *count) {
    Look const *look = map->builds[map->cur].look;
    *count = look ? look->says.stat_count : 0;
    return look ? look->says.stats : 0;
}

MapRegion const *Map_Regions(Map *map, u32 *count, u64 *live_bytes) {
    Build *b = &map->builds[map->cur];
    *count = b->region_count;
    *live_bytes = b->live_bytes;
    return b->regions;
}

u32 Map_Nodes(Map *map) {
    return map->builds[map->cur].nodes;
}
u32 Map_Promoted(Map *map) {
    return map->builds[map->cur].promoted;
}
b32 Map_OfObjects(Map *map) {
    return map->builds[map->cur].by_type;
}
b32 Map_Pending(Map *map) {
    return map->builds[map->cur].pending;
}
