/*
 * The chunks a program already had when heappopotamus came to it: events
 * tell only what happens from then on, so the heap is read as glibc's
 * malloc left it (glibc 2.32 and later, 64 bits).
 *
 * malloc writes a header of two words before each chunk: the size of the
 * one before (when that one is free) and its own size, whose low bits are
 * flags. Chunks follow each other without gaps, from the start of a heap
 * to its top chunk (the free rest), so a heap can be walked header to
 * header. A chunk is in use when the next one's PREV_INUSE bit says so,
 * except those malloc keeps aside to give out again soon, which still look
 * in use: the tcache (a list per size and thread, its heads in a chunk of
 * 0x290 at the start of each heap) and the fastbins (lists in the arena,
 * malloc_state). Both lists are "safe-linked": each link is stored xored
 * with its own address shifted right by 12.
 *
 *   the main heap         [heap], from its first chunk to its top
 *   a thread's heap       at a multiple of 64 MB, in an anonymous mapping:
 *                         heap_info (ar_ptr, prev, size, ...), the arena
 *                         itself in the first one, then chunks up to
 *                         heap_info.size; when full, another beside it
 *   a big chunk           a mapping of its own, its header saying IS_MMAPPED
 *
 * Where the first chunk of a thread's heap is depends on the size of
 * glibc's structures, so it is found: the start from which the walk ends
 * exactly at the heap's end. The main arena is not exported by libc (and
 * its symbol table is stripped), so it is found by its top: the word in
 * libc's data that holds the address of the main heap's top chunk.
 *
 * A heap may be bigger than the memory that is left, and the program
 * stands still meanwhile: so it is gone through a piece at a time, and of
 * a chunk its header and its first two words are read. Where it is too
 * much all the same, the rest is left out, and that is said.
 */

#include "arch.h"
#include "heap.h"
#include "heap_rt.h"

#define PREV_INUSE 1ull
#define IS_MMAPPED 2ull
#define SIZE_BITS  7ull
/* malloc maps a block of its own from here on, unless it is told another threshold (M_MMAP_THRESHOLD) */
#define MMAPPED_LEAST  KB(128)
#define TCACHE_CHUNK   0x290 /* tcache_perthread_struct: 64 counts of 2 bytes, 64 heads, and the header */
#define TCACHE_BINS    64
#define ARENA_FAST     16 /* offsetof(struct malloc_state, fastbinsY) */
#define ARENA_TOP      96 /* offsetof(struct malloc_state, top) */
#define ARENA_TOP_BARE 8  /* the same in glibc 2.44, which has no fastbins */
#define NFASTBINS      10
/* The program stands still while its heaps are gone through, and as long again while what was found is noted: the newest heap of each
 * thread is read always, the main heap and the older ones, one after the other, until so much time is over. 0.7 s are some 10
 * million chunks; less, if they come back from swap. (Asked where a piece of a heap is
 * read. Pages that were never touched cost next to nothing, and those that are looked at for big chunks HEADS_READ bounds) */
#ifndef HEAPS_MS /* (tests/run.sh builds it with less) */
#define HEAPS_MS 700
#endif
#define OLDER_MOST 1024 /* and so many older ones */
/* What a chunk takes of our memory by the time it is on a window's map (300 to 450, of a million). All of them together get half of what the machine has left */
#ifndef CHUNK_COST
#define CHUNK_COST 400
#endif
#ifndef CHUNKS_MOST
#define CHUNKS_MOST (1u << 27)
#endif
/* of mappings over HEADS_ALL so many pages, of all together, are looked at for big chunks (a quarter of a second, in which the
 * program stands still), and what lies at a mapping's beginning, one behind the other */
#define HEADS_ALL  GB(1)
#define HEADS_READ GB(4)

/* a copy of some of its memory */
typedef struct {
    u64 lo, len;
    u8 *bytes;
} Region;

typedef struct {
    u64 addr; /* the chunk: its header */
    u64 csize : 62, inuse : 1, mmapped : 1;
    u64 first; /* the first word in it: the link, if malloc keeps it aside */
} Raw;

enum {
    PIECE_LEAST = KB(4),
    PIECE_MOST = MB(1),
};

typedef struct {
    Proc *p;
    Mappings maps;
    Arena *raw_arena; /* the chunks found, and nothing else: it grows in place */
    Raw *raw;
    u32 raw_count, raw_cap, raw_most;
    Arena *aside_arena; /* those that may be in a tcache, in the same way */
    HeapAside *aside;
    u32 aside_count, aside_cap;
    Pages pages; /* of a program attached to: what is in swap is brought back only for the headers in it */
    u64 back;    /* so many bytes were */
    /* The heap that is gone through, and the piece of it that is here: a heap may be bigger than our memory. The next piece is
     * twice as big if it lies right behind this one, and small if a big chunk was passed over */
    u64 heap_lo, heap_hi, lo, hi;
    u8 *piece;
    u8 *away; /* by page: it is in swap, and not read so far */
    u64 begun;
    b32 late; /* HEAPS_MS are over */
    u64 cut;  /* where the last walk had to stop: it was too much. 0: it didn't */
} Walk;

