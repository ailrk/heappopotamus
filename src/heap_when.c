/* Conditions on what a program allocates and frees: see heap_when.h */

#include "heap_when.h"

/* the last blocks that were freed, and by whom: so many are remembered while When_FreedTwice is asked. A power of two */
#define FREED_KEPT (1u << 16)

typedef struct {
    u64 addr, era; /* in the same as When.era, or it is forgotten */
    Stack by;
} Freed;

typedef struct {
    WhenKind kind;
    u32 tag;
    u64 addr, most, live;
    u64 high;   /* When_MoreLive: so many were told, or are no matter */
    b32 over;   /* When_Freed: it was, */
    b32 missed; /* in a call that was over, and that wasn't told yet */
    b32 seen_only;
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
    Freed *freed;       /* by address: each new one in the place of the one before */
    Arena *freed_arena; /* its own, as it goes from one When to the next */
    u64 era;            /* one more each time that all of it is forgotten (When_Forget) */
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
                              .high = Max(conds[i].most, conds[i].high) };
        all += conds[i].path_count;
        twice = twice || conds[i].kind == When_FreedTwice;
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
    if (!w->freed || !before->freed)
        return;
    Arena *arena = w->freed_arena;
    Freed *freed = w->freed;
    w->freed_arena = before->freed_arena;
    w->freed = before->freed;
    w->era = before->era;
    before->freed_arena = arena;
    before->freed = freed;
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

void When_There(When *w, Stack const *stack, u64 size) {
    for (u32 i = 0; i < w->count; i++)
        if (w->conds[i].kind == When_MoreLive && of_paths(w, i, stack, size))
            w->conds[i].live++;
}

internal Freed *freed_slot(When const *w, u64 addr) {
    return &w->freed[mixed(0, addr) & (FREED_KEPT - 1)];
}
internal b32 is_freed(When const *w, u64 addr) {
    Freed const *f = freed_slot(w, addr);
    return f->addr == addr && f->era == w->era;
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

b32 When_Alloc(When *w, u64 addr, u64 size, b32 stands, Stack const *stack, WhenMet *met) {
    b32 any = b_false;
    for (u32 i = 0; i < w->count; i++) {
        Cond *c = &w->conds[i];
        if ((c->kind != When_Allocated && c->kind != When_MoreLive) || !of_paths(w, i, stack, size))
            continue;
        c->live++;
        /* (`high` is what was told: the next that can be halted in is told of the limit, too) */
        if (!stands || (c->kind == When_MoreLive && c->live <= c->high))
            continue;
        c->high = c->live;
        met_by(w, i, addr, size, stack, met, &any);
    }
    /* (given out anew: whoever frees it now frees this one) */
    if (w->freed && is_freed(w, addr))
        freed_slot(w, addr)->addr = 0;
    return any;
}

b32 When_Free(When *w, u64 addr, b32 stands, Stack const *by, Stack const *made, u64 size, WhenMet *met) {
    b32 any = b_false;
    for (u32 i = 0; i < w->count; i++) {
        Cond *c = &w->conds[i];
        if (c->kind == When_MoreLive && made && c->live && of_paths(w, i, made, size)) {
            c->live--;
        } else if (c->kind == When_Freed && !c->over && made && c->addr == addr) {
            if (stands)
                met_by(w, i, addr, size, by, met, &any);
            else
                c->missed = b_true;
            c->over = b_true;
        } else if (c->kind == When_FreedTwice && stands && !made && (!c->seen_only || is_freed(w, addr))) {
            met_by(w, i, addr, 0, by, met, &any);
        }
    }
    if (!w->freed)
        return any;
    Freed *f = freed_slot(w, addr);
    if (any && met->kind == When_FreedTwice && is_freed(w, addr)) {
        met->freed_before = b_true;
        met->before = f->by;
    }
    if (made)
        *f = (Freed){ addr, w->era, *by };
    return any;
}

void When_Miss(When *w, u32 cond) {
    w->conds[cond].over = w->conds[cond].missed = b_true;
}

b32 When_Missed(When *w, u32 *tag) {
    for (u32 i = 0; i < w->count; i++)
        if (w->conds[i].missed) {
            w->conds[i].missed = b_false;
            *tag = w->conds[i].tag;
            return b_true;
        }
    return b_false;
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
        if ((c->kind == When_Allocated || c->kind == When_MoreLive) && (w->any_size || w->size_count))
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
