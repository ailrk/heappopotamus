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
#include "heap_build.h"

#include <math.h>
#include <stdlib.h>
#include <time.h>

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

String8 Map_SizeText(Arena *arena, u64 n) {
    return Rt_SizeText(arena, n);
}

String8 Map_HashHex(Arena *arena, String8 s) {
    return HashToHex(arena, HashBytes(s));
}

u64 Map_Clock(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64)ts.tv_sec * 1000 + (u64)ts.tv_nsec / 1000000;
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
            Groups_BucketRange(nodes[i].id, &lo_of[i], &end_of[i]);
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
                    Memo *mw = Text_MemoFind(prev, c->addr), *mn = Text_MemoFind(b, c->addr);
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
            Groups_BucketRange(bn->id, &lo, &end);
            u16 alloc0 = bn->nmembers ? chunks[bn->members[0]].allocator : 0;
            for (u32 k = Groups_ChunkFrom(was, nwas, lo); k < nwas && was[k].addr < end; k++)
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

/* A build of the map under way: what its stages leave for each other (Map_Build has their order) */
typedef struct {
    Map *map;
    Build *b, *prev; /* the one made, and the one before */
    Look *look;
    Memory *memory;
    ViewKind view;
    Visible const *vis;
    Arena *arena;      /* kept until after the next build */
    Arena *aside;      /* until this one is done */
    Arena *node_arena; /* the nodes alone: they are added to in place */
    ChunkInfo *info;   /* of every chunk */
    u32 *lines;        /* each chunk's, as known */
    Order ord;         /* where a shape's chunks are drawn (heap_order.c): of a look that has one */
    Group *groups;
    Split *splits; /* each group's buckets */
    u32 group_count, bucket_total;
    TNode *nodes; /* the root, the groups, the buckets, then the chunks shown */
    u32 node_count;
    Shown *shown_of; /* of the chunks shown (ChunkInfo.shown) */
    u32 shown_count;
    Out refs, edges; /* what the texts mention and point to */
} Making;

/* groups: regions or sites */
internal void make_groups(Making *m) {
    Look *look = m->look;
    ViewKind view = m->view;
    Arena *arena = m->arena;
    ChunkInfo *info = m->info;
    Chunk const *chunks = look->chunks;
    u32 n = look->count;
    u32 const *site = look->site;
    Mappings maps = look->maps;
    /* (room for those there may be at first, doubled when it is not enough: there are few, though each
     * chunk could be one of its own) */
    u32 group_cap = Max(look->site_count, 1u) + maps.count + 64;
    m->groups = PushArray(arena, Group, group_cap);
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
                m->groups[g].count++;
                m->groups[g].bytes += chunks[i].size;
                continue;
            }
        }
        if (view == View_Site) {
            if (site_group[site[i]] != ~0u) {
                g = site_group[site[i]];
                info[i].group = g;
                m->groups[g].count++;
                m->groups[g].bytes += chunks[i].size;
                continue;
            }
            key = look->sites[site[i]].name;
            name = key;
        } else {
            key = Groups_RegionKey(arena, maps, &chunks[i], &name);
        }
        for (; g < m->group_count; g++)
            if (Str8Match(m->groups[g].key, key))
                break;
        if (slot == memo_count && memo_count < MEMO) {
            memo_of[memo_count] = of;
            memo_group[memo_count++] = g;
        }
        if (view == View_Site)
            site_group[site[i]] = g;
        if (g == m->group_count) {
            if (m->group_count + maps.count + 1 >= group_cap) { /* (and the mappings', added after) */
                Group *more = PushArray(arena, Group, (usize)group_cap * 2);
                MemCopy(more, m->groups, (usize)m->group_count * sizeof(Group));
                m->groups = more;
                group_cap *= 2;
            }
            m->groups[g].site = view == View_Site ? site[i] : ~0u;
            m->groups[g].key = key;
            m->groups[g].name = name;
            m->groups[g].first_addr = chunks[i].addr;
            Runtime const *its = chunks[i].allocator ? Look_RuntimeOf(look, chunks[i].allocator) : 0;
            m->groups[g].front = its && its->regions_first;
            m->group_count++;
        }
        info[i].group = g;
        m->groups[g].count++;
        m->groups[g].bytes += chunks[i].size;
    }
    for (u32 g = 0; g < m->group_count; g++)
        m->groups[g].chunks = PushArrayNoZero(arena, u32, m->groups[g].count);
    for (u32 i = 0; i < n; i++) {
        Group *g = &m->groups[info[i].group];
        g->chunks[g->n++] = i;
        g->used += Min(chunks[i].used, chunks[i].size);
    }
    if (view == View_Address)
        Groups_OfMappings(arena, look, m->groups, &m->group_count);
    Sort(m->groups, m->group_count, sizeof(Group), view == View_Site ? group_name_cmp : group_cmp, 0);
    for (u32 g = 0; g < m->group_count; g++)
        for (u32 k = 0; k < m->groups[g].n; k++)
            info[m->groups[g].chunks[k]].group = g;
}

/* buckets in each group */
internal void make_buckets(Making *m) {
    Build *b = m->b;
    Build *prev = m->prev;
    Look *look = m->look;
    ViewKind view = m->view;
    Visible const *vis = m->vis;
    Arena *arena = m->arena;
    Group *groups = m->groups;
    u32 group_count = m->group_count;
    Chunk const *chunks = look->chunks;
    m->splits = PushArray(arena, Split, group_count + 1);
    b->cuts = PushArray(arena, BuiltCut, group_count + 1);
    u32 cut_next = 0;
    for (u32 g = 0; g < group_count; g++) {
        Group *gr = &groups[g];
        Split *s = &m->splits[g];
        if (!gr->n)
            continue; /* a mapping: no buckets */
        if (look->reach) {
            Groups_SplitInOrder(arena, look, &m->ord, gr, Str8F(arena, "site-%.*s", Str8Expand(gr->key)), s);
            m->bucket_total += s->count;
            continue;
        }
        String8 key = view == View_Site ? Str8F(arena, "site-%.*s", Str8Expand(gr->key)) : gr->key;
        Groups_Split(arena, chunks, gr, key, prev, vis, &cut_next, s);
        b->cuts[b->cut_count++] = (BuiltCut){ key, s->ranges, s->count };
        m->bucket_total += s->count;
    }
}

