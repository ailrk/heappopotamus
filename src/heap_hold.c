/*
 * What a page shows is of one moment. The program runs on while a page is made of it, in one reading after the other: a pointer,
 * then what it leads to. If another object's values come in between, one line shows those of two.
 *
 * So a page is made in rounds. The first is made of the program as it runs, and what it read is remembered; read once more, all in
 * one go, and the same, it was so in between, all of it at once. Else the next round is made of one reading: what was followed,
 * the page's own bytes, and what was followed again. What was the same before and after the own bytes was so with them.
 *
 * Whoever reads a place twice in a round does it on purpose, until it holds still (a runtime's list that is written over): the
 * second time it is read from the program, and if it isn't the same, the round is none.
 *
 * It is the thread's that began it: others read as ever.
 */
#include "heap.h"

#define HOLD_AT_ONCE KB(256) /* a reading of more is of a whole heap: whoever does that has a moment of their own */
#define HOLD_MOST    MB(4)   /* and so much in a round: past it nothing is held */
#define HOLD_PLACES  (1u << 14)
#define HOLD_OWN     512

typedef struct {
    u64 addr;
    u8 *bytes, *after; /* as this round has it; as it was after the own bytes */
    u32 len, got, got_after;
    b32 own, asked; /* own: it is what the page is of. asked: in this round */
} HeldPlace;

typedef struct {
    Proc *p;
    Arena *arena;
    HeldPlace *places;
    u32 *at; /* by address and length: its place + 1 */
    u32 count;
    u32 owns[HOLD_OWN], own_count; /* which of them are the page's own */
    u32 own_goes;                  /* in so many readings of the program */
    u64 bytes;
    b32 read, own; /* it is made from one reading; the reading going on is of the page's own */
    b32 beyond;    /* it asked for what was not in that */
    b32 torn;      /* what was asked for twice was not the same */
    b32 full;
    u32 aside; /* so many times it was said, one in the other */
} Hold;

global __thread Hold *t_hold;

internal u32 *place_slot(Hold *h, u64 addr, u32 len) {
    u32 mask = HOLD_PLACES * 2 - 1, i = (u32)(((addr ^ (u64)len << 48) * 0x9e3779b97f4a7c15ull) >> 40) & mask;
    while (h->at[i] && (h->places[h->at[i] - 1].addr != addr || h->places[h->at[i] - 1].len != len))
        i = (i + 1) & mask;
    return &h->at[i];
}

internal void places_make(Hold *h) {
    h->places = PushArrayNoZero(h->arena, HeldPlace, HOLD_PLACES);
    h->at = PushArray(h->arena, u32, HOLD_PLACES * 2);
    h->count = h->own_count = h->own_goes = 0;
    h->bytes = 0;
}

internal HeldPlace *place_add(Hold *h, u64 addr, u32 len) {
    if (h->count == HOLD_PLACES || h->bytes + len > HOLD_MOST) {
        h->full = b_true;
        return 0;
    }
    HeldPlace *it = &h->places[h->count++];
    *it = (HeldPlace){ .addr = addr, .len = len };
    it->bytes = PushArrayNoZero(h->arena, u8, len + 1);
    it->after = PushArrayNoZero(h->arena, u8, len + 1);
    h->bytes += len;
    *place_slot(h, addr, len) = h->count;
    return it;
}

internal void place_own(Hold *h, u32 at) {
    if (!h->places[at].own && h->own_count < HOLD_OWN)
        h->owns[h->own_count++] = at;
    h->places[at].own = b_true;
}

/* The page's own bytes, or a part of them: taken from what was read of them, however often they are asked for, as they are of one
 * moment. 0: they aren't, or nobody asked for them yet */
internal u8 const *own_part(Hold const *h, u64 addr, u32 len) {
    for (u32 i = 0; i < h->own_count; i++) {
        HeldPlace const *it = &h->places[h->owns[i]];
        if (addr >= it->addr && addr - it->addr < it->got && len <= it->got - (addr - it->addr))
            return it->bytes + (addr - it->addr);
    }
    return 0;
}

void Proc_HoldBegin(Proc *p) {
    Arena *arena = ArenaAlloc(MB(256));
    Hold *h = PushStruct(arena, Hold);
    h->p = p;
    h->arena = arena;
    places_make(h);
    t_hold = h;
}

void Proc_HoldEnd(void) {
    Hold *h = t_hold;
    t_hold = 0;
    if (h)
        ArenaRelease(h->arena);
}

