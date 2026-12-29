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
#define ORDER_SMALL 6  /* a tree's last pieces, if none has more chunks than this, stay in the piece above */

#define ORDER_BESIDE 0.5f /* slots between two pieces in a line */

/* `count` blocks from `first` on, in lines no wider than `line_wide` (a block alone may be), a row
 * between two lines: how wide and how many rows they are together; and, if asked, where each is */
internal void pieces_place(f32 const *wide, u32 const *rows, u32 first, u32 count, f32 line_wide, f32 *x_out,
                           u32 *y_out, f32 *across, u32 *down) {
    f32 x = 0, most = 0;
    u32 y = 0, tall = 0;
    for (u32 k = first; k < first + count; k++) {
        if (x > 0 && x + wide[k] > line_wide) {
            y += tall + 1;
            x = 0;
            tall = 0;
        }
        if (x_out) {
            x_out[k] = x;
            y_out[k] = y;
        }
        x += wide[k];
        most = Max(most, x);
        x += ORDER_BESIDE;
        tall = Max(tall, rows[k]);
    }
    *across = most;
    *down = y + tall;
}

internal int addr_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = *(u64 const *)a, y = *(u64 const *)b;
    return x < y ? -1 : x > y;
}

/* a tree that hangs from a word of a table */
typedef struct {
    u32 site, top; /* its first chunk's place in the order reached */
    u64 word;      /* its address */
} TableTree;

/* the room under a tree that stands at the top of a band of deeper ones: a line of it is being filled */
typedef struct {
    u32 wide, row; /* its slots, and the line's first level in the band */
    u32 x, deep;   /* so many slots of the line are taken, and the deepest there has so many levels */
} Under;

/* the cells of all tables that are almost empty */
typedef struct {
    TableCell *cells;
    u32 count;
} SparseTables;

internal int table_tree_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    TableTree const *x = a, *y = b;
    if (x->site != y->site)
        return x->site < y->site ? -1 : 1;
    return x->word < y->word ? -1 : x->word > y->word;
}

internal int table_cell_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = ((TableCell const *)a)->word, y = ((TableCell const *)b)->word;
    return x < y ? -1 : x > y;
}

/* How many cells a table of `words` has for a site's trees, and in cell_of which each of these is in (by word; given: the word itself).
 * Nearly all empty (three quarters; one that was so before, half), it has as many as trees, rounded up. They are given out in the
 * words' order the first time; from then on a tree stays in its own, and one that is new takes the first that is free: put in between,
 * it would move all after it. And they stay as many until there are four times as many as trees: how many stand in a line comes from
 * that, and one tree coming and going would move all of them */
internal u32 sparse_cells(SparseTables *all, OrderKept const *was, u64 site, TableTree const *trees, u32 count,
                          u32 words, u32 *cell_of) {
    ArenaTemp t = ScratchGet(0, 0);
    u32 const none = ~0u;
    u32 *had = PushArrayNoZero(t.arena, u32, count + 1), cells = 0;
    for (u32 i = 0; i < count; i++) {
        u32 at = SortedFrom(was->cells, was->cell_count, word, trees[i].word);
        TableCell const *own = &was->cells[at];
        b32 stays = at < was->cell_count && own->word == trees[i].word && own->site == site;
        had[i] = stays ? own->cell : none;
        cells = stays ? own->cells : cells;
    }
    if (words <= count * (cells ? 2ull : 4ull)) {
        ScratchRelease(t);
        return words;
    }
    if (cells > 4ull * count) { /* (most have gone: closer together again) */
        cells = 0;
        for (u32 i = 0; i < count; i++)
            had[i] = none;
    }
    for (cells = Max(cells, 1u); cells < count;)
        cells *= 2;
    u8 *taken = PushArray(t.arena, u8, cells);
    for (u32 i = 0; i < count; i++)
        if (had[i] != none)
            taken[had[i]] = 1;
    u32 next = 0;
    for (u32 i = 0; i < count; i++) {
        u32 cell = had[i];
        if (cell == none) {
            while (taken[next])
                next++;
            cell = next++;
        }
        cell_of[trees[i].top] = cell;
        all->cells[all->count++] = (TableCell){ trees[i].word, site, cell, cells };
    }
    ScratchRelease(t);
    return cells;
}

