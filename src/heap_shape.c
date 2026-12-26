/*
 * A shape: the structure one chunk is in (or those some chunks are in: a call site's, a box's of the
 * map). First back, among the chunks of its own site, to those that lead to it (the list's nodes before
 * it, the tree's above it); then from all of them, every word that is an address in another chunk is
 * followed, and so on from each chunk reached, until nothing new is found: a list whole from any node of
 * it, a tree from any leaf, a table and all it holds. What comes back is a Look of those chunks alone, so
 * the map shows the structure and nothing else, by call site as it shows a whole heap.
 *
 * Nothing is known of types. A chunk's kind is its call site, and a link is "a chunk of this site, at
 * this offset, points to one of that site": a heap has few of those however many chunks it has. What a
 * site's chunks make among themselves (a chain, a list linked both ways, a tree) is read off the links
 * from the site to itself, and said of the site with its links to the others. No list of structures is
 * kept: what fits none of the words is said as it is, by its offsets.
 *
 * What it cannot see: structures inside one chunk (a vector of structs), links that are not plain
 * addresses (indexes, tagged or packed pointers), and a number that happens to be an address is taken
 * for a link. A link seen from fewer than one in a hundred of a site's chunks, or from one alone among
 * more than three, is left out of what is said, though what it reaches is still shown.
 */
#include "heap_look.h"
#include "heap_memory.h"

#include <math.h>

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

/* how many chunks of `count` must have a link for it to be said: fewer are chance, or one chunk's oddity
 * (one stray word in a list of a hundred is no field) */
internal u32 shape_least(u32 count) {
    return Max((count + 99) / 100, count > 3 ? 2u : 1u);
}

enum {
    Role_On,   /* leads on: the structure's own shape */
    Role_Back, /* the way back: a list's `prev`, a tree's `parent` */
    Role_Held  /* to what the structure holds, of its own site: a node's name */
};

/* Do the links fit, some of them (bit k of `back`) taken as ways back? What leads on without those
 * must be chains and trees, each chunk led to once and all of them under a head, or rings; and a way
 * back must point to a chunk above its own (in a ring: to the one before it). next[k][x]: the chunk
 * (its number + 1, of `count`) chunk x points to by link k; `held` are not looked at */
internal b32 roles_fit(Arena *scratch, u32 *const *next, u32 noff, u32 count, u32 held, u32 back) {
    ArenaTemp t = { scratch, ArenaPos(scratch) };
    u32 on = ((1u << noff) - 1) & ~held & ~back;
    b32 fit = on != 0;
    u8 *into = PushArray(scratch, u8, count + 1), *part = PushArray(scratch, u8, count + 1);
    for (u32 k = 0; k < noff && fit; k++) {
        if (!(on >> k & 1))
            continue;
        for (u32 x = 0; x < count && fit; x++)
            if (next[k][x]) {
                part[x] = part[next[k][x] - 1] = 1;
                fit = ++into[next[k][x] - 1] < 2;
            }
    }
    /* where each chunk's own are, as a walk down from the heads comes to them: in .. out */
    u32 *in = PushArray(scratch, u32, count + 1), *out = PushArray(scratch, u32, count + 1);
    u32 *stack = PushArrayNoZero(scratch, u32, count + 1), clock = 0;
    for (u32 h = 0; h < count && fit; h++) {
        if (!part[h] || into[h])
            continue;
        u32 top = 0;
        stack[top++] = h;
        in[h] = ++clock;
        while (top) {
            u32 x = stack[top - 1];
            b32 down = b_false;
            for (u32 k = 0; k < noff && !down; k++) {
                u32 y = (on >> k & 1) && next[k][x] ? next[k][x] - 1 : ~0u;
                if (y != ~0u && !in[y]) {
                    in[y] = ++clock;
                    stack[top++] = y;
                    down = b_true;
                }
            }
            if (!down) {
                out[x] = clock;
                top--;
            }
        }
    }
    /* what no head leads to is rings (each led to once): there no chunk is above another */
    for (u32 k = 0; k < noff && fit; k++) {
        if (!(back >> k & 1))
            continue;
        u32 set = 0, above = 0;
        for (u32 x = 0; x < count; x++) {
            if (!next[k][x])
                continue;
            u32 y = next[k][x] - 1;
            set++;
            if (in[x] && in[y])
                above += in[y] < in[x] && in[x] <= out[y];
            else if (!in[x] && !in[y])
                for (u32 j = 0; j < noff; j++)
                    if ((on >> j & 1) && next[j][y] == x + 1) {
                        above++;
                        break;
                    }
        }
        fit = set && above * 10 >= set * 8;
    }
    ArenaPopTo(t.arena, t.pos);
    return fit;
}