internal Region read_region(Proc *p, u64 lo, u64 len, Arena *arena) {
    Region r = { lo, len, PushArray(arena, u8, len) };
    u32 pieces = (u32)((len + MB(1) - 1) / MB(1));
    ArenaTemp t = ScratchGet(&arena, 1);
    u64 *src = PushArrayNoZero(t.arena, u64, pieces);
    u8 **dst = PushArrayNoZero(t.arena, u8 *, pieces);
    u32 *lens = PushArrayNoZero(t.arena, u32, pieces);
    u32 *got = PushArray(t.arena, u32, pieces);
    for (u32 i = 0; i < pieces; i++) {
        src[i] = lo + (u64)i * MB(1);
        dst[i] = r.bytes + (u64)i * MB(1);
        lens[i] = (u32)Min(MB(1), len - (u64)i * MB(1));
    }
    Proc_ReadMany(p, src, dst, lens, got, pieces);
    ScratchRelease(t);
    return r;
}

/* from here on words are read of this heap */
internal void heap_begin(Walk *w, u64 lo, u64 hi) {
    w->heap_lo = lo;
    w->heap_hi = hi;
    w->lo = w->hi = 0;
}

internal void piece_read(Walk *w, u64 lo, u64 hi) {
    u8 *dst = w->piece + (lo - w->lo);
    u32 want = (u32)(hi - lo), got = 0;
    Proc_ReadMany(w->p, &lo, &dst, &want, &got, 1);
    MemZero(dst + got, want - got);
    w->late = w->late || OS_NowMs() - w->begun >= HEAPS_MS;
}

/* The piece with addr in it. Of a program attached to only the pages that are there: what was never touched is zeros, and what is
 * in swap waits until a word of it is wanted */
internal void piece_take(Walk *w, u64 addr) {
    u64 page = Arch_PageSize(), least = Max((u64)PIECE_LEAST, page), size = w->hi - w->lo;
    u64 lo = Max(addr & ~(page - 1), w->heap_lo);
    size = size && lo == w->hi ? Min(size * 2, (u64)PIECE_MOST) : least;
    w->lo = lo;
    w->hi = Min(AlignUpPow2(lo + 1, page) - page + size, w->heap_hi);
    if (w->pages.fd < 0) {
        MemZero(w->away, PIECE_MOST / PIECE_LEAST);
        piece_read(w, w->lo, w->hi);
        return;
    }
    for (u64 at = w->lo, to; at < w->hi; at = to) {
        PageIs is = Proc_PageIs(&w->pages, at);
        for (to = AlignUpPow2(at + 1, page); to < w->hi && Proc_PageIs(&w->pages, to) == is;)
            to += page;
        to = Min(to, w->hi);
        MemSet(w->away + (at - lo) / page, is == Page_Swapped, (to - at + page - 1) / page);
        if (is == Page_Never || is == Page_Guard || is == Page_Swapped)
            MemZero(w->piece + (at - lo), to - at);
        else
            piece_read(w, at, to);
    }
}

/* the word at addr, in the heap that is gone through; 0 if it isn't in it */
internal u64 word_at(Walk *w, u64 addr) {
    if (addr < w->heap_lo || addr + 8 > w->heap_hi)
        return 0;
    if (addr < w->lo || addr + 8 > w->hi)
        piece_take(w, addr);
    u64 size = Arch_PageSize(), k = (addr - w->lo) / size;
    if (w->away[k]) { /* (a word lies in one page: headers stand at multiples of 16) */
        u64 lo = w->lo + k * size, hi = Min(lo + size, w->hi);
        w->away[k] = 0;
        piece_read(w, lo, hi);
        w->back += hi - lo;
    }
    return GetLE(w->piece + (addr - w->lo), 8);
}

internal void raw_push(Walk *w, Raw r) {
    enum {
        MORE = 1 << 14
    };
    if (w->raw_count == w->raw_cap) {
        PushArrayNoZero(w->raw_arena, Raw, MORE);
        w->raw = (Raw *)(void *)w->raw_arena->base;
        w->raw_cap += MORE;
    }
    w->raw[w->raw_count++] = r;
}

internal void aside_push(Walk *w, HeapAside is) {
    enum {
        MORE = 1 << 12
    };
    if (w->aside_count == w->aside_cap) {
        PushArrayNoZero(w->aside_arena, HeapAside, MORE);
        w->aside = (HeapAside *)(void *)w->aside_arena->base;
        w->aside_cap += MORE;
    }
    w->aside[w->aside_count++] = is;
}

/* the last chunk that was found is none */
internal u64 raw_pop(Walk *w) {
    u64 addr = w->raw[--w->raw_count].addr;
    if (w->aside_count && w->aside[w->aside_count - 1].at == addr + 16)
        w->aside_count--;
    return addr;
}

/* Is it the top of a main heap that ends here, though it says that it goes on, to the end of a page that is there no more? So it is
 * while free gives the heap's end back: the kernel has it, and malloc hasn't written yet that its top is shorter. (The top's one flag
 * is that what is before it lives) */
internal b32 is_top_cut(u64 word, u64 at, u64 end) {
    u64 size = word & ~SIZE_BITS;
    return (word & SIZE_BITS) == PREV_INUSE && size >= 32 && size < GB(1) && at + size > end && !((at + size) & 4095);
}