void Proc_ReadMany(Proc *p, u64 const *src, u8 **dst, u32 const *len, u32 *got, u32 n) {
    Hold *h = t_hold;
    u64 all = 0;
    for (u32 i = 0; h && i < n; i++)
        all += len[i];
    if (!h || h->p != p || h->full || h->aside || all > HOLD_AT_ONCE) {
        Proc_ReadNow(p, src, dst, len, got, n);
        return;
    }
    ArenaTemp t = ScratchGet(0, 0);
    u64 *from = PushArrayNoZero(t.arena, u64, n + 1);
    u8 **to = PushArrayNoZero(t.arena, u8 *, n + 1);
    u32 *want = PushArrayNoZero(t.arena, u32, n + 1), *had = PushArray(t.arena, u32, n + 1),
        *whose = PushArrayNoZero(t.arena, u32, n + 1), misses = 0;
    for (u32 i = 0; i < n; i++) {
        u32 at = *place_slot(h, src[i], len[i]);
        HeldPlace *it = at ? &h->places[at - 1] : 0;
        u8 const *part = it && !it->asked ? 0 : own_part(h, src[i], len[i]);
        if (part) {
            got[i] = len[i];
            MemCopy(dst[i], part, len[i]);
        } else if (it && !it->asked) {
            it->asked = b_true;
            if (h->own)
                place_own(h, at - 1);
            got[i] = it->got;
            MemCopy(dst[i], it->bytes, it->got);
        } else {
            from[misses] = src[i], to[misses] = dst[i], want[misses] = len[i], whose[misses++] = i;
        }
    }
    Proc_ReadNow(p, from, to, want, had, misses);
    h->own_goes += h->own && misses;
    for (u32 k = 0; k < misses; k++) {
        u32 i = whose[k], at = h->full ? 0 : *place_slot(h, src[i], len[i]);
        got[i] = had[k];
        if (at) {
            HeldPlace const *it = &h->places[at - 1];
            h->torn |= it->got != had[k] || !MemMatch(it->bytes, dst[i], had[k]);
            continue;
        }
        HeldPlace *it = h->full ? 0 : place_add(h, src[i], len[i]);
        if (!it)
            continue;
        it->got = had[k];
        it->asked = b_true;
        if (h->own)
            place_own(h, h->count - 1);
        MemCopy(it->bytes, dst[i], had[k]);
        h->beyond |= h->read;
    }
    ScratchRelease(t);
}

void Proc_HoldAside(b32 aside) {
    if (t_hold)
        t_hold->aside += aside ? 1 : -1u;
}

b32 Proc_HoldAgain(void) {
    return t_hold && t_hold->read;
}

void Proc_ReadOwn(Proc *p, u64 const *src, u8 **dst, u32 const *len, u32 *got, u32 n) {
    if (t_hold)
        t_hold->own = b_true;
    Proc_ReadMany(p, src, dst, len, got, n);
    if (t_hold)
        t_hold->own = b_false;
}

/* `after` of each that was asked for, and whether it is as `bytes` */
internal b32 same_after(HeldPlace const *it) {
    return it->got == it->got_after && MemMatch(it->bytes, it->after, it->got);
}

HoldIs Proc_HoldRound(void) {
    Hold *h = t_hold;
    if (!h || h->full)
        return Hold_Not;
    b32 same = !h->torn, alone = b_true;
    for (u32 i = 0; i < h->count && alone; i++)
        alone = !h->places[i].asked || h->places[i].own;
    /* nothing beside its own bytes, and those were read in one go: not a part of them first, and then the whole object */
    if (alone && same && (h->read ? !h->beyond : h->own_goes < 2))
        return Hold_Still;
    if (h->read && !h->beyond) {
        for (u32 i = 0; i < h->count && same; i++)
            same = !h->places[i].asked || h->places[i].own || same_after(&h->places[i]);
        return same ? Hold_Still : Hold_Moved;
    }
    /* made of the program as it ran, or a part of it: the same now? */
    ArenaTemp t = ScratchGet(0, 0);
    u64 *from = PushArrayNoZero(t.arena, u64, h->count + 1);
    u8 **to = PushArrayNoZero(t.arena, u8 *, h->count + 1);
    u32 *want = PushArrayNoZero(t.arena, u32, h->count + 1), *had = PushArray(t.arena, u32, h->count + 1),
        *whose = PushArrayNoZero(t.arena, u32, h->count + 1), n = 0;
    for (u32 i = 0; i < h->count; i++)
        if (h->places[i].asked)
            from[n] = h->places[i].addr, to[n] = h->places[i].after, want[n] = h->places[i].len, whose[n++] = i;
    if (same)
        Proc_ReadNow(h->p, from, to, want, had, n);
    for (u32 k = 0; k < n && same; k++) {
        HeldPlace *it = &h->places[whose[k]];
        it->got_after = had[k];
        same = same_after(it);
    }
    ScratchRelease(t);
    return same ? Hold_Still : h->beyond ? Hold_Beyond : Hold_Moved;
}

void Proc_HoldNext(void) {
    Hold *h = t_hold;
    if (!h || h->full)
        return;
    HeldPlace *was = h->places;
    u32 count = h->count, n = 0;
    places_make(h);
    for (u32 i = 0; i < count; i++)
        if (was[i].asked && place_add(h, was[i].addr, was[i].len) && was[i].own)
            place_own(h, h->count - 1);
    ArenaTemp t = ScratchGet(0, 0);
    u64 *from = PushArrayNoZero(t.arena, u64, h->count * 2 + 1);
    u8 **to = PushArrayNoZero(t.arena, u8 *, h->count * 2 + 1);
    u32 *want = PushArrayNoZero(t.arena, u32, h->count * 2 + 1), *had = PushArray(t.arena, u32, h->count * 2 + 1),
        **its = PushArrayNoZero(t.arena, u32 *, h->count * 2 + 1);
    for (u32 step = 0; step < 3; step++)
        for (u32 i = 0; i < h->count; i++) {
            HeldPlace *it = &h->places[i];
            if (it->own != (step == 1))
                continue;
            from[n] = it->addr;
            want[n] = it->len;
            to[n] = step == 2 ? it->after : it->bytes;
            its[n++] = step == 2 ? &it->got_after : &it->got;
        }
    Proc_ReadNow(h->p, from, to, want, had, n);
    for (u32 k = 0; k < n; k++)
        *its[k] = had[k];
    ScratchRelease(t);
    h->read = b_true;
    h->beyond = h->torn = b_false;
}
