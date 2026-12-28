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
#define HEAP_MAX       MB(64) /* glibc's HEAP_MAX_SIZE on 64 bits */
#define ARENA_FAST     16     /* offsetof(struct malloc_state, fastbinsY) */
#define ARENA_TOP      96     /* offsetof(struct malloc_state, top) */
#define ARENA_TOP_BARE 8      /* the same in glibc 2.44, which has no fastbins */
#define NFASTBINS      10
#ifndef WALK_MAX       /* (tests/run.sh builds it with less) */
#define WALK_MAX GB(1) /* a heap bigger than this is not read */
#endif
/* a thread has several heaps when one is full: its newest is read always, and of the older ones, of all threads together, so many
 * bytes (they are copied) */
#ifndef OLDER_READ
#define OLDER_READ GB(1)
#endif
#define OLDER_MOST 1024 /* and so many */
/* of mappings over HEADS_ALL so many pages, of all together, are looked at for big chunks (a quarter of a second, in which the
 * program stands still), and what lies at a mapping's beginning, one behind the other */
#define HEADS_ALL  GB(1)
#define HEADS_READ GB(4)

/* a copy of some of its memory */
typedef struct {
    u64 lo, len;
    u8 *bytes;
    u8 *away; /* by page: it is in swap, and not read so far. 0: all is read */
} Region;

typedef struct {
    u64 addr, csize; /* the chunk (its header), its size */
    b32 inuse;
    b32 mmapped;
} Raw;

typedef struct {
    Region *regions;
    u32 region_count;
    Raw *raw;
    u32 raw_count, raw_cap;
    Arena *arena;
    Proc *p;
    Pages pages; /* of a program attached to: what is in swap is brought back only for the headers in it */
    u64 back;    /* so many bytes were */
} Walk;

