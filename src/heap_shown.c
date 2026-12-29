/*
 * What a view shows: which buckets are near enough, and big enough on the screen, for their chunks to be boxes of their own.
 */

#include "heap_build.h"

#include <math.h>

/* a bucket this big on screen shows its chunks, when the window does not say how big an open
 * box is (OPEN in its view): lopan opens one at 150 px times its interface scale (1 to 2) */
#define OPEN_PX 120.0

#define PROMOTE_MAX 40000 /* chunks shown at most: the buckets nearest the middle of the view first */

#define MARGIN 0.33 /* around the view, this much of it again on each side: shown ahead of a pan */

#define PROMOTE_AT                                                                                                     \
    2.5 /* a bucket shows its chunks once this many times as big as lopan opens a box: smaller, its
                           chunks are too small for lopan to draw, and it is better seen as a box with its name */

#define READ_PX                                                                                                        \
    4.0 /* chunks get their text (lopan draws it, as bars at first) when a line is this high:
                           smaller, they are boxes with names, and lopan fetches no text to draw them */

#define MARGIN_STEP 8 /* buckets in the margin newly shown per build: the rest at the next ones */

#define PIECE_PX 24.0 /* a tree's pieces show their chunks once a chunk's place is this wide on screen */

typedef struct {
    f64 distance;
    u32 bucket;
} Near;

internal int near_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    f64 x = ((Near const *)a)->distance, y = ((Near const *)b)->distance;
    return x < y ? -1 : x > y;
}

void Shown_Decide(Arena *arena, BucketBox const *bx, u32 n, Visible const *vis, u8 *shown, b32 *pending) {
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
    Shown_Decide(t.arena, bx, b->bucket_count, vis, shown, &pending);
    b32 differs = other_picked || (Shown_Reads(vis) != b->texts && b->promoted > 0);
    for (u32 i = 0; i < b->bucket_count && !differs; i++)
        differs = (b32)shown[i] != b->buckets[i].promoted;
    ScratchRelease(t);
    return differs;
}

b32 Shown_Reads(Visible const *vis) {
    if (!vis)
        return b_true;
    f64 ui = vis->open > 0 ? vis->open / 150.0 : 1.0;
    return vis->scale * 2 >= READ_PX * ui;
}
