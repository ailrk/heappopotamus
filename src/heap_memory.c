/*
 * The makers of a Memory (heap_memory.h): the program running, and what was read of it kept for a pause.
 */
#include "heap_memory.h"

/* ---- the program as it is ---- */

typedef struct {
    Memory memory;
    Arena *arena;
} Live;

internal void live_read(Memory *mem, u64 const *addr, u8 *const *dst, u32 const *len, u32 *got, b32 *late, u32 count) {
    Proc_ReadMany(mem->live, addr, (u8 **)dst, len, got, count);
    for (u32 i = 0; i < count; i++)
        late[i] = b_false;
}

internal void live_release(Memory *mem) {
    ArenaRelease(((Live *)mem)->arena);
}

Memory *Memory_Live(Proc *p) {
    Arena *arena = ArenaAlloc(MB(1));
    Live *l = PushStruct(arena, Live);
    l->arena = arena;
    l->memory = (Memory){ live_read, live_release, p };
    return &l->memory;
}

/* of the pages from an address on: is it to be read? *to: as far as that holds */
internal b32 there(Pages *pages, b32 own, u64 at, u64 end, u64 *to, b32 *swapped) {
    PageIs const is = Proc_PageIs(pages, at);
    *to = Min(at - at % pages->size + pages->size, end);
    while (*to < end && Proc_PageIs(pages, *to) == is)
        *to = Min(*to + pages->size, end);
    *swapped = is == Page_Swapped;
    return is == Page_Unknown || is == Page_There || is == Page_Filed || (is == Page_Never && !own);
}

void Memory_ReadThere(Memory *mem, Pages *pages, b32 own, u64 const *addr, u8 *const *dst, u32 const *len, u32 *got,
                      b32 *late, u32 count, u64 *swapped) {
    if (pages->fd < 0) {
        mem->read(mem, addr, dst, len, got, late, count);
        return;
    }
    /* those that are there whole, as almost all are, together */
    ArenaTemp t = ScratchGet(0, 0);
    u64 *src = PushArrayNoZero(t.arena, u64, count);
    u8 **to = PushArrayNoZero(t.arena, u8 *, count);
    u32 *want = PushArrayNoZero(t.arena, u32, count), *had = PushArray(t.arena, u32, count),
        *whose = PushArrayNoZero(t.arena, u32, count), n = 0;
    b32 *after = PushArray(t.arena, b32, count);
    for (u32 i = 0; i < count; i++) {
        u64 end = addr[i] + len[i], upto = end;
        b32 swap = b_false, is = !len[i] || there(pages, own, addr[i], end, &upto, &swap);
        if (is && upto == end) {
            src[n] = addr[i], to[n] = dst[i], want[n] = len[i], whose[n++] = i;
            continue;
        }
        got[i] = 0;
        late[i] = b_false;
        for (u64 at = addr[i]; at < end; at = upto) {
            is = there(pages, own, at, end, &upto, &swap);
            u32 piece = (u32)(upto - at), have = piece;
            u8 *into = dst[i] + (at - addr[i]);
            b32 since = b_false;
            if (is) {
                have = 0;
                mem->read(mem, &at, &into, &piece, &have, &since, 1);
            } else {
                MemZero(into, piece);
                *swapped += swap ? piece : 0;
            }
            got[i] += have;
            late[i] = late[i] || since;
            if (have < piece)
                break;
        }
    }
    mem->read(mem, src, to, want, had, after, n);
    for (u32 k = 0; k < n; k++)
        got[whose[k]] = had[k], late[whose[k]] = after[k];
    ScratchRelease(t);
}

/* ---- kept for a pause ---- */

typedef struct {
    Memory memory;
    Arena *arena;
    Memory *under;
    /* what was read, by address (sorted) */
    u64 *addr;
    u8 **bytes;
    u32 *got, count;
    u8 *late; /* each: read during the pause, not before it */
} Kept;

/* the first kept place at or after addr */
internal u32 kept_at(Kept *k, u64 addr) {
    u32 lo = SortedFromKeys(k->addr, k->count, addr);
    return lo;
}

/* `count` more places (by address, none of them kept yet), each marked `late`: merged in */
internal void kept_add(Kept *k, u64 const *addr, u8 *const *bytes, u32 const *got, u32 count, b32 late) {
    Arena *a = k->arena;
    u32 n = k->count, total = n + count;
    u64 *addrs = PushArrayNoZero(a, u64, total + 1);
    u8 **bs = PushArrayNoZero(a, u8 *, total + 1);
    u32 *gots = PushArrayNoZero(a, u32, total + 1);
    u8 *lates = PushArrayNoZero(a, u8, total + 1);
    for (u32 i = 0, j = 0, at = 0; at < total; at++) {
        if (j < count && (i >= n || addr[j] < k->addr[i])) {
            addrs[at] = addr[j];
            gots[at] = got[j];
            bs[at] = PushArrayNoZero(a, u8, got[j] + 8);
            MemCopy(bs[at], bytes[j], got[j]);
            lates[at] = (u8)late;
            j++;
        } else {
            addrs[at] = k->addr[i];
            bs[at] = k->bytes[i];
            gots[at] = k->got[i];
            lates[at] = k->late[i];
            i++;
        }
    }
    k->addr = addrs;
    k->bytes = bs;
    k->got = gots;
    k->late = lates;
    k->count = total;
}