/* Header to header from `start`. `exact`: the top chunk must end at `end`
 * exactly (a thread's heap); else the walk may also end on a header of
 * zeros (the main heap, whose mapping runs past its top), or where it is
 * too much: that is w->cut then. Returns how many chunks, 0 if the walk
 * went wrong (then none of them stays), and in *top the top chunk. */
internal u32 walk_heap(Walk *w, u64 start, u64 end, b32 exact, u64 *top) {
    u64 c = start;
    u32 n = 0, first = w->raw_count, first_aside = w->aside_count;
    u64 last = 0;
    w->cut = 0;
    /* A thread's heap that was full ends in two headers of no chunk: 16, and then 0, in the last 32 bytes; what was
     * left of its top is free. If that was next to nothing, it is a chunk of 32 with the first of them in it */
    b32 ok, full = exact && Rt_ReadWord(w->p, end - 8, &ok) == PREV_INUSE && ok;
    while (c + 16 <= end) {
        if (!exact && (w->late || w->raw_count >= w->raw_most)) {
            w->cut = c;
            return n;
        }
        u64 word = word_at(w, c + 8), size = word & ~SIZE_BITS;
        if (size == 0 && !exact && n > 0)
            break;
        if (full && n > 0 && size == 16 && c + 32 == end)
            return n;
        if (full && n > 0 && c + 16 == end && last == 32) {
            raw_pop(w);
            return n;
        }
        if (!exact && n > 1 && size > end - c && is_top_cut(word, c, end)) {
            *top = c;
            return n + 1;
        }
        if (size < 32 || (size & 15) || size > end - c)
            goto wrong;
        if (c + size + 16 > end) {
            /* the top: free, the rest of the heap */
            if (exact && c + size != end)
                goto wrong;
            *top = c;
            return n + 1;
        }
        /* (its first words before the next header, which may be in another piece) */
        HeapAside is = { c + 16, word_at(w, c + 16), word_at(w, c + 24) };
        b32 inuse = (word_at(w, c + size + 8) & PREV_INUSE) != 0;
        raw_push(w, (Raw){ c, size, inuse, 0, is.first });
        if (inuse && Heap_MayBeAside(w->maps, &is))
            aside_push(w, is);
        n++;
        last = size;
        c += size;
    }
    if (exact)
        goto wrong;
    /* ended on zeros: the last one pushed was the top */
    if (w->raw_count > first)
        *top = raw_pop(w);
    return n;
wrong:
    w->raw_count = first;
    w->aside_count = first_aside;
    return 0;
}

/* the chunk whose header is at addr, among those walked; 0 if none */
internal Raw *raw_find(Walk *w, u64 addr) {
    u32 lo = SortedFrom(w->raw, w->raw_count, addr, addr);
    return lo < w->raw_count && w->raw[lo].addr == addr ? &w->raw[lo] : 0;
}

/* a safe-linked pointer, stored at `at`, as it was meant */
internal u64 reveal(u64 stored, u64 at) {
    return stored ^ (at >> 12);
}

/* The chunk with this header is free: out of the live ones, if it was (*n: one more). What its first word leads to, unlinked; 0: no
 * further. One that the walk didn't come to is asked for its word: behind it are others */
internal u64 take_out(Walk *w, u64 chunk, u32 *n) {
    Raw *r = raw_find(w, chunk);
    b32 ok = b_true;
    u64 link = r ? r->first : Rt_ReadWord(w->p, chunk + 16, &ok);
    if (r && r->inuse) {
        r->inuse = 0;
        *n += 1;
    }
    return ok ? reveal(link, chunk + 16) : 0;
}

/* the tcache whose heads are in the chunk at `c`: its counts and lists */
internal u32 take_out_tcache(Walk *w, u64 c) {
    u8 heads[TCACHE_CHUNK - 16];
    u8 *dst = heads;
    u32 n = 0, want = sizeof(heads), got = 0;
    c += 16;
    Proc_ReadMany(w->p, &c, &dst, &want, &got, 1);
    for (u32 b = 0; b < TCACHE_BINS && got == want; b++) {
        u32 count = (u32)GetLE(heads + b * 2, 2);
        u64 entry = GetLE(heads + 128 + b * 8, 8); /* a user pointer, as its links are: the chunk is 16 before */
        for (u32 k = 0; k < count && k < 1024 && entry && !(entry & 15); k++)
            entry = take_out(w, entry - 16, &n);
    }
    return n;
}

/* the fastbins of the arena at `arena`: lists of headers */
internal u32 take_out_fastbins(Walk *w, u64 arena) {
    u8 heads[NFASTBINS * 8];
    u8 *dst = heads;
    u32 n = 0, want = sizeof(heads), got = 0;
    arena += ARENA_FAST;
    Proc_ReadMany(w->p, &arena, &dst, &want, &got, 1);
    for (u32 i = 0; i < NFASTBINS && got == want; i++) {
        u64 chunk = GetLE(heads + i * 8, 8);
        for (u32 steps = 0; chunk && !(chunk & 15) && steps < 1u << 20; steps++)
            chunk = take_out(w, chunk, &n);
    }
    return n;
}

