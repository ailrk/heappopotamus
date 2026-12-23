#include "base_sort.h"
#include "base_arena.h"

/* one item from src to dst: whole words when its size allows */
internal void item_copy(u8 *dst, u8 const *src, usize size) {
    if (size == 4) {
        MemCopy(dst, src, 4);
    } else if (size == 8) {
        MemCopy(dst, src, 8);
    } else {
        MemCopy(dst, src, size);
    }
}

/* runs this short are sorted by insertion: fewer steps than merging them */
#define SORT_RUN 16

internal void insertion_sort(u8 *items, usize count, usize size, SortCmp cmp, void *ctx, u8 *hold) {
    for (usize i = 1; i < count; i++) {
        u8 *item = items + i * size;
        if (cmp(item - size, item, ctx) <= 0) {
            continue; /* already in place: the usual case in a run nearly sorted */
        }
        item_copy(hold, item, size);
        usize j = i;
        while (j > 0 && cmp(items + (j - 1) * size, hold, ctx) > 0) {
            item_copy(items + j * size, items + (j - 1) * size, size);
            j--;
        }
        item_copy(items + j * size, hold, size);
    }
}

/* two sorted runs, a = [0, mid) and b = [mid, count) of src, merged into dst;
 * on a tie the item of a comes first, which keeps the sort stable */
internal void merge(u8 *dst, u8 const *src, usize mid, usize count, usize size, SortCmp cmp, void *ctx) {
    usize i = 0, j = mid, k = 0;
    while (i < mid && j < count) {
        if (cmp(src + j * size, src + i * size, ctx) < 0) {
            item_copy(dst + k++ * size, src + j++ * size, size);
        } else {
            item_copy(dst + k++ * size, src + i++ * size, size);
        }
    }
    if (i < mid) {
        MemCopy(dst + k * size, src + i * size, (mid - i) * size);
        k += mid - i;
    }
    if (j < count) {
        MemCopy(dst + k * size, src + j * size, (count - j) * size);
    }
}

void Sort(void *items, usize count, usize size, SortCmp cmp, void *ctx) {
    if (count < 2) {
        return;
    }
    ArenaTemp scratch = ScratchGet(0, 0);
    u8 *hold = (u8 *)ArenaPushAligned(scratch.arena, size, 16);
    u8 *a = (u8 *)items;

    /* first, short runs sorted where they are */
    for (usize at = 0; at < count; at += SORT_RUN) {
        usize n = Min(SORT_RUN, count - at);
        insertion_sort(a + at * size, n, size, cmp, ctx, hold);
    }
    if (count <= SORT_RUN) {
        ScratchRelease(scratch);
        return;
    }

    /* then runs merged two by two, back and forth between the items and a buffer as long */
    u8 *b = (u8 *)ArenaPushAligned(scratch.arena, count * size, 16);
    u8 *from = a, *to = b;
    for (usize width = SORT_RUN; width < count; width *= 2) {
        for (usize at = 0; at < count; at += 2 * width) {
            usize mid = Min(width, count - at);
            usize n = Min(2 * width, count - at);
            if (mid == n) {
                MemCopy(to + at * size, from + at * size, n * size); /* a run with nothing to merge */
            } else {
                merge(to + at * size, from + at * size, mid, n, size, cmp, ctx);
            }
        }
        u8 *swap = from;
        from = to;
        to = swap;
    }
    if (from != a) {
        MemCopy(a, from, count * size);
    }
    ScratchRelease(scratch);
}

Buckets Bucket(Arena *arena, u32 const *key, u32 const *value, u32 count, u32 keys) {
    Buckets b;
    b.first = PushArray(arena, u32, keys + 2);
    b.list = PushArray(arena, u32, count + 1);
    for (u32 i = 0; i < count; i++) {
        b.first[key[i] + 1]++;
    }
    for (u32 k = 0; k < keys; k++) {
        b.first[k + 1] += b.first[k];
    }
    u32 *fill = PushArray(arena, u32, keys + 1);
    MemCopy(fill, b.first, sizeof(u32) * keys);
    for (u32 i = 0; i < count; i++) {
        b.list[fill[key[i]]++] = value ? value[i] : i;
    }
    return b;
}
