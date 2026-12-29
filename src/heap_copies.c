#include "heap_copies.h"

enum {
    SUM_FILLED = 1, /* a byte that isn't 0 has come */
    SUM_NOT = 2,    /* not to be counted */
};

CopyCount Copies_Begin(Arena *arena, Chunk const *chunks, u32 count) {
    return (CopyCount){ .arena = arena,
                        .chunks = chunks,
                        .count = count,
                        .sum = PushArray(arena, u64, count + 1),
                        .had = PushArray(arena, u32, count + 1),
                        .seen = PushArray(arena, u8, count + 1) };
}

/* Both halves of the product of 128 bits. The lower one alone won't do: there a word's highest bit changes only the highest of
 * the sum, whatever the rest is, and the next word can take that back. (1, 2, 3, 4) and (1, -2, -3, -4) were the same so */
internal u64 mixed(u64 sum, u64 word) {
    unsigned __int128 all = (unsigned __int128)(sum ^ word ^ 0xa0761d6478bd642full) * 0xe7037ed1a0b428dbull;
    return (u64)all ^ (u64)(all >> 64);
}

void Copies_Add(CopyCount *c, u32 chunk, u8 const *bytes, u64 size) {
    u64 sum = c->sum[chunk], any = 0, at = 0;
    for (; at + 8 <= size; at += 8) {
        u64 word = GetLE(bytes + at, 8);
        any |= word;
        sum = mixed(sum, word);
    }
    if (at < size) {
        u64 word = GetLE(bytes + at, (u32)(size - at));
        any |= word;
        sum = mixed(sum, word);
    }
    c->sum[chunk] = sum;
    c->had[chunk] += (u32)((size + 7) / 8);
    if (any)
        c->seen[chunk] |= SUM_FILLED;
}

void Copies_Not(CopyCount *c, u32 chunk) {
    c->seen[chunk] |= SUM_NOT;
}

/* (By a sum of 64 bits and the size, not byte for byte: of a million contents that differ, two are taken for one in about one of
 * thirty million heaps) */
Copies *Copies_End(CopyCount *c) {
    typedef struct {
        u64 sum;
        u32 first; /* the chunk's number + 1; 0: none */
    } Slot;
    ArenaTemp t = ScratchGet(&c->arena, 1);
    u32 cap = 256;
    while (cap < c->count * 2ull)
        cap *= 2;
    Slot *slots = PushArray(t.arena, Slot, cap);
    u32 *like = PushArrayNoZero(t.arena, u32, c->count + 1);
    u32 told = 0;
    enum {
        NONE = 0xffffffffu,
        ZERO = 0xfffffffeu,
        NOT = 0xfffffffdu
    };
    for (u32 i = 0; i < c->count; i++) {
        u64 size = c->chunks[i].size;
        like[i] = NONE;
        if (c->seen[i] & SUM_NOT) {
            like[i] = NOT;
            told++;
            continue;
        }
        if (!size || c->had[i] != (u32)((size + 7) / 8))
            continue;
        if (!(c->seen[i] & SUM_FILLED)) {
            like[i] = ZERO;
            told++;
            continue;
        }
        u64 sum = mixed(c->sum[i], size);
        u32 at = (u32)(sum >> 20) & (cap - 1);
        while (slots[at].first && slots[at].sum != sum)
            at = (at + 1) & (cap - 1);
        if (!slots[at].first) {
            slots[at] = (Slot){ sum, i + 1 };
            continue;
        }
        like[i] = slots[at].first - 1;
        told++;
    }
    Arena *arena = ArenaAlloc(MB(1) + (usize)told * 17);
    Copies *made = PushStruct(arena, Copies);
    *made = (Copies){ .arena = arena,
                      .refs = 1,
                      .addr = PushArrayNoZero(arena, u64, told + 1),
                      .like = PushArrayNoZero(arena, u64, told + 1),
                      .is = PushArrayNoZero(arena, u8, told + 1) };
    for (u32 i = 0; i < c->count; i++) {
        if (c->chunks[i].born_ns != BORN_BEFORE)
            made->latest_born = Max(made->latest_born, c->chunks[i].born_ns);
        if (like[i] == NONE)
            continue;
        u32 k = made->count++;
        made->addr[k] = c->chunks[i].addr;
        made->like[k] = like[i] >= NOT ? 0 : c->chunks[like[i]].addr;
        made->is[k] = like[i] == NOT ? COPY_NOT : like[i] == ZERO ? COPY_ZERO : COPY_YES;
    }
    ScratchRelease(t);
    return made;
}

Copies *Copies_Keep(Copies *copies) {
    if (copies)
        copies->refs++;
    return copies;
}

void Copies_Release(Copies *copies) {
    if (copies && !--copies->refs)
        ArenaRelease(copies->arena);
}

u8 *Copies_Of(Arena *arena, Copies const *copies, Chunk const *chunks, u32 count, u64 **like) {
    u8 *is = PushArray(arena, u8, count + 1);
    if (like)
        *like = PushArray(arena, u64, count + 1);
    for (u32 i = 0, k = 0; copies && i < count && k < copies->count; i++) {
        while (k < copies->count && copies->addr[k] < chunks[i].addr)
            k++;
        if (k == copies->count || copies->addr[k] != chunks[i].addr ||
            (chunks[i].born_ns != BORN_BEFORE && chunks[i].born_ns > copies->latest_born))
            continue;
        is[i] = copies->is[k];
        if (like)
            (*like)[i] = copies->like[k];
    }
    return is;
}
