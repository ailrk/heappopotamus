/*
 * A shape: the structure one chunk is in (or those some chunks are in: a call site's, a box's of the map). First back, among the chunks of its own site, to those that
 * lead to it (the list's nodes before it, the tree's above it); then from all of them, every word that is
 * an address in another chunk is followed, and so on from each chunk reached, until nothing new is found:
 * a list whole from any node of it, a tree from any leaf, a table and all it holds. What comes back is a Look of those chunks alone, so the
 * map shows the structure and nothing else, by call site as it shows a whole heap.
 *
 * Nothing is known of types. A chunk's kind is its call site, and a link is "a chunk of this site, at
 * this offset, points to one of that site": a heap has few of those however many chunks it has. What a
 * site's chunks make among themselves (a chain, a list linked both ways, a tree) is read off the links
 * from the site to itself, and said of the site with its links to the others. No list of structures is
 * kept: what fits none of the words is said as it is, by its offsets.
 *
 * What it cannot see: structures inside one chunk (a vector of structs), links that are not plain
 * addresses (indexes, tagged or packed pointers), and a number that happens to be an address is taken
 * for a link. A link seen from fewer than one in a hundred of a site's chunks is left out of what is
 * said, though what it reaches is still shown.
 */
#include "heap_look.h"
#include "heap_memory.h"

#define SHAPE_SCAN  (64 * 1024) /* bytes of a chunk looked through for addresses */
#define SHAPE_MAX   200000      /* chunks reached at most */
#define SHAPE_BATCH 256         /* chunks read at once */
#define SHAPE_OFFS  6           /* offsets told apart for one pair of sites; pointers at others are counted */

/* chunks of site `from` pointing to chunks of site `to` */
typedef struct {
    u32 from, to;
    u32 off[SHAPE_OFFS];
    u32 n[SHAPE_OFFS]; /* pointers at each */
    u32 offs;
    u64 more; /* pointers at other offsets */
} Link;

/* a pointer between two chunks of one site: both by their place in the order reached */
typedef struct {
    u32 from, to, off;
} Own;

typedef struct {
    u32 count, depth_lo, depth_hi;
    u64 bytes;
} Kind;

internal Link *link_of(Link *links, u32 *count, u32 cap, u32 from, u32 to, u32 *last) {
    if (*last < *count && links[*last].from == from && links[*last].to == to)
        return &links[*last];
    for (u32 i = 0; i < *count; i++)
        if (links[i].from == from && links[i].to == to) {
            *last = i;
            return &links[i];
        }
    if (*count == cap)
        return 0;
    *last = *count;
    links[*count] = (Link){ .from = from, .to = to };
    return &links[(*count)++];
}

/* "+8, +16" */
internal String8 offs_text(Arena *arena, u32 const *off, u32 n) {
    String8 s = Str8(0, 0);
    for (u32 i = 0; i < n; i++)
        s = Str8F(arena, "%.*s%s+%u", Str8Expand(s), i ? ", " : "", off[i]);
    return s;
}

/* What a site's chunks make among themselves, from the pointers between them (`own`, those of this site
 * at the offsets `off`): a link is one back if what it points to points here again by another (a list's
 * `prev`, a tree's `parent`); the others lead on. One leading on is a chain, more are a tree if nothing
 * is reached twice */