/* the program: how it is, how much it has, and what is not told here */
internal String8 root_name(Making *m) {
    Map *map = m->map;
    Look *look = m->look;
    Memory *memory = m->memory;
    Arena *arena = m->arena;
    u32 n = look->count;
    ModelStats stats = look->stats;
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
    String8 name = Str8F(arena, "%.*s (pid %d%.*s)  %.*s, %u %s", Str8Expand(look->name), look->pid, Str8Expand(how),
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
        name = Str8F(arena, "%.*s of %s; ", Str8Expand(name), of_c ? "C code and stacks" : "stacks");
        if (never.size)
            name = Str8Cat2(arena, name, never);
        else if (types->language)
            name = Str8F(arena, "%.*swhat %s made is told by type (g)", Str8Expand(name), types->language);
    }
    if (walked && types && types->part)
        name = Str8F(arena, "%.*s; of what %s made only %s", Str8Expand(name), types->language, types->part);
    if (whole->left_out.size)
        name = Str8F(arena, "%.*s; %.*s", Str8Expand(name), Str8Expand(whole->left_out));
    if (look->note.size)
        name = Str8F(arena, "%.*s  %.*s", Str8Expand(name), Str8Expand(look->note));
    return name;
}

/* a group's name, with how much it has and what is known of it. One that has no site gets a name of its own
 * (Group.name, brief) */
internal String8 group_name(Making *m, Group *gr) {
    Look *look = m->look;
    ViewKind view = m->view;
    Arena *arena = m->arena;
    Chunk const *chunks = look->chunks;
    ModelStats stats = look->stats;
    /* how far, in tenths: a nursery fills all the time, and exact it would be another name at every look */
    u64 tenths = view == View_Address && gr->used ? (gr->used * 10 + gr->bytes / 2) / gr->bytes : 0;
    String8 filled = tenths >= 10 ? Str8Lit(", full")
                     : tenths     ? Str8F(arena, ", about %llu0%% filled", (unsigned long long)tenths)
                     : view == View_Address && gr->used ? Str8Lit(", hardly filled")
                                                        : Str8(0, 0);
    String8 name = gr->mapping ? gr->name
                               /* (the size first: a small box cuts its name, and the size says the most) */
                               : Str8F(arena, "%.*s  %.*s%.*s, %u %s", Str8Expand(gr->name),
                                       Str8Expand(Map_SizeText(arena, gr->bytes)), Str8Expand(filled), gr->count,
                                       gr->count == 1 ? "chunk" : "chunks");
    if (look->site_note && !gr->mapping && gr->site != ~0u && look->site_note[gr->site].size)
        name = Str8F(arena, "%.*s  %.*s", Str8Expand(name), Str8Expand(look->site_note[gr->site]));
    /* the chunks no call site is known of: said what they are, the half that matters first (a small
     * box cuts its name at the end) */
    if (view == View_Site && !gr->mapping && Str8Match(gr->key, Str8Lit(SITE_FOUND))) {
        /* (all of it a language's: then that is what it is, and where it is told apart) */
        Runtime const *its = gr->n ? Look_RuntimeOf(look, chunks[gr->chunks[0]].allocator) : 0;
        for (u32 k = 0; k < gr->n && its; k++)
            if (chunks[gr->chunks[k]].allocator != chunks[gr->chunks[0]].allocator || !chunks[gr->chunks[k]].allocator)
                its = 0;
        String8 rest = Str8Trim(Str8Skip(name, gr->name.size));
        gr->name = its && its->language ? Str8F(arena, "%swhat %s made", its->part ? "a part of " : "", its->language)
                                        : Str8Lit("not seen being allocated");
        gr->brief = its && its->language ? Str8F(arena, "%s's", its->language) : Str8Lit("not seen");
        name = its && its->language && its->part
                   ? Str8F(arena, "%.*s  %.*s: %s", Str8Expand(gr->name), Str8Expand(rest), its->part)
               : its && its->language
                   ? Str8F(arena, "%.*s  %.*s, by which calls is not known; %s", Str8Expand(gr->name), Str8Expand(rest),
                           its->types ? "by type (g) says what it is" : "by address (g) tells it apart")
                   : Str8F(arena, "%.*s  %.*s, there before heappopotamus looked, or a runtime's own",
                           Str8Expand(gr->name), Str8Expand(rest));
    }
    if (view == View_Site && !gr->mapping && Str8Match(gr->key, Str8Lit(SITE_STACKS))) {
        String8 rest = Str8Trim(Str8Skip(name, gr->name.size));
        gr->name = Str8Lit("the threads' stacks");
        gr->brief = Str8Lit("stacks");
        name = Str8F(arena, "%.*s  %.*s, a frame each", Str8Expand(gr->name), Str8Expand(rest));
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
            name =
                Str8F(arena, "%.*s  (what points to it: not known, %.*s of the memory is in swap and was left there)",
                      Str8Expand(name), Str8Expand(Map_SizeText(arena, look->unheld_swap)));
        else if (lost && look->unheld_partial)
            name = Str8F(arena, "%.*s  (what points to it: not known, not all memory was read)", Str8Expand(name));
        else if (lost && lost == gr->count)
            name = Str8F(arena, "%.*s  none pointed to%.*s", Str8Expand(name), Str8Expand(ago));
        else if (lost)
            name = Str8F(arena, "%.*s  %u not pointed to (%.*s)%.*s", Str8Expand(name), lost,
                         Str8Expand(Map_SizeText(arena, lost_bytes)), Str8Expand(ago));
    }
    if (Str8Match(gr->key, Str8Lit("heap")) && stats.brks)
        name = Str8F(arena, "%.*s  (its end moved by %.*s too, %llu times)", Str8Expand(name),
                     Str8Expand(look->sites[look->brk_site].name), (unsigned long long)stats.brks);
    return name;
}

