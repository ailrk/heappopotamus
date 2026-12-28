/*
 * Whose a place in the program's memory is (heap_whose.h).
 */
#include "heap_whose.h"

#include <string.h>

enum {
    SLOTS = 1 << 16, /* of the names' table: twice as many as there may be */
    PAGE = 4096,
};

struct Whose {
    Arena *arena;
    String8 *names;
    u32 count;
    u16 *slots; /* by the name's hash: its number; 0: free (nobody looks for the first name, `not known`) */
    Look const *look;
    Proc *p;
    b32 all_seen;
    i32 pid;
    u64 serial;
    u16 *of_site; /* of this look: 1 + the number of each site; 0: not asked yet */
    u32 site_cap;
    u64 lo, hi;              /* the last answer is so far the same, */
    u32 last;                /* and is this */
    u64 piece, piece_serial; /* a piece of malloc's, and the look it was found in: the next is looked for from there */
    u64 key;                 /* the program's tcache key; 0: not known */
};

Whose *Whose_Make(void) {
    Arena *arena = ArenaAlloc(MB(256));
    Whose *w = PushArray(arena, Whose, 1);
    w->arena = arena;
    w->names = PushArrayNoZero(arena, String8, WHOSE_MOST + 1);
    w->slots = PushArray(arena, u16, SLOTS);
    w->names[w->count++] = Str8Lit("not known");
    w->names[w->count++] = Str8Lit("freed");
    return w;
}

void Whose_Release(Whose *w) {
    ArenaRelease(w->arena);
}

internal u32 number_of(Whose *w, String8 name) {
    if (!name.size)
        return WHOSE_UNKNOWN;
    u32 at = (u32)Str8Hash(name) & (SLOTS - 1);
    for (; w->slots[at]; at = (at + 1) & (SLOTS - 1))
        if (Str8Match(w->names[w->slots[at]], name))
            return w->slots[at];
    if (w->count > WHOSE_MOST)
        return WHOSE_UNKNOWN;
    w->names[w->count] = Str8Copy(w->arena, name);
    return w->slots[at] = (u16)w->count++;
}

internal u32 of_chunk(Whose *w, u32 chunk) {
    Look const *look = w->look;
    u32 site = look->site[chunk];
    String8 name = look->sites[site].name;
    if (!Look_Walked(name)) {
        if (!w->of_site[site])
            w->of_site[site] = (u16)(number_of(w, name) + 1);
        return w->of_site[site] - 1u;
    }
    /* found walking a runtime's heap: the part of it that it is in, as the map's box is called */
    Chunk const *c = &look->chunks[chunk];
    if (!c->allocator)
        return WHOSE_UNKNOWN;
    ArenaTemp t = ScratchGet(&w->arena, 1);
    Runtime const *rt = Runtime_Of(c->allocator);
    String8 part = Alloc_Get(c->allocator)->title;
    if (rt && rt->region && c->cls)
        rt->region(c->cls, t.arena, &part);
    u32 whose = number_of(w, part);
    ScratchRelease(t);
    return whose;
}

/* is it memory that malloc gives out, as glibc lays it out: the heap's own, or a thread's, which begins at a round address */
internal b32 of_malloc(Mapping const *m) {
    return Str8Match(m->path, Str8Lit("[heap]")) || (m->anonymous && !(m->lo & (MB(64) - 1)));
}

/* the piece of malloc's with addr in it, which is in no chunk; by its headers, from the last chunk before it on */
internal b32 piece_of(Whose *w, Mapping const *m, u64 addr, HeapPiece *out) {
    Look const *look = w->look;
    u32 before = SortedAfter(look->chunks, look->count, addr, addr);
    while (before && look->chunks[before - 1].allocator && look->chunks[before - 1].addr >= m->lo)
        before--;
    if (!before || look->chunks[before - 1].addr < m->lo + 16)
        return b_false;
    u64 from = look->chunks[before - 1].addr - 16;
    /* (from where it got to the last time, if that is nearer: a program that let go of much has long rows of them) */
    if (w->piece > from && w->piece <= addr && w->piece_serial == look->serial)
        from = w->piece;
    if (!Heap_PieceAt(w->p, from, addr, m->hi, out))
        return b_false;
    w->piece = out->lo;
    w->piece_serial = look->serial;
    return out->lo > look->chunks[before - 1].addr; /* (the end of a chunk that is in use is nobody's we know) */
}

/* The program's tcache key: malloc writes it into each piece it keeps aside to give it out again, and those still look in use.
 * It is random, so a word that looks so and stands in several pieces nobody has is that */
internal void key_look(Whose *w) {
    enum {
        TRIED = 4096,
        SAME = 3
    };
    Look const *look = w->look;
    u64 seen[64];
    u32 count[64], n = 0, tried = 0;
    for (u32 i = 0; i + 1 < look->count && tried < TRIED && !w->key; i++) {
        Chunk const *c = &look->chunks[i], *after = c + 1;
        if (c->allocator || after->allocator || after->addr - c->addr - c->size < 48)
            continue;
        Mapping const *m = Maps_Find(look->maps, c->addr);
        HeapPiece is;
        if (!m || !of_malloc(m))
            continue;
        tried++;
        if (!piece_of(w, m, after->addr - 17, &is) || is.free || !Heap_MayBeKey(look->maps, is.mark))
            continue;
        u32 k = 0;
        while (k < n && seen[k] != is.mark)
            k++;
        if (k == n) {
            if (n == ArrayCount(seen))
                continue;
            seen[n] = is.mark;
            count[n++] = 0;
        }
        if (++count[k] == SAME)
            w->key = is.mark;
    }
}