/* What each of a site's links to itself is, from where they point (next[k][x] as roles_fit has it).
 * Held: its chunks all point no further (a node's name, got at the same call site).
 * Back: taken as ways back, the fewest links that leave the rest chains, trees or rings (roles_fit); of
 * two choices as good, the earlier link leads on (next, not prev). So a tree's parent is told whatever
 * its children are (left and right; a first child and its siblings), and a list's prev.
 * If no choice fits, all lead on, and the chunks are said to be linked as they are seen to be (some
 * reached more than once): no shape is named that they may not have */
internal void own_roles(Arena *scratch, u32 *const *next, u32 noff, u32 count, u8 *role) {
    u8 *leads = PushArray(scratch, u8, count + 1);
    for (u32 k = 0; k < noff; k++)
        for (u32 x = 0; x < count; x++)
            leads[x] = leads[x] || next[k][x];
    u32 held = 0;
    for (u32 k = 0; k < noff; k++) {
        b32 any = b_false, further = b_false;
        for (u32 x = 0; x < count && !further; x++) {
            any = any || next[k][x];
            further = next[k][x] && leads[next[k][x] - 1];
        }
        if (any && !further)
            held |= 1u << k;
    }
    if (held == (1u << noff) - 1)
        held = 0; /* all of it: two chunks, or a struct and what it holds */
    u32 back = 0;
    b32 found = b_false;
    for (u32 size = 0; size < noff && !found; size++)
        for (u32 mask = 1u << noff; mask-- > 0 && !found;) {
            u32 bits = 0;
            for (u32 k = 0; k < noff; k++)
                bits += mask >> k & 1;
            if (bits != size || (mask & held))
                continue;
            if (roles_fit(scratch, next, noff, count, held, mask)) {
                back = mask;
                found = b_true;
            }
        }
    for (u32 k = 0; k < noff; k++)
        role[k] = (held >> k & 1) ? Role_Held : (back >> k & 1) ? Role_Back : Role_On;
}

/* "a chain of 9", "5 rings", "5 rings of 4": so many structures of a kind, with their size if they have one */
internal String8 kind_text(Arena *arena, char const *one, char const *many, u32 count, u32 size, b32 same) {
    if (count == 1)
        return Str8F(arena, "a %s of %u", one, size);
    return same ? Str8F(arena, "%u %s of %u", count, many, size) : Str8F(arena, "%u %s", count, many);
}

/* What a site's chunks make among themselves, from the pointers between them (`own`, those of this site
 * at the offsets `off`): each structure by itself (the chunks joined by the links that lead on), so
 * five rings are five and a ring beside a chain is both. One link leading on makes chains and rings, more
 * make trees if nothing is reached twice */