/* how far apart the levels of a tree are (TNode.pitch) */
internal f64 tree_pitch(Making *m, Group const *gr) {
    Map *map = m->map;
    Look *look = m->look;
    Chunk const *chunks = look->chunks;
    /* far enough for the tallest chunk it may have and its bucket's frame,
     * and for the whole to be about twice as wide as it is tall: its lines have room */
    f64 across = 0, tallest = 0;
    u32 levels = 0;
    for (u32 k = 0; k < gr->n; k++) {
        u32 ci = gr->chunks[k];
        if (!m->ord.beside[ci])
            continue;
        across = Max(across, (f64)m->ord.slot[ci] + 1);
        levels = Max(levels, m->ord.row[ci] + 1);
        tallest = Max(tallest, 2.0 * Max(Text_LinesKnown(map, look, &chunks[ci]), Text_LinesGuessed(&chunks[ci])) + 2);
    }
    return levels ? Max(tallest + 6 * GAP, floor(across * TREE_PITCH / (2.0 * levels))) : 0;
}

/* what most of its chunks are, how many they are, and where */
internal String8 bucket_name(Making *m, Group const *gr, Split const *s, u32 k) {
    Look *look = m->look;
    ViewKind view = m->view;
    Arena *arena = m->arena;
    Chunk const *chunks = look->chunks;
    u32 const *site = look->site;
    Mappings maps = look->maps;
    u64 lo = chunks[gr->chunks[s->first[k]]].addr;
    /* its name says what is in it: the site most of its chunks come from, how many, and where */
    u32 best = 0, best_n = 0;
    for (u32 j = 0; j < s->n[k]; j++) {
        u32 sj = site[gr->chunks[s->first[k] + j]], same = 0;
        for (u32 q = 0; q < s->n[k]; q++)
            same += site[gr->chunks[s->first[k] + q]] == sj;
        if (same > best_n) {
            best_n = same;
            best = sj;
        }
        if (best_n * 2 > s->n[k])
            break;
    }
    String8 most = look->sites[best].name;
    if (Look_Walked(most) && s->n[k]) {
        /* found by walking (no call site): named by what they are, their region's few letters */
        Chunk const *c0 = &chunks[gr->chunks[s->first[k]]];
        String8 rname;
        String8 rkey = Groups_RegionKey(arena, maps, c0, &rname);
        most = Groups_RegionShort(arena, rkey, rname, View_Address);
    }
    String8 name;
    /* (in the box of that very site its name would say nothing, but be read as another of the same) */
    if (view == View_Site && best_n == s->n[k] && Str8Match(most, gr->name))
        name = Str8F(arena, "%u %s  %llx", best_n, best_n == 1 ? "chunk" : "chunks", (unsigned long long)lo);
    else
        name = best_n == s->n[k] ? Str8F(arena, "%.*s  x%u  %llx", Str8Expand(most), best_n, (unsigned long long)lo)
                                 : Str8F(arena, "%.*s  x%u +%u  %llx", Str8Expand(most), best_n, s->n[k] - best_n,
                                         (unsigned long long)lo);
    /* where a structure begins is said from far too */
    for (u32 j = 0; look->head && j < s->n[k]; j++) {
        u32 ci = gr->chunks[s->first[k] + j];
        if (look->head[ci]) { /* (a tree's is its root) */
            name = Str8F(arena, "%.*s  (%s)", Str8Expand(name), m->ord.beside[ci] ? "root" : "head");
            break;
        }
    }
    return name;
}

/* the k-th bucket of a group, and that its chunks are in it */
internal void bucket_node(Making *m, u32 g, u32 k, TNode *bn) {
    Map *map = m->map;
    Look *look = m->look;
    ChunkInfo *info = m->info;
    u32 *lines = m->lines;
    TNode *nodes = m->nodes;
    Chunk const *chunks = look->chunks;
    Group *gr = &m->groups[g];
    Split const *s = &m->splits[g];
    TNode const *gn = &m->nodes[1 + g];
    bn->kind = N_Bucket;
    bn->id = s->ids[k];
    bn->range = s->ranges[k];
    bn->key = Str8Hash(bn->id);
    bn->name = bucket_name(m, gr, s, k);
    bn->parent = 1 + g;
    bn->members = &gr->chunks[s->first[k]];
    bn->nmembers = s->n[k];
    if (look->reach && bn->nmembers) {
        bn->row = m->ord.row[bn->members[0]];
        bn->across = m->ord.beside[bn->members[0]];
        bn->pitch = gn->pitch;
        bn->at = bn->across ? m->ord.slot[bn->members[0]] : 0;
        for (u32 j = 0; j < bn->nmembers && bn->across; j++) {
            bn->at = Min(bn->at, (f64)m->ord.slot[bn->members[j]]);
            bn->row = Min(bn->row, m->ord.row[bn->members[j]]);
        }
    }
    for (u32 j = 0; j < bn->nmembers; j++) {
        u32 ci = bn->members[j];
        lines[ci] = Text_LinesKnown(map, look, &chunks[ci]);
        info[ci].bucket = info[ci].node = (u32)(bn - nodes); /* its bucket stands for it until shown */
    }
}

