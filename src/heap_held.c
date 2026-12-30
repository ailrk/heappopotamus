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
 *
 * As every chunk's bytes pass by here, those with the very same content are counted from them as well (heap_copies.c).
 */
#include "arch.h"
#include "heap_copies.h"
#include "heap_look.h"
#include "heap_memory.h"

#define HELD_BATCH 512   /* small chunks read at once */
#define HELD_PIECE MB(1) /* of a big chunk or a mapping, read at once */
#define HELD_SMALL KB(4) /* a chunk up to this is read with others, a bigger one by itself in pieces */
#define HELD_MOST  GB(4) /* a mapping larger than this is not looked through: then not all is known */

/* A chunk is mostly held from one other site: that one is kept by chunk, the others apart, OTHERS_MOST of them; and
 * of all that is said to be held by whom, HELD_BY_MOST (64 MB). What is more is not said of its chunk */
#define OTHERS_MOST  (1u << 20)
#define HELD_BY_MOST (1u << 22)

/* so many of each two, open addressing: count 0, none */
typedef struct {
    SiteLink *all;
    u32 count, cap;
} Pairs;

typedef struct {
    u32 from, count; /* count 0: none */
} FirstHolder;

/* what is being found out: of each chunk whether it is held, and of each two sites how often */
typedef struct {
    Look const *look;
    u64 lo, hi; /* the chunks' addresses */
    u8 *held;
    Arena *arena;
    Pairs sites;        /* of site to site */
    FirstHolder *first; /* by chunk: the first other site found to point to it */
    Pairs others;       /* of any more: site to chunk */
} Holders;

internal SiteLink *pair_slot(SiteLink *pairs, u32 cap, u32 from, u32 to) {
    u32 at = (u32)((((u64)from << 32 | to) * 0x9e3779b97f4a7c15ull) >> 32) & (cap - 1);
    while (pairs[at].count && (pairs[at].from != from || pairs[at].to != to))
        at = (at + 1) & (cap - 1);
    return &pairs[at];
}

internal void pair_count(Arena *arena, Pairs *pairs, u32 from, u32 to, u32 most) {
    if ((pairs->count + 1) * 2 > pairs->cap) {
        u32 cap = Max(pairs->cap * 2, 256u);
        SiteLink *more = PushArray(arena, SiteLink, cap);
        for (u32 i = 0; i < pairs->cap; i++)
            if (pairs->all[i].count)
                *pair_slot(more, cap, pairs->all[i].from, pairs->all[i].to) = pairs->all[i];
        pairs->all = more;
        pairs->cap = cap;
    }
    SiteLink *pair = pair_slot(pairs->all, pairs->cap, from, to);
    if (!pair->count && pairs->count >= most)
        return;
    if (!pair->count++) {
        pair->from = from;
        pair->to = to;
        pairs->count++;
    }
}

internal int by_size(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = *(u64 const *)a, y = *(u64 const *)b;
    return x < y ? -1 : x > y;
}

internal int by_held(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    SiteLink const *x = a, *y = b;
    return x->to != y->to ? (x->to < y->to ? -1 : 1) : x->from < y->from ? -1 : x->from > y->from;
}

/* Who holds each chunk, by address. Not of a runtime that walks its own heap: its objects may be moved, and at an address
 * is another one by the time this is said */
internal HeldBy *held_by_make(Holders *h) {
    Look const *look = h->look;
    SiteLink *others = PushArrayNoZero(h->arena, SiteLink, h->others.count + 1);
    u32 other_count = 0;
    for (u32 i = 0; i < h->others.cap; i++)
        if (h->others.all[i].count)
            others[other_count++] = h->others.all[i];
    Sort(others, other_count, sizeof(SiteLink), by_held, 0);
    u32 most = other_count;
    for (u32 i = 0; i < look->count; i++)
        most += h->first[i].count != 0;
    most = Min(most, HELD_BY_MOST);
    Arena *arena = ArenaAlloc(MB(1) + (usize)most * sizeof(HeldLink));
    HeldBy *by = PushStruct(arena, HeldBy);
    *by = (HeldBy){ .arena = arena, .refs = 1, .links = PushArrayNoZero(arena, HeldLink, most + 1) };
    for (u32 i = 0, k = 0; i < look->count; i++) {
        Chunk const *c = &look->chunks[i];
        if (c->born_ns != BORN_BEFORE)
            by->latest_born = Max(by->latest_born, c->born_ns);
        Runtime const *rt = c->allocator ? Look_RuntimeOf(look, c->allocator) : 0;
        b32 moves = rt && rt->walk;
        if (h->first[i].count && !moves && by->count < most)
            by->links[by->count++] = (HeldLink){ c->addr, h->first[i].from, h->first[i].count };
        for (; k < other_count && others[k].to == i; k++)
            if (!moves && by->count < most)
                by->links[by->count++] = (HeldLink){ c->addr, others[k].from, (u32)others[k].count };
    }
    return by;
}