internal String8 own_shape(Arena *arena, Own const *own, u32 own_count, u32 site, u32 const *site_at, u32 reached,
                           u32 const *off, u32 noff, u32 const *depth, Own *made,
                           u32 *made_count, u32 made_cap) {
    ArenaTemp t = ScratchGet(&arena, 1);
    u32 *next[SHAPE_OFFS];
    for (u32 k = 0; k < noff; k++)
        next[k] = PushArray(t.arena, u32, reached + 1); /* place + 1 of what it points to at off[k] */
    for (u32 i = 0; i < own_count; i++) {
        if (site_at[own[i].from] != site)
            continue;
        for (u32 k = 0; k < noff; k++)
            if (off[k] == own[i].off)
                next[k][own[i].from] = own[i].to + 1;
    }
    /* a link whose chunks all point no further is to what the structure holds (a node's name, got at
     * the same call site), not part of its shape */
    u8 *leads = PushArray(t.arena, u8, reached + 1);
    for (u32 k = 0; k < noff; k++)
        for (u32 x = 0; x < reached; x++)
            leads[x] = leads[x] || next[k][x];
    b32 held[SHAPE_OFFS] = { 0 }, back[SHAPE_OFFS] = { 0 };
    u32 helds = 0, backs = 0;
    for (u32 k = 0; k < noff; k++) {
        b32 any = b_false, further = b_false;
        for (u32 x = 0; x < reached && !further; x++) {
            any = any || next[k][x];
            further = next[k][x] && leads[next[k][x] - 1];
        }
        held[k] = any && !further;
        helds += held[k];
    }
    if (helds == noff)
        MemZero(held, sizeof(held)), helds = 0; /* all of it: two chunks, or a struct and what it holds */
    for (u32 k = 0; k < noff; k++) {
        u32 set = 0, returned = 0;
        for (u32 x = 0; x < reached && !held[k]; x++) {
            if (!next[k][x])
                continue;
            set++;
            for (u32 j = 0; j < noff; j++)
                if (j != k && !held[j] && next[j][next[k][x] - 1] == x + 1) {
                    returned++;
                    break;
                }
        }
        back[k] = set && returned * 10 >= set * 8;
        backs += back[k];
    }
    /* each the other's way back (next and prev): the first leads on */
    if (backs && backs == noff - helds)
        for (u32 k = 0; k < noff; k++)
            if (back[k]) {
                back[k] = b_false;
                break;
            }
    u32 on[SHAPE_OFFS], non = 0, bk[SHAPE_OFFS], nbk = 0, hd[SHAPE_OFFS], nhd = 0;
    for (u32 k = 0; k < noff; k++) {
        if (held[k])
            hd[nhd++] = off[k];
        else if (back[k])
            bk[nbk++] = off[k];
        else
            on[non++] = off[k];
    }
    u8 *into = PushArray(t.arena, u8, reached + 1); /* how many lead on to it: 2 for more */
    u8 *part = PushArray(t.arena, u8, reached + 1); /* it is of the structure, not held by it */
    for (u32 k = 0; k < noff; k++) {
        if (back[k] || held[k])
            continue;
        for (u32 x = 0; x < reached; x++)
            if (next[k][x]) {
                part[x] = part[next[k][x] - 1] = 1;
                if (into[next[k][x] - 1] < 2)
                    into[next[k][x] - 1]++;
            }
    }
    /* the links that make it, for the map to draw: those that lead on */
    for (u32 k = 0; k < noff; k++)
        for (u32 x = 0; x < reached && !back[k] && !held[k]; x++)
            if (next[k][x] && *made_count < made_cap)
                made[(*made_count)++] = (Own){ x, next[k][x] - 1, off[k] };
    u32 heads = 0, shared = 0, parts = 0, deep_lo = ~0u, deep_hi = 0;
    for (u32 x = 0; x < reached; x++) {
        if (!part[x])
            continue;
        parts++;
        heads += into[x] == 0;
        shared += into[x] > 1;
        deep_lo = Min(deep_lo, depth[x]);
        deep_hi = Max(deep_hi, depth[x]);
    }
    String8 by = offs_text(arena, on, non), s;
    if (non == 1 && !shared && heads == 0)
        s = Str8F(arena, "a ring of %u by %.*s", parts, Str8Expand(by));
    else if (non == 1 && !shared && heads == 1)
        s = Str8F(arena, "a chain of %u by %.*s", parts, Str8Expand(by));
    else if (non == 1 && !shared)
        s = Str8F(arena, "%u chains by %.*s", heads, Str8Expand(by));
    else if (non == 1)
        s = Str8F(arena, "chains by %.*s that join", Str8Expand(by));
    else if (!shared && heads == 1)
        s = Str8F(arena, "a tree of %u by %.*s, %u deep", parts, Str8Expand(by), deep_hi - deep_lo + 1);
    else if (!shared)
        s = Str8F(arena, "%u trees by %.*s", heads, Str8Expand(by));
    else
        s = Str8F(arena, "linked to itself by %.*s, some reached twice", Str8Expand(by));
    if (nbk)
        s = Str8F(arena, "%.*s, back by %.*s", Str8Expand(s), Str8Expand(offs_text(arena, bk, nbk)));
    if (nhd)
        s = Str8F(arena, "%.*s; %.*s -> others of its site", Str8Expand(s), Str8Expand(offs_text(arena, hd, nhd)));
    ScratchRelease(t);
    return s;
}