/* the root, the groups, the buckets; a chunk has a node only once its bucket is shown (show_chunks) */
internal void make_nodes(Making *m) {
    Look *look = m->look;
    ViewKind view = m->view;
    Arena *arena = m->arena;
    Group *groups = m->groups;
    u32 group_count = m->group_count;
    Split *splits = m->splits;
    u32 bucket_total = m->bucket_total;
    Chunk const *chunks = look->chunks;
    m->node_count = 1 + group_count + bucket_total;
    m->node_arena =
        ArenaAlloc(GB(64)); /* (nothing else is in it: they are added to in place, and go with the build done) */
    TNode *nodes = m->nodes = PushArray(m->node_arena, TNode, m->node_count + 1);
    nodes[0].kind = N_Root;
    nodes[0].id = Str8Lit(".");
    nodes[0].key = Str8Hash(nodes[0].id);
    nodes[0].parent = ~0u;
    nodes[0].name = root_name(m);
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
        gn->name = group_name(m, gr);
        gn->parent = 0;
        gn->rows = look->reach != 0 && !gr->mapping;
        if (gn->rows && gr->n > 1) {
            Chunk const *head = &chunks[gr->chunks[0]], *tail = &chunks[gr->chunks[gr->n - 1]];
            gn->grows_first =
                head->born_ns != BORN_BEFORE && tail->born_ns != BORN_BEFORE && head->born_ns > tail->born_ns;
        }
        if (gn->rows)
            gn->pitch = tree_pitch(m, gr);
        gn->first = next_bucket;
        gn->count = splits[g].count;
        for (u32 k = 0; k < splits[g].count; k++)
            bucket_node(m, g, k, &nodes[next_bucket++]);
    }
}

/* the bucket that is chosen or has the chunk that is, and those that chunk's pointers lead to (Build.linked); -1: none */
internal i64 chosen_bucket(Making *m) {
    Build *b = m->b;
    Look *look = m->look;
    Memory *memory = m->memory;
    Visible const *vis = m->vis;
    Arena *arena = m->arena;
    ChunkInfo *info = m->info;
    u32 bucket_total = m->bucket_total;
    TNode *nodes = m->nodes;
    Chunk const *chunks = look->chunks;
    u32 n = look->count;
    u32 bucket_first = 1 + m->group_count;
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
    return sel_bucket;
}

/* the chunks of the buckets shown: nodes now, after the buckets' (each with an id, its address,
 * and a place it keeps) */
internal void show_chunks(Making *m, u8 const *shown) {
    Build *b = m->b;
    Look *look = m->look;
    Arena *arena = m->arena;
    Arena *node_arena = m->node_arena;
    ChunkInfo *info = m->info;
    u32 *lines = m->lines;
    u32 bucket_total = m->bucket_total;
    TNode *nodes = m->nodes;
    Chunk const *chunks = look->chunks;
    u32 const *site = look->site;
    u32 bucket_first = 1 + m->group_count;
    for (u32 bi = 0; bi < bucket_total; bi++)
        if (shown[bi])
            b->promoted += nodes[bucket_first + bi].nmembers;
    PushArray(node_arena, TNode, b->promoted);
    for (u32 bi = 0; bi < bucket_total; bi++) {
        TNode *bn = &nodes[bucket_first + bi];
        bn->promoted = shown[bi];
        if (!shown[bi])
            continue;
        bn->first = m->node_count;
        bn->count = bn->nmembers;
        for (u32 j = 0; j < bn->nmembers; j++) {
            u32 ci = bn->members[j];
            TNode *cn = &nodes[m->node_count];
            cn->kind = N_Chunk;
            cn->name = look->sites[site[ci]].name;
            if (look->head && look->head[ci])
                cn->name = Str8F(arena, "%.*s  (%s)", Str8Expand(cn->name), m->ord.beside[ci] ? "root" : "head");
            cn->parent = bucket_first + bi;
            cn->chunk = ci;
            cn->lines = lines[ci];
            cn->promoted = b_true;
            cn->id = Str8F(arena, "0x%llx", (unsigned long long)chunks[ci].addr);
            cn->key = Str8Hash(cn->id);
            info[ci].node = m->node_count++;
            info[ci].shown = ++m->shown_count;
        }
    }
    m->shown_of = PushArray(arena, Shown, m->shown_count + 1);
}