HeldBy *HeldBy_Keep(HeldBy *by) {
    if (by)
        by->refs++;
    return by;
}

void HeldBy_Release(HeldBy *by) {
    if (by && !--by->refs)
        ArenaRelease(by->arena);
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
        if (self == ~0u || h->look->site[self] == h->look->site[to])
            continue;
        u32 from = h->look->site[self];
        pair_count(h->arena, &h->sites, from, h->look->site[to], ~0u);
        FirstHolder *first = &h->first[to];
        if (!first->count)
            first->from = from;
        if (first->from == from)
            first->count++;
        else
            pair_count(h->arena, &h->others, from, (u32)to, OTHERS_MOST);
    }
}

/* the sizes of the chunks bigger than a piece, in order */
internal u64 *big_sizes(Arena *arena, Look const *look, u32 *count) {
    *count = 0;
    for (u32 i = 0; i < look->count; i++)
        *count += look->chunks[i].size > HELD_PIECE;
    u64 *sizes = PushArrayNoZero(arena, u64, *count + 1);
    for (u32 i = 0, k = 0; i < look->count; i++)
        if (look->chunks[i].size > HELD_PIECE)
            sizes[k++] = look->chunks[i].size;
    Sort(sizes, *count, sizeof(u64), by_size, 0);
    return sizes;
}

/* a runtime that walks its own heap says what is there: its garbage, too, and its objects' own marks are among their bytes */
internal b32 is_counted(Look const *look, u32 chunk) {
    u16 allocator = look->chunks[chunk].allocator;
    Runtime const *rt = allocator ? Look_RuntimeOf(look, allocator) : 0;
    return !rt || !rt->walk;
}

/* What of a mapping is no chunk's and still the program's own. The kernel makes one mapping of neighbours: a thread's stack and
 * another's heap, a stack and a big block. A gap between chunks may as well be what an allocator has free, and the old words there
 * would hold what is lost: so a thread's heap (glibc's) is left out whole, as is what glibc has free elsewhere, and a gap has to be a
 * big one */
#define GAP_LEAST KB(64)

/* Below where a thread stands its stack has what earlier calls left, and an old word there would hold what is lost. That is known of the
 * first thread alone, while it waits: its stack is a mapping by itself, and in another thread's something else may lie below. (A signal's
 * handler that waits on a stack made of a variable of main's stands above some of main's own calls: these are then taken for old) */
#define BELOW_SP 128 /* bytes that a function may use there without saying so (x86-64) */

internal u64 stack_from(Proc *live, Mapping const *in) {
    if (!live || !Str8Match(in->path, Str8Lit("[stack]")))
        return in->lo;
    u64 sp = Proc_FirstStackPointer(live);
    return sp >= in->lo + BELOW_SP && sp < in->hi ? (sp - BELOW_SP) & ~7ull : in->lo;
}

typedef struct {
    Look const *look;
    Memory *memory;
    Mapping const *in;
    u64 at;                /* so far it was gone through */
    u32 chunk;             /* the first that may lie beyond */
    u64 asked, asked_size; /* where a thread's heap was looked for last, and how big it is (0: none) */
} Rest;

typedef struct {
    u64 lo, hi;
} Stretch;

internal Rest rest_of(Look const *look, Memory *memory, Mapping const *in) {
    u32 first = SortedFrom(look->chunks, look->count, addr, in->lo);
    return (Rest){ look, memory, in, in->lo, first - (first > 0), ~0ull, 0 }; /* (the one before may reach into it) */
}