internal b32 is_libc(String8 path) {
    return Str8HasPrefix(Str8PathBase(path), Str8Lit("libc.so")) || Str8HasPrefix(Str8PathBase(path), Str8Lit("libc-"));
}

/* is glibc mapped? (musl's file may be named libc.so, too) */
internal b32 has_glibc(Mappings maps) {
    for (u32 i = 0; i < maps.count; i++) {
        String8 file = Str8PathBase(maps.maps[i].path);
        if (Str8HasPrefix(file, Str8Lit("libc.so.6")) || Str8HasPrefix(file, Str8Lit("libc-2.")))
            return b_true;
    }
    return b_false;
}

#define LIBC_DATA_MAX MB(16)

/* is mapping i data of glibc's: of its file, or the bss after it? (any: of any file) */
internal b32 is_data_of_libc(Mappings maps, u32 i, b32 any) {
    Mapping *m = &maps.maps[i];
    if (!m->readable || !m->writable || m->hi - m->lo > LIBC_DATA_MAX)
        return b_false;
    Mapping *of = !m->path.size && i > 0 && m[-1].hi == m->lo ? m - 1 : m;
    return any ? of->path.size && of->path.str[0] == '/' : is_libc(of->path);
}

internal int u64_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = *(u64 const *)a, y = *(u64 const *)b;
    return x < y ? -1 : x > y;
}

/* The words of glibc's own variables, sorted: its data and the bss after it. Of a program with no libc of its own mapped
 * (linked statically), those of its files */
internal u64 *libc_words(Proc *p, Mappings maps, Arena *arena, u32 *count) {
    u64 total = 0;
    for (u32 pass = 0; pass < 2 && !total; pass++)
        for (u32 i = 0; i < maps.count; i++)
            if (is_data_of_libc(maps, i, pass == 1))
                total += (maps.maps[i].hi - maps.maps[i].lo) / 8;
    u64 *words = PushArrayNoZero(arena, u64, total + 1);
    u32 n = 0;
    for (u32 pass = 0; pass < 2 && !n; pass++)
        for (u32 i = 0; i < maps.count; i++) {
            if (!is_data_of_libc(maps, i, pass == 1))
                continue;
            Region r = read_region(p, maps.maps[i].lo, maps.maps[i].hi - maps.maps[i].lo, arena);
            for (u64 off = 0; off + 8 <= r.len; off += 8)
                words[n++] = GetLE(r.bytes + off, 8);
        }
    Sort(words, n, sizeof(u64), u64_cmp, 0);
    *count = n;
    return words;
}

/* may a chunk's first word be a tcache's link: the end of its list, or a chunk's address? */
internal b32 links_on(Mappings maps, HeapAside const *c) {
    u64 next = reveal(c->first, c->at);
    Mapping *m = next && !(next & 15) ? Maps_Find(maps, next) : 0;
    return !next || (m && m->writable);
}

b32 Heap_IsAside(Mappings maps, u64 key, HeapAside const *c) {
    return key && c->mark == key && links_on(maps, c);
}

b32 Heap_MayBeAside(Mappings maps, HeapAside const *c) {
    u32 bits = (u32)__builtin_popcountll(c->mark);
    return bits >= 16 && bits <= 48 && !Maps_Find(maps, c->mark) && links_on(maps, c);
}

u64 Heap_KeyOf(Proc *p, Mappings maps, HeapAside const *chunks, u32 count) {
    if (!count)
        return 0;
    ArenaTemp t = ScratchGet(0, 0);
    u32 words = 0, n = 0;
    u64 *own = libc_words(p, maps, t.arena, &words), *seen = PushArrayNoZero(t.arena, u64, count);
    for (u32 i = 0; i < count; i++) {
        u32 at = SortedFromKeys(own, words, chunks[i].mark);
        if (at < words && own[at] == chunks[i].mark && Heap_MayBeAside(maps, &chunks[i]))
            seen[n++] = chunks[i].mark;
    }
    Sort(seen, n, sizeof(u64), u64_cmp, 0);
    u64 key = 0;
    u32 best = 0;
    for (u32 i = 0; i < n;) {
        u32 j = i;
        while (j < n && seen[j] == seen[i])
            j++;
        if (j - i > best) {
            best = j - i;
            key = seen[i];
        }
        i = j;
    }
    ScratchRelease(t);
    return key;
}

/* the chunks in a tcache, wherever its heads are (glibc 2.44 has them outside the heap) */
internal u32 take_out_keyed(Walk *w) {
    u64 key = Heap_KeyOf(w->p, w->maps, w->aside, w->aside_count);
    u32 taken = 0;
    for (u32 i = 0; key && i < w->aside_count; i++) {
        Raw *r = Heap_IsAside(w->maps, key, &w->aside[i]) ? raw_find(w, w->aside[i].at - 16) : 0;
        if (r && r->inuse) {
            r->inuse = 0;
            taken++;
        }
    }
    return taken;
}

/* the program's memory from an address on, some of it at once: who goes on a little is mostly answered by what is here */
typedef struct {
    u64 at, words[2048];
    u32 got;
} Ahead;