/* where the buckets would be, their chunks as they will look (pass 1): which the view shows */
internal void choose_shown(Making *m) {
    Build *b = m->b;
    Build *prev = m->prev;
    Visible const *vis = m->vis;
    Arena *arena = m->arena;
    u32 *lines = m->lines;
    u32 bucket_total = m->bucket_total;
    TNode *nodes = m->nodes;
    u32 node_count = m->node_count;
    u32 bucket_first = 1 + m->group_count;
    nodes[0].least_w = prev->least_w;
    nodes[0].least_h = prev->least_h;
    for (i64 i = node_count - 1; i >= 0; i--)
        Flow_Size(nodes, (u32)i, prev, lines, &m->ord);
    nodes[0].x = nodes[0].y = 0;
    Flow_Place(nodes, 0);
    i64 sel_bucket = chosen_bucket(m);
    BucketBox *bx = PushArray(arena, BucketBox, bucket_total + 1);
    for (u32 bi = 0; bi < bucket_total; bi++) {
        TNode *bn = &nodes[bucket_first + bi];
        BuiltBucket *was = prev->made ? Groups_BuiltFind(prev, bn->id) : 0;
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
    Shown_Decide(arena, bx, bucket_total, vis, shown, &b->pending);
    show_chunks(m, shown);
}

/* what their runtimes say the chunks read are: each runtime its chunks, all at once */
internal void ask_runtimes(Making *m, u32 const *which) {
    Look *look = m->look;
    Memory *memory = m->memory;
    Arena *arena = m->arena;
    ChunkInfo *info = m->info;
    Shown *shown_of = m->shown_of;
    Chunk const *chunks = look->chunks;
    u32 n = look->count;
    u8 **dst = m->b->read_bytes;
    u32 *got = m->b->read_got, reads = m->b->read_count;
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

/* the first bytes of the chunks shown: the only memory read */
internal void read_shown(Making *m) {
    Build *b = m->b;
    Look *look = m->look;
    Memory *memory = m->memory;
    Arena *arena = m->arena;
    ChunkInfo *info = m->info;
    TNode *nodes = m->nodes;
    Shown *shown_of = m->shown_of;
    Chunk const *chunks = look->chunks;
    u32 n = look->count;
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
    ask_runtimes(m, which);
}

/* hashes of the groups and the root: of their children's (a bucket's of its chunks, open or not:
 * zooming into one changes nothing above it) */
internal void hash_groups(Making *m) {
    Arena *arena = m->arena;
    u32 group_count = m->group_count;
    TNode *nodes = m->nodes;
    for (i64 i = 1 + group_count - 1; i >= 0; i--) {
        TNode *pn = &nodes[i];
        HashCtx ctx;
        HashBegin(&ctx);
        for (u32 c = pn->first; c < pn->first + pn->count; c++) {
            HashUpdate(&ctx, nodes[c].kind == N_Bucket ? nodes[c].set : nodes[c].hash);
            HashUpdate(&ctx, nodes[c].name);
        }
        pn->hash = pn->kind == N_Mapping ? Map_HashHex(arena, pn->name) : HashToHex(arena, HashEnd(&ctx));
    }
}

/* boxes again, the chunks shown as they are (pass 2): sizes from the chunks up, then places from the root down */
internal void place_boxes(Making *m) {
    Build *b = m->b;
    Build *prev = m->prev;
    u32 *lines = m->lines;
    TNode *nodes = m->nodes;
    u32 node_count = m->node_count;
    for (i64 i = node_count - 1; i >= 0; i--)
        Flow_Size(nodes, (u32)i, prev, lines, &m->ord);
    b->least_w = nodes[0].least_w;
    b->least_h = nodes[0].least_h;
    nodes[0].x = 0;
    nodes[0].y = 0;
    Flow_Place(nodes, 0);
    Flow_Keep(b, nodes, node_count);
}

/* its n records */
internal void write_nodes(Making *m, Out *o) {
    Map *map = m->map;
    TNode *nodes = m->nodes;
    u32 node_count = m->node_count;
    char const *kinds[] = { "dir", "dir", "file", "chunk", "file" };
    for (u32 i = 0; i < node_count; i++) {
        TNode *nd = &nodes[i];
        OutStr(o, Str8Lit("n\t"));
        OutField(o, nd->id);
        OutStr(o, Str8Lit("\t"));
        if (nd->parent != ~0u)
            OutField(o, nodes[nd->parent].id);
        OutF(o, "\t%s\t%.*s\t%u\t%u\t", kinds[nd->kind], Str8Expand(nd->hash), nd->line0, nd->line1);
        OutField(o, nd->name);
        OutStr(o, Str8Lit("\n"));
        index_flush(map, o, b_false);
    }
}

/* what is said of each node, and its box */
internal void write_boxes(Making *m, Out *o) {
    Map *map = m->map;
    Build *b = m->b;
    Look *look = m->look;
    Arena *arena = m->arena;
    TNode *nodes = m->nodes;
    u32 node_count = m->node_count;
    Chunk const *chunks = look->chunks;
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
        String8 what = Layers_WhatItIs(nd);
        if (what.size) {
            OutStr(o, Str8Lit("a\t"));
            OutField(o, nd->id);
            OutF(o, "\twhat\t%.*s\n", Str8Expand(what));
        }
        if (nd->kind == N_Mapping && Str8HasPrefix(nd->id, Str8Lit("map-"))) {
            u64 lo = Str8ToU64(Str8Skip(nd->id, 4), 16);
            b->span_lo[b->span_count] = lo;
            b->span_hi[b->span_count] = lo + nd->bytes;
            usize cut = Str8FindSubstr(nd->name, Str8Lit("  ")); /* its name, less its size and permissions */
            b->span_name[b->span_count++] = cut == STR8_NOT_FOUND ? nd->name : Str8Prefix(nd->name, cut);
        }
        if (nd->kind == N_Chunk) {
            OutStr(o, Str8Lit("a\t"));
            OutField(o, nd->id);
            OutF(o, "\tcols\t%u\n", CHUNK_COLS);
            OutStr(o, Str8Lit("a\t"));
            OutField(o, nd->id);
            OutF(o, "\tbytes\t%llu\n", (unsigned long long)chunks[nd->chunk].size);
            /* all its bytes, a page at a time, for lopan's pager: what each is said there (its cells), so a
             * small chunk has its page too, though its box shows all of it */
            u64 size = chunks[nd->chunk].size;
            if (size) {
                Layers_PagesSay(o, nd->id, size, 0, map->halts && !chunks[nd->chunk].allocator);
            }
        }
        /* a block's or a region's: its chunks' bytes, one after another (a chunk of none takes one: Block) */
        if ((nd->kind == N_Bucket || nd->kind == N_Group) && held[i])
            Layers_PagesSay(o, nd->id, held[i], held_chunks[i], map->halts && nd->kind == N_Group && Halts_For(nd->id));
        if (nd->kind == N_Mapping && nd->bytes) {
            Layers_PagesSay(o, nd->id, nd->bytes, 0, b_false);
        }
        b32 leaf = nd->kind == N_Chunk || nd->kind == N_Mapping || (nd->kind == N_Bucket && !nd->promoted);
        /* a summary is a leaf without text, a box with its name; so is a chunk while too far to read */
        b32 text = nd->kind == N_Chunk && b->texts;
        f64 x = map->relative ? nd->rx : nd->x, y = map->relative ? nd->ry : nd->y;
        if (i == 0)
            x = y = 0;
        OutStr(o, Str8Lit("b\t"));
        OutField(o, nd->id);
        OutF(o, "\t%.2f\t%.2f\t%.2f\t%.2f\t%.2f\t%u\t%u\n", x, y, nd->w, nd->h, leaf ? 0 : nd->head, text ? 1 : 0,
             text ? CHUNK_COLS : 0);
        index_flush(map, o, b_false);
    }
}

/* Which site's chunks point to which other's, of all there are: the chunks shown say their own pointers alone, and
 * of a site whose holders are not in sight the window would say that nothing holds it. Not beside what is said chunk
 * by chunk. And of what is picked, a bucket or a chunk, which sites hold that very one; what is said there is
 * not said of its site again */
internal void write_site_links(Making *m, Out *o) {
    Look *look = m->look;
    ViewKind view = m->view;
    Visible const *vis = m->vis;
    Arena *aside = m->aside;
    ChunkInfo *info = m->info;
    u32 group_count = m->group_count;
    TNode *nodes = m->nodes;
    u32 node_count = m->node_count;
    Shown *shown_of = m->shown_of;
    u32 n = look->count;
    u32 const *site = look->site;
    u32 bucket_first = 1 + m->group_count;
    if (view != View_Site || !look->site_link_count || look->reach)
        return;
    u8 *shows = PushArray(aside, u8, group_count + 1);           /* the site has chunks that say their own */
    u32 *group_of = PushArray(aside, u32, look->site_count + 1); /* + 1 */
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
        holds = holders_of(aside, look, picked, info, shown_of);
        picked_group = info[picked->kind == N_Chunk ? picked->chunk : picked->members[0]].group + 1;
    }
    u32 said = 0;
    SiteLink *holders = PushArray(aside, SiteLink, look->site_link_count + look->site_count + 1);
    for (u32 i = 0; i < look->site_count && holds; i++)
        if (holds[i] && group_of[i] && group_of[i] != picked_group)
            holders[said++] = (SiteLink){ group_of[i], (u32)(picked - nodes), holds[i] };
    for (u32 i = 0; i < look->site_link_count; i++) {
        SiteLink l = look->site_links[i];
        u32 from = l.from < look->site_count ? group_of[l.from] : 0, to = l.to < look->site_count ? group_of[l.to] : 0;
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
        OutStr(o, Str8Lit("e\tuse\t"));
        OutField(o, nodes[sum.from].id);
        OutStr(o, Str8Lit("\t"));
        OutField(o, nodes[sum.to].id);
        OutF(o, "\t%llu\tscan\n", (unsigned long long)Map_Rounded(sum.count, 1));
    }
}