/* (`bytes` of the program's memory, all of them or none) */
internal b32 rest_read(Rest *r, u64 at, u8 *bytes, u32 size) {
    u32 got = 0;
    b32 late = b_false;
    r->memory->read(r->memory, &at, &bytes, &size, &got, &late, 1);
    return got == size;
}

/* Is there no block that isn't known? One from before the attach may not be, nor one whose event was lost */
internal b32 rest_all_seen(Rest const *r) {
    Proc *live = r->memory->live;
    return live && !Proc_Attached(live) && !r->look->stats.lost;
}

/* What glibc has free beside a chunk is its own, however big: its headers say how far that goes. Asked where a gap is a big one,
 * and only where all blocks are known: a piece that is no chunk is a free one then, and else a table that holds others may be in it */
internal Stretch rest_with_free(Rest *r, Chunk const *c, Stretch is) {
    Look const *look = r->look;
    u64 next = r->chunk + 1 < look->count ? Min(look->chunks[r->chunk + 1].addr, r->in->hi) : r->in->hi;
    b32 below = is.lo > r->at && is.lo - r->at >= GAP_LEAST, above = next > is.hi && next - is.hi >= GAP_LEAST;
    u8 header[HEAP_HEADER];
    u64 before;
    if (c->allocator || !(below || above) || !rest_all_seen(r) || c->addr < r->in->lo + HEAP_HEADER ||
        !rest_read(r, c->addr - HEAP_HEADER, header, HEAP_HEADER) || !Heap_IsHeader(header, c->size, &before))
        return is;
    if (above) {
        u64 end = next == r->in->hi ? next : next - HEAP_HEADER;
        HeapSteps steps = { .at = c->addr - HEAP_HEADER };
        u8 bytes[KB(4)];
        u64 from = 0;
        u32 has = 0;
        while (!steps.ended) {
            if (steps.at < from || steps.at + HEAP_HEADER > from + has) {
                from = steps.at;
                has = (u32)Min((u64)sizeof(bytes), end - from);
                if (has < HEAP_HEADER || !rest_read(r, from, bytes, has))
                    has = 0;
            }
            /* (what can't be read is no header) */
            Heap_Step(&steps, has ? bytes + (steps.at - from) : (u8[HEAP_HEADER]){ 0 }, end);
        }
        is.hi = Max(is.hi, steps.at);
    }
    if (below && before && before <= c->addr - HEAP_HEADER - r->at) {
        HeapSteps steps = { .at = c->addr - HEAP_HEADER - before };
        if (rest_read(r, steps.at, header, HEAP_HEADER))
            Heap_Step(&steps, header, c->addr - HEAP_HEADER);
        if (steps.last == before)
            is.lo = c->addr - HEAP_HEADER - before;
    }
    return is;
}

/* how far that is an allocator's which a chunk is in: the thread's heap, or the chunk and what is free beside it */
internal Stretch rest_taken(Rest *r, Chunk const *c) {
    u64 lo = c->addr & ~(u64)(HEAP_SPAN - 1);
    if (r->asked != lo) {
        u8 head[HEAP_HEAD];
        u64 arena;
        r->asked = lo;
        r->asked_size = rest_read(r, lo, head, sizeof(head)) ? Heap_OfThread(head, lo, lo + HEAP_SPAN, &arena) : 0;
    }
    u64 end = AlignUpPow2(c->addr + Max(c->size, 1ull), 8); /* (a pointer lies at a multiple of 8) */
    if (c->addr < lo + r->asked_size)
        return (Stretch){ lo, Max(lo + r->asked_size, end) };
    return rest_with_free(r, c, (Stretch){ c->addr, end });
}

/* The next part to look through; false: there is none. A stack's chunks are its frames as far as they are understood, and a
 * pointer kept in a register is saved in a frame that is not (the C library's, as the program waits): they count as none here */