/* the words at an address; false: not all of them are there */
internal b32 words_read(Proc *p, Ahead *ahead, u64 addr, u64 *words, u32 count) {
    if (addr < ahead->at || addr + count * 8 > ahead->at + ahead->got) {
        u8 *to = (u8 *)ahead->words;
        u32 want = ahead->got ? sizeof(ahead->words) : 256; /* (most who ask want the next one only) */
        ahead->at = addr;
        ahead->got = 0;
        Proc_ReadMany(p, &addr, &to, &want, &ahead->got, 1);
    }
    if (addr + count * 8 > ahead->at + ahead->got)
        return b_false;
    MemCopy(words, (u8 *)ahead->words + (addr - ahead->at), count * 8);
    return b_true;
}

b32 Heap_PieceAt(Proc *p, u64 from, u64 addr, u64 end, HeapPiece *out) {
    enum {
        STEPS = 1 << 20 /* (32 MB of the smallest: some 10 ms) */
    };
    u64 here[4], next[2]; /* the size of the one before, its own, and the first two words given out */
    Ahead ahead;
    ahead.at = ahead.got = 0;
    *out = (HeapPiece){ .lo = from };
    if (addr < from || addr >= end || !words_read(p, &ahead, from, here, 4))
        return b_false;
    for (u32 i = 0; i < STEPS; i++) {
        u64 size = here[1] & ~SIZE_BITS;
        if (size < 32 || (size & 15) || (here[1] & IS_MMAPPED) || size > end - from)
            return b_false;
        b32 last = end - from - size < 32; /* the rest of the heap, never given out or given back */
        if (!last && !words_read(p, &ahead, from + size, next, 2))
            return b_false;
        /* (malloc writes the size of a free one at its end, too: where it doesn't stand, this is somebody else's memory) */
        b32 is_free = last || !(next[1] & PREV_INUSE);
        if (is_free && !last && next[0] != size)
            return b_false;
        if (addr < from + size) {
            *out = (HeapPiece){ from, from + size, is_free, { from + 16, here[2], here[3] } };
            return b_true;
        }
        from += size;
        out->lo = from;
        if (last || !words_read(p, &ahead, from, here, 4))
            return b_false;
    }
    return b_false;
}

void Heap_Step(HeapSteps *s, u8 const *header, u64 end) {
    u64 before = GetLE(header, 8), word = GetLE(header + 8, 8), size = word & ~SIZE_BITS;
    /* (two of 16 end a region that could grow no more) */
    b32 is = size >= 16 && !(size & 15) && !(word & IS_MMAPPED) && size <= end - s->at &&
             (!s->last || (word & PREV_INUSE) || before == s->last);
    if (is) {
        s->last = size;
        s->at += size;
        s->ended = s->at + HEAP_HEADER > end;
        return;
    }
    s->ended = b_true;
    if (s->at & 4095) /* (a region's last piece ends with a page, and somebody else's memory may follow) */
        s->at -= s->last;
}

b32 Heap_IsHeader(u8 const *header, u64 size, u64 *before) {
    u64 word = GetLE(header + 8, 8), has = word & ~SIZE_BITS;
    *before = word & PREV_INUSE ? 0 : GetLE(header, 8);
    /* (8 more than was asked for, a multiple of 16, and what was left over if that was too little for a piece) */
    return !(word & IS_MMAPPED) && !(has & 15) && has >= size + 8 && has < size + 64;
}

internal int raw_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = ((Raw const *)a)->addr, y = ((Raw const *)b)->addr;
    return x < y ? -1 : x > y;
}

/* Where a heap that begins with this mapping may end: it may lie in several, one right behind the other. What a program had when
 * it forked and what the child's heap grew by after that aren't one to the kernel; to malloc they are, and a chunk may lie across */
internal u64 heap_end(Mappings maps, u32 i) {
    Mapping const *m = &maps.maps[i];
    u64 hi = m->hi;
    for (u32 k = i + 1; k < maps.count; k++) {
        Mapping const *next = &maps.maps[k];
        if (next->lo != hi || !next->readable || !next->writable || !Str8Match(next->path, m->path))
            break;
        hi = next->hi;
    }
    return hi;
}

/* (by its heap_info: its arena, the arena's heap before it, how much of it is in use) */
u64 Heap_OfThread(u8 const *head, u64 lo, u64 end, u64 *ar) {
    *ar = GetLE(head, 8);
    u64 before = GetLE(head + 8, 8), size = GetLE(head + 16, 8);
    /* (the arena is in its first heap, which has none before it) */
    b32 sane = before ? !(before & (HEAP_SPAN - 1)) && before != lo : *ar > lo && *ar < lo + 256;
    return *ar && sane && size >= 4096 && size <= HEAP_SPAN && lo + size <= end ? size : 0;
}

internal u64 thread_heap(Proc *p, u64 lo, u64 end, u64 *ar) {
    u8 head[HEAP_HEAD];
    u8 *dst = head;
    u32 want = sizeof(head), got = 0;
    Proc_ReadMany(p, &lo, &dst, &want, &got, 1);
    return got == sizeof(head) ? Heap_OfThread(head, lo, end, ar) : 0;
}

