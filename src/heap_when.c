/* Conditions on what a program allocates and frees: see heap_when.h */

#include "heap_when.h"

/* the last blocks that were freed, and by whom: so many are remembered while When_FreedTwice is asked. A power of two */
#define FREED_KEPT (1u << 16)
#define FREED_WAYS 4 /* each has so many places, and the one longest there makes room */

typedef struct {
    u64 addr, era; /* in the same as When.era, or it is forgotten */
    u64 nth;       /* When.frees then */
    Stack by;
} Freed;

typedef struct {
    WhenKind kind;
    u32 tag;
    u64 addr, most, live;
    u64 high;   /* When_MoreLive: so many were told, or are no matter */
    b32 over;   /* When_Freed: it was, */
    b32 missed; /* in a call that didn't stand, and that wasn't told yet. When_FreedTwice: When.gone is that */
    b32 seen_only;
    CodeRanges own, lines;
    u64 unsure;
    u64 missed_size;
    b32 miss_told; /* an allocation that was one, and couldn't be halted in: once until one is */
} Cond;

struct When {
    Arena *arena;
    Cond conds[WHEN_MOST];
    u32 count;
    u64 *paths; /* a set of hashes: a condition, a path's frames and its size; 0: empty */
    u64 path_cap;
    u64 sizes[TAP_ASK_SIZES]; /* all sizes the paths are of */
    u32 size_count;
    b32 any_size;
    Freed *freed;       /* by address (freed_places) */
    Arena *freed_arena; /* its own, as it goes from one When to the next */
    WhenMet gone;       /* freed twice, in a call that didn't stand: the first that wasn't told yet */
    u64 frees;          /* so many went into `freed` */
    b32 anew; /* it was asked for before, too: a call that didn't wait was made while the tap was asked anew */
    u64 era;  /* one more each time that all of it is forgotten (When_Forget) */
};

internal u64 mixed(u64 h, u64 x) {
    h = (h ^ x) * 0x9e3779b97f4a7c15ull;
    return h ^ (h >> 32);
}

internal u64 path_key(u32 cond, u64 frames, u32 nframes, u64 size) {
    u64 h = mixed(mixed(mixed(frames, cond + 1), nframes), size);
    return h ? h : 1;
}

/* its place in the set, or the empty one where it would be */
internal u64 *path_slot(When const *w, u64 key) {
    u64 i = key & (w->path_cap - 1);
    while (w->paths[i] && w->paths[i] != key)
        i = (i + 1) & (w->path_cap - 1);
    return &w->paths[i];
}

internal void size_add(When *w, u64 size) {
    for (u32 i = 0; i < w->size_count; i++)
        if (w->sizes[i] == size)
            return;
    if (!size || w->size_count == TAP_ASK_SIZES)
        w->any_size = b_true;
    else
        w->sizes[w->size_count++] = size;
}

/* a path by its hash, and whose the chunks are that begin so */
typedef struct {
    u64 key;
    b32 wanted, other, taken;
} PathSeen;

internal PathSeen *seen_slot(PathSeen *all, u64 cap, u64 key) {
    u64 i = key & (cap - 1);
    while (all[i].key && all[i].key != key)
        i = (i + 1) & (cap - 1);
    return &all[i];
}

