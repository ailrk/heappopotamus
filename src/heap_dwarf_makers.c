/*
 * Who made a chunk, and what that says of its type. `Node *n = malloc(sizeof *n)`: the function declares a pointer to
 * something just as big as what it asked for. Often it doesn't ask itself: `n = xmalloc(sizeof *n)`, and the function
 * nearest to malloc returns a `void *` and knows nothing. So one goes out from there, past functions that only hand
 * memory on, as far as each returns what the next one takes. Functions the compiler put into others count as written.
 *
 * It is a word, and no proof: a function that makes a node and a text may by chance make a text as long as a node. It
 * counts for sure only where a function makes few things, and declares a type for each (Evidence.made_sure).
 */

#include "heap_dwarf_heap.h"

#define CHAIN  4  /* functions, one in another, that are asked */
#define FEW    4  /* so many sizes: a function that makes no more knows what each is */
#define SMALL  24 /* bytes */
#define MAKERS (1 << 16)
#define CHAINS (1 << 18)

/* a function that asks for memory and knows for what */
typedef struct {
    DwFile *df;
    i64 fn;
    u64 step;      /* what all sizes it asks for are multiples of */
    u32 sizes;     /* how many different ones */
    b32 others;    /* it makes something of which nothing that it declares can be the type */
    b32 hands_out; /* it returns a pointer: who called it has it then */
    b32 anything;  /* and that to anything, a `void *` */
    u32 returns;   /* the kind it returns a pointer to; NO_KIND: none, or nobody knows */
} Maker;

/* those of a stack, from malloc out */
typedef struct {
    u32 maker[CHAIN];
    u32 count;
} Chain;

typedef struct {
    Maker *items;
    u32 count;
    RtCache by_function; /* a file and its function -> its maker + 1 */
    Chain *chains;
    u32 chain_count;
    RtCache of_stack; /* a stack (or a site, if stacks aren't known) + 1 -> its chain + 1 */
    RtCache by_size;  /* a maker and a size -> what it makes of it + 2, one or `several`; 1: nothing one knows */
    RtCache several;
    RtCache makes; /* a maker and a kind: it makes single ones */
} Makers;

internal u64 pair_of(u32 maker, u64 what) {
    return ((u64)maker + 1) << 40 ^ what;
}

/* the functions around a return address, the innermost first: those the compiler put into others are among them */
u32 Makers_FunctionsAt(DwState *s, DwHeap const *heap, u64 pc, DwFile **df, i64 *out, u32 most) {
    String8 path;
    u64 vaddr;
    *df = pc && Proc_FileAddress(heap->p, heap->maps, pc - 1, &path, &vaddr) ? Dw_File(heap->p, s, path) : 0;
    i64 fn = *df ? Dw_Function(*df, vaddr) : -1;
    return fn >= 0 ? Dw_Scopes(*df, fn, vaddr, out, most) : 0;
}

/* what a function returns */
internal void returned_by(Census *c, DwState *s, Maker *m) {
    DwFile *df = m->df;
    u32 type = df->dies[m->fn].type;
    i64 is = type ? Dw_Strip(df, Dw_At(df, type)) : -1;
    m->hands_out = is >= 0 && df->dies[is].tag == T_pointer;
    /* (Rust's allocator returns a pointer to letters, `*mut u8`: its `void *`) */
    i64 to = m->hands_out && df->dies[is].type ? Dw_Strip(df, Dw_At(df, df->dies[is].type)) : -1;
    m->anything =
        m->hands_out &&
        (!df->dies[is].type || (to >= 0 && df->dies[to].tag == T_base && Str8Match(df->dies[to].name, Str8Lit("u8"))));
    m->returns =
        m->hands_out && !m->anything ? Kind_OfDie(c, s, (u32)(df - s->files), Dw_At(df, df->dies[is].type)) : NO_KIND;
}

internal u32 maker_of(Makers *makers, Census *c, DwState *s, DwFile *df, i64 fn) {
    b32 found;
    u64 *slot = Rt_CacheSlot(&makers->by_function, ((u64)(df - s->files) + 1) << 40 | (u64)fn, &found);
    if (found)
        return (u32)*slot - 1;
    if (!slot || makers->count == MAKERS)
        return NO_KIND;
    Maker *m = &makers->items[makers->count++];
    *m = (Maker){ .df = df, .fn = fn };
    returned_by(c, s, m);
    *slot = makers->count;
    return makers->count - 1;
}

/* The program's functions that made a chunk: its call site's, or the first out from there that doesn't return a `void *`;
 * and on, as long as each returns a pointer */