internal String8 own_shape(Arena *arena, Own const *own, u32 own_count, u32 site, u32 const *site_at, u32 reached,
                           u32 const *off, u32 noff, u32 const *depth, Own *made, u32 *made_count, u32 made_cap) {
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
    u8 role[SHAPE_OFFS];
    own_roles(t.arena, next, noff, reached, role);
    u32 on[SHAPE_OFFS], non = 0, bk[SHAPE_OFFS], nbk = 0, hd[SHAPE_OFFS], nhd = 0;
    for (u32 k = 0; k < noff; k++) {
        if (role[k] == Role_Held)
            hd[nhd++] = off[k];
        else if (role[k] == Role_Back)
            bk[nbk++] = off[k];
        else
            on[non++] = off[k];
    }
    u8 *into = PushArray(t.arena, u8, reached + 1);         /* how many lead on to it: 2 for more */
    u8 *part = PushArray(t.arena, u8, reached + 1);         /* it is of the structure, not held by it */
    u32 *root = PushArrayNoZero(t.arena, u32, reached + 1); /* the structure it is in, by one of its chunks */
    for (u32 x = 0; x < reached; x++)
        root[x] = x;
    for (u32 k = 0; k < noff; k++) {
        if (role[k] != Role_On)
            continue;
        for (u32 x = 0; x < reached; x++) {
            if (!next[k][x])
                continue;
            u32 y = next[k][x] - 1, a = x, b = y;
            part[x] = part[y] = 1;
            if (into[y] < 2)
                into[y]++;
            while (root[a] != a)
                a = root[a] = root[root[a]];
            while (root[b] != b)
                b = root[b] = root[root[b]];
            root[a] = b;
            /* the links that make it, for the map to draw */
            if (*made_count < made_cap)
                made[(*made_count)++] = (Own){ x, y, off[k] };
        }
    }
    /* each structure: how many chunks, how many of them nothing leads to, whether any is reached twice */
    u32 *size = PushArray(t.arena, u32, reached + 1), *heads = PushArray(t.arena, u32, reached + 1);
    u8 *twice = PushArray(t.arena, u8, reached + 1);
    u32 deep_lo = ~0u, deep_hi = 0;
    for (u32 x = 0; x < reached; x++) {
        if (!part[x])
            continue;
        u32 r = x;
        while (root[r] != r) /* (the way shortened as it is gone: else a list of n chunks takes n * n steps) */
            r = root[r] = root[root[r]];
        size[r]++;
        heads[r] += into[x] == 0;
        twice[r] = twice[r] || into[x] > 1;
        deep_lo = Min(deep_lo, depth[x]);
        deep_hi = Max(deep_hi, depth[x]);
    }
    /* by kind: chains or trees (one head, nothing reached twice), rings (no head), the rest */
    enum {
        Open,
        Ring,
        Other,
        KINDS
    };
    u32 count[KINDS] = { 0 }, chunks_of[KINDS] = { 0 };
    b32 same[KINDS] = { b_true, b_true, b_true };
    for (u32 x = 0; x < reached; x++) {
        if (!part[x] || root[x] != x)
            continue;
        u32 kind = twice[x] || heads[x] > 1 ? Other : heads[x] == 0 ? Ring : Open;
        same[kind] = same[kind] && (!count[kind] || chunks_of[kind] == size[x]);
        chunks_of[kind] = size[x];
        count[kind]++;
    }
    String8 by = offs_text(arena, on, non), s = Str8(0, 0);
    char const *one = non == 1 ? "chain" : "tree", *many = non == 1 ? "chains" : "trees";
    if (count[Open])
        s = kind_text(arena, one, many, count[Open], chunks_of[Open], same[Open]);
    if (count[Ring])
        s = Str8F(arena, "%.*s%s%.*s", Str8Expand(s), s.size ? " and " : "",
                  Str8Expand(kind_text(arena, "ring", "rings", count[Ring], chunks_of[Ring], same[Ring])));
    /* what is neither is said as it is seen, and given no name */
    if (count[Other] == 1)
        s = Str8F(arena, "%.*s%s%u chunks linked, some reached more than once,", Str8Expand(s), s.size ? " and " : "",
                  chunks_of[Other]);
    else if (count[Other])
        s = Str8F(arena, "%.*s%s%u groups linked, some chunks reached more than once,", Str8Expand(s),
                  s.size ? " and " : "", count[Other]);
    s = Str8F(arena, "%.*s by %.*s", Str8Expand(s), Str8Expand(by));
    if (non > 1 && count[Open] == 1 && !count[Ring] && !count[Other])
        s = Str8F(arena, "%.*s, %u deep", Str8Expand(s), deep_hi - deep_lo + 1);
    if (nbk)
        s = Str8F(arena, "%.*s, back by %.*s", Str8Expand(s), Str8Expand(offs_text(arena, bk, nbk)));
    if (nhd)
        s = Str8F(arena, "%.*s; %.*s -> others of its site", Str8Expand(s), Str8Expand(offs_text(arena, hd, nhd)));
    ScratchRelease(t);
    return s;
}

/* Where the walk begins: not at the chunks chosen alone (one; a site's; a box's), but at those of each
 * one's site that lead to it (a list's nodes before it, a tree's above it), so that any chunk of a
 * structure gives the whole of it and not only what lies past that chunk. Their sites' chunks are read
 * for this, and no others: who else holds the structure (a variable, a struct with its head) is not
 * looked for, or one chunk would give all the heap.
 * The heads come first: the chunks no link that leads on points to (own_roles: a tree's root, though
 * every child names it as its parent). *part: by chunk, it is in a link that leads on (a chunk of some
 * structure, not only held by one) */