CallPath *When_Paths(Arena *arena, WhenSeen const *seen, u32 count, b32 sized, u32 *path_count, u32 *unsure) {
    ArenaTemp t = ScratchGet(&arena, 1);
    /* (most chunks are of few stacks: the table holds each path once, and grows with them) */
    u64 cap = 1 << 10, used = 0;
    PathSeen *all = PushArray(t.arena, PathSeen, cap);
    for (u32 i = 0; i < count; i++) {
        u64 frames = 0;
        for (u32 n = 1; n <= seen[i].stack->nframes; n++) {
            frames = mixed(frames, seen[i].stack->frames[n - 1]);
            if (n < seen[i].least)
                continue;
            u64 key = path_key(0, frames, n, sized ? seen[i].size : 0);
            PathSeen *at = seen_slot(all, cap, key);
            if (!at->key) {
                at->key = key;
                used++;
            }
            at->wanted = at->wanted || seen[i].wanted;
            at->other = at->other || !seen[i].wanted;
            if (used * 2 <= cap)
                continue;
            PathSeen *more = PushArray(t.arena, PathSeen, cap * 2);
            for (u64 k = 0; k < cap; k++)
                if (all[k].key)
                    *seen_slot(more, cap * 2, all[k].key) = all[k];
            all = more;
            cap *= 2;
        }
    }
    u32 room = 0, n_paths = 0;
    CallPath *paths = 0;
    *unsure = 0;
    for (u32 i = 0; i < count; i++) {
        if (!seen[i].wanted)
            continue;
        u64 frames = 0;
        b32 told = b_false;
        for (u32 n = 1; n <= seen[i].stack->nframes && !told; n++) {
            frames = mixed(frames, seen[i].stack->frames[n - 1]);
            if (n < seen[i].least)
                continue;
            PathSeen *at = seen_slot(all, cap, path_key(0, frames, n, sized ? seen[i].size : 0));
            told = !at->other;
            if (!told || at->taken)
                continue;
            at->taken = b_true;
            if (n_paths == room) {
                CallPath *more = PushArrayNoZero(arena, CallPath, room ? room * 2 : 16);
                if (n_paths)
                    MemCopy(more, paths, n_paths * sizeof(CallPath));
                paths = more;
                room = room ? room * 2 : 16;
            }
            CallPath *path = &paths[n_paths++];
            *path = (CallPath){ .nframes = n, .size = sized ? seen[i].size : 0 };
            MemCopy(path->frames, seen[i].stack->frames, n * sizeof(u64));
        }
        *unsure += !told;
    }
    ScratchRelease(t);
    *path_count = n_paths;
    return paths;
}

When *When_Make(WhenCond const *conds, u32 count) {
    Arena *arena = ArenaAlloc(GB(1));
    When *w = PushStruct(arena, When);
    w->arena = arena;
    w->count = Min(count, (u32)WHEN_MOST);
    u64 all = 0;
    b32 twice = b_false;
    for (u32 i = 0; i < w->count; i++) {
        w->conds[i] = (Cond){ .kind = conds[i].kind,
                              .tag = conds[i].tag,
                              .addr = conds[i].addr,
                              .most = conds[i].most,
                              .seen_only = conds[i].seen_only,
                              .own = conds[i].own,
                              .lines = conds[i].lines,
                              .high = Max(conds[i].most, conds[i].high) };
        all += conds[i].path_count;
        twice = twice || conds[i].kind == When_FreedTwice;
        w->any_size = w->any_size || conds[i].kind == When_AllocatedAt;
    }
    w->path_cap = 16;
    while (w->path_cap < all * 2)
        w->path_cap *= 2;
    w->paths = PushArray(arena, u64, w->path_cap);
    for (u32 i = 0; i < w->count; i++)
        for (u32 k = 0; k < conds[i].path_count; k++) {
            CallPath const *path = &conds[i].paths[k];
            u32 n = Min(path->nframes, (u32)TAP_FRAMES);
            u64 frames = 0;
            for (u32 f = 0; f < n; f++)
                frames = mixed(frames, path->frames[f]);
            u64 key = path_key(i, frames, n, path->size);
            *path_slot(w, key) = key;
            size_add(w, path->size);
        }
    if (twice) {
        w->freed_arena = ArenaAlloc(FREED_KEPT * sizeof(Freed) + KB(64));
        w->freed = PushArray(w->freed_arena, Freed, FREED_KEPT);
    }
    return w;
}

void When_Release(When *w) {
    if (!w)
        return;
    if (w->freed_arena)
        ArenaRelease(w->freed_arena);
    ArenaRelease(w->arena);
}

