/*
 * What points to a chunk, asked of all there is: every chunk's words, and every word of the program's
 * memory that may be written and is no chunk's (its variables, its threads' stacks). A chunk none of
 * them holds the address of is one nothing was found to point to.
 *
 * That is not "leaked". A pointer is a guess here (a word that is an address in a chunk), so a number
 * that happens to be one holds a chunk that is lost; and what is only in a register, or kept as
 * something other than a plain address (an index, a tagged or packed pointer, an address past a
 * chunk's end), holds a chunk that reads as held by nothing. Whoever shows this says so.
 *
 * The program is not stopped for it: it is read as it runs, and what it frees or stores meanwhile is
 * seen or not. *all_read: every chunk and mapping was read whole; if not (a chunk gone as it was read,
 * a mapping too big to look through), a chunk nothing was found to point to may be held from what was
 * not read, and nothing should be said of any.
 */
#include "heap_look.h"
#include "heap_memory.h"

#define HELD_BATCH 512   /* small chunks read at once */
#define HELD_PIECE MB(1) /* of a big chunk or a mapping, read at once */
#define HELD_SMALL KB(4) /* a chunk up to this is read with others, a bigger one by itself in pieces */
#define HELD_MOST  GB(4) /* a mapping larger than this is not looked through: then not all is known */

/* what is being found out: of each chunk whether it is held, and of each two sites how often */
typedef struct {
    Look const *look;
    u64 lo, hi; /* the chunks' addresses */
    u8 *held;
    /* pairs of sites, open addressing: count 0, none */
    Arena *arena;
    SiteLink *pairs;
    u32 pair_count, pair_cap;
} Holders;

internal SiteLink *pair_slot(SiteLink *pairs, u32 cap, u32 from, u32 to) {
    u32 at = (u32)((((u64)from << 32 | to) * 0x9e3779b97f4a7c15ull) >> 32) & (cap - 1);
    while (pairs[at].count && (pairs[at].from != from || pairs[at].to != to))
        at = (at + 1) & (cap - 1);
    return &pairs[at];
}

internal void pair_count(Holders *h, u32 from, u32 to) {
    if ((h->pair_count + 1) * 2 > h->pair_cap) {
        u32 cap = Max(h->pair_cap * 2, 256u);
        SiteLink *more = PushArray(h->arena, SiteLink, cap);
        for (u32 i = 0; i < h->pair_cap; i++)
            if (h->pairs[i].count)
                *pair_slot(more, cap, h->pairs[i].from, h->pairs[i].to) = h->pairs[i];
        h->pairs = more;
        h->pair_cap = cap;
    }
    SiteLink *pair = pair_slot(h->pairs, h->pair_cap, from, to);
    if (!pair->count++) {
        pair->from = from;
        pair->to = to;
        h->pair_count++;
    }
}

/* the words of `bytes`: those that are an address in a chunk other than `self` (~0: none) mark it. refs: which of them may
 * be a pointer, that of the i-th there (0: all) */
internal void held_mark(Holders *h, u8 const *bytes, u32 got, u32 self, ChunkRefs const *refs, u32 i) {
    for (u32 off = 0; off + 8 <= got; off += 8) {
        u64 word = GetLE(bytes + off, 8);
        if (word < h->lo || word >= h->hi || !Refs_May(refs, i, off))
            continue;
        i64 to = Look_ChunkAt(h->look->chunks, h->look->count, word);
        if (to < 0 || (u32)to == self)
            continue;
        h->held[to] = 1;
        if (self != ~0u && h->look->site[self] != h->look->site[to])
            pair_count(h, h->look->site[self], h->look->site[to]);
    }
}