/* Where the walk begins: not at the chunks chosen alone (one; a site's; a bucket's), but at those of
 * each one's site that lead to it (a
 * list's nodes before it, a tree's above it), so that any chunk of a structure gives the whole of it and
 * not only what lies past that chunk. Its site's chunks are read for this, and no others: who else holds
 * the structure (a variable, a struct with its head) is not looked for, or one chunk would give all the
 * heap. Those nothing of the site points to come first (the heads); if there is none (a ring), the chunk
 * chosen does */
internal u32 *shape_starts(Arena *arena, Look const *of, Memory *memory, u8 const *chosen, u32 *count, u32 *heads) {
    ArenaTemp t = ScratchGet(&arena, 1);
    u32 n = of->count, members = 0, edge_count = 0, edge_cap = 0;
    /* the sites of the chunks chosen: their chunks are read */
    u8 *among = PushArray(t.arena, u8, of->site_count + 1);
    for (u32 i = 0; i < n; i++)
        if (chosen[i])
            among[of->site[i]] = 1;
    Chunk const *chunks = of->chunks;
    u64 lo = chunks[0].addr, hi = chunks[n - 1].addr + Max(chunks[n - 1].size, 1ull);
    u32 *member = PushArrayNoZero(t.arena, u32, n + 1);
    for (u32 i = 0; i < n; i++)
        if (among[of->site[i]])
            member[members++] = i;
    edge_cap = members * 4 + 16;
    u32 *from = PushArrayNoZero(t.arena, u32, edge_cap), *to = PushArrayNoZero(t.arena, u32, edge_cap);
    u32 *into = PushArray(t.arena, u32, n + 2); /* by chunk: pointers to it from its site, then where they begin */
    Arena *batch = ArenaAlloc(GB(1));
    for (u32 done = 0; done < members;) {
        ArenaClear(batch);
        u32 k = Min(members - done, (u32)SHAPE_BATCH);
        u64 *addr = PushArrayNoZero(batch, u64, k);
        u8 **dst = PushArrayNoZero(batch, u8 *, k);
        u32 *len = PushArrayNoZero(batch, u32, k), *got = PushArray(batch, u32, k);
        b32 *late = PushArray(batch, b32, k);
        for (u32 i = 0; i < k; i++) {
            Chunk const *c = &chunks[member[done + i]];
            addr[i] = c->addr;
            len[i] = (u32)Min(c->size, (u64)SHAPE_SCAN);
            dst[i] = PushArrayNoZero(batch, u8, len[i] + 8);
        }
        memory->read(memory, addr, dst, len, got, late, k);
        for (u32 i = 0; i < k; i++)
            for (u32 off = 0; off + 8 <= got[i] && edge_count < edge_cap; off += 8) {
                u64 word = GetLE(dst[i] + off, 8);
                if (word < lo || word >= hi)
                    continue;
                i64 at = Look_ChunkAt(chunks, n, word);
                if (at < 0 || (u32)at == member[done + i] || of->site[at] != of->site[member[done + i]])
                    continue;
                from[edge_count] = member[done + i];
                to[edge_count++] = (u32)at;
                into[at + 1]++;
            }
        done += k;
    }
    ArenaRelease(batch);
    /* who points to each, together: into[i] .. into[i + 1] of `who` */
    u8 *pointed = PushArray(t.arena, u8, n + 1);
    for (u32 i = 0; i < n; i++) {
        pointed[i] = into[i + 1] > 0;
        into[i + 1] += into[i];
    }
    u32 *who = PushArrayNoZero(t.arena, u32, edge_count + 1), *fill = PushArrayNoZero(t.arena, u32, n + 1);
    MemCopy(fill, into, (usize)n * sizeof(u32));
    for (u32 e = 0; e < edge_count; e++)
        who[fill[to[e]]++] = from[e];
    /* back from the chunk chosen */
    u32 *lead = PushArrayNoZero(t.arena, u32, members + 1), leads = 0;
    u8 *is = PushArray(t.arena, u8, n + 1);
    for (u32 i = 0; i < members; i++)
        if (chosen[member[i]]) {
            lead[leads++] = member[i];
            is[member[i]] = 1;
        }
    for (u32 done = 0; done < leads; done++)
        for (u32 e = into[lead[done]]; e < into[lead[done] + 1]; e++)
            if (!is[who[e]]) {
                is[who[e]] = 1;
                lead[leads++] = who[e];
            }
    u32 *starts = PushArrayNoZero(arena, u32, leads + 1), k = 0;
    for (u32 pass = 0; pass < 2; pass++) {
        for (u32 i = 0; i < leads; i++)
            if ((pointed[lead[i]] != 0) == (pass == 1))
                starts[k++] = lead[i];
        if (pass == 0)
            *heads = k;
    }
    *count = leads;
    ScratchRelease(t);
    return starts;
}