void When_Remembers(When *w, When *before) {
    for (u32 i = 0; i < w->count; i++)
        for (u32 k = 0; k < before->count; k++)
            if (w->conds[i].tag == before->conds[k].tag && w->conds[i].kind == before->conds[k].kind) {
                w->conds[i].miss_told = before->conds[k].miss_told;
                w->conds[i].unsure = before->conds[k].unsure;
                if (w->conds[i].kind == When_Allocated || w->conds[i].kind == When_AllocatedAt)
                    w->conds[i].missed = before->conds[k].missed,
                    w->conds[i].missed_size = before->conds[k].missed_size;
            }
    if (!w->freed || !before->freed)
        return;
    Arena *arena = w->freed_arena;
    Freed *freed = w->freed;
    w->freed_arena = before->freed_arena;
    w->freed = before->freed;
    w->era = before->era;
    w->frees = before->frees;
    before->freed_arena = arena;
    before->freed = freed;
    /* one that wasn't told yet is told by this one */
    b32 missed = b_false;
    for (u32 i = 0; i < before->count; i++)
        missed = missed || (before->conds[i].kind == When_FreedTwice && before->conds[i].missed);
    for (u32 i = 0; i < w->count; i++) {
        if (w->conds[i].kind != When_FreedTwice)
            continue;
        w->conds[i].missed = missed;
        w->gone = before->gone;
        w->gone.cond = i;
        w->gone.tag = w->conds[i].tag;
    }
    w->anew = b_true;
}

void When_Forget(When *w) {
    if (w->freed)
        w->era++; /* (emptied for each of many losses, the reader would lose more) */
}

internal b32 of_paths(When const *w, u32 cond, Stack const *stack, u64 size) {
    u64 frames = 0;
    for (u32 n = 0; n <= stack->nframes && n <= TAP_FRAMES; n++) {
        if (n)
            frames = mixed(frames, stack->frames[n - 1]);
        if (*path_slot(w, path_key(cond, frames, n, size)) || *path_slot(w, path_key(cond, frames, n, 0)))
            return b_true;
    }
    return b_false;
}

internal b32 of_lines(Cond *c, Stack const *stack) {
    b32 other = b_false;
    for (u32 i = 0; i < stack->nframes; i++) {
        CodeStep step = Code_Step(&c->own, &c->lines, stack->frames[i] - 1, &other);
        if (step != CodeStep_Further)
            return step == CodeStep_On;
    }
    c->unsure++;
    return b_false;
}

void When_There(When *w, Stack const *stack, u64 size) {
    for (u32 i = 0; i < w->count; i++)
        if (w->conds[i].kind == When_MoreLive && of_paths(w, i, stack, size))
            w->conds[i].live++;
}

internal Freed *freed_places(When const *w, u64 addr) {
    return &w->freed[mixed(0, addr) & (FREED_KEPT - FREED_WAYS)];
}
/* what is known of this block, freed and not given out since; 0: nothing */
internal Freed *freed_at(When const *w, u64 addr) {
    Freed *f = w->freed ? freed_places(w, addr) : 0;
    for (u32 i = 0; f && i < FREED_WAYS; i++)
        if (f[i].addr == addr && f[i].era == w->era)
            return &f[i];
    return 0;
}
internal void freed_put(When *w, u64 addr, Stack const *by) {
    Freed *places = freed_places(w, addr), *to = freed_at(w, addr);
    for (u32 i = 0; !to && i < FREED_WAYS; i++)
        if (!places[i].addr || places[i].era != w->era)
            to = &places[i];
    if (!to) {
        to = places;
        for (u32 i = 1; i < FREED_WAYS; i++)
            if (places[i].nth < to->nth)
                to = &places[i];
    }
    *to = (Freed){ addr, w->era, ++w->frees, *by };
}

/* the first that is met is told; the others go on counting */
internal void met_by(When const *w, u32 cond, u64 addr, u64 size, Stack const *stack, WhenMet *met, b32 *any) {
    if (!*any)
        *met = (WhenMet){ .cond = cond,
                          .tag = w->conds[cond].tag,
                          .kind = w->conds[cond].kind,
                          .addr = addr,
                          .size = size,
                          .live = w->conds[cond].live,
                          .stack = *stack };
    *any = b_true;
}