internal u32 *shape_starts(Arena *arena, Look const *of, Memory *memory, u8 const *chosen, u32 *count, u32 *heads,
                           u8 **part_out, b32 *short_of) {
    ArenaTemp t = ScratchGet(&arena, 1);
    u32 n = of->count, edge_count = 0;
    Chunk const *chunks = of->chunks;
    u64 lo = chunks[0].addr, hi = chunks[n - 1].addr + Max(chunks[n - 1].size, 1ull);
    /* the sites of the chunks chosen, and each one's chunks together */
    u8 *among = PushArray(t.arena, u8, of->site_count + 1);
    u32 *first = PushArray(t.arena, u32, of->site_count + 2), members = 0;
    for (u32 i = 0; i < n; i++)
        if (chosen[i])
            among[of->site[i]] = 1;
    for (u32 i = 0; i < n; i++)
        if (among[of->site[i]]) {
            first[of->site[i] + 1]++;
            members++;
        }
    for (u32 k = 0; k < of->site_count; k++)
        first[k + 1] += first[k];
    u32 *member = PushArrayNoZero(t.arena, u32, members + 1), *fill = PushArrayNoZero(t.arena, u32, of->site_count + 1);
    u32 *at_of = PushArrayNoZero(t.arena, u32, n + 1); /* by chunk: which of its site's it is */
    MemCopy(fill, first, (usize)of->site_count * sizeof(u32));
    for (u32 i = 0; i < n; i++)
        if (among[of->site[i]]) {
            at_of[i] = fill[of->site[i]] - first[of->site[i]];
            member[fill[of->site[i]]++] = i;
        }
    u32 edge_cap = members * 4 + 16; /* a chunk full of pointers to its own site has its first ones kept */
    u32 *from = PushArrayNoZero(t.arena, u32, edge_cap), *to = PushArrayNoZero(t.arena, u32, edge_cap);
    u32 *where = PushArrayNoZero(t.arena, u32, edge_cap);
    u8 *part = PushArray(arena, u8, n + 1), *led = PushArray(t.arena, u8, n + 1);
    Arena *batch = ArenaAlloc(GB(1)), *work = ArenaAlloc(GB(8));
    for (u32 site = 0; site < of->site_count; site++) {
        u32 m0 = first[site], m1 = first[site + 1], e0 = edge_count;
        if (!among[site] || m0 == m1)
            continue;
        for (u32 done = m0; done < m1;) {
            ArenaClear(batch);
            u32 k = Min(m1 - done, (u32)SHAPE_BATCH);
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
                    if (at < 0 || (u32)at == member[done + i] || of->site[at] != site)
                        continue;
                    from[edge_count] = member[done + i];
                    to[edge_count] = (u32)at;
                    where[edge_count++] = off;
                    *short_of = edge_count == edge_cap; /* the rest are not kept: said on the map */
                }
            done += k;
        }
        /* its links: the offsets enough of its chunks have, and what each is */
        ArenaClear(work);
        u32 off[SHAPE_OFFS], seen[SHAPE_OFFS], offs = 0, least = shape_least(m1 - m0);
        b32 more = b_false;
        for (u32 e = e0; e < edge_count; e++) {
            u32 k = 0;
            for (; k < offs && off[k] != where[e]; k++) {
            }
            if (k == offs && offs < SHAPE_OFFS) {
                off[offs] = where[e];
                seen[offs++] = 0;
            }
            if (k < offs)
                seen[k]++;
            else
                more = b_true;
        }
        if (more)
            continue; /* pointers all over: a table, no fields to tell apart */
        u32 *next[SHAPE_OFFS], noff = 0, kept[SHAPE_OFFS];
        for (u32 k = 0; k < offs; k++)
            if (seen[k] >= least) {
                kept[noff] = off[k];
                next[noff++] = PushArray(work, u32, m1 - m0 + 1);
            }
        for (u32 e = e0; e < edge_count; e++)
            for (u32 k = 0; k < noff; k++)
                if (kept[k] == where[e])
                    next[k][at_of[from[e]]] = at_of[to[e]] + 1;
        u8 role[SHAPE_OFFS];
        own_roles(work, next, noff, m1 - m0, role);
        for (u32 k = 0; k < noff; k++)
            for (u32 x = 0; x < m1 - m0 && role[k] == Role_On; x++)
                if (next[k][x]) {
                    part[member[m0 + x]] = part[member[m0 + next[k][x] - 1]] = 1;
                    led[member[m0 + next[k][x] - 1]] = 1;
                }
    }
    ArenaRelease(batch);
    ArenaRelease(work);
    /* who points to each, together: into[i] .. into[i + 1] of `who` */
    u32 *into = PushArray(t.arena, u32, n + 2);
    for (u32 e = 0; e < edge_count; e++)
        into[to[e] + 1]++;
    for (u32 i = 0; i < n; i++)
        into[i + 1] += into[i];
    u32 *who = PushArrayNoZero(t.arena, u32, edge_count + 1), *put = PushArrayNoZero(t.arena, u32, n + 1);
    MemCopy(put, into, (usize)n * sizeof(u32));
    for (u32 e = 0; e < edge_count; e++)
        who[put[to[e]]++] = from[e];
    /* back from the chunks chosen */
    u32 *lead = PushArrayNoZero(t.arena, u32, members + 1), leads = 0;
    u8 *is = PushArray(t.arena, u8, n + 1);
    for (u32 i = 0; i < n; i++)
        if (chosen[i]) {
            lead[leads++] = i;
            is[i] = 1;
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
            if ((part[lead[i]] && !led[lead[i]]) == (pass == 0))
                starts[k++] = lead[i];
        if (pass == 0)
            *heads = k;
    }
    *count = leads;
    *part_out = part;
    ScratchRelease(t);
    return starts;
}

#define SHAPE_PIECE 48 /* chunks in a piece of a tree, about: a box of the map */

/* The order the map shows a shape in (look->rank, row, beside, slot, piece: by chunk of the shape). The
 * chunks as they were reached, nearest first, so a list is in the list's order; but what a chunk holds
 * (a chunk it was reached from that points nowhere itself, of another site or size: a node's name)
 * comes right after it, wherever it is.
 * A site none of whose levels has more than one chunk is a chain: one row, a chunk under another.
 * Any other is drawn as a tree, by who each chunk was first reached from: every level a row of its own,
 * a chunk with nothing under it in the next free slot of its row, any other over the middle of what is
 * under it. So what a chunk leads to is under it, and no two lines cross. A tree is cut into pieces, each
 * a box of the map: a chunk and all under it if they are few, else a chunk and the levels under it that
 * are few, what hangs from those being pieces of their own: far out the map is a tree of boxes, as near
 * it is one of chunks */
