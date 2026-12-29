/*
 * Where the boxes are: each one's size from its children's, in columns, and every one near the place it had.
 */

#include "heap_build.h"

#include <math.h>

/* ---- boxes ---- */

/* Boxes that stay put. A node is given a slot in its parent, as big as it
 * is or as it was: a box that shrinks keeps its room (unless it shrank to
 * less than SHRINK of it), one that grows takes GROW more than it needs.
 * A container keeps how tall its columns are and its gap while they still
 * fit. So a chunk coming or going moves nothing but its bucket, and lopan
 * gets only what changed (index-delta): positions are absolute, and one box
 * moving would move everything inside it. */
#define GROW 1.15

#define SHRINK 0.6

/* none so small beside the biggest that its name can't be read: at the least these parts of its width and height */
#define LEAST_WIDE      5
#define SITE_LEAST_WIDE 3 /* (a function's name is longer than a type's) */
#define LEAST_TALL      10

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
        /* A site's (or a region's) box is at the least a third as wide and a tenth as tall as the
         * biggest of them, which is room for its name: a box is as big as its chunks are many, so a site of one chunk of 2 MB was a sliver with
         * no room for its name or a layer's colour, though it holds the most. Its chunks stay where they
         * are, in its corner; the rest of it is empty */
        if (p->kind == N_Root && !p->by_content) {
            f64 most_w = 0, most_h = 0;
            for (u32 c = 0; c < count; c++)
                if (kids[c].kind == N_Group) {
                    most_w = Max(most_w, kids[c].w);
                    most_h = Max(most_h, kids[c].h);
                }
            /* The least is kept from the build before while it is still between two thirds and one and a half
             * times what it would be now: taken anew at
             * every look, each step the biggest site grew by moved every other box, just when one
             * watches a leak. So all move once as the biggest grows by a half */
            f64 least_w = most_w / SITE_LEAST_WIDE, least_h = most_h / LEAST_TALL;
            if (!(p->least_w >= least_w / 1.5 && p->least_w <= least_w * 1.5))
                p->least_w = ceil(least_w);
            if (!(p->least_h >= least_h / 1.5 && p->least_h <= least_h * 1.5))
                p->least_h = ceil(least_h);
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
                kids[c].w = Max(kids[c].w, ceil(most_w / LEAST_WIDE));
                kids[c].h = Max(kids[c].h, ceil(most_h / LEAST_TALL));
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