internal Chain const *chain_of(Makers *makers, Census *c, DwState *s, DwHeap const *heap, u32 chunk) {
    enum {
        FRAMES = 10,
        SCOPES = 12
    };
    static Chain const none;
    u32 stack = heap->chunks[chunk].stack;
    u64 key = heap->model ? ((u64)heap->site[chunk] + 1) << 32 | stack : heap->site[chunk] + 1;
    b32 found;
    u64 *slot = Rt_CacheSlot(&makers->of_stack, key, &found);
    if (found)
        return &makers->chains[*slot - 1];
    if (!slot || makers->chain_count == CHAINS)
        return &none;
    Chain *chain = &makers->chains[makers->chain_count++];
    *slot = makers->chain_count;
    *chain = (Chain){ .count = 0 };

    DwFile *df;
    i64 scopes[SCOPES];
    u32 deep = Makers_FunctionsAt(s, heap, heap->sites[heap->site[chunk]].pc, &df, scopes, SCOPES);
    Stack frames = { .nframes = 0 };
    u32 at = 0;
    if (deep && heap->model) {
        /* where the site's function is on this very stack */
        i64 site = scopes[deep - 1];
        DwFile *in = df;
        frames = Model_Stack(heap->model, stack);
        for (deep = 0; at < frames.nframes; at++) {
            deep = Makers_FunctionsAt(s, heap, frames.frames[at], &df, scopes, SCOPES);
            if (deep && df == in && scopes[deep - 1] == site)
                break;
        }
    }
    b32 on = b_true;
    for (u32 up = at; deep && on; up++) {
        if (up > at) {
            if (up >= frames.nframes || up > at + FRAMES)
                break;
            deep = Makers_FunctionsAt(s, heap, frames.frames[up], &df, scopes, SCOPES);
        }
        for (u32 i = 0; i < deep && on; i++) {
            u32 maker = maker_of(makers, c, s, df, scopes[i]);
            if (maker == NO_KIND) {
                on = b_false;
                break;
            }
            Maker const *m = &makers->items[maker];
            if (!m->anything || chain->count)
                chain->maker[chain->count++] = maker;
            on = m->hands_out && chain->count < CHAIN;
        }
    }
    return chain;
}

/* what a maker makes of a size, by the pointers it declares: one of a kind, or (*several) so many; NO_KIND: nobody knows */
internal u32 made_of(Makers *makers, Census *c, DwState *s, u32 maker, u64 size, u32 *several) {
    Maker const *m = &makers->items[maker];
    b32 found, there;
    u64 unkept = 1, *slot = Rt_CacheSlot(&makers->by_size, pair_of(maker, size), &found);
    if (!slot)
        slot = &unkept;
    if (!found) {
        u64 many;
        i64 die = Dw_SiteType(m->df, m->fn, size, b_false, &many);
        u32 is = die >= 0 ? Kind_OfDie(c, s, (u32)(m->df - s->files), die) : NO_KIND;
        *slot = is != NO_KIND && many == 1 ? (u64)is + 2 : 1;
        u64 *also = is == NO_KIND ? 0
                    : many == 1   ? Rt_CacheSlot(&makers->makes, pair_of(maker, is), &there)
                                  : Rt_CacheSlot(&makers->several, pair_of(maker, size), &there);
        if (also)
            *also = (u64)is + 2;
    }
    u64 *so_many = Kept_Has(&makers->several, pair_of(maker, size), &there);
    *several = there ? (u32)*so_many - 2 : NO_KIND;
    return *slot > 1 ? (u32)*slot - 2 : NO_KIND;
}