u8 *Look_Held(Arena *arena, Look const *look, Memory *memory, b32 *all_read, SiteLink **links, u32 *link_count) {
    u32 n = look->count;
    Chunk const *chunks = look->chunks;
    u8 *held = PushArray(arena, u8, n + 1);
    *all_read = b_true;
    *links = 0;
    *link_count = 0;
    if (!n)
        return held;
    u64 lo = chunks[0].addr, hi = chunks[n - 1].addr + Max(chunks[n - 1].size, 1ull);
    Holders h = { .look = look, .lo = lo, .hi = hi, .held = held, .arena = arena };
    Arena *batch = ArenaAlloc(GB(1));
    /* The chunks, each whole: a table of a million pointers holds its chunks at any of its words, and
     * read by its first kilobytes alone the rest of them would be told as held by nothing. Small ones
     * together, a big one by itself, a piece at a time */
    for (u32 done = 0; done < n;) {
        ArenaClear(batch);
        if (chunks[done].size > HELD_SMALL) {
            b32 none = b_false; /* (a long text: behind its beginning there is none) */
            for (u64 off = 0; off < chunks[done].size && !none; off += HELD_PIECE) {
                ArenaClear(batch);
                u64 at = chunks[done].addr + off;
                u32 len = (u32)Min((u64)HELD_PIECE, chunks[done].size - off), got = 0;
                u8 *dst = PushArrayNoZero(batch, u8, len + 8);
                b32 late = b_false;
                memory->read(memory, &at, &dst, &len, &got, &late, 1);
                ChunkRefs *refs = off ? 0 : Look_Refs(look, memory->live, batch, 0, done, &dst, &got, 1);
                none = refs && refs[0].none_after;
                held_mark(&h, dst, got, done, refs, 0);
                *all_read = *all_read && got == len;
            }
            done++;
            continue;
        }
        u32 count = 0;
        while (done + count < n && count < HELD_BATCH && chunks[done + count].size <= HELD_SMALL)
            count++;
        u64 *addr = PushArrayNoZero(batch, u64, count);
        u8 **dst = PushArrayNoZero(batch, u8 *, count);
        u32 *len = PushArrayNoZero(batch, u32, count), *got = PushArray(batch, u32, count);
        b32 *late = PushArray(batch, b32, count);
        for (u32 i = 0; i < count; i++) {
            addr[i] = chunks[done + i].addr;
            len[i] = (u32)chunks[done + i].size;
            dst[i] = PushArrayNoZero(batch, u8, len[i] + 8);
        }
        memory->read(memory, addr, dst, len, got, late, count);
        ChunkRefs *refs = Look_Refs(look, memory->live, batch, 0, done, dst, got, count);
        for (u32 i = 0; i < count; i++) {
            held_mark(&h, dst[i], got[i], done + i, refs, i);
            *all_read = *all_read && got[i] == len[i];
        }
        done += count;
    }
    /* what else may be written: the program's variables, its stacks, what it mapped for itself. Not a
     * mapping that holds chunks (those were read), nor one that cannot be written (code, constants: an
     * address of the heap is not in a file) */
    for (u32 m = 0; m < look->maps.count; m++) {
        Mapping const *mp = &look->maps.maps[m];
        /* (nor the tap's ring, which is in the program too: every address malloc gave out is in it) */
        if (!mp->writable || !mp->readable ||
            Str8FindSubstr(mp->path, Str8Lit("memfd:heappopotamus")) != STR8_NOT_FOUND)
            continue;
        if (mp->hi - mp->lo > HELD_MOST) {
            *all_read = b_false; /* (what it may hold is not known, so nothing can be told as held by nothing) */
            continue;
        }
        /* A mapping with chunks was read chunk by chunk; but a stack's chunks are its frames as far as
         * they are understood, and a pointer kept in a register is saved in a frame that is not (the
         * C library's, as the program waits): a stack is looked through whole */
        u32 first = SortedFrom(chunks, n, addr, mp->lo);
        if (first < n && chunks[first].addr < mp->hi) {
            Runtime const *rt = chunks[first].allocator ? Look_RuntimeOf(look, chunks[first].allocator) : 0;
            if (!rt || !rt->regions_first)
                continue;
        }
        for (u64 at = mp->lo; at < mp->hi; at += HELD_PIECE) {
            ArenaClear(batch);
            u32 len = (u32)Min((u64)HELD_PIECE, mp->hi - at), got = 0;
            u8 *dst = PushArrayNoZero(batch, u8, len + 8);
            b32 late = b_false;
            memory->read(memory, &at, &dst, &len, &got, &late, 1);
            held_mark(&h, dst, got, ~0u, 0, 0);
        }
    }
    ArenaRelease(batch);
    *links = PushArrayNoZero(arena, SiteLink, h.pair_count + 1);
    for (u32 i = 0; i < h.pair_cap; i++)
        if (h.pairs[i].count)
            (*links)[(*link_count)++] = h.pairs[i];
    return held;
}