/* does a thread's arena end at `at`, by its last two words? `size`: of the heap it is in */
internal b32 ends_arena(Walk *w, u64 at, u64 size) {
    u64 has = word_at(w, at - 16), most = word_at(w, at - 8);
    return !((has | most) & 4095) && has >= size && most >= has;
}

/* The top of a thread's arena, in its newest heap; 0: not known. *fastbins: it has them. glibc 2.44 has none, and top right behind
 * the lock and flags, where the older have a flag and never an address; what is at ARENA_TOP there is a bin's */
internal u64 arena_top(Proc *p, u64 ar, b32 *fastbins) {
    u64 const at[] = { ARENA_TOP_BARE, ARENA_TOP };
    for (u32 i = 0; i < ArrayCount(at); i++) {
        b32 ok, there;
        u64 top = Rt_ReadWord(p, ar + at[i], &ok);
        *fastbins = at[i] == ARENA_TOP;
        if (ok && top && !(top & 15) && Rt_ReadWord(p, top & ~(HEAP_SPAN - 1), &there) == ar && there)
            return top;
    }
    *fastbins = b_false;
    return 0;
}

/* Its chunks; *tcache: the header of the chunk with its thread's lists, if it is in there. false: they aren't to be made out.
 * The first is behind the arena (malloc_state), whose end says how much memory it has and the most it ever had; other words of
 * it can read like a chunk's size that leads to one. Elsewhere it is looked for if there is none behind these */
internal b32 walk_thread_heap(Walk *w, u64 lo, u64 size, u64 *tcache) {
    heap_begin(w, lo, lo + size);
    b32 with_arena = !word_at(w, lo + 8);
    for (u32 sure = with_arena; sure < 2; sure--) {
        for (u64 s = lo + 32; s < lo + 8192; s += 16) {
            u64 top = 0;
            /* (before glibc 2.42 a word lies between, as a chunk begins at a multiple of 16) */
            if (sure && !ends_arena(w, s, size) && !ends_arena(w, s - 8, size))
                continue;
            u32 first = w->raw_count;
            if (walk_heap(w, s, lo + size, b_true, &top)) {
                if (w->raw_count > first && w->raw[first].csize == TCACHE_CHUNK)
                    *tcache = w->raw[first].addr;
                return b_true;
            }
        }
    }
    return b_false;
}

/* A big chunk that was asked for with an alignment (posix_memalign) begins further on in its mapping: there is a header again, of
 * what is left from there, and before it how much was passed over. The first one, at `at`, stays as it was. The one the program has;
 * the first if there is no other */
internal Raw big_chunk(Proc *p, u64 at, u64 csize) {
    enum {
        ALIGNS = 40
    };
    u64 src[ALIGNS];
    u8 heads[ALIGNS][16];
    u8 *dst[ALIGNS];
    u32 want[ALIGNS], got[ALIGNS], n = 0;
    /* (at + 16 is a page's beginning and a header; for 32 there are two: older glibc leaves room for a whole chunk before it) */
    for (u64 align = 16; align < csize && n < ALIGNS; align *= 2) {
        u64 to = align == 16 ? at + 16 : at + 48;
        if (align > 32)
            to = AlignUpPow2(at + 16, align) - 16;
        if (to + 32 > at + csize || (n && src[n - 1] == to))
            continue;
        src[n] = to;
        dst[n] = heads[n];
        want[n] = 16;
        got[n++] = 0;
    }
    Proc_ReadMany(p, src, dst, want, got, n);
    for (u32 i = 0; i < n; i++) {
        u64 passed = src[i] - at;
        if (got[i] == 16 && GetLE(heads[i], 8) == passed && GetLE(heads[i] + 8, 8) == ((csize - passed) | IS_MMAPPED))
            return (Raw){ src[i], csize - passed, 1, 1, 0 };
    }
    return (Raw){ at, csize, 1, 1, 0 };
}

/* Big chunks, each a mapping of its own. The kernel merges neighbouring anonymous mappings,
 * so one can be anywhere in [lo, hi) (where it lands differs by machine): every page's start
 * is looked at, a batch of headers a read, and a chunk found is skipped whole. Not all that reads
 * like a header is one: what Python keeps before an object's fields does, and hid 64 KB of objects.
 * So the size must be of whole pages; and a small one, which malloc maps only if the program asked
 * for it, stands where the mapping begins or right behind another. `chained`: so are they looked for first, one by one, and
 * the rest only as far as HEADS_READ goes. Of a program attached to only pages that are there are read, and of those in swap
 * the ones where such a chunk may well begin: at the mapping's start, behind another, and where the swapped ones begin. The rest
 * stays where it is, and is told */