internal void shape_order(Arena *arena, Look *look, Look const *of, u32 const *order, u32 const *depth,
                          u32 const *found, u32 const *via, u32 const *points, u32 const *place, u32 reached) {
    ArenaTemp t = ScratchGet(&arena, 1);
    Chunk const *chunks = of->chunks;
    u8 *held = PushArray(t.arena, u8, reached + 1);
    u32 *level = PushArrayNoZero(t.arena, u32, reached + 1);
    u32 *first = PushArray(t.arena, u32, reached + 1),
        *next = PushArray(t.arena, u32, reached + 1); /* held: place + 1 */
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
    u32 *site_level = PushArray(t.arena, u32, of->site_count + 1),
        *site_row = PushArray(t.arena, u32, of->site_count + 1);
    u8 *tree = PushArray(t.arena, u8, of->site_count + 1); /* by site: some level of it has several chunks */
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
        tree[s] = tree[s] || run_count[site_run[s]] > 1;
    }
    /* a tree's slots: under each chunk, those of its site first reached from it, in the order reached;
     * its own width is one, and one more for each chunk of its site it holds. And how many are under it */
    f32 *slot = PushArray(t.arena, f32, reached + 1), *lo = PushArray(t.arena, f32, reached + 1),
        *hi = PushArray(t.arena, f32, reached + 1);
    u32 *child = PushArray(t.arena, u32, reached + 1), *sibling = PushArray(t.arena, u32, reached + 1); /* place + 1 */
    u32 *todo = PushArrayNoZero(t.arena, u32, reached + 1); /* its next child to go down to */
    u32 *wide = PushArrayNoZero(t.arena, u32, reached + 1), *from = PushArrayNoZero(t.arena, u32, reached + 1);
    u32 *all = PushArrayNoZero(t.arena, u32, reached + 1); /* it, what it holds of its site, and all under it */
    u32 *stack = PushArrayNoZero(t.arena, u32, reached + 1), *free_at = PushArray(t.arena, u32, of->site_count + 1);
    u8 *under = PushArray(t.arena, u8, reached + 1);          /* it is under another of its site */
    u32 *top_of = PushArrayNoZero(t.arena, u32, reached + 1); /* the chunk its tree hangs from */
    u32 *deep = PushArrayNoZero(t.arena, u32, reached + 1);   /* its levels, with those under it */
    for (u32 p = reached; p-- > 0;) {
        u32 by = found[p], s = of->site[order[p]];
        wide[p] = 1;
        if (by == ~0u || of->site[order[by]] != s || !tree[s] || held[p])
            continue;
        under[p] = 1;
        sibling[p] = child[by];
        child[by] = p + 1;
    }
    for (u32 p = 0; p < reached; p++)
        if (held[p] && of->site[order[found[p]]] == of->site[order[p]])
            wide[found[p]]++;
    for (u32 r = 0; r < reached; r++) {
        u32 s = of->site[order[r]], top = 0;
        if (!tree[s] || held[r] || under[r])
            continue;
        stack[top++] = r;
        from[r] = free_at[s];
        todo[r] = child[r];
        all[r] = wide[r];
        top_of[r] = r;
        deep[r] = 1;
        while (top) {
            u32 p = stack[top - 1];
            if (todo[p]) {
                u32 c = todo[p] - 1;
                todo[p] = sibling[c];
                stack[top++] = c;
                from[c] = free_at[s];
                todo[c] = child[c];
                all[c] = wide[c];
                top_of[c] = r;
                deep[c] = 1;
                continue;
            }
            if (!child[p]) {
                slot[p] = (f32)free_at[s];
                free_at[s] += wide[p];
            } else {
                /* over the middle of its own; and they are at least as wide as it is */
                if (free_at[s] - from[p] < wide[p])
                    free_at[s] = from[p] + wide[p];
                slot[p] = Min((lo[p] + hi[p]) / 2, (f32)(free_at[s] - wide[p]));
            }
            top--;
            if (top) {
                u32 over = stack[top - 1];
                if (child[over] == p + 1)
                    lo[over] = slot[p];
                hi[over] = slot[p];
                all[over] += all[p];
                deep[over] = Max(deep[over], deep[p] + 1);
            }
        }
    }
    /* by chunk of the shape (they are by address, as the chunks reached are in the other look) */
    u32 *sub = PushArrayNoZero(t.arena, u32, of->count + 1), subs = 0;
    for (u32 i = 0; i < of->count; i++)
        sub[i] = place[i] ? subs++ : ~0u;
    look->rank = PushArrayNoZero(arena, u32, reached + 1);
    look->row = PushArrayNoZero(arena, u32, reached + 1);
    look->beside = PushArrayNoZero(arena, u8, reached + 1);
    look->slot = PushArray(arena, f32, reached + 1);
    look->piece = PushArray(arena, u32, reached + 1);
    /* A site's trees side by side, and many of them (a table's chains, a forest) in bands one under
     * another: as many bands as make the whole about twice as wide as tall, where one row of them all
     * would be a line across the map. Each tree is moved to its place in its band: `shift` along, and
     * its first level to the band's (`row_of`) */
    u32 *most = PushArray(t.arena, u32, of->site_count + 1);    /* by site: its deepest tree's levels */
    u32 *band_at = PushArray(t.arena, u32, of->site_count + 1); /* the slot the next tree of the band begins at */
    u32 *band_row = PushArray(t.arena, u32, of->site_count + 1),
        *band_deep = PushArray(t.arena, u32, of->site_count + 1);
    u32 *band_wide = PushArrayNoZero(t.arena, u32, of->site_count + 1);
    f32 *shift = PushArray(t.arena, f32, reached + 1);
    u32 *row_of = PushArray(t.arena, u32, reached + 1);
    for (u32 r = 0; r < reached; r++)
        if (tree[of->site[order[r]]] && !held[r] && !under[r])
            most[of->site[order[r]]] = Max(most[of->site[order[r]]], deep[r]);
    /* each tree's slots (from its own first to the next tree's first, or the site's last), the widest
     * of each site, and whether all of a site's hang from one chunk of another site: a table's */
    u32 *span = PushArray(t.arena, u32, reached + 1), *widest = PushArray(t.arena, u32, of->site_count + 1);
    u32 *holder = PushArrayNoZero(t.arena, u32, of->site_count + 1),
        *last = PushArrayNoZero(t.arena, u32, of->site_count + 1);
    for (u32 i = 0; i < of->site_count; i++)
        holder[i] = last[i] = ~0u;
    for (u32 r = 0; r < reached; r++) {
        u32 s = of->site[order[r]];
        if (!tree[s] || held[r] || under[r])
            continue;
        if (last[s] != ~0u) {
            span[last[s]] = from[r] - from[last[s]];
            widest[s] = Max(widest[s], span[last[s]]);
        }
        holder[s] = last[s] == ~0u || holder[s] == found[r] ? found[r] : ~0u - 1;
        last[s] = r;
    }
    for (u32 i = 0; i < of->site_count; i++)
        if (last[i] != ~0u) {
            span[last[i]] = free_at[i] - from[last[i]];
            widest[i] = Max(widest[i], span[last[i]]);
        }
    /* A table's (all hang from one chunk, each from a word of it): a cell for each word, the cells all
     * as wide as the widest tree and the bands as deep as the deepest (both rounded up, to change
     * seldom): a tree is where its word is, whatever comes and goes in the other cells. Entries put and
     * dropped all the time moved every chain on the map at every look, placed one after another */
    u32 *cell = PushArray(t.arena, u32, of->site_count + 1), *cells = PushArray(t.arena, u32, of->site_count + 1);
    u32 *across = PushArray(t.arena, u32, of->site_count + 1), *down = PushArray(t.arena, u32, of->site_count + 1);
    for (u32 i = 0; i < of->site_count; i++) {
        if (!most[i])
            continue;
        b32 table = holder[i] < ~0u - 1;
        u32 words = table ? (u32)(Min(of->chunks[order[holder[i]]].size, (u64)SHAPE_SCAN) / 8) : 0;
        for (cell[i] = 1; cell[i] < widest[i]; cell[i] *= 2) {
        }
        for (down[i] = 2; down[i] < most[i] + 1; down[i] *= 2) {
        }
        cells[i] = words > 1 ? words : 0;
        /* a slot is about 82 wide and a level at least 36 tall: bands b with (slots / b) * 82 = 2 * b * levels * 36 */
        f64 slots = cells[i] ? (f64)cells[i] * cell[i] : free_at[i], levels = cells[i] ? down[i] : most[i];
        f64 bands = sqrt(1.14 * slots / levels);
        band_wide[i] = bands > 1.5 ? (u32)(slots / bands) + 1 : ~0u;
        across[i] = cells[i] ? Max(band_wide[i] / cell[i], 1u) : 0; /* cells in a band */
    }
    for (u32 r = 0; r < reached; r++) {
        u32 s = of->site[order[r]];
        if (!tree[s] || held[r] || under[r])
            continue;
        if (cells[s]) {
            u32 at = via[r] / 8;
            shift[r] = (f32)(at % across[s] * cell[s]) - (f32)from[r];
            row_of[r] = at / across[s] * down[s];
            band_row[s] = Max(band_row[s], row_of[r]);
            band_deep[s] = down[s];
            continue;
        }
        if (band_at[s] && band_at[s] + span[r] > band_wide[s]) {
            band_row[s] += band_deep[s] + 1;
            band_at[s] = 0;
            band_deep[s] = 0;
        }
        shift[r] = (f32)band_at[s] - (f32)from[r];
        row_of[r] = band_row[s];
        band_at[s] += span[r];
        band_deep[s] = Max(band_deep[s], deep[r]);
    }
    /* the chains, and what a tree's site has that is no part of its trees (held by a chunk of another
     * site): in the order reached; each of those a piece of its own, in a band after the trees */
    u32 pieces = 0, *extra = PushArray(t.arena, u32, of->site_count + 1);
    for (u32 i = 0; i < reached; i++) {
        u32 p = seq[i], s = of->site[order[p]], j = sub[order[p]];
        look->rank[j] = i;
        look->beside[j] = tree[s];
        if (tree[s] && held[p] && of->site[order[found[p]]] != s) {
            look->row[j] = band_row[s] + band_deep[s] + 1;
            look->slot[j] = (f32)extra[s]++;
            look->piece[j] = ++pieces;
        }
    }
    /* the trees, piece by piece: a chunk and all under it if they are few; else the chunk and its levels
     * while they are few, and each chunk of the level after begins a piece. A piece's chunks level by
     * level, left to right, each followed by what it holds */
    /* places: those that begin pieces still to do, then the piece being done, level after level */
    u32 *line = PushArrayNoZero(t.arena, u32, 2 * (usize)reached + 2);
    u32 ranks = reached;
    for (u32 r = 0; r < reached; r++) {
        u32 s = of->site[order[r]];
        if (!tree[s] || held[r] || under[r])
            continue;
        u32 begin = 0, end = 0; /* line[begin .. end): the chunks that begin a piece, still to do */
        line[end++] = r;
        while (begin < end) {
            u32 top = line[begin++], piece = ++pieces, taken = 0;
            b32 whole = all[top] <= SHAPE_PIECE + SHAPE_PIECE / 2;
            /* its levels: line[a .. b) is one, and what is under them is added after `end` */
            u32 a = end, b = end;
            line[b++] = top;
            for (;;) {
                u32 after = b, count = 0;
                for (u32 q = a; q < b; q++)
                    count += wide[line[q]];
                if (taken && !whole && taken + count > SHAPE_PIECE)
                    break; /* this level begins pieces of its own */
                taken += count;
                for (u32 q = a; q < b; q++) {
                    u32 p = line[q], j = sub[order[p]], n = 0;
                    look->rank[j] = ranks++;
                    look->row[j] = row_of[top_of[p]] + level[p] - level[top_of[p]];
                    look->slot[j] = slot[p] + shift[top_of[p]];
                    look->piece[j] = piece;
                    for (u32 h = first[p]; h; h = next[h - 1]) {
                        if (of->site[order[h - 1]] != s)
                            continue;
                        u32 hj = sub[order[h - 1]];
                        look->rank[hj] = ranks++;
                        look->row[hj] = look->row[j];
                        look->slot[hj] = look->slot[j] + (f32)++n;
                        look->piece[hj] = piece;
                    }
                    for (u32 c = child[p]; c; c = sibling[c - 1])
                        line[after++] = c - 1;
                }
                a = b;
                b = after;
                if (a == b)
                    break;
            }
            /* what is left is the level that begins pieces: after those still to do */
            MemMove(&line[end], &line[a], (usize)(b - a) * sizeof(u32));
            end += b - a;
        }
    }
    ScratchRelease(t);
    Unused(run_of);
    Unused(site_row);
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
    if (what.all)
        start = -1;
    for (u32 i = 0, k = 0; i < n && (what.all || !what.chunk); i++) {
        while (k < what.count && what.addrs[k] < chunks[i].addr)
            k++;
        chosen[i] = what.all         ? 1
                    : what.site.size ? Str8Match(of->sites[of->site[i]].name, what.site)
                                     : k < what.count && what.addrs[k] == chunks[i].addr;
    }
    for (u32 i = 0; i < n; i++)
        chosen_count += chosen[i];
    if (!chosen_count) {
        look->note = what.all ? Str8Lit("no chunks yet: nothing to reach")
                     : what.chunk
                         ? Str8F(arena, "0x%llx is no chunk now: nothing to reach", (unsigned long long)what.chunk)
                     : what.site.size ? Str8F(arena, "%.*s has no chunk now: nothing to reach", Str8Expand(what.site))
                                      : Str8Lit("the chunks chosen are gone: nothing to reach");
        ScratchRelease(t);
        return look;
    }
    u32 cap = Min(n, (u32)SHAPE_MAX);
    u32 *order = PushArrayNoZero(t.arena, u32, cap + 1); /* the chunks as reached */
    u32 *depth = PushArrayNoZero(t.arena, u32, cap + 1); /* links from the first, by place */
    u32 *found = PushArrayNoZero(t.arena, u32, cap + 1); /* by place: the place it was first reached from; ~0 a start */
    u32 *via = PushArray(t.arena, u32, cap + 1);         /* by place: where in that chunk the pointer to it is */
    u32 *points = PushArray(t.arena, u32, cap + 1);      /* by place: its pointers to other chunks */
    u32 *place = PushArray(t.arena, u32, n + 1);         /* by chunk: its place + 1; 0 not reached */
    u32 own_cap = cap * 4, own_count = 0, link_cap = 4096, link_count = 0, last = 0, reached = 0;
    Own *own = PushArrayNoZero(t.arena, Own, own_cap + 1);
    Link *links = PushArrayNoZero(t.arena, Link, link_cap);
    b32 stopped = b_false;
    u64 lo = chunks[0].addr, hi = chunks[n - 1].addr + Max(chunks[n - 1].size, 1ull);

    u32 start_count = 0, started = 0, head_count = 0;
    u8 *part = 0;
    b32 short_of = b_false; /* the sites chosen link their own in more places than are kept */
    u32 *starts = shape_starts(t.arena, of, memory, chosen, &start_count, &head_count, &part, &short_of);
    Arena *batch = ArenaAlloc(GB(1));
    b32 near = b_false; /* the limit cut the chunks chosen off: walked again from them alone */