/* the look's own links (a shape's), between the nodes that stand for their chunks now: the chunk if
 * shown, else its bucket; those between the same two nodes are one, none from a node to itself */
internal void write_links(Making *m, Out *o) {
    Map *map = m->map;
    Look *look = m->look;
    Arena *arena = m->arena;
    ChunkInfo *info = m->info;
    TNode *nodes = m->nodes;
    Chunk const *chunks = look->chunks;
    if (!look->link_count)
        return;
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
            OutF(o, "a\t.\tall-links:%s\t1\n", kind[k]);
    for (u32 i = 0; i < pairs;) {
        u32 same = i;
        while (same < pairs && pair[same] == pair[i])
            same++;
        OutF(o, "e\t%s\t", kind[pair[i] & 1]);
        OutField(o, nodes[pair[i] >> 33].id);
        OutStr(o, Str8Lit("\t"));
        OutField(o, nodes[(u32)(pair[i] >> 1)].id);
        OutF(o, "\t%u\tscan\n", same - i);
        i = same;
        index_flush(map, o, b_false);
    }
}

/* the texts of the buckets whose chunks can be read, sent along (t records): lopan keeps them as if it
 * had asked, so it asks nothing for them, a round trip each saved. In a delta a bucket's t goes only
 * when the bucket changed (it is one of its records) */
internal void write_texts(Making *m, Out *o) {
    Map *map = m->map;
    Build *b = m->b;
    ChunkInfo *info = m->info;
    TNode *nodes = m->nodes;
    Shown *shown_of = m->shown_of;
    u32 bucket_first = 1 + m->group_count;
    if (!b->texts)
        return;
    TextOut again = { 0 };
    if (map->out)
        again = (TextOut){ .text = OutMake(), .paint = OutMake(), .refs = m->refs, .edges = m->edges };
    for (u32 bi = 0; bi < b->bucket_count; bi++) {
        BuiltBucket *bk = &b->buckets[bi];
        if (bk->summary)
            continue;
        if (map->out)
            Text_Again(b, nodes, bucket_first + bi, info, shown_of, &again);
        OutStr(o, Str8Lit("t\t"));
        OutField(o, bk->id);
        OutStr(o, Str8Lit("\t"));
        OutField(o, map->out ? OutString(&again.text) : bk->text);
        OutStr(o, Str8Lit("\t"));
        OutField(o, map->out ? OutString(&again.paint) : bk->paint);
        OutStr(o, Str8Lit("\t"));
        OutField(o, bk->hunks);
        OutStr(o, Str8Lit("\n"));
        index_flush(map, o, b_false);
    }
    if (map->out) {
        OutRelease(&again.text);
        OutRelease(&again.paint);
    }
}