internal void big_chunks(Walk *w, Proc *p, u64 lo, u64 hi, b32 chained, WalkStats *stats) {
    enum {
        BATCH = 1024
    };
    u64 src[BATCH];
    u8 heads[BATCH][16];
    u8 *dst[BATCH];
    u32 want[BATCH], got[BATCH], found = 0;
    b32 away[BATCH] = { 0 }, away_before = b_false;
    u64 page_size = Arch_PageSize(), behind = lo, page = lo;
    b32 of_budget = chained;
    while (page < hi && (chained || !of_budget || stats->looked < HEADS_READ / page_size)) {
        u32 n = 0, most = chained ? 1 : BATCH;
        for (u64 at = page; at + 16 <= hi && n < most; at += page_size, n++) {
            src[n] = at;
            dst[n] = heads[n];
            want[n] = 16;
            got[n] = 0;
            if (w->pages.fd < 0)
                continue;
            PageIs is = Proc_PageIs(&w->pages, at);
            away[n] = is == Page_Swapped;
            if (away[n] || is == Page_Never || is == Page_Guard)
                want[n] = 0;
        }
        if (!n)
            break;
        stats->looked += of_budget ? n : 0;
        Proc_ReadMany(p, src, dst, want, got, n);
        u64 next = page + (u64)n * page_size;
        for (u32 k = 0; k < n; k++) {
            b32 was_away = away_before;
            away_before = away[k];
            if (src[k] < page)
                continue; /* inside a chunk found earlier in this batch */
            if (away[k] && was_away && src[k] != behind) {
                stats->left_in_swap += page_size;
                continue;
            }
            if (away[k]) {
                want[k] = 16;
                Proc_ReadMany(p, &src[k], &dst[k], &want[k], &got[k], 1);
                w->back += page_size;
            }
            u64 prev = GetLE(heads[k], 8), size = GetLE(heads[k] + 8, 8);
            u64 csize = size & ~SIZE_BITS;
            /* its size: what was mapped, less a header in newer glibc (seen in 2.44, not in 2.42); the next
             * on the next page */
            u64 end = src[k] + prev + csize, whole = AlignUpPow2(end, page_size);
            if (got[k] != 16 || !(size & IS_MMAPPED) || (size & 1) || (csize & 15) || csize < 4096 ||
                prev > page_size || (prev & 15) || csize > hi - src[k] || end > hi)
                continue;
            if (whole - end != 0 && whole - end != 16)
                continue;
            if (whole - src[k] <= MMAPPED_LEAST && src[k] != behind)
                continue;
            raw_push(w, big_chunk(p, src[k] + prev, csize));
            stats->mmapped++;
            found++;
            page = behind = whole;
            if (page > next)
                next = page;
        }
        page = next;
        chained = chained && behind == page;
    }
    /* (one with none of malloc's in it may be anybody's) */
    if (found && page < hi)
        stats->left_out += hi - page;
}