OrderKept Order_Keep(Arena *arena, OrderKept const *kept) {
    OrderKept own = { .whole_count = kept->whole_count, .cell_count = kept->cell_count };
    own.whole = PushArrayNoZero(arena, u64, kept->whole_count + 1);
    own.cells = PushArrayNoZero(arena, TableCell, kept->cell_count + 1);
    if (kept->whole_count)
        MemCopy(own.whole, kept->whole, (usize)kept->whole_count * sizeof(u64));
    if (kept->cell_count)
        MemCopy(own.cells, kept->cells, (usize)kept->cell_count * sizeof(TableCell));
    Sort(own.cells, own.cell_count, sizeof(TableCell), table_cell_cmp, 0);
    return own;
}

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
Order Order_Make(Arena *arena, Look const *look, OrderKept const *was) {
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
    /* a tree: under each chunk, those of its site first reached from it, in the order reached; its own
     * width is one, and one more for each chunk of its site it holds. And how many are under it */
    u32 *child = PushArray(t.arena, u32, reached + 1), *sibling = PushArray(t.arena, u32, reached + 1); /* place + 1 */
    u32 *wide = PushArrayNoZero(t.arena, u32, reached + 1);
    u32 *all = PushArrayNoZero(t.arena, u32, reached + 1);    /* it, what it holds of its site, and all under it */
    u8 *under = PushArray(t.arena, u8, reached + 1);          /* it is under another of its site */
    u32 *top_of = PushArrayNoZero(t.arena, u32, reached + 1); /* the chunk its tree hangs from */
    u32 *deep = PushArrayNoZero(t.arena, u32, reached + 1);   /* a tree's levels as drawn (by its first chunk) */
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
    for (u32 p = 0; p < reached; p++) {
        all[p] = wide[p];
        top_of[p] = under[p] ? top_of[found[p]] : p; /* (a chunk is reached after the one it is under) */
    }
    for (u32 p = reached; p-- > 0;)
        if (under[p])
            all[found[p]] += all[p];
    Order o = { 0 };
    o.rank = PushArrayNoZero(arena, u32, reached + 1);
    o.row = PushArray(arena, u32, reached + 1); /* (a chain is all one row: 0) */
    o.beside = PushArrayNoZero(arena, u8, reached + 1);
    o.slot = PushArray(arena, f32, reached + 1);
    o.piece = PushArray(arena, u32, reached + 1);
    for (u32 i = 0; i < reached; i++) { /* (the chains' and the held ones' rank: the order reached) */
        o.rank[order[seq[i]]] = i;
        o.beside[order[seq[i]]] = tree[of->site[order[seq[i]]]];
    }
    /* The trees, cut into pieces: a chunk and all under it if they are few; else the chunk and its levels
     * while they are few, and each chunk of the level after begins a piece (but one with no more than
     * one other stays: a box for it alone says nothing). `taken`: the trees' chunks piece by piece, a
     * piece's level by level, left to right. A piece's pieces are numbered one after another */
    u32 *line = PushArrayNoZero(t.arena, u32, 2 * (usize)reached + 2);
    u32 *in = PushArrayNoZero(t.arena, u32, reached + 1); /* by place: its piece */
    u32 *taken = PushArrayNoZero(t.arena, u32, reached + 1), took = 0;
    u32 *piece_top = PushArrayNoZero(t.arena, u32, reached + 1),
        *kid_first = PushArrayNoZero(t.arena, u32, reached + 1);
    u32 *kid_count = PushArrayNoZero(t.arena, u32, reached + 1), pieces = 0;
    u64 *wholes =
        PushArrayNoZero(t.arena, u64, reached + 1); /* the pieces that have all under them, by their first chunk */
    u32 whole_count = 0;
    for (u32 r = 0; r < reached; r++) {
        u32 s = of->site[order[r]];
        if (!tree[s] || held[r] || under[r])
            continue;
        u32 begin = 0, end = 0; /* line[begin .. end): the chunks that begin a piece, still to do */
        line[end++] = r;
        while (begin < end) {
            u32 top = line[begin++], piece = pieces++, has = 0;
            /* (one that was a piece with all under it in the build before stays so until it is well past
             * the size it would be cut at: a tree that went between 130 and 131 chunks was one piece and
             * thirty-three by turns, drawn anew at every look with all beside it) */
            u64 top_addr = of->chunks[order[top]].addr;
            u32 at = SortedFromKeys(was->whole, was->whole_count, top_addr);
            b32 stays = at < was->whole_count && was->whole[at] == top_addr;
            u32 lenient = stays ? 3 : 2; /* halves */
            b32 whole = all[top] <= (ORDER_PIECE + ORDER_PIECE / 2) * lenient / 2;
            piece_top[piece] = top;
            /* its levels: line[a .. b) is one, and what is under them is added after `end` */
            u32 a = end, b = end;
            line[b++] = top;
            for (;;) {
                u32 after = b, count = 0;
                for (u32 q = a; q < b; q++)
                    count += wide[line[q]];
                if (has && !whole && has + count > ORDER_PIECE) {
                    /* (what hangs here is all small, and not much together: it stays, the piece is the
                     * rest of the tree. A tree of 127 was a root's piece over 32 boxes of three) */
                    u32 biggest = 0, rest = 0;
                    for (u32 q = a; q < b; q++) {
                        biggest = Max(biggest, all[line[q]]);
                        rest += all[line[q]];
                    }
                    whole = biggest <= ORDER_SMALL * lenient / 2 && has + rest <= 3 * ORDER_PIECE * lenient / 2;
                }
                if (has && !whole && has + count > ORDER_PIECE) {
                    u32 keep = a; /* this level begins pieces of its own, but for the smallest */
                    for (u32 q = a; q < b; q++) {
                        u32 p = line[q];
                        if (all[p] > 2) {
                            line[keep++] = p;
                            continue;
                        }
                        in[p] = piece;
                        taken[took++] = p;
                        if (child[p]) {
                            in[child[p] - 1] = piece;
                            taken[took++] = child[p] - 1;
                        }
                    }
                    b = keep;
                    break;
                }
                has += count;
                for (u32 q = a; q < b; q++) {
                    u32 p = line[q];
                    in[p] = piece;
                    taken[took++] = p;
                    for (u32 c = child[p]; c; c = sibling[c - 1])
                        line[after++] = c - 1;
                }
                a = b;
                b = after;
                if (a == b)
                    break;
            }
            /* what is left is the level that begins pieces: after those still to do */
            kid_first[piece] = pieces + (end - begin);
            kid_count[piece] = b - a;
            if (b == a && all[top] > ORDER_PIECE)
                wholes[whole_count++] = top_addr;
            MemMove(&line[end], &line[a], (usize)(b - a) * sizeof(u32));
            end += b - a;
        }
    }
    /* Each piece laid out for itself, as wide as it is and not as all that hangs from it (a tree's top
     * levels were mostly empty, drawn over the whole width of its leaves): a chunk with none of the
     * piece under it in the piece's next free slot, any other over the middle of those under it */
    f32 *slot = PushArray(t.arena, f32, reached + 1), *lo = PushArray(t.arena, f32, reached + 1),
        *hi = PushArray(t.arena, f32, reached + 1);
    u32 *todo = PushArrayNoZero(t.arena, u32, reached + 1), *from = PushArrayNoZero(t.arena, u32, reached + 1);
    u32 *has_under = PushArrayNoZero(t.arena, u32, reached + 1), *stack = PushArrayNoZero(t.arena, u32, reached + 1);
    u32 *piece_wide = PushArrayNoZero(t.arena, u32, pieces + 1),
        *piece_rows = PushArrayNoZero(t.arena, u32, pieces + 1);
    for (u32 i = 0; i < pieces; i++) {
        u32 top = piece_top[i], free_at = 0, rows = 1, n = 0;
        stack[n++] = top;
        from[top] = 0;
        todo[top] = child[top];
        has_under[top] = 0;
        while (n) {
            u32 p = stack[n - 1], c = 0;
            while (todo[p] && !c) {
                u32 q = todo[p] - 1;
                todo[p] = sibling[q];
                if (in[q] == i)
                    c = q + 1;
            }
            if (c) {
                c--;
                stack[n++] = c;
                from[c] = free_at;
                todo[c] = child[c];
                has_under[c] = 0;
                rows = Max(rows, level[c] - level[top] + 1);
                continue;
            }
            if (!has_under[p]) {
                slot[p] = (f32)free_at;
                free_at += wide[p];
            } else {
                /* over the middle of its own; and they are at least as wide as it is */
                if (free_at - from[p] < wide[p])
                    free_at = from[p] + wide[p];
                slot[p] = Min((lo[p] + hi[p]) / 2, (f32)(free_at - wide[p]));
            }
            n--;
            if (n) {
                u32 over = stack[n - 1];
                if (!has_under[over]++)
                    lo[over] = slot[p];
                hi[over] = slot[p];
            }
        }
        piece_wide[i] = free_at;
        piece_rows[i] = rows;
    }
    /* What hangs from a piece stands under it in lines, in its order, the whole (a block) about the
     * window's shape; and so each of those with what hangs from it. A line's width goes in steps (2, 4,
     * 8... slots), so a tree growing moves its pieces seldom. The price: a line from a piece to one
     * under it may be long, and cross other pieces */
    f32 *block_wide = PushArrayNoZero(t.arena, f32, pieces + 1), *own_at = PushArray(t.arena, f32, pieces + 1);
    u32 *block_rows = PushArrayNoZero(t.arena, u32, pieces + 1);
    f32 *block_x = PushArray(t.arena, f32, pieces + 1);
    u32 *block_y = PushArray(t.arena, u32, pieces + 1);
    for (u32 i = pieces; i-- > 0;) {
        block_wide[i] = (f32)piece_wide[i];
        block_rows[i] = piece_rows[i];
        if (!kid_count[i])
            continue;
        f64 need = piece_wide[i], sum = 0, best = 0, best_score = 0;
        for (u32 kid = kid_first[i]; kid < kid_first[i] + kid_count[i]; kid++) {
            need = Max(need, (f64)block_wide[kid]);
            sum += block_wide[kid] + ORDER_BESIDE;
        }
        f64 line_wide = 2;
        while (line_wide < need)
            line_wide *= 2;
        for (;; line_wide *= 2) {
            f32 across;
            u32 down;
            pieces_place(block_wide, block_rows, kid_first[i], kid_count[i], (f32)line_wide, 0, 0, &across, &down);
            f64 w = Max((f64)across, (f64)piece_wide[i]) * TREE_PITCH, h = (f64)(piece_rows[i] + 1 + down) * TREE_LEVEL;
            f64 score = Max(w / 1.6, h);
            if (!best || score < best_score) {
                best = line_wide;
                best_score = score;
            }
            if (line_wide >= sum)
                break;
        }
        f32 across;
        u32 down;
        pieces_place(block_wide, block_rows, kid_first[i], kid_count[i], (f32)best, block_x, block_y, &across, &down);
        block_wide[i] = Max(across, (f32)piece_wide[i]);
        block_rows[i] = piece_rows[i] + 1 + down;
        own_at[i] = (block_wide[i] - (f32)piece_wide[i]) / 2;
    }
    /* (from the block's corner to the tree's: a piece is numbered before those that hang from it) */
    for (u32 i = 0; i < pieces; i++) {
        if (!under[piece_top[i]]) {
            block_x[i] = 0;
            block_y[i] = 0;
            deep[piece_top[i]] = block_rows[i];
        }
        for (u32 kid = kid_first[i]; kid < kid_first[i] + kid_count[i]; kid++) {
            block_x[kid] += block_x[i];
            block_y[kid] += block_y[i] + piece_rows[i] + 1;
        }
    }
    /* A site's trees side by side, and many of them (a table's chains, a forest) in bands one under
     * another: as many bands as make the whole about twice as wide as tall, where one row of them all
     * would be a line across the map. Each tree is moved to its place in its band: `shift` along, and
     * its first level to the band's (`row_of`) */
    u32 *most = PushArray(t.arena, u32, of->site_count + 1);    /* by site: its deepest tree's levels */
    u32 *band_at = PushArray(t.arena, u32, of->site_count + 1); /* the slot the next tree of the band begins at */
    u32 *band_row = PushArray(t.arena, u32, of->site_count + 1),
        *band_deep = PushArray(t.arena, u32, of->site_count + 1);
    u32 *band_wide = PushArrayNoZero(t.arena, u32, of->site_count + 1);
    Under *room_under = PushArray(t.arena, Under, of->site_count + 1); /* the last tree at the band's top */
    f32 *shift = PushArray(t.arena, f32, reached + 1);
    u32 *row_of = PushArray(t.arena, u32, reached + 1);
    /* each tree's slots, the widest of each site and all of them, and whether all of a site's hang from
     * one chunk of another site: a table's */
    u32 *span = PushArray(t.arena, u32, reached + 1), *widest = PushArray(t.arena, u32, of->site_count + 1);
    u32 *total = PushArray(t.arena, u32, of->site_count + 1);
    u32 *holder = PushArrayNoZero(t.arena, u32, of->site_count + 1);
    u8 *seen = PushArray(t.arena, u8, of->site_count + 1);
    for (u32 i = 0; i < pieces; i++) {
        u32 r = piece_top[i], s = of->site[order[r]];
        if (under[r])
            continue;
        span[r] = (u32)ceil(block_wide[i]);
        most[s] = Max(most[s], deep[r]);
        widest[s] = Max(widest[s], span[r]);
        total[s] += span[r];
        holder[s] = !seen[s] || holder[s] == found[r] ? found[r] : ~0u - 1;
        seen[s] = 1;
    }
    /* A table's (all hang from one chunk, each from a word of it): a cell for each word, the cells all
     * as wide as the widest tree and the bands as deep as the deepest (both rounded up, to change
     * seldom): a tree is where its word is, whatever comes and goes in the other cells. Entries put and
     * dropped all the time moved every chain on the map at every look, placed one after another.
     * One that is almost empty has cells only for what hangs from it (sparse_cells): of 1024 words with 10 chains
     * the box was all white */
    SparseTables sparse = { .cells = PushArrayNoZero(t.arena, TableCell, pieces + 1) };
    TableTree *hang = PushArrayNoZero(t.arena, TableTree, pieces + 1);
    u32 hanging = 0;
    for (u32 i = 0; i < pieces; i++) {
        u32 r = piece_top[i], s = of->site[order[r]];
        if (!under[r] && holder[s] < ~0u - 1)
            hang[hanging++] = (TableTree){ s, r, of->chunks[order[holder[s]]].addr + via[r] };
    }
    Sort(hang, hanging, sizeof(TableTree), table_tree_cmp, 0);
    u32 *hang_first = PushArray(t.arena, u32, of->site_count + 1),
        *hang_count = PushArray(t.arena, u32, of->site_count + 1);
    for (u32 i = hanging; i-- > 0;) {
        hang_first[hang[i].site] = i;
        hang_count[hang[i].site]++;
    }
    u32 *cell_of = PushArrayNoZero(t.arena, u32, reached + 1); /* by a tree's first chunk */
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
        for (u32 n = hang_first[i]; n < hang_first[i] + hang_count[i]; n++)
            cell_of[hang[n].top] = via[hang[n].top] / 8;
        if (cells[i])
            cells[i] = sparse_cells(&sparse, was, Str8Hash(of->sites[i].name), &hang[hang_first[i]], hang_count[i],
                                    words, cell_of);
        /* a slot is TREE_PITCH wide and a level TREE_LEVEL tall at the least: bands b with
         * (slots / b) * TREE_PITCH = 2 * b * levels * TREE_LEVEL */
        f64 slots = cells[i] ? (f64)cells[i] * cell[i] : total[i], levels = cells[i] ? down[i] : most[i];
        f64 bands = sqrt(TREE_PITCH / (2.0 * TREE_LEVEL) * slots / levels);
        band_wide[i] = bands > 1.5 ? (u32)(slots / bands) + 1 : ~0u;
        across[i] = cells[i] ? Max(band_wide[i] / cell[i], 1u) : 0; /* cells in a band */
    }
    for (u32 r = 0; r < reached; r++) {
        u32 s = of->site[order[r]];
        if (!tree[s] || held[r] || under[r])
            continue;
        if (cells[s]) {
            u32 at = cell_of[r];
            shift[r] = (f32)(at % across[s] * cell[s]);
            row_of[r] = at / across[s] * down[s];
            band_row[s] = Max(band_row[s], row_of[r]);
            band_deep[s] = down[s];
            continue;
        }
        /* Under one that stands at the band's top, in lines as wide as that one, nearly as far down as the band goes already: beside
         * one tree of 26 levels, nine of one to six levels stood in a row over nothing */
        Under *u = &room_under[s];
        if (u->x + span[r] > u->wide) {
            u->x = 0;
            u->row += u->deep + 1;
            u->deep = 0;
        }
        u32 down_to = 1; /* (in steps, too: a list beside it that gets longer at every look moves them seldom) */
        while (down_to * 2 <= band_deep[s])
            down_to *= 2;
        if (span[r] <= u->wide && u->row + deep[r] <= down_to) {
            shift[r] = (f32)(band_at[s] - u->wide + u->x);
            row_of[r] = band_row[s] + u->row;
            u->x += span[r];
            u->deep = Max(u->deep, deep[r]);
            continue;
        }
        if (band_at[s] && band_at[s] + span[r] > band_wide[s]) {
            band_row[s] += band_deep[s] + 1;
            band_at[s] = 0;
            band_deep[s] = 0;
        }
        shift[r] = (f32)band_at[s];
        row_of[r] = band_row[s];
        band_at[s] += span[r];
        band_deep[s] = Max(band_deep[s], deep[r]);
        *u = (Under){ .wide = span[r], .row = deep[r] + 1 };
    }
    /* what a tree's site has that is no part of its trees (held by a chunk of another site): each a piece
     * of its own, in a band after the trees */
    u32 *extra = PushArray(t.arena, u32, of->site_count + 1), extras = 0;
    for (u32 i = 0; i < reached; i++) {
        u32 p = seq[i], s = of->site[order[p]], j = order[p];
        if (tree[s] && held[p] && of->site[order[found[p]]] != s) {
            o.row[j] = band_row[s] + band_deep[s] + 1;
            o.slot[j] = (f32)extra[s]++;
            o.piece[j] = pieces + ++extras;
        }
    }
    /* the trees' chunks: each where its piece is, in its tree's place; followed by what it holds */
    u32 ranks = reached;
    for (u32 i = 0; i < took; i++) {
        u32 p = taken[i], j = order[p], piece = in[p], r = top_of[p], s = of->site[j], n = 0;
        o.rank[j] = ranks++;
        o.row[j] = row_of[r] + block_y[piece] + level[p] - level[piece_top[piece]];
        o.slot[j] = shift[r] + block_x[piece] + own_at[piece] + slot[p];
        o.piece[j] = piece + 1;
        for (u32 h = first[p]; h; h = next[h - 1]) {
            if (of->site[order[h - 1]] != s)
                continue;
            u32 hj = order[h - 1];
            o.rank[hj] = ranks++;
            o.row[hj] = o.row[j];
            o.slot[hj] = o.slot[j] + (f32)++n;
            o.piece[hj] = piece + 1;
        }
    }
    Sort(wholes, whole_count, sizeof(u64), addr_cmp, 0);
    o.kept = Order_Keep(arena, &(OrderKept){ wholes, whole_count, sparse.cells, sparse.count });
    ScratchRelease(t);
    return o;
}