/* the index, a part at a time where the map has somebody to give it to */
internal void write_index(Making *m) {
    Out o = OutMake();
    OutStr(&o, Str8Lit("lopan\t1\n"));
    write_nodes(m, &o);
    write_boxes(m, &o);
    Layers_Say(m->map, m->b, &o, m->nodes, m->node_count, m->groups, m->group_count);
    index_add(m->map, &o, OutString(&m->edges));
    write_site_links(m, &o);
    write_links(m, &o);
    index_add(m->map, &o, OutString(&m->refs));
    write_texts(m, &o);
    index_flush(m->map, &o, b_true);
    Build_Say(m->b, o);
    OutRelease(&m->refs);
    OutRelease(&m->edges);
}

/* the regions (or sites) with chunks, biggest first */
internal void keep_regions(Making *m) {
    Build *b = m->b;
    ViewKind view = m->view;
    Arena *arena = m->arena;
    Group *groups = m->groups;
    u32 group_count = m->group_count;
    TNode *nodes = m->nodes;
    b->regions = PushArrayNoZero(arena, MapRegion, group_count + 1);
    for (u32 g = 0; g < group_count; g++) {
        if (groups[g].mapping)
            continue;
        MapRegion *rg = &b->regions[b->region_count++];
        rg->id = nodes[1 + g].id;
        rg->name = groups[g].name;
        rg->short_name =
            groups[g].brief.size ? groups[g].brief : Groups_RegionShort(arena, groups[g].key, groups[g].name, view);
        rg->bytes = groups[g].bytes;
        rg->chunks = groups[g].count;
    }
    for (u32 a = 1; a < b->region_count; a++)
        for (u32 k = a; k > 0 && b->regions[k].bytes > b->regions[k - 1].bytes; k--) {
            MapRegion sw = b->regions[k];
            b->regions[k] = b->regions[k - 1];
            b->regions[k - 1] = sw;
        }
}

/* which bucket each chunk is in; where each bucket ended up, and whether it was shown: for the next view */
internal void keep_buckets(Making *m) {
    Build *b = m->b;
    Look *look = m->look;
    Arena *arena = m->arena;
    ChunkInfo *info = m->info;
    TNode *nodes = m->nodes;
    Chunk const *chunks = look->chunks;
    u32 n = look->count;
    u32 bucket_first = 1 + m->group_count;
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
}

/* what only came into or went out of sight since the last build: a bucket opened or closed by
 * the view, a chunk shown that was alive before (or no longer shown, though still alive). lopan
 * shows these without calling them changes (index-delta's shown and hidden) */
internal void keep_sight(Making *m) {
    Build *b = m->b;
    Build *prev = m->prev;
    Look *look = m->look;
    Arena *arena = m->arena;
    TNode *nodes = m->nodes;
    u32 node_count = m->node_count;
    Chunk const *chunks = look->chunks;
    u32 n = look->count;
    if (!prev->made)
        return;
    ArenaTemp t = ScratchGet(&m->arena, 1);
    u64 *sight = PushArrayNoZero(arena, u64, b->bucket_count + 3 * b->promoted + prev->memo_count + 1);
    u32 ns = 0;
    b32 reading = b->texts != prev->texts; /* zoomed close enough to read, or out again: lines come or go */
    for (u32 bi = 0; bi < b->bucket_count; bi++) {
        BuiltBucket *was = Groups_BuiltFind(prev, b->buckets[bi].id);
        if (was && (was->promoted != b->buckets[bi].promoted || (reading && was->promoted)))
            sight[ns++] = Str8Hash(b->buckets[bi].id);
    }
    for (u32 i = 0; i < node_count; i++) {
        if (nodes[i].kind != N_Chunk)
            continue;
        u64 addr = chunks[nodes[i].chunk].addr;
        i64 before = prev->look ? Look_ChunkAt(prev->look->chunks, prev->look->count, addr) : -1;
        b32 was_shown = Text_MemoFind(prev, addr) != 0;
        if (before >= 0 && prev->look->chunks[before].addr == addr && (!was_shown || reading))
            sight[ns++] = nodes[i].key;
    }
    /* read during the pause, and now again as it is: no change of its own (its note went), unless its
     * kind says (and its bucket's text changed with it) */
    for (u32 i = 0; i < node_count; i++) {
        if (nodes[i].kind != N_Chunk)
            continue;
        Memo *mw = Text_MemoFind(prev, chunks[nodes[i].chunk].addr);
        Mark *mk = Mark_Find(b->marks, b->mark_count, nodes[i].key);
        if (mw && mw->late && (!mk || !mk->kind)) {
            sight[ns++] = nodes[i].key;
            sight[ns++] = nodes[nodes[i].parent].key;
        }
    }
    for (u32 mi = 0; mi < prev->memo_count; mi++) {
        u64 addr = prev->memos[mi].addr;
        i64 now_at = Look_ChunkAt(chunks, n, addr);
        if (!Text_MemoFind(b, addr) && now_at >= 0 && chunks[now_at].addr == addr)
            sight[ns++] = Str8Hash(Str8F(t.arena, "0x%llx", (unsigned long long)addr));
    }
    Sort(sight, ns, sizeof(u64), key_cmp, 0);
    b->sight = sight;
    b->sight_count = ns;
    ScratchRelease(t);
}