void Whose_Look(Whose *w, Look const *look, Proc *p, b32 all_seen) {
    if (w->look == look && w->serial == look->serial && w->all_seen == all_seen)
        return;
    w->look = look;
    w->serial = look->serial;
    w->p = p;
    w->all_seen = all_seen;
    w->lo = w->hi = 0;
    if (look->site_count > w->site_cap) {
        w->site_cap = Max(look->site_count * 2, 256u);
        w->of_site = PushArrayNoZero(w->arena, u16, w->site_cap);
    }
    if (look->site_count)
        MemZero(w->of_site, look->site_count * sizeof(u16));
    if (w->pid != look->pid || !w->key) {
        w->pid = look->pid;
        w->key = 0;
        if (all_seen)
            key_look(w);
    }
}

/* a frame of a thread's is in it */
internal b32 of_thread(Look const *look, Mapping const *m) {
    u32 i = SortedFrom(look->chunks, look->count, addr, m->lo);
    return i < look->count && look->chunks[i].addr < m->hi &&
           Str8HasPrefix(look->sites[look->site[i]].name, Str8Lit(SITE_STACKS));
}

/* no chunk's: where a stack, a file's variables, or malloc's own memory is */
internal u32 of_mapping(Whose *w, u64 addr) {
    Look const *look = w->look;
    Mapping const *m = Maps_Find(look->maps, addr);
    if (!m)
        return WHOSE_UNKNOWN;
    ArenaTemp t = ScratchGet(&w->arena, 1);
    MappingSeen const *seen = look->seen ? &look->seen[m - look->maps.maps] : 0;
    u32 whose = WHOSE_UNKNOWN;
    String8 path;
    if (Str8Match(m->path, Str8Lit("[stack]")))
        whose = number_of(w, Str8Lit("the main thread's stack"));
    else if ((seen && seen->stack) || of_thread(look, m))
        whose = number_of(w, Str8Lit("a thread's stack"));
    else if (Proc_InFile(w->p, look->maps, addr, &path))
        whose = number_of(w, Str8F(t.arena, "%.*s's data", Str8Expand(Str8PathBase(path))));
    else if (seen && seen->mmaps == 1 && addr >= seen->mmap_lo && addr < seen->mmap_hi)
        whose = number_of(w, Str8F(t.arena, "mapped by %.*s", Str8Expand(look->sites[seen->mmap_site].name)));
    else if (w->all_seen && of_malloc(m)) {
        /* In no chunk, and so free? Some chunks nobody saw: what was got before the tap was there. Only malloc knows */
        HeapPiece is;
        if (piece_of(w, m, addr, &is)) {
            w->hi = Min(w->hi, is.hi);
            whose = is.free || (w->key && is.mark == w->key) ? WHOSE_FREED : WHOSE_UNKNOWN;
        }
    }
    ScratchRelease(t);
    return whose;
}

u32 Whose_At(void *ctx, u64 addr) {
    Whose *w = ctx;
    if (addr >= w->lo && addr < w->hi)
        return w->last;
    Look const *look = w->look;
    if (!look)
        return WHOSE_UNKNOWN;
    i64 in = Look_ChunkAt(look->chunks, look->count, addr);
    /* (a frame on a stack is a chunk to the map: here it is the stack's, as what lies between two is) */
    if (in >= 0 && !Str8HasPrefix(look->sites[look->site[in]].name, Str8Lit(SITE_STACKS))) {
        w->lo = look->chunks[in].addr;
        w->hi = w->lo + look->chunks[in].size;
        return w->last = of_chunk(w, (u32)in);
    }
    /* the same up to the next chunk, or the end of the page (a file's variables may end there) */
    u32 next = SortedAfter(look->chunks, look->count, addr, addr);
    u64 end = addr - addr % PAGE + PAGE;
    w->lo = addr;
    w->hi = next < look->count ? Min(end, look->chunks[next].addr) : end;
    return w->last = of_mapping(w, addr); /* (which may know that it is so for less) */
}

String8 Whose_Name(Whose *w, u32 whose) {
    return w->names[whose < w->count ? whose : WHOSE_UNKNOWN];
}

u64 *Whose_Counts(Arena *arena) {
    return PushArray(arena, u64, WHOSE_MOST + 1);
}

String8 Whose_Variable(Whose *w, Arena *arena, u64 addr) {
    Symbol is = Proc_DataSymbol(w->p, w->look->maps, addr, arena);
    return is.name.size ? Sym_Readable(arena, is.name) : Str8(0, 0);
}

/* what is not known and what is freed stand behind the others, however much it is */
internal int count_most(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    WhoseCount const *x = a, *y = b;
    b32 last_x = x->whose <= WHOSE_FREED, last_y = y->whose <= WHOSE_FREED;
    if (last_x != last_y)
        return last_x ? 1 : -1;
    if (last_x)
        return x->whose < y->whose ? -1 : 1;
    return x->count != y->count ? (x->count > y->count ? -1 : 1) : x->whose < y->whose ? -1 : x->whose > y->whose;
}

WhoseCount *Whose_Counted(Whose *w, Arena *arena, u64 const *counts, u32 *count) {
    WhoseCount *out = PushArray(arena, WhoseCount, w->count);
    *count = 0;
    for (u32 i = 0; i < w->count; i++)
        if (counts[i])
            out[(*count)++] = (WhoseCount){ i, counts[i] };
    Sort(out, *count, sizeof(WhoseCount), count_most, 0);
    return out;
}