internal b32 rest_next(Rest *r, Stretch *out) {
    Look const *look = r->look;
    u64 const hi = r->in->hi;
    b32 of_brk = Str8Match(r->in->path, Str8Lit("[heap]"));
    while (r->at < hi) {
        b32 frames = b_false, theirs = of_brk;
        Stretch taken = { hi, hi };
        b32 none = r->at == r->in->lo; /* no chunk in all of it */
        for (; r->chunk < look->count && look->chunks[r->chunk].addr < hi; r->chunk++) {
            Chunk const *c = &look->chunks[r->chunk];
            Runtime const *rt = c->allocator ? Look_RuntimeOf(look, c->allocator) : 0;
            if (c->addr + Max(c->size, 1ull) <= r->at)
                continue;
            if (rt && rt->regions_first) {
                frames = b_true;
                continue;
            }
            taken = rest_taken(r, c);
            theirs = theirs || (rt && rt->walk);
            none = b_false;
            break;
        }
        *out = (Stretch){ r->at, Clamp(r->at, taken.lo, hi) };
        /* (what has a chunk in [heap] is malloc's alone, and so has a runtime that walks its heap the mapping for itself) */
        r->at = theirs ? hi : Max(taken.hi, r->at);
        u64 size = out->hi - out->lo;
        if (size && (frames || none || (!theirs && size >= GAP_LEAST)))
            return b_true;
    }
    return b_false;
}

/* what of a mapping is the program's own marks what it points to, as far as it lies within `only` */
internal void rest_mark(Holders *h, Memory *memory, Pages *pages, Arena *batch, Mapping const *in, Stretch only,
                        u64 *in_swap) {
    Stretch part;
    for (Rest rest = rest_of(h->look, memory, in); rest_next(&rest, &part);)
        for (u64 at = Max(part.lo, only.lo), end = Min(part.hi, only.hi); at < end;) {
            ArenaClear(batch);
            u32 len = (u32)Min((u64)HELD_PIECE, end - at), got = 0;
            u8 *dst = PushArrayNoZero(batch, u8, len + 8);
            b32 late = b_false;
            Memory_ReadThere(memory, pages, Maps_Own(in), &at, &dst, &len, &got, &late, 1, in_swap);
            held_mark(h, dst, got, ~0u, 0, 0);
            /* It stopped at a page that can't be read: on behind that. Threads' stacks lie side by side in one mapping, a
             * page made to fail between each two, and the maps don't tell of it */
            at += got;
            if (got < len)
                at = (at / Arch_PageSize() + 1) * Arch_PageSize();
        }
}