/* The order the map shows a shape in (look->rank, row, beside: by chunk of the shape). The chunks as they
 * were reached, nearest first, so a list is in the list's order and a tree level by level; but what a
 * chunk holds (a chunk it was reached from that points nowhere itself, of another site or size: a node's
 * name) comes right after it, wherever it is. In each site, a level of several chunks is a row of its
 * own, its chunks side by side (a tree's levels, widening); levels of one chunk each run on in one row,
 * one chunk under another (a chain) */
internal void shape_order(Arena *arena, Look *look, Look const *of, u32 const *order, u32 const *depth,
                          u32 const *found, u32 const *points, u32 const *place, u32 reached) {
    ArenaTemp t = ScratchGet(&arena, 1);
    Chunk const *chunks = of->chunks;
    u8 *held = PushArray(t.arena, u8, reached + 1);
    u32 *level = PushArrayNoZero(t.arena, u32, reached + 1);
    u32 *first = PushArray(t.arena, u32, reached + 1), *next = PushArray(t.arena, u32, reached + 1); /* held: place + 1 */
    for (u32 p = 0; p < reached; p++) {
        u32 by = found[p];
        held[p] = by != ~0u && !points[p] &&
                  (of->site[order[p]] != of->site[order[by]] || chunks[order[p]].size != chunks[order[by]].size);
        level[p] = held[p] ? level[by] : depth[p];
    }
    for (u32 p = reached; p-- > 0;)
        if (held[p]) {
            next[p] = first[found[p]];
            first[found[p]] = p + 1;
        }
    u32 *seq = PushArrayNoZero(t.arena, u32, reached + 1), k = 0; /* the places in the map's order */
    for (u32 p = 0; p < reached; p++) {
        if (held[p])
            continue;
        seq[k++] = p;
        for (u32 h = first[p]; h; h = next[h - 1])
            seq[k++] = h - 1;
    }
    /* each site's runs of one level, and how many chunks of its own structure each has */
    u32 *run_of = PushArrayNoZero(t.arena, u32, reached + 1), *run_count = PushArray(t.arena, u32, reached + 1);
    u32 *site_run = PushArrayNoZero(t.arena, u32, of->site_count + 1), runs = 0;
    u32 *site_level = PushArray(t.arena, u32, of->site_count + 1), *site_row = PushArray(t.arena, u32, of->site_count + 1);
    for (u32 i = 0; i < of->site_count; i++)
        site_run[i] = ~0u;
    for (u32 i = 0; i < reached; i++) {
        u32 p = seq[i], s = of->site[order[p]];
        if (site_run[s] == ~0u || site_level[s] != level[p]) {
            site_run[s] = runs++;
            site_level[s] = level[p];
        }
        run_of[i] = site_run[s];
        run_count[site_run[s]] += !held[p];
    }
    /* by chunk of the shape (they are by address, as the chunks reached are in the other look) */
    u32 *sub = PushArrayNoZero(t.arena, u32, of->count + 1), subs = 0;
    for (u32 i = 0; i < of->count; i++)
        sub[i] = place[i] ? subs++ : ~0u;
    look->rank = PushArrayNoZero(arena, u32, reached + 1);
    look->row = PushArrayNoZero(arena, u32, reached + 1);
    look->beside = PushArrayNoZero(arena, u8, reached + 1);
    for (u32 i = 0; i < of->site_count; i++)
        site_run[i] = ~0u;
    for (u32 i = 0; i < reached; i++) {
        u32 p = seq[i], s = of->site[order[p]], r = run_of[i], j = sub[order[p]];
        if (site_run[s] != ~0u && r != site_run[s] && (run_count[r] > 1 || run_count[site_run[s]] > 1))
            site_row[s]++;
        site_run[s] = r;
        look->rank[j] = i;
        look->row[j] = site_row[s];
        look->beside[j] = run_count[r] > 1;
    }
    ScratchRelease(t);
}