internal int place_order_cmp(void const *a, void const *b, void *ctx) {
    u64 const *addr = (u64 const *)ctx;
    u64 x = addr[*(u32 const *)a], y = addr[*(u32 const *)b];
    return x < y ? -1 : x > y;
}

/* the bytes as they were at the pause where they were read then; the rest now, all at once, and kept so
 * they stay these until it ends */
internal void kept_read(Memory *mem, u64 const *addr, u8 *const *dst, u32 const *len, u32 *got, b32 *late, u32 count) {
    Kept *k = (Kept *)mem;
    ArenaTemp t = ScratchGet(0, 0);
    u32 *miss = PushArrayNoZero(t.arena, u32, count + 1), misses = 0;
    for (u32 i = 0; i < count; i++) {
        u32 at = kept_at(k, addr[i]);
        if (at < k->count && k->addr[at] == addr[i]) {
            got[i] = Min(len[i], k->got[at]);
            MemCopy(dst[i], k->bytes[at], got[i]);
            late[i] = k->late[at];
        } else {
            late[i] = b_true;
            miss[misses++] = i;
        }
    }
    if (misses) {
        u64 *maddr = PushArrayNoZero(t.arena, u64, misses);
        u8 **mdst = PushArrayNoZero(t.arena, u8 *, misses);
        u32 *mlen = PushArrayNoZero(t.arena, u32, misses), *mgot = PushArrayNoZero(t.arena, u32, misses);
        b32 *mlate = PushArrayNoZero(t.arena, b32, misses);
        for (u32 j = 0; j < misses; j++) {
            maddr[j] = addr[miss[j]];
            mdst[j] = dst[miss[j]];
            mlen[j] = len[miss[j]];
        }
        k->under->read(k->under, maddr, mdst, mlen, mgot, mlate, misses);
        for (u32 j = 0; j < misses; j++)
            got[miss[j]] = mgot[j];
        /* asked for by address or not: kept by address */
        u32 *order = PushArrayNoZero(t.arena, u32, misses);
        for (u32 j = 0; j < misses; j++)
            order[j] = j;
        Sort(order, misses, sizeof(u32), place_order_cmp, maddr);
        u64 *saddr = PushArrayNoZero(t.arena, u64, misses);
        u8 **sdst = PushArrayNoZero(t.arena, u8 *, misses);
        u32 *sgot = PushArrayNoZero(t.arena, u32, misses);
        for (u32 j = 0; j < misses; j++) {
            saddr[j] = maddr[order[j]];
            sdst[j] = mdst[order[j]];
            sgot[j] = mgot[order[j]];
        }
        kept_add(k, saddr, sdst, sgot, misses, b_true);
    }
    ScratchRelease(t);
}

internal void kept_release(Memory *mem) {
    ArenaRelease(((Kept *)mem)->arena);
}

Memory *Memory_Kept(Memory *under, u64 const *addr, u8 *const *bytes, u32 const *got, u32 count) {
    Arena *arena = ArenaAlloc(GB(16));
    Kept *k = PushStruct(arena, Kept);
    k->arena = arena;
    k->under = under;
    k->memory = (Memory){ kept_read, kept_release, under->live };
    ArenaTemp t = ScratchGet(0, 0);
    u32 *order = PushArrayNoZero(t.arena, u32, count + 1);
    for (u32 i = 0; i < count; i++)
        order[i] = i;
    Sort(order, count, sizeof(u32), place_order_cmp, (void *)addr);
    u64 *saddr = PushArrayNoZero(t.arena, u64, count + 1);
    u8 **sbytes = PushArrayNoZero(t.arena, u8 *, count + 1);
    u32 *sgot = PushArrayNoZero(t.arena, u32, count + 1);
    for (u32 i = 0; i < count; i++) {
        saddr[i] = addr[order[i]];
        sbytes[i] = bytes[order[i]];
        sgot[i] = got[order[i]];
    }
    kept_add(k, saddr, sbytes, sgot, count, b_false);
    ScratchRelease(t);
    return &k->memory;
}

void Memory_Release(Memory *mem) {
    if (mem)
        mem->release(mem);
}