internal Region read_region(Proc *p, u64 lo, u64 len, Arena *arena) {
    Region r = { lo, len, PushArray(arena, u8, len), 0 };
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

/* A heap of malloc's. Of a program attached to only the pages that are there: what was never touched is zeros, and what is in
 * swap waits until a word of it is wanted (word_at) */
internal Region read_heap(Walk *w, u64 lo, u64 len) {
    if (w->pages.fd < 0)
        return read_region(w->p, lo, len, w->arena);
    u64 size = w->pages.size;
    Region r = { lo, len, PushArray(w->arena, u8, len), PushArray(w->arena, u8, len / size + 1) };
    for (u64 at = lo, to; at < lo + len; at = to) {
        PageIs is = Proc_PageIs(&w->pages, at);
        to = at + size;
        while (to < lo + len && to - at < MB(1) && Proc_PageIs(&w->pages, to) == is)
            to += size;
        to = Min(to, lo + len);
        if (is == Page_Never || is == Page_Guard)
            continue;
        if (is == Page_Swapped) {
            for (u64 k = at; k < to; k += size)
                r.away[(k - lo) / size] = 1;
            continue;
        }
        u8 *dst = r.bytes + (at - lo);
        u32 want = (u32)(to - at), got = 0;
        Proc_ReadMany(w->p, &at, &dst, &want, &got, 1);
    }
    return r;
}

/* the word at addr, from what has been read; 0 if it has not been */
internal u64 word_at(Walk *w, u64 addr) {
    for (u32 i = w->region_count; i--;) { /* (the last one first: it is the one being walked) */
        Region *r = &w->regions[i];
        if (addr < r->lo || addr + 8 > r->lo + r->len)
            continue;
        u64 off = addr - r->lo, page = r->away ? off / w->pages.size : 0;
        if (r->away && r->away[page]) { /* (a word lies in one page: headers stand at multiples of 16) */
            r->away[page] = 0;
            u64 src = r->lo + page * w->pages.size;
            u8 *dst = r->bytes + page * w->pages.size;
            u32 want = (u32)Min(w->pages.size, r->len - page * w->pages.size), got = 0;
            Proc_ReadMany(w->p, &src, &dst, &want, &got, 1);
            w->back += got;
        }
        return GetLE(r->bytes + off, 8);
    }
    return 0;
}

internal b32 read_here(Walk *w, u64 addr) {
    for (u32 i = 0; i < w->region_count; i++)
        if (addr >= w->regions[i].lo && addr + 8 <= w->regions[i].lo + w->regions[i].len)
            return b_true;
    return b_false;
}

internal void raw_push(Walk *w, Raw r) {
    if (w->raw_count == w->raw_cap) {
        u32 cap = w->raw_cap ? w->raw_cap * 2 : 4096;
        Raw *grown = PushArrayNoZero(w->arena, Raw, cap);
        if (w->raw_count)
            MemCopy(grown, w->raw, w->raw_count * sizeof(Raw));
        w->raw = grown;
        w->raw_cap = cap;
    }
    w->raw[w->raw_count++] = r;
}

/* Header to header from `start`. `exact`: the top chunk must end at `end`
 * exactly (a thread's heap); else the walk may also end on a header of
 * zeros (the main heap, whose mapping runs past its top). The chunks are
 * pushed when `push`; returns how many, 0 if the walk went wrong, and in
 * *top the top chunk. */
internal u32 walk_heap(Walk *w, u64 start, u64 end, b32 exact, b32 push, u64 *top) {
    u64 c = start;
    u32 n = 0;
    u32 first = w->raw_count;
    u64 last = 0;
    while (c + 16 <= end) {
        u64 size = word_at(w, c + 8) & ~SIZE_BITS;
        if (size == 0 && !exact && n > 0)
            break;
        /* A thread's heap that was full ends in two headers of no chunk: 16, and then 0, in the last 32 bytes; what was
         * left of its top is free. If that was next to nothing, it is a chunk of 32 with the first of them in it */
        b32 marked = exact && n > 0 && word_at(w, end - 8) == PREV_INUSE;
        if (marked && size == 16 && c + 32 == end)
            return n;
        if (marked && c + 16 == end && last == 32) {
            w->raw_count -= push ? 1 : 0;
            return n;
        }
        /* Caught while free gives the main heap's end back: the kernel has it, and the top still says that it goes on, to the
         * end of a page that is there no more. (The top's one flag is that what is before it lives) */
        if (!exact && n > 1 && size >= 32 && (word_at(w, c + 8) & SIZE_BITS) == PREV_INUSE && size < GB(1) &&
            c + size > end && !((c + size) & 4095)) {
            *top = c;
            return n + 1;
        }
        if (size < 32 || (size & 15) || c + size > end) {
            w->raw_count = first;
            return 0;
        }
        if (c + size + 16 > end) {
            /* the top: free, the rest of the heap */
            if (exact && c + size != end) {
                w->raw_count = first;
                return 0;
            }
            *top = c;
            return n + 1;
        }
        u64 next = word_at(w, c + size + 8);
        if (push)
            raw_push(w, (Raw){ c, size, (next & PREV_INUSE) != 0, b_false });
        n++;
        last = size;
        c += size;
    }
    if (exact) {
        w->raw_count = first;
        return 0;
    }
    /* ended on zeros: the last one pushed was the top */
    if (push && w->raw_count > first) {
        w->raw_count--;
        *top = w->raw[w->raw_count].addr;
    }
    return n;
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

/* a fastbin's chunks taken out of the live ones: `chunk` the first
 * header, each next one's header in its fd (the word after its header) */
internal u32 take_out_list(Walk *w, u64 chunk, u32 max) {
    u32 n = 0;
    for (u32 steps = 0; chunk && steps < max; steps++) {
        if ((chunk & 15) || !read_here(w, chunk + 16))
            break;
        Raw *r = raw_find(w, chunk);
        if (r && r->inuse) {
            r->inuse = b_false;
            n++;
        }
        chunk = reveal(word_at(w, chunk + 16), chunk + 16); /* a fastbin's fd: the next header */
    }
    return n;
}

/* the tcache whose heads are in the chunk at `c`: its counts and lists */
internal u32 take_out_tcache(Walk *w, u64 c) {
    u64 mem = c + 16;
    u32 n = 0;
    for (u32 b = 0; b < TCACHE_BINS; b++) {
        u64 counts = word_at(w, mem + (b / 4) * 8);
        u32 count = (u32)((counts >> ((b % 4) * 16)) & 0xffff);
        u64 entry = word_at(w, mem + 128 + (u64)b * 8); /* a user pointer: the chunk is 16 before */
        for (u32 k = 0; k < count && k < 1024 && entry; k++) {
            if ((entry & 15) || !read_here(w, entry))
                break;
            Raw *r = raw_find(w, entry - 16);
            if (r && r->inuse) {
                r->inuse = b_false;
                n++;
            }
            entry = reveal(word_at(w, entry), entry);
        }
    }
    return n;
}

/* the fastbins of the arena at `arena`, its words read */
internal u32 take_out_fastbins(Walk *w, u64 arena) {
    u32 n = 0;
    for (u32 i = 0; i < NFASTBINS; i++)
        n += take_out_list(w, word_at(w, arena + ARENA_FAST + i * 8), 1u << 20);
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

internal HeapAside aside_at(Walk *w, Raw const *r) {
    return (HeapAside){ r->addr + 16, word_at(w, r->addr + 16), word_at(w, r->addr + 24) };
}

/* the chunks in a tcache, wherever its heads are (glibc 2.44 has them outside the heap) */
internal u32 take_out_keyed(Proc *p, Walk *w, Mappings maps) {
    ArenaTemp t = ScratchGet(&w->arena, 1);
    HeapAside *may = PushArrayNoZero(t.arena, HeapAside, w->raw_count + 1);
    u32 n = 0, taken = 0;
    for (u32 i = 0; i < w->raw_count; i++) {
        Raw const *r = &w->raw[i];
        HeapAside is = aside_at(w, r);
        if (r->inuse && !r->mmapped && r->csize >= 32 && Heap_MayBeAside(maps, &is))
            may[n++] = is;
    }
    u64 key = Heap_KeyOf(p, maps, may, n);
    ScratchRelease(t);
    for (u32 i = 0; key && i < w->raw_count; i++) {
        Raw *r = &w->raw[i];
        HeapAside is = aside_at(w, r);
        if (r->inuse && !r->mmapped && r->csize >= 32 && Heap_IsAside(maps, key, &is)) {
            r->inuse = b_false;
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

/* A thread's heap at lo, a multiple of HEAP_MAX: its size, by its heap_info (its arena, the arena's heap before it, how much of
 * it is in use), and *ar the arena; 0 if there is none */
internal u64 thread_heap(Proc *p, u64 lo, u64 end, u64 *ar) {
    u8 head[32];
    u8 *dst = head;
    u32 want = sizeof(head), got = 0;
    Proc_ReadMany(p, &lo, &dst, &want, &got, 1);
    if (got != sizeof(head))
        return 0;
    *ar = GetLE(head, 8);
    u64 before = GetLE(head + 8, 8), size = GetLE(head + 16, 8);
    /* (the arena is in its first heap, which has none before it) */
    b32 sane = before ? !(before & (HEAP_MAX - 1)) && before != lo : *ar > lo && *ar < lo + 256;
    return *ar && sane && size >= 4096 && size <= HEAP_MAX && lo + size <= end ? size : 0;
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
        if (ok && top && !(top & 15) && Rt_ReadWord(p, top & ~(HEAP_MAX - 1), &there) == ar && there)
            return top;
    }
    *fastbins = b_false;
    return 0;
}

/* Its chunks; *tcache: the header of the chunk with its thread's lists, if it is in there. false: they aren't to be made out.
 * The first is behind the arena (malloc_state), whose end says how much memory it has and the most it ever had; other words of
 * it can read like a chunk's size that leads to one. Elsewhere it is looked for if there is none behind these */
internal b32 walk_thread_heap(Walk *w, u64 lo, u64 size, u64 *tcache) {
    w->regions[w->region_count++] = read_heap(w, lo, size);
    b32 with_arena = !word_at(w, lo + 8);
    for (u32 sure = with_arena; sure < 2; sure--) {
        for (u64 s = lo + 32; s < lo + 8192; s += 16) {
            u64 top = 0;
            /* (before glibc 2.42 a word lies between, as a chunk begins at a multiple of 16) */
            if (sure && !ends_arena(w, s, size) && !ends_arena(w, s - 8, size))
                continue;
            if (walk_heap(w, s, lo + size, b_true, b_false, &top)) {
                u32 first = w->raw_count;
                walk_heap(w, s, lo + size, b_true, b_true, &top);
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
            return (Raw){ src[i], csize - passed, b_true, b_true };
    }
    return (Raw){ at, csize, b_true, b_true };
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

Chunk *Heap_Walk(Proc *p, Mappings maps, Arena *arena, u32 *count, WalkStats *stats) {
    MemZero(stats, sizeof(*stats));
    Walk w = { 0 };
    w.arena = arena;
    w.p = p;
    w.pages.fd = -1;
    if (Proc_Attached(p))
        w.pages = Proc_Pages(p, arena);
    u32 most = 2 * maps.count + OLDER_MOST + 8;
    w.regions = PushArray(arena, Region, most);
    u64 *tcaches = PushArray(arena, u64, most);
    u64 *arenas = PushArray(arena, u64, most);
    u32 tcache_count = 0, arena_count = 0;
    u64 main_top = 0, main_lo = 0, main_hi = 0;
    u64 taken = 0; /* so far threads' heaps go */
    u64 older = 0;
    u32 older_count = 0;

    for (u32 i = 0; i < maps.count; i++) {
        Mapping *m = &maps.maps[i];
        if (!m->readable || !m->writable)
            continue;
        if (Str8Match(m->path, Str8Lit("[heap]"))) {
            u64 hi = heap_end(maps, i);
            if (hi - m->lo > WALK_MAX) {
                stats->left_out += hi - m->lo;
                while (maps.maps[i].hi < hi)
                    i++;
                continue;
            }
            Region r = read_heap(&w, m->lo, hi - m->lo);
            w.regions[w.region_count++] = r;
            /* its first chunk: at the start, unless something took a little of it before malloc */
            for (u64 s = m->lo; s < m->lo + 4096 && s < hi; s += 16) {
                u64 top = 0;
                u32 first = w.raw_count;
                if (walk_heap(&w, s, hi, b_false, b_true, &top) >= 2) {
                    stats->heaps++;
                    main_top = top;
                    main_lo = m->lo;
                    main_hi = hi;
                    if (w.raw_count > first && w.raw[first].csize == TCACHE_CHUNK)
                        tcaches[tcache_count++] = w.raw[first].addr;
                    break;
                }
            }
            /* (caught while a piece is cut off its top, say. Without glibc it is musl's own books, and nothing is missing) */
            if (!main_top && has_glibc(maps))
                stats->left_out += hi - m->lo;
            while (maps.maps[i].hi < hi)
                i++;
            continue;
        }
        if (!m->anonymous) /* glibc may name its own mappings ([anon: glibc: malloc]) */
            continue;

        /* threads' heaps, each at a multiple of HEAP_MAX: neighbours may be one mapping to the kernel, and big chunks may be
         * in it, too */
        u64 at = Max(m->lo, taken);
        b32 chained = m->hi - m->lo > HEADS_ALL;
        for (u64 lo = AlignUpPow2(at, HEAP_MAX); lo + 4096 <= m->hi; lo += HEAP_MAX) {
            u64 ar, size = thread_heap(p, lo, heap_end(maps, i), &ar);
            if (!size)
                continue;
            /* the newest is where its arena's top is */
            b32 fastbins, newest = arena_top(p, ar, &fastbins) - lo < size;
            b32 may = newest || (older + size <= OLDER_READ && older_count < OLDER_MOST);
            if (may && !newest)
                older += size, older_count++;
            u64 tcache = 0;
            if (may && w.region_count + maps.count < most && walk_thread_heap(&w, lo, size, &tcache)) {
                stats->heaps++;
                if (tcache)
                    tcaches[tcache_count++] = tcache;
                /* the arena lives in the first heap of a thread's arena: right after heap_info */
                if (fastbins && ar > lo && ar < lo + 256)
                    arenas[arena_count++] = ar;
            } else {
                stats->left_out += size;
            }
            big_chunks(&w, p, at, lo, chained, stats);
            at = taken = lo + size;
        }
        big_chunks(&w, p, at, m->hi, chained, stats);
    }
    Sort(w.raw, w.raw_count, sizeof(Raw), raw_cmp, 0);

    /* the main arena: in libc's data (or the bss after it), the word holding the main heap's top */
    u64 main_arena = 0;
    if (main_top) {
        for (u32 i = 0; i < maps.count && !main_arena; i++) {
            Mapping *m = &maps.maps[i];
            if (!is_data_of_libc(maps, i, b_false))
                continue;
            Region r = read_region(p, m->lo, m->hi - m->lo, arena);
            for (u64 off = ARENA_TOP; off + 8 <= r.len && !main_arena; off += 8) {
                if (GetLE(r.bytes + off, 8) != main_top)
                    continue;

                /* its fastbins: each empty or in the main heap */
                b32 sane = off >= ARENA_TOP;
                for (u32 k = 0; k < NFASTBINS && sane; k++) {
                    u64 head = GetLE(r.bytes + off - ARENA_TOP + ARENA_FAST + k * 8, 8);
                    sane = head == 0 || (head >= main_lo && head < main_hi);
                }
                if (sane) {
                    main_arena = m->lo + off - ARENA_TOP;
                    w.regions[w.region_count++] = r;
                }
            }
        }
    }
    stats->found_main_arena = main_arena != 0;

    /* what malloc keeps aside, out: tcaches by their key (and by their heads, where those are in the heap) */
    stats->cached += take_out_keyed(p, &w, maps);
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
    *count = n;
    return out;
}