Look *Shape_Look(Look *of, Memory *memory, ShapeFrom what) {
    Arena *arena = ArenaAlloc(GB(4));
    Look *look = PushStruct(arena, Look);
    *look = *of;
    look->arena = arena;
    look->refs = 1;
    look->of = Look_Keep(of); /* its sites, mappings and what was said are the other's */
    look->count = 0;
    look->chunks = PushArray(arena, Chunk, 1);
    look->site = PushArray(arena, u32, 1);
    look->stats.live = look->stats.live_bytes = look->stats.brks = 0;

    u32 n = of->count;
    Chunk const *chunks = of->chunks;
    ArenaTemp t = ScratchGet(0, 0);
    /* the chunks chosen: the one at an address, a site's, or those in a range of addresses */
    u8 *chosen = PushArray(t.arena, u8, n + 1);
    i64 start = what.chunk ? Look_ChunkAt(chunks, n, what.chunk) : -1;
    u32 chosen_count = 0;
    if (start >= 0)
        chosen[start] = 1;
    for (u32 i = 0, k = 0; i < n && !what.chunk; i++) {
        while (k < what.count && what.addrs[k] < chunks[i].addr)
            k++;
        chosen[i] = what.site.size ? Str8Match(of->sites[of->site[i]].name, what.site)
                                   : k < what.count && what.addrs[k] == chunks[i].addr;
    }
    for (u32 i = 0; i < n; i++)
        chosen_count += chosen[i];
    if (!chosen_count) {
        look->note =
            what.chunk       ? Str8F(arena, "0x%llx is no chunk now: nothing to reach", (unsigned long long)what.chunk)
            : what.site.size ? Str8F(arena, "%.*s has no chunk now: nothing to reach", Str8Expand(what.site))
            : what.count     ? Str8Lit("the chunks chosen are gone: nothing to reach")
                             : Str8Lit("nothing chosen: select a chunk, a bucket of chunks or a call site, by address "
                                       "or by site, then choose shape");
        ScratchRelease(t);
        return look;
    }
    u32 cap = Min(n, (u32)SHAPE_MAX);
    u32 *order = PushArrayNoZero(t.arena, u32, cap + 1); /* the chunks as reached */
    u32 *depth = PushArrayNoZero(t.arena, u32, cap + 1); /* links from the first, by place */
    u32 *found = PushArrayNoZero(t.arena, u32, cap + 1); /* by place: the place it was first reached from; ~0 a start */
    u32 *points = PushArray(t.arena, u32, cap + 1);      /* by place: its pointers to other chunks */
    u32 *place = PushArray(t.arena, u32, n + 1);         /* by chunk: its place + 1; 0 not reached */
    u32 own_cap = cap * 4, own_count = 0, link_cap = 4096, link_count = 0, last = 0, reached = 0;
    Own *own = PushArrayNoZero(t.arena, Own, own_cap + 1);
    Link *links = PushArrayNoZero(t.arena, Link, link_cap);
    b32 stopped = b_false;
    u64 lo = chunks[0].addr, hi = chunks[n - 1].addr + Max(chunks[n - 1].size, 1ull);

    u32 start_count = 0, started = 0, head_count = 0;
    u32 *starts = shape_starts(t.arena, of, memory, chosen, &start_count, &head_count);
    Arena *batch = ArenaAlloc(GB(1));
    for (u32 done = 0;;) {
        /* nothing left to follow: on from the next start not yet reached (the first: a head) */
        for (; done == reached && started < start_count && reached < cap; started++)
            if (!place[starts[started]]) {
                order[reached] = starts[started];
                depth[reached] = 0;
                found[reached] = ~0u;
                place[starts[started]] = ++reached;
            }
        if (done == reached)
            break;
        ArenaClear(batch);
        u32 count = Min(reached - done, (u32)SHAPE_BATCH);
        u64 *addr = PushArrayNoZero(batch, u64, count);
        u8 **dst = PushArrayNoZero(batch, u8 *, count);
        u32 *len = PushArrayNoZero(batch, u32, count), *got = PushArray(batch, u32, count);
        b32 *late = PushArray(batch, b32, count);
        for (u32 i = 0; i < count; i++) {
            Chunk const *c = &chunks[order[done + i]];
            addr[i] = c->addr;
            len[i] = (u32)Min(c->size, (u64)SHAPE_SCAN);
            dst[i] = PushArrayNoZero(batch, u8, len[i] + 8);
        }
        memory->read(memory, addr, dst, len, got, late, count);
        for (u32 i = 0; i < count; i++) {
            u32 ci = order[done + i], from = of->site[ci];
            for (u32 off = 0; off + 8 <= got[i]; off += 8) {
                u64 word = GetLE(dst[i] + off, 8);
                if (word < lo || word >= hi)
                    continue;
                i64 to = Look_ChunkAt(chunks, n, word);
                if (to < 0 || (u32)to == ci)
                    continue;
                points[done + i]++;
                if (!place[to]) {
                    if (reached == cap) {
                        stopped = b_true;
                        continue;
                    }
                    order[reached] = (u32)to;
                    depth[reached] = depth[done + i] + 1;
                    found[reached] = done + i;
                    place[to] = ++reached;
                }
                Link *l = link_of(links, &link_count, link_cap, from, of->site[to], &last);
                if (l) {
                    u32 k = 0;
                    for (; k < l->offs && l->off[k] != off; k++) {
                    }
                    if (k == l->offs && l->offs < SHAPE_OFFS)
                        l->off[l->offs++] = off;
                    if (k < l->offs)
                        l->n[k]++;
                    else
                        l->more++;
                }
                if (from == of->site[to] && own_count < own_cap)
                    own[own_count++] = (Own){ done + i, place[to] - 1, off };
            }
        }
        done += count;
    }
    ArenaRelease(batch);

    /* the chunks reached, by address as a Look has them */
    look->chunks = PushArrayNoZero(arena, Chunk, reached + 1);
    look->site = PushArrayNoZero(arena, u32, reached + 1);
    Kind *kinds = PushArray(t.arena, Kind, of->site_count + 1);
    u32 *site_at = PushArrayNoZero(t.arena, u32, reached + 1); /* by place: its site */
    for (u32 i = 0; i < n; i++) {
        if (!place[i])
            continue;
        u32 s = of->site[i], d = depth[place[i] - 1];
        look->chunks[look->count] = chunks[i];
        look->site[look->count++] = s;
        look->stats.live_bytes += chunks[i].size;
        site_at[place[i] - 1] = s;
        Kind *k = &kinds[s];
        k->depth_lo = k->count ? Min(k->depth_lo, d) : d;
        k->depth_hi = k->count ? Max(k->depth_hi, d) : d;
        k->count++;
        k->bytes += chunks[i].size;
    }
    look->stats.live = look->count;
    shape_order(arena, look, of, order, depth, found, points, place, reached);

    /* what is said of each site: its own shape first, then what it points to */
    look->site_note = PushArray(arena, String8, of->site_count + 1);
    Own *made = PushArrayNoZero(t.arena, Own, own_cap + 1); /* the links that make the shapes, by place */
    u32 made_count = 0;
    for (u32 pass = 0; pass < 2; pass++) {
        for (u32 i = 0; i < link_count; i++) {
            Link *l = &links[i];
            if ((l->from == l->to) != (pass == 0))
                continue;
            u32 least = (kinds[l->from].count + 99) / 100; /* fewer are chance, or one chunk's oddity */
            u32 off[SHAPE_OFFS], noff = 0;
            for (u32 k = 0; k < l->offs; k++)
                if (l->n[k] >= least)
                    off[noff++] = l->off[k];
            /* by offset, as a struct's fields are */
            for (u32 a = 1; a < noff; a++)
                for (u32 b = a; b > 0 && off[b - 1] > off[b]; b--) {
                    u32 swap = off[b];
                    off[b] = off[b - 1];
                    off[b - 1] = swap;
                }
            String8 says = Str8(0, 0), to = of->sites[l->to].name;
            /* many offsets: a table of pointers, not fields */
            b32 table = l->more > 0;
            if (table) {
                u64 words = l->more;
                for (u32 k = 0; k < l->offs; k++)
                    words += l->n[k];
                says = l->from == l->to ? Str8F(arena, "%llu words to its own", (unsigned long long)words)
                                        : Str8F(arena, "%llu words -> %.*s", (unsigned long long)words, Str8Expand(to));
            } else if (!noff) {
                continue;
            } else if (l->from == l->to) {
                says = own_shape(arena, own, own_count, l->from, site_at, reached, off, noff, depth, made, &made_count,
                                 own_cap);
            } else {
                says = Str8F(arena, "%.*s -> %.*s", Str8Expand(offs_text(arena, off, noff)), Str8Expand(to));
            }
            String8 *note = &look->site_note[l->from];
            *note = note->size ? Str8F(arena, "%.*s; %.*s", Str8Expand(*note), Str8Expand(says)) : says;
        }
    }
    /* those links by chunk of the shape (by address, as its chunks are) */
    u32 *sub = PushArrayNoZero(t.arena, u32, n + 1), subs = 0;
    for (u32 i = 0; i < n; i++)
        sub[i] = place[i] ? subs++ : ~0u;
    look->link_from = PushArrayNoZero(arena, u32, made_count + 1);
    look->link_to = PushArrayNoZero(arena, u32, made_count + 1);
    look->link_count = made_count;
    for (u32 i = 0; i < made_count; i++) {
        look->link_from[i] = sub[order[made[i].from]];
        look->link_to[i] = sub[order[made[i].to]];
    }
    if (start >= 0)
        look->note = Str8F(arena, "reached from 0x%llx", (unsigned long long)chunks[start].addr);
    else if (what.site.size)
        look->note = Str8F(arena, "reached from the %u chunks of %.*s", chosen_count, Str8Expand(what.site));
    else
        look->note = Str8F(arena, "reached from %u chunks", chosen_count);
    if (start_count > chosen_count)
        look->note = Str8F(arena, "%.*s and the %u of %s that lead to %s", Str8Expand(look->note),
                           start_count - chosen_count, start >= 0 ? "its site" : "their sites", start >= 0 ? "it" : "them");
    /* where each structure begins: the chunks the walk began at that none of their site points to (a
     * ring has none: there, the one chosen). A tree's is its root */
    look->head = PushArray(arena, u8, reached + 1);
    u8 *levels = PushArray(t.arena, u8, of->site_count + 1);
    for (u32 j = 0; j < look->count; j++)
        levels[look->site[j]] |= look->beside[j];
    for (u32 i = 0; i < Max(head_count, 1u) && i < start_count; i++)
        if (place[starts[i]])
            look->head[sub[starts[i]]] = levels[of->site[starts[i]]] ? 2 : 1;
    if (stopped)
        look->note = Str8F(arena, "%.*s (stopped at %u chunks: there are more)", Str8Expand(look->note), cap);
    ScratchRelease(t);
    return look;
}