b32 Map_Build(Map *map, Look *look, Memory *memory, ViewKind view, Visible const *vis) {
    b32 by_line = view == View_Site && Types_SitesToo(map, look, memory);
    if (view == View_Type || by_line)
        return Types_Build(map, look, memory, vis, by_line);
    u64 t0 = Map_Clock();
    prof(0);
    Making m = { .map = map, .memory = memory, .view = view, .vis = vis };
    Build *prev = m.prev = &map->builds[map->cur];
    map->cur ^= 1;
    Build *b = m.b = &map->builds[map->cur];
    m.arena = b->arena; /* (empty: let go at the end of the build before) */
    b->look = m.look = Look_Keep(look);
    Build_LetIndexGo(prev); /* (whoever was told it has what it needs of it) */

    /* What is said of every chunk only while the map is built (where it is on the map, how many lines it
     * has) is made aside and given back when the build is done, which itself is kept until after the next */
    ArenaTemp aside = ScratchGet(&m.arena, 1);
    m.aside = aside.arena;
    m.info = PushArray(m.aside, ChunkInfo, look->count + 1);
    m.lines = PushArrayNoZero(m.aside, u32, look->count + 1);
    if (look->reach)
        m.ord = Order_Make(m.aside, look, &prev->order);
    b->order = Order_Keep(m.arena, &m.ord.kept);

    prof("info");
    make_groups(&m);
    prof("groups");
    make_buckets(&m);
    prof("buckets");
    make_nodes(&m);
    prof("nodes");
    choose_shown(&m);
    b->texts = Shown_Reads(vis);
    prof("layout 1, promote");
    read_shown(&m);
    prof("read");
    Text_MakeAll(map, b, prev, m.nodes, 1 + m.group_count, m.bucket_total, m.info, m.shown_of, &m.refs, &m.edges);
    prof("texts");
    hash_groups(&m);
    kinds_mark(b, prev, view, m.nodes, m.node_count, m.group_count, m.bucket_total, m.info);
    prof("hashes, kinds");
    place_boxes(&m);
    prof("layout 2, places");
    write_index(&m);
    b->live_bytes = look->stats.live_bytes;
    b->nodes = m.node_count;
    prof("index");
    keep_regions(&m);
    keep_buckets(&m);
    keep_sight(&m);
    prof("regions, tables");
    Hash h = HashBytes(b->index);
    b32 changed = !MemMatch(h.b, map->last.b, sizeof(h.b));
    map->last = h;
    prof("hash, rest");
    ArenaRelease(m.node_arena);
    ScratchRelease(aside);
    Build_LetGo(prev);
    map->last_ms = Map_Clock() - t0;
    return changed;
}

internal BuiltBucket *bucket_find(Map *map, String8 id) {
    return Groups_BuiltFind(&map->builds[map->cur], id);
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
        Text_HeadLine(tmp.arena, &t, &b->look->chunks[ci], b->look->sites[b->look->site[ci]].name);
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

Look const *Map_LookOf(Map const *map) {
    return map->builds[map->cur].look;
}

internal int share_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    BoxShare const *x = a, *y = b;
    return x->bytes != y->bytes ? (x->bytes > y->bytes ? -1 : 1) : Str8Cmp(x->id, y->id);
}

/* a chunk's bytes, into a box's */
internal void share_add(BoxShare *to, u64 size, b32 here, b32 through) {
    size = Max(size, 1ull); /* (one of no bytes is one all the same) */
    to->bytes += size;
    to->here += here ? size : 0;
    to->through += !here && through ? size : 0;
}

u32 Map_Shares(Map *map, Proc *p, Arena *arena, u8 const *here, u8 const *through, BoxShare **out) {
    Build const *b = &map->builds[map->cur];
    Look const *look = b->look;
    *out = 0;
    if (!look)
        return 0;
    if (b->by_type)
        return Types_Shares(map, p, arena, here, through, out);
    if (!b->bucket_of)
        return 0;
    /* the regions (or call sites), their blocks, and the chunks that are shown */
    u32 groups = b->region_count, blocks = b->bucket_count, n = 0;
    BoxShare *all = PushArray(arena, BoxShare, groups + blocks + b->promoted + 1);
    ArenaTemp t = ScratchGet(&arena, 1);
    u32 *group_of = PushArray(t.arena, u32, blocks + 1); /* + 1; 0: none */
    for (u32 g = 0; g < groups; g++)
        all[g].id = b->regions[g].id;
    for (u32 i = 0; i < blocks; i++) {
        /* (a block's id is its group's, `/`, and where it is) */
        String8 id = all[groups + i].id = b->buckets[i].id;
        usize slash = Str8FindByteRev(id, '/');
        String8 in = slash == STR8_NOT_FOUND ? Str8(0, 0) : Str8Prefix(id, slash);
        /* (a group's blocks follow each other) */
        if (i && group_of[i - 1] && Str8Match(all[group_of[i - 1] - 1].id, in))
            group_of[i] = group_of[i - 1];
        for (u32 g = 0; g < groups && !group_of[i]; g++)
            group_of[i] = Str8Match(all[g].id, in) ? g + 1 : 0;
    }
    u32 count = groups + blocks, ones = 0;
    for (u32 i = 0; i < look->count; i++) {
        u32 of = b->bucket_of[i];
        u64 size = look->chunks[i].size;
        if (group_of[of])
            share_add(&all[group_of[of] - 1], size, here[i], through[i]);
        share_add(&all[groups + of], size, here[i], through[i]);
        if (b->buckets[of].promoted && (here[i] || through[i]) && ones < b->promoted) {
            all[count + ones].id = Str8F(arena, "0x%llx", (unsigned long long)look->chunks[i].addr);
            share_add(&all[count + ones++], size, here[i], through[i]);
        }
    }
    ScratchRelease(t);
    Sort(all, groups, sizeof(*all), share_cmp, 0);
    Sort(all + groups, blocks, sizeof(*all), share_cmp, 0);
    for (u32 i = 0; i < count + ones; i++)
        if (all[i].here || all[i].through)
            all[n++] = all[i];
    *out = all;
    return n;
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
    return map->builds[map->cur].pending || Types_Further(map);
}