u8 *Look_Held(Arena *arena, Look const *look, Memory *memory, b32 *all_read, u64 *in_swap, SiteLink **links,
              u32 *link_count, HeldBy **held_by, Copies **copies) {
    u32 n = look->count;
    Chunk const *chunks = look->chunks;
    u8 *held = PushArray(arena, u8, n + 1);
    *all_read = b_true;
    *in_swap = 0;
    *links = 0;
    *link_count = 0;
    *held_by = 0;
    if (copies)
        *copies = 0;
    if (!n)
        return held;
    u64 lo = chunks[0].addr, hi = chunks[n - 1].addr + Max(chunks[n - 1].size, 1ull);
    Holders h = { .look = look, .lo = lo, .hi = hi, .held = held, .arena = arena };
    h.first = PushArray(arena, FirstHolder, n);
    CopyCount same = { 0 };
    u32 big_count = 0;
    u64 *big = 0;
    if (copies) {
        same = Copies_Begin(arena, chunks, n);
        big = big_sizes(arena, look, &big_count);
    }
    Arena *batch = ArenaAlloc(GB(1));
    Pages pages = { .fd = -1 };
    if (memory->live && Proc_Attached(memory->live))
        pages = Proc_Pages(memory->live, arena);
    /* The chunks, each whole: a table of a million pointers holds its chunks at any of its words, and
     * read by its first kilobytes alone the rest of them would be told as held by nothing. Small ones
     * together, a big one by itself, a piece at a time */
    for (u32 done = 0, m = 0; done < n;) {
        ArenaClear(batch);
        /* (both are by address. A chunk may lie in shared memory: where this process has no page, there may well be something) */
        while (m < look->maps.count && look->maps.maps[m].hi <= chunks[done].addr)
            m++;
        Mapping const *in =
            m < look->maps.count && look->maps.maps[m].lo <= chunks[done].addr ? &look->maps.maps[m] : 0;
        u64 in_hi = in ? in->hi : 0;
        b32 own = Maps_Own(in) && chunks[done].addr + chunks[done].size <= in_hi;
        if (chunks[done].size > HELD_SMALL) {
            u64 const size = chunks[done].size;
            b32 none = b_false; /* (a long text: behind its beginning there is none) */
            b32 counted = copies && is_counted(look, done);
            /* the rest of such a text is read if another chunk is as big, and may be the same */
            u32 as_big = counted && size > HELD_PIECE ? SortedFromKeys(big, big_count, size) : 0;
            b32 alike = counted && size > HELD_PIECE && as_big + 1 < big_count && big[as_big + 1] == size;
            for (u64 off = 0; off < size && (!none || (counted && alike)); off += HELD_PIECE) {
                ArenaClear(batch);
                u64 at = chunks[done].addr + off;
                u32 len = (u32)Min((u64)HELD_PIECE, size - off), got = 0;
                u8 *dst = PushArrayNoZero(batch, u8, len + 8);
                b32 late = b_false;
                u64 swapped = 0;
                Memory_ReadThere(memory, &pages, own, &at, &dst, &len, &got, &late, 1, &swapped);
                if (counted && !swapped && got == len)
                    Copies_Add(&same, done, dst, len);
                else if (counted) {
                    Copies_Not(&same, done);
                    counted = b_false;
                }
                if (none)
                    continue; /* (read for the copies alone: what points where doesn't hang on it) */
                *in_swap += swapped;
                ChunkRefs *refs = off ? 0 : Look_Refs(look, memory->live, batch, 0, done, &dst, &got, 1);
                none = refs && refs[0].none_after;
                held_mark(&h, dst, got, done, refs, 0);
                *all_read = *all_read && got == len;
            }
            done++;
            continue;
        }
        u32 count = 1; /* (as far as they are in one mapping, if that is asked) */
        while (done + count < n && count < HELD_BATCH && chunks[done + count].size <= HELD_SMALL &&
               (!own || chunks[done + count].addr + chunks[done + count].size <= in_hi))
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
        u64 swapped = 0;
        Memory_ReadThere(memory, &pages, own, addr, dst, len, got, late, count, &swapped);
        *in_swap += swapped;
        ChunkRefs *refs = Look_Refs(look, memory->live, batch, 0, done, dst, got, count);
        for (u32 i = 0; i < count; i++) {
            held_mark(&h, dst[i], got[i], done + i, refs, i);
            *all_read = *all_read && got[i] == len[i];
            if (!copies || !is_counted(look, done + i))
                continue;
            if (swapped || got[i] < len[i]) /* (whose bytes are in swap isn't said) */
                Copies_Not(&same, done + i);
            else
                Copies_Add(&same, done + i, dst[i], len[i]);
        }
        done += count;
    }
    /* what else may be written: the program's variables, its stacks, what it mapped for itself. Not the
     * chunks (those were read), nor what cannot be written (code, constants: an address of the heap is not in a file) */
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
        /* (it is where it was, once that is read? Else it may have called on meanwhile, and all counts) */
        u64 from = stack_from(memory->live, mp);
        rest_mark(&h, memory, &pages, batch, mp, (Stretch){ from, mp->hi }, in_swap);
        if (from > mp->lo && stack_from(memory->live, mp) != from)
            rest_mark(&h, memory, &pages, batch, mp, (Stretch){ mp->lo, from }, in_swap);
    }
    ArenaRelease(batch);
    Proc_PagesClose(&pages);
    *all_read = *all_read && !*in_swap;
    *links = PushArrayNoZero(arena, SiteLink, h.sites.count + 1);
    for (u32 i = 0; i < h.sites.cap; i++)
        if (h.sites.all[i].count)
            (*links)[(*link_count)++] = h.sites.all[i];
    *held_by = held_by_make(&h);
    /* the program ran on: one that is gone by now isn't lost, and at its address other bytes may have been */
    u8 const *gone = Look_Gone(arena, look);
    for (u32 i = 0; i < n; i++)
        if (gone[i]) {
            held[i] = 1;
            if (copies)
                Copies_Not(&same, i);
        }
    if (copies)
        *copies = Copies_End(&same);
    return held;
}