void Makers_Ask(Census *c, DwState *s, DwHeap const *heap) {
    ArenaTemp t = ScratchGet(0, 0);
    Makers makers = { .items = PushArrayNoZero(t.arena, Maker, MAKERS),
                      .chains = PushArrayNoZero(t.arena, Chain, CHAINS),
                      .by_function = Rt_CacheMake(t.arena, MAKERS * 4),
                      .of_stack = Rt_CacheMake(t.arena, CHAINS * 2),
                      .by_size = Rt_CacheMake(t.arena, 1 << 18),
                      .several = Rt_CacheMake(t.arena, 1 << 18),
                      .makes = Rt_CacheMake(t.arena, 1 << 17) };
    RtCache sizes = Rt_CacheMake(t.arena, 1 << 18);

    /* what a language's library made it says for certain */
    RtCache library =
        Rt_CacheMake(t.arena, 1 << 18); /* a stack (or a site) -> its kind + 1, and in the lowest bits its room */
    for (u32 i = 0; i < heap->count; i++) {
        b32 found;
        Room room = Room_One;
        u64 key = heap->model ? ((u64)heap->site[i] + 1) << 32 | heap->chunks[i].stack : heap->site[i] + 1;
        u64 unkept, *slot = Rt_CacheSlot(&library, key, &found);
        slot = slot ? slot : &unkept;
        if (!found) {
            u32 kind = NO_KIND;
            for (u32 k = 1; k <= Lang_Count() && kind == NO_KIND && room != Room_Several; k++) {
                room = Room_One;
                kind = Lang_At(k)->made_at ? Lang_At(k)->made_at(c, s, heap, i, &room) : NO_KIND;
            }
            *slot = room == Room_Several ? Room_Several : kind == NO_KIND ? 0 : ((u64)kind + 1) << 2 | room;
        }
        c->said[i].several = *slot == Room_Several;
        if (!*slot || c->said[i].several)
            continue;
        Chunk const *of = &heap->chunks[i];
        u32 kind = (u32)(*slot >> 2) - 1;
        room = (Room)(*slot & 3);
        b32 text = room == Room_One && c->kinds[kind].kind == Type_Bytes;
        u64 each = c->kinds[kind].size, rest = room == Room_Table || text ? 0
                                               : room == Room_List        ? of->size % each
                                                                          : of->size - each;
        if (of->size < each || rest >= (of->born_ns == BORN_BEFORE ? ROUNDED_BY : 1))
            continue;
        c->said[i].made = kind;
        c->said[i].chosen = 1;
        c->said[i].list = room != Room_One;
    }

    /* first what each of them makes at all */
    for (u32 i = 0; i < heap->count; i++) {
        Chain const *chain = chain_of(&makers, c, s, heap, i);
        for (u32 k = 0; k < chain->count; k++) {
            Maker *m = &makers.items[chain->maker[k]];
            b32 found;
            (void)Rt_CacheSlot(&sizes, pair_of(chain->maker[k], heap->chunks[i].size), &found);
            if (found)
                continue;
            m->sizes++;
            u32 several;
            m->others =
                m->others || (made_of(&makers, c, s, chain->maker[k], heap->chunks[i].size, &several) == NO_KIND &&
                              several == NO_KIND);
            for (u64 b = heap->chunks[i].size; b;) { /* (the greatest common divisor) */
                u64 rest = m->step % b;
                m->step = b;
                b = rest;
            }
        }
    }

    for (u32 i = 0; i < heap->count; i++) {
        Chain const *chain = chain_of(&makers, c, s, heap, i);
        Evidence *e = &c->said[i];
        u64 size = heap->chunks[i].size;
        if (!chain->count || !size || e->chosen || e->several)
            continue;
        for (u32 k = 0; k < chain->count && e->made == NO_KIND; k++) {
            u32 several, made = made_of(&makers, c, s, chain->maker[k], size, &several);
            /* one further out may only say what the inner one leaves open: it returned a part of it, or anything */
            u32 inner = k ? makers.items[chain->maker[k - 1]].returns : NO_KIND;
            if (made == NO_KIND || (inner != NO_KIND && inner != made && !Kind_BeginsWith(c, s, made, inner)))
                continue;
            e->made = made;
            e->made_sure = makers.items[chain->maker[k]].sizes <= FEW && !makers.items[chain->maker[k]].others;
        }
    }
    /* The weaker words. A function that makes a node and a text returns the node: what it makes single ones of, nothing else
     * is; and several, one behind the other, are only where nothing is made that doesn't fit. (Attached to, nobody knows who made
     * what was there before, and so not what else a function makes: a buffer of 30,000 bytes was 1,250 of 24) */
    b32 all_seen = b_true;
    for (u32 i = 0; i < heap->count && all_seen; i++)
        all_seen = heap->chunks[i].born_ns != BORN_BEFORE;
    for (u32 i = 0; i < heap->count; i++) {
        Chain const *chain = chain_of(&makers, c, s, heap, i);
        Evidence *e = &c->said[i];
        u64 size = heap->chunks[i].size;
        if (!chain->count || !size || e->made != NO_KIND || e->several)
            continue;
        u32 maker = chain->maker[0], several;
        Maker const *m = &makers.items[maker];
        b32 single = b_false;
        if (m->returns != NO_KIND) {
            Kind const *is = &c->kinds[m->returns];
            Kept_Has(&makers.makes, pair_of(maker, m->returns), &single);
            if (!single && is->size <= size && (!is->row || size % is->size == 0)) {
                e->weak = m->returns;
                continue;
            }
        }
        (void)made_of(&makers, c, s, maker, size, &several);
        /* (a small struct divides whatever there is, and one that makes many things makes others, too) */
        if (!all_seen || several == NO_KIND || c->kinds[several].size < SMALL || m->sizes > FEW ||
            m->step % c->kinds[several].size)
            continue;
        Kept_Has(&makers.makes, pair_of(maker, several), &single);
        if (!single) {
            e->weak = several;
            e->weak_several = 1;
        }
    }

    /* who made it, by name; where there is no debug info of any, the call site */
    c->names = PushArrayNoZero(c->data, String8, makers.count + heap->site_count + 1);
    c->name_count = makers.count + heap->site_count;
    for (u32 i = 0; i < makers.count; i++) {
        String8 name = makers.items[i].df->dies[makers.items[i].fn].name;
        c->names[i] = name.size ? Str8Copy(c->data, name) : Str8Lit("a function without a name");
    }
    for (u32 i = 0; i < heap->site_count; i++)
        c->names[makers.count + i] = Str8Copy(c->data, heap->sites[i].name);
    for (u32 i = 0; i < heap->count; i++) {
        Chain const *chain = chain_of(&makers, c, s, heap, i);
        c->all[i].name = chain->count ? chain->maker[0] : makers.count + heap->site[i];
    }
    ScratchRelease(t);
}

b32 Makers_Stack(DwHeap const *heap, u32 chunk, Stack *out) {
    if (heap->model)
        *out = Model_Stack(heap->model, heap->chunks[chunk].stack);
    return heap->model != 0;
}