walk:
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
                    via[reached] = off;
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
    /* The limit reached before the chunks chosen were: they must be on the map, whatever else is. Again
     * from them alone and on, without what leads to them */
    for (u32 i = 0; i < n && stopped && !near; i++)
        if (chosen[i] && !place[i]) {
            near = b_true;
            starts = PushArrayNoZero(t.arena, u32, chosen_count + 1);
            start_count = 0;
            for (u32 k = 0; k < n; k++)
                if (chosen[k])
                    starts[start_count++] = k;
            MemZero(place, (usize)(n + 1) * sizeof(u32));
            MemZero(points, (usize)(cap + 1) * sizeof(u32));
            reached = own_count = link_count = last = started = 0;
            stopped = b_false;
            goto walk;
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
    shape_order(arena, look, of, order, depth, found, via, points, place, reached);

    /* what is said of each site: its own shape first, then what it points to */
    look->site_note = PushArray(arena, String8, of->site_count + 1);
    Own *made = PushArrayNoZero(t.arena, Own, own_cap + 1); /* the links that make the shapes, by place */
    u32 made_count = 0;
    for (u32 pass = 0; pass < 2; pass++) {
        for (u32 i = 0; i < link_count; i++) {
            Link *l = &links[i];
            if ((l->from == l->to) != (pass == 0))
                continue;
            u32 least = shape_least(kinds[l->from].count);
            u32 off[SHAPE_OFFS], noff = 0;
            String8 few = Str8(0, 0); /* links too few of its chunks have to be a field: said so, with how few */
            for (u32 k = 0; k < l->offs; k++) {
                if (l->n[k] >= least)
                    off[noff++] = l->off[k];
                else if (!l->more)
                    few = Str8F(arena, "%.*s; +%u -> %.*s (%u of %u)", Str8Expand(few), l->off[k],
                                Str8Expand(l->from == l->to ? Str8Lit("its own") : of->sites[l->to].name), l->n[k],
                                kinds[l->from].count);
            }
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
                says = Str8(0, 0);
            } else if (l->from == l->to) {
                says = own_shape(arena, own, own_count, l->from, site_at, reached, off, noff, depth, made, &made_count,
                                 own_cap);
            } else {
                says = Str8F(arena, "%.*s -> %.*s", Str8Expand(offs_text(arena, off, noff)), Str8Expand(to));
            }
            says = says.size ? Str8Cat2(arena, says, few) : Str8Skip(few, 2);
            if (!says.size)
                continue;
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
    else if (what.all)
        look->note = Str8Lit("every structure there is");
    else if (what.site.size)
        look->note = Str8F(arena, "reached from the %u chunks of %.*s", chosen_count, Str8Expand(what.site));
    else
        look->note = Str8F(arena, "reached from %u chunks", chosen_count);
    if (near)
        look->note = Str8F(arena, "%.*s on: what leads to %s is left out", Str8Expand(look->note),
                           chosen_count == 1 ? "it" : "them");
    else if (start_count > chosen_count)
        look->note =
            Str8F(arena, "%.*s and the %u of %s that lead to %s", Str8Expand(look->note), start_count - chosen_count,
                  start >= 0 ? "its site" : "their sites", start >= 0 ? "it" : "them");
    /* where each structure begins: the chunks the walk began at that are of a structure (its head, a
     * tree's root; a ring has none, and begins where the walk came to it first) */
    look->head = PushArray(arena, u8, reached + 1);
    u8 *levels = PushArray(t.arena, u8, of->site_count + 1);
    for (u32 j = 0; j < look->count; j++)
        levels[look->site[j]] |= look->beside[j];
    for (u32 p = 0; p < reached; p++)
        if (found[p] == ~0u && part[order[p]] && !near)
            look->head[sub[order[p]]] = levels[of->site[order[p]]] ? 2 : 1;
    if (stopped)
        look->note = Str8F(arena, "%.*s (stopped at %u chunks: there are more)", Str8Expand(look->note), cap);
    if (short_of) /* (four a chunk are kept, over all of a site) */
        look->note = Str8F(arena, "%.*s (too many links to follow them all: where it begins may be wrong)",
                           Str8Expand(look->note));
    ScratchRelease(t);
    return look;
}
