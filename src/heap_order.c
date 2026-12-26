/*
 * Where a shape's chunks are drawn: the map's part of a shape (heap_shape.c finds a structure and says,
 * of each chunk, how the walk came to it; nothing of where it is put). From that: which sites are chains
 * and which trees, each chunk's place in its row and each row's in its site, the pieces a tree is cut
 * into (each a box), the bands many small structures stand in, the cells of a table's chains.
 */
#include "heap_map.h"

#include <math.h>

#define ORDER_TABLE (64 * 1024) /* bytes of a chunk whose words may each hold a chain (as much as a shape reads) */

#define ORDER_PIECE 48 /* chunks in a piece of a tree, about: a box of the map */

/* The order the map shows a shape in (rank, row, beside, slot, piece: by chunk of the shape). The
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
Order Order_Make(Arena *arena, Look const *look) {
    ArenaTemp t = ScratchGet(&arena, 1);
    Look const *of = look;
    u32 reached = look->count;
    /* by place (the order reached): the chunk there, and what the walk said of it */
    u32 *order = PushArrayNoZero(t.arena, u32, reached + 1), *found = PushArrayNoZero(t.arena, u32, reached + 1);
    u32 *depth = PushArrayNoZero(t.arena, u32, reached + 1), *via = PushArrayNoZero(t.arena, u32, reached + 1);
    for (u32 j = 0; j < reached; j++) {
        u32 p = look->reach[j];
        order[p] = j;
        found[p] = look->from[j] == ~0u ? ~0u : look->reach[look->from[j]];
        depth[p] = look->depth[j];
        via[p] = look->via[j];
    }
    u8 *held = PushArray(t.arena, u8, reached + 1);
    u32 *level = PushArrayNoZero(t.arena, u32, reached + 1);
    u32 *first = PushArray(t.arena, u32, reached + 1),
        *next = PushArray(t.arena, u32, reached + 1); /* held: place + 1 */
    for (u32 p = 0; p < reached; p++) {
        u32 by = found[p];
        held[p] = look->owned[order[p]];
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
    u32 *run_count = PushArray(t.arena, u32, reached + 1);
    u32 *site_run = PushArrayNoZero(t.arena, u32, of->site_count + 1), runs = 0;
    u32 *site_level = PushArray(t.arena, u32, of->site_count + 1);
    u8 *tree = PushArray(t.arena, u8, of->site_count + 1); /* by site: some level of it has several chunks */
    for (u32 i = 0; i < of->site_count; i++)
        site_run[i] = ~0u;
    for (u32 i = 0; i < reached; i++) {
        u32 p = seq[i], s = of->site[order[p]];
        if (site_run[s] == ~0u || site_level[s] != level[p]) {
            site_run[s] = runs++;
            site_level[s] = level[p];
        }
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
    Order o = { 0 };
    o.rank = PushArrayNoZero(arena, u32, reached + 1);
    o.row = PushArray(arena, u32, reached + 1); /* (a chain is all one row: 0) */
    o.beside = PushArrayNoZero(arena, u8, reached + 1);
    o.slot = PushArray(arena, f32, reached + 1);
    o.piece = PushArray(arena, u32, reached + 1);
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
        u32 words = table ? (u32)(Min(of->chunks[order[holder[i]]].size, (u64)ORDER_TABLE) / 8) : 0;
        for (cell[i] = 1; cell[i] < widest[i]; cell[i] *= 2) {
        }
        for (down[i] = 2; down[i] < most[i] + 1; down[i] *= 2) {
        }
        cells[i] = words > 1 ? words : 0;
        /* a slot is TREE_PITCH wide and a level TREE_LEVEL tall at the least: bands b with
         * (slots / b) * TREE_PITCH = 2 * b * levels * TREE_LEVEL */
        f64 slots = cells[i] ? (f64)cells[i] * cell[i] : free_at[i], levels = cells[i] ? down[i] : most[i];
        f64 bands = sqrt(TREE_PITCH / (2.0 * TREE_LEVEL) * slots / levels);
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
        u32 p = seq[i], s = of->site[order[p]], j = order[p];
        o.rank[j] = i;
        o.beside[j] = tree[s];
        if (tree[s] && held[p] && of->site[order[found[p]]] != s) {
            o.row[j] = band_row[s] + band_deep[s] + 1;
            o.slot[j] = (f32)extra[s]++;
            o.piece[j] = ++pieces;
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
            b32 whole = all[top] <= ORDER_PIECE + ORDER_PIECE / 2;
            /* its levels: line[a .. b) is one, and what is under them is added after `end` */
            u32 a = end, b = end;
            line[b++] = top;
            for (;;) {
                u32 after = b, count = 0;
                for (u32 q = a; q < b; q++)
                    count += wide[line[q]];
                if (taken && !whole && taken + count > ORDER_PIECE)
                    break; /* this level begins pieces of its own */
                taken += count;
                for (u32 q = a; q < b; q++) {
                    u32 p = line[q], j = order[p], n = 0;
                    o.rank[j] = ranks++;
                    o.row[j] = row_of[top_of[p]] + level[p] - level[top_of[p]];
                    o.slot[j] = slot[p] + shift[top_of[p]];
                    o.piece[j] = piece;
                    for (u32 h = first[p]; h; h = next[h - 1]) {
                        if (of->site[order[h - 1]] != s)
                            continue;
                        u32 hj = order[h - 1];
                        o.rank[hj] = ranks++;
                        o.row[hj] = o.row[j];
                        o.slot[hj] = o.slot[j] + (f32)++n;
                        o.piece[hj] = piece;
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
    return o;
}