Chunk *Heap_Walk(Proc *p, Mappings maps, Arena *arena, u64 each, u32 *count, WalkStats *stats) {
    MemZero(stats, sizeof(*stats));
    Walk w = { 0 };
    w.p = p;
    w.maps = maps;
    w.begun = OS_NowMs();
    w.raw_arena = ArenaAlloc(GB(64));
    w.aside_arena = ArenaAlloc(GB(64));
    w.piece = PushArrayNoZero(arena, u8, PIECE_MOST + Arch_PageSize());
    w.away = PushArray(arena, u8, PIECE_MOST / PIECE_LEAST + 1);
    u64 free = Rt_MemoryFree(); /* (0: not known) */
    w.raw_most = free ? (u32)Min(free / 2 / (each ? each : CHUNK_COST), (u64)CHUNKS_MOST) : CHUNKS_MOST;
    w.pages.fd = -1;
    if (Proc_Attached(p))
        w.pages = Proc_Pages(p, arena);
    u32 most = 2 * maps.count + OLDER_MOST + 8;
    u64 *tcaches = PushArray(arena, u64, most);
    u64 *arenas = PushArray(arena, u64, most);
    u32 tcache_count = 0, arena_count = 0;
    u64 main_top = 0, main_lo = 0, main_hi = 0;
    u64 taken = 0; /* so far threads' heaps go */
    u32 older_count = 0;

    for (u32 i = 0; i < maps.count; i++) {
        Mapping *m = &maps.maps[i];
        if (!m->readable || !m->writable)
            continue;
        if (Str8Match(m->path, Str8Lit("[heap]"))) {
            u64 hi = heap_end(maps, i);
            heap_begin(&w, m->lo, hi);
            /* its first chunk: at the start, unless something took a little of it before malloc */
            for (u64 s = m->lo; s < m->lo + 4096 && s < hi; s += 16) {
                u64 top = 0;
                u32 first = w.raw_count;
                if (walk_heap(&w, s, hi, b_false, &top) >= 2) {
                    stats->heaps++;
                    main_top = top;
                    main_lo = m->lo;
                    main_hi = hi;
                    if (w.raw_count > first && w.raw[first].csize == TCACHE_CHUNK)
                        tcaches[tcache_count++] = w.raw[first].addr;
                }
                if (w.cut && !main_lo) { /* (right at its beginning: too few to know that it is malloc's) */
                    w.raw_count = first;
                    w.cut = m->lo;
                }
                if (w.cut)
                    stats->left_out += hi - w.cut;
                if (w.cut || main_lo)
                    break;
            }
            /* (caught while a piece is cut off its top, say. Without glibc it is musl's own books, and nothing is missing) */
            if (!main_lo && !w.cut && has_glibc(maps)) {
                stats->left_out += hi - m->lo;
                stats->caught += hi - m->lo;
            }
            while (maps.maps[i].hi < hi)
                i++;
            continue;
        }
        if (!m->anonymous) /* glibc may name its own mappings ([anon: glibc: malloc]) */
            continue;

        /* threads' heaps, each at a multiple of HEAP_SPAN: neighbours may be one mapping to the kernel, and big chunks may be
         * in it, too */
        u64 at = Max(m->lo, taken);
        b32 chained = m->hi - m->lo > HEADS_ALL;
        for (u64 lo = AlignUpPow2(at, HEAP_SPAN); lo + 4096 <= m->hi; lo += HEAP_SPAN) {
            u64 ar, size = thread_heap(p, lo, heap_end(maps, i), &ar);
            if (!size)
                continue;
            big_chunks(&w, p, at, lo, chained, stats);
            /* the newest is where its arena's top is */
            b32 fastbins, newest = arena_top(p, ar, &fastbins) - lo < size;
            b32 may = w.raw_count < w.raw_most && (newest || (!w.late && older_count < OLDER_MOST));
            older_count += may && !newest;
            /* the arena lives in the first heap of a thread's arena, right after heap_info: its lists lead into the others, so they
             * are followed whether this one is read or not */
            if (fastbins && ar > lo && ar < lo + 256 && arena_count < most)
                arenas[arena_count++] = ar;
            u64 tcache = 0;
            may = may && tcache_count + maps.count < most;
            if (may && walk_thread_heap(&w, lo, size, &tcache)) {
                stats->heaps++;
                if (tcache)
                    tcaches[tcache_count++] = tcache;
            } else {
                stats->left_out += size;
                stats->caught += may ? size : 0;
            }
            at = taken = lo + size;
        }
        big_chunks(&w, p, at, m->hi, chained, stats);
    }
    b32 sorted = b_true; /* (they are found by address, but nobody promises that the mappings are said so) */
    for (u32 i = 1; i < w.raw_count && sorted; i++)
        sorted = w.raw[i - 1].addr <= w.raw[i].addr;
    if (!sorted)
        Sort(w.raw, w.raw_count, sizeof(Raw), raw_cmp, 0);

    /* the main arena: in libc's data (or the bss after it), the word holding the main heap's top */
    u64 main_arena = 0;
    if (main_lo) {
        for (u32 i = 0; i < maps.count && !main_arena; i++) {
            Mapping *m = &maps.maps[i];
            if (!is_data_of_libc(maps, i, b_false))
                continue;
            Region r = read_region(p, m->lo, m->hi - m->lo, arena);
            for (u64 off = ARENA_TOP; off + 8 <= r.len && !main_arena; off += 8) {
                /* (of a heap whose end wasn't come to: a chunk in it that ends where it does) */
                u64 top = GetLE(r.bytes + off, 8);
                if (main_top ? top != main_top : (top & 15) || top < main_lo || top >= main_hi)
                    continue;
                b32 ok = b_true;
                u64 word = main_top ? 0 : Rt_ReadWord(p, top + 8, &ok);
                if (!main_top && (!ok || (top + (word & ~SIZE_BITS) != main_hi && !is_top_cut(word, top, main_hi))))
                    continue;

                /* its fastbins: each empty, or its first a chunk of the main heap that is as big as its list's are */
                b32 sane = off >= ARENA_TOP;
                for (u32 k = 0; k < NFASTBINS && sane; k++) {
                    u64 head = GetLE(r.bytes + off - ARENA_TOP + ARENA_FAST + k * 8, 8);
                    sane = head == 0 || (head >= main_lo && head < main_hi &&
                                         (Rt_ReadWord(p, head + 8, &ok) & ~SIZE_BITS) == (k + 2) * 16 && ok);
                }
                if (sane)
                    main_arena = m->lo + off - ARENA_TOP;
            }
        }
    }
    stats->found_main_arena = main_arena != 0;

    /* what malloc keeps aside, out: tcaches by their key (and by their heads, where those are in the heap) */
    stats->cached += take_out_keyed(&w);
    for (u32 i = 0; i < tcache_count; i++)
        stats->cached += take_out_tcache(&w, tcaches[i]);
    if (main_arena)
        stats->cached += take_out_fastbins(&w, main_arena);
    for (u32 i = 0; i < arena_count; i++)
        stats->cached += take_out_fastbins(&w, arenas[i]);

    /* the live ones, as the user sees them: after the header, as big as usable */
    Chunk *out = PushArrayNoZero(arena, Chunk, w.raw_count + 1);
    u32 n = 0;
    for (u32 i = 0; i < w.raw_count; i++) {
        Raw *r = &w.raw[i];
        if (!r->inuse)
            continue;
        b32 is_tcache = b_false;
        for (u32 k = 0; k < tcache_count; k++)
            is_tcache = is_tcache || tcaches[k] == r->addr;
        if (is_tcache)
            continue; /* malloc's own */
        Chunk c = { 0 };
        c.addr = r->addr + 16;
        c.size = r->mmapped ? r->csize - 16 : r->csize - 8;
        out[n++] = c;
    }
    stats->chunks = n;
    stats->back_from_swap = w.back;
    Proc_PagesClose(&w.pages);
    ArenaRelease(w.raw_arena);
    ArenaRelease(w.aside_arena);
    *count = n;
    return out;
}