b32 When_Alloc(When *w, u64 addr, u64 size, WhenCall call, Stack const *stack, WhenMet *met) {
    b32 any = b_false;
    for (u32 i = 0; i < w->count; i++) {
        Cond *c = &w->conds[i];
        if (c->kind == When_AllocatedAt
                ? !of_lines(c, stack)
                : (c->kind != When_Allocated && c->kind != When_MoreLive) || !of_paths(w, i, stack, size))
            continue;
        c->live++;
        if (call == Call_GaveUp && c->kind != When_MoreLive && !c->miss_told) {
            c->missed = c->miss_told = b_true;
            c->missed_size = size;
        } else if (call == Call_Stands)
            c->miss_told = b_false;
        /* (`high` is what was told: the next that can be halted in is told of the limit, too) */
        if (call != Call_Stands || (c->kind == When_MoreLive && c->live <= c->high))
            continue;
        c->high = c->live;
        met_by(w, i, addr, size, stack, met, &any);
    }
    /* (given out anew: whoever frees it now frees this one) */
    Freed *was = freed_at(w, addr);
    if (was)
        was->addr = 0;
    return any;
}

internal void freed_before(When const *w, u64 addr, WhenMet *met) {
    Freed const *was = freed_at(w, addr);
    if (!was)
        return;
    met->freed_before = b_true;
    met->before = was->by;
}

b32 When_Free(When *w, u64 addr, WhenCall call, Stack const *by, Stack const *made, u64 size, WhenMet *met) {
    b32 any = b_false;
    for (u32 i = 0; i < w->count; i++) {
        Cond *c = &w->conds[i];
        if (c->kind == When_MoreLive && made && c->live && of_paths(w, i, made, size)) {
            c->live--;
        } else if (c->kind == When_Freed && !c->over && made && c->addr == addr) {
            if (call == Call_Stands)
                met_by(w, i, addr, size, by, met, &any);
            else
                c->missed = b_true;
            c->over = b_true;
        } else if (c->kind == When_FreedTwice && !made && (!c->seen_only || freed_at(w, addr))) {
            if (call == Call_Stands) {
                met_by(w, i, addr, 0, by, met, &any);
            } else if ((call == Call_GaveUp || w->anew) && !c->missed) {
                b32 one = b_false;
                met_by(w, i, addr, 0, by, &w->gone, &one);
                freed_before(w, addr, &w->gone);
                c->missed = b_true;
            }
        }
    }
    if (!w->freed)
        return any;
    if (any && met->kind == When_FreedTwice)
        freed_before(w, addr, met);
    if (made)
        freed_put(w, addr, by);
    return any;
}

void When_Miss(When *w, u32 cond) {
    w->conds[cond].over = w->conds[cond].missed = b_true;
}

b32 When_Missed(When *w, WhenMet *met) {
    for (u32 i = 0; i < w->count; i++) {
        Cond *c = &w->conds[i];
        if (!c->missed)
            continue;
        c->missed = b_false;
        *met = c->kind == When_FreedTwice
                   ? w->gone
                   : (WhenMet){ .cond = i, .tag = c->tag, .kind = c->kind, .addr = c->addr, .size = c->missed_size };
        return b_true;
    }
    return b_false;
}

u64 When_Unsure(When const *w, u32 cond) {
    return cond < w->count ? w->conds[cond].unsure : 0;
}

u64 When_Live(When const *w, u32 cond) {
    return cond < w->count ? w->conds[cond].live : 0;
}

b32 When_Asks(When const *w, TapAsk *ask) {
    MemZero(ask, sizeof(*ask));
    u32 frees = 0, all_frees = 0;
    for (u32 i = 0; i < w->count; i++) {
        Cond const *c = &w->conds[i];
        /* (no size: nobody knows yet by which calls they are made, and none can be the one) */
        if ((c->kind == When_Allocated || c->kind == When_MoreLive || c->kind == When_AllocatedAt) &&
            (w->any_size || w->size_count))
            ask->kinds |= 1u << Tap_Alloc;
        if (c->kind == When_Freed && !c->over) {
            ask->kinds |= 1u << Tap_Free;
            frees++;
            ask->addr = c->addr;
        }
        if (c->kind == When_FreedTwice) {
            ask->kinds |= 1u << Tap_Free;
            all_frees++;
        }
    }
    if (all_frees || frees > 1)
        ask->addr = 0;
    ask->size_count = w->any_size ? 0 : w->size_count;
    MemCopy(ask->sizes, w->sizes, sizeof(ask->sizes));
    return all_frees > 0;
}
