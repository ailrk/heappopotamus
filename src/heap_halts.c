/* What the program is to be halted at, as it is set on the map: see heap_halts.h */

#include "heap_halts.h"
#include "heap_map.h"
#include "heap_rt.h"

#include <stdio.h>

#define EDIT_ID  "halt:"
#define AGAIN_MS 2000 /* by which calls a box's chunks come is found anew so often at the most, */
#define BLANK_MS 200  /* and so often while none are known of one */

typedef struct {
    b32 on;
    WhenKind kind;
    u64 addr, born_ns, most;
    u64 high; /* When_MoreLive: so many live were told */
    u32 id_len;
    u8 id[512]; /* the box */
    /* by which calls its chunks come, as far as they were seen: at the moment of a look there may be none of them */
    Arena *kept;
    CallPath *paths;
    u32 path_count;
} Asked;

struct Halts {
    Asked asked[WHEN_MOST];
    b32 changed; /* since they were last given to the model */
    u32 stacks;  /* the highest stack's number then */
    b32 blank;   /* of one no calls were known then */
    u64 at_ms;
};

Halts *Halts_Make(void) {
    Halts *h = (Halts *)OS_MemReserve(sizeof(Halts));
    OS_MemCommit(h, sizeof(Halts));
    MemZero(h, sizeof(*h));
    return h;
}

void Halts_Release(Halts *h) {
    if (!h)
        return;
    for (u32 i = 0; i < WHEN_MOST; i++)
        if (h->asked[i].kept)
            ArenaRelease(h->asked[i].kept);
    OS_MemRelease(h, sizeof(*h));
}

internal b32 is_group(String8 id) {
    return Str8HasPrefix(id, Str8Lit("type/")) ||
           (Str8HasPrefix(id, Str8Lit("site-")) && Str8FindByte(id, '/') == STR8_NOT_FOUND &&
            Str8FindByte(id, '(') == STR8_NOT_FOUND); /* (a part of one, or no function: `(stacks)`) */
}

b32 Halts_For(String8 id) {
    return Str8Match(id, Str8Lit(".")) || Str8HasPrefix(id, Str8Lit("0x")) || is_group(id);
}

internal Asked *asked_of(Halts *h, WhenKind kind, String8 id) {
    for (u32 i = 0; i < WHEN_MOST; i++)
        if (h->asked[i].on && h->asked[i].kind == kind && Str8Match(Str8(h->asked[i].id, h->asked[i].id_len), id))
            return &h->asked[i];
    return 0;
}

/* ---- which chunks are the box's ---- */

/* the call that says whose a chunk is: the one its call site is named after, + 1 */
internal u32 calls_to_site(Look const *look, Proc *p, Arena *arena, Stack const *stack, String8 site) {
    for (u32 i = 0; i < stack->nframes; i++) {
        Symbol sym = Proc_Symbol(p, look->maps, stack->frames[i], arena);
        String8 name = sym.name.size ? sym.name : Look_Unnamed(p, look->maps, arena, sym.module, stack->frames[i]);
        if (Str8Match(name, site))
            return i + 1;
    }
    return stack->nframes;
}

/* the calls that lead to a box's blocks. *live, if asked for: how many there are now, as they will be counted: with those whose type
 * nobody knows yet. *before: how many were there before the program was attached to, and aren't */
internal CallPath *paths_of(Look *look, Proc *p, Arena *arena, String8 id, u32 *count, u64 *live, u32 *unsure,
                            u32 *before) {
    enum {
        SIZES = 32,
        ASKED_MOST = 1 << 16 /* chunks whose type is asked for: of one site and size there may be millions */
    };
    ArenaTemp t = ScratchGet(&arena, 1);
    b32 type = Str8HasPrefix(id, Str8Lit("type/"));
    /* 1: it is the box's; 2: nobody knows whose it is, which speaks neither for its calls nor against them. (A type is often known
     * only some looks after the chunk was made, as soon as a pointer leads to it) */
    u8 *is = PushArray(t.arena, u8, look->count + 1);
    *count = *unsure = *before = 0;
    TypeSource from;
    if (type && Source_Of(look, p, t.arena, &from)) {
        u32 *its, n = Source_Chunks(&from, look, t.arena, Str8Skip(id, 5), &its), asked = 0;
        u64 sizes[SIZES];
        u32 size_count = 0;
        for (u32 i = 0; i < n; i++) {
            u64 size = look->chunks[its[i]].size;
            u32 k = 0;
            while (k < size_count && sizes[k] != size)
                k++;
            if (k == size_count && size_count < SIZES)
                sizes[size_count++] = size;
            is[its[i]] = 1;
        }
        for (u32 i = 0; i < look->count; i++) {
            b32 as_big = b_false;
            for (u32 k = 0; k < size_count && !is[i] && !as_big; k++)
                as_big = sizes[k] == look->chunks[i].size;
            HeapObject other;
            if (as_big && asked++ < ASKED_MOST &&
                (!Source_ObjectAt(&from, t.arena, look->chunks[i].addr, &other) || !other.key.size))
                is[i] = 2;
        }
    } else if (!type) {
        for (u32 i = 0; i < look->count; i++)
            is[i] = Str8Match(look->sites[look->site[i]].name, Str8Skip(id, 5));
    }
    u32 most = 0, n = 0;
    for (u32 i = 0; i < look->count; i++)
        most = Max(most, look->chunks[i].stack + 1);
    Stack **stacks = PushArray(t.arena, Stack *, most + 1);
    u32 *least = PushArray(t.arena, u32, most + 1);
    WhenSeen *seen = PushArrayNoZero(t.arena, WhenSeen, look->count + 1);
    for (u32 i = 0; i < look->count; i++) {
        Chunk const *c = &look->chunks[i];
        if (c->allocator) /* (malloc's alone are seen by the tap) */
            continue;
        if (c->born_ns == BORN_BEFORE) { /* (attached: who made it isn't known) */
            *before += is[i] == 1;
            continue;
        }
        if (!stacks[c->stack]) {
            Stack *s = PushArrayNoZero(t.arena, Stack, 1);
            *s = Model_Stack(look->model, c->stack);
            stacks[c->stack] = s;
            least[c->stack] = calls_to_site(look, p, t.arena, s, look->sites[look->site[i]].name);
        }
        if (is[i] != 2)
            seen[n++] = (WhenSeen){ stacks[c->stack], least[c->stack], c->size, is[i] == 1 };
    }
    CallPath *paths = When_Paths(arena, seen, n, type, count, unsure);
    if (live) {
        When *w = When_Make(&(WhenCond){ .kind = When_MoreLive, .paths = paths, .path_count = *count }, 1);
        for (u32 i = 0; i < look->count; i++)
            if (!look->chunks[i].allocator && look->chunks[i].born_ns != BORN_BEFORE)
                When_There(w, stacks[look->chunks[i].stack], look->chunks[i].size);
        *live = When_Live(w, 0);
        When_Release(w);
    }
    ScratchRelease(t);
    return paths;
}

/* What was seen this time, with what was before. A call site's calls stay its own; what a type's have in common may turn out to be
 * others', too: of that only the last is kept */
internal void paths_keep(Asked *a, CallPath const *paths, u32 count) {
    if (!count)
        return;
    if (!a->kept)
        a->kept = ArenaAlloc(MB(64));
    u32 was = Str8HasPrefix(Str8(a->id, a->id_len), Str8Lit("type/")) ? 0 : a->path_count, n = was;
    ArenaTemp t = ScratchGet(0, 0);
    CallPath *all = PushArray(t.arena, CallPath, was + count);
    if (was)
        MemCopy(all, a->paths, was * sizeof(CallPath));
    for (u32 i = 0; i < count; i++) {
        b32 there = b_false;
        for (u32 k = 0; k < was && !there; k++)
            there = all[k].nframes == paths[i].nframes && all[k].size == paths[i].size &&
                    MemCmp(all[k].frames, paths[i].frames, paths[i].nframes * sizeof(u64)) == 0;
        if (!there)
            all[n++] = paths[i];
    }
    ArenaClear(a->kept);
    a->paths = PushArrayNoZero(a->kept, CallPath, n);
    MemCopy(a->paths, all, n * sizeof(CallPath));
    a->path_count = n;
    ScratchRelease(t);
}

b32 Halts_Arm(Halts *h, Look *look, Proc *p) {
    u32 on = 0, stacks = 0;
    b32 types = b_false; /* (more is known of them from look to look) */
    for (u32 i = 0; i < WHEN_MOST; i++) {
        on += h->asked[i].on;
        types = types || (h->asked[i].on && Str8HasPrefix(Str8(h->asked[i].id, h->asked[i].id_len), Str8Lit("type/")));
    }
    if (!on && !h->changed)
        return b_true;
    for (u32 i = 0; on && i < look->count; i++)
        stacks = Max(stacks, look->chunks[i].stack);
    if (!h->changed &&
        ((stacks == h->stacks && !types && !h->blank) || OS_NowMs() - h->at_ms < (h->blank ? BLANK_MS : AGAIN_MS)))
        return b_true;
    ArenaTemp t = ScratchGet(0, 0);
    WhenCond *conds = PushArray(t.arena, WhenCond, WHEN_MOST);
    h->blank = b_false;
    u32 n = 0;
    for (u32 i = 0; i < WHEN_MOST; i++) {
        Asked *a = &h->asked[i];
        if (!a->on)
            continue;
        WhenCond *c = &conds[n++];
        *c = (WhenCond){ .kind = a->kind,
                         .tag = i,
                         .addr = a->addr,
                         .born_ns = a->born_ns,
                         .most = a->most,
                         .high = a->high,
                         .seen_only = Proc_Attached(p) };
        if (a->kind == When_Allocated || a->kind == When_MoreLive) {
            u32 unsure, before, count;
            CallPath *paths = paths_of(look, p, t.arena, Str8(a->id, a->id_len), &count, 0, &unsure, &before);
            paths_keep(a, paths, count);
            c->paths = a->paths;
            c->path_count = a->path_count;
            h->blank = h->blank || !a->path_count;
        }
    }
    b32 can = Model_HaltWhen(look->model, conds, n), twice = b_false;
    if (!can) {
        u32 left = 0;
        for (u32 i = 0; i < n; i++) {
            if (conds[i].kind != When_FreedTwice) {
                conds[left++] = conds[i];
                continue;
            }
            h->asked[conds[i].tag].on = b_false;
            twice = b_true;
        }
        if (twice)
            Model_HaltWhen(look->model, conds, left);
    }
    ScratchRelease(t);
    h->changed = b_false;
    h->stacks = stacks;
    h->at_ms = OS_NowMs();
    return !twice;
}

/* ---- the rows of a box's tab ---- */

internal HaltRow row_of(Halts *h, Arena *arena, WhenKind kind, String8 id, char const *says) {
    Asked *a = asked_of(h, kind, id);
    String8 value = !a ? Str8Lit("no") : kind == When_MoreLive ? Types_Number(arena, a->most) : Str8Lit("yes");
    return (HaltRow){ Str8C(says), value, Str8(0, 0), Str8F(arena, EDIT_ID "%u:%.*s", (u32)kind, Str8Expand(id)) };
}

HaltRow *Halts_Rows(Halts *h, Look *look, Proc *p, Arena *arena, String8 id, u32 *count) {
    HaltRow *rows = PushArray(arena, HaltRow, 4);
    u32 n = 0;
    if (Str8Match(id, Str8Lit("."))) {
        rows[n++] = row_of(h, arena, When_FreedTwice, id, "a block is freed twice");
    } else if (Str8HasPrefix(id, Str8Lit("0x"))) {
        rows[n++] = row_of(h, arena, When_Freed, id, "it is freed");
    } else if (is_group(id)) {
        u32 path_count, unsure, before;
        u64 live;
        (void)paths_of(look, p, arena, id, &path_count, &live, &unsure, &before);
        rows[n++] = row_of(h, arena, When_Allocated, id, "one more is allocated");
        rows[n] = row_of(h, arena, When_MoreLive, id, "more than so many live");
        rows[n].beside =
            path_count || unsure
                ? Str8F(arena, "now %.*s", Str8Expand(Types_Number(arena, live)))
                : Str8Lit("who makes them isn't known yet: they are replaced faster than they can be read");
        if (unsure)
            rows[n].beside = Str8F(arena, "%.*s; %.*s of them are made in the same place as others, and don't count",
                                   Str8Expand(rows[n].beside), Str8Expand(Types_Number(arena, unsure)));
        if (before)
            rows[n].beside = Str8F(arena, "%.*s; %.*s were there before you attached, and don't count",
                                   Str8Expand(rows[n].beside), Str8Expand(Types_Number(arena, before)));
        n++;
    }
    *count = n;
    return rows;
}

b32 Halts_IsEdit(String8 edit) {
    return Str8HasPrefix(edit, Str8Lit(EDIT_ID));
}

b32 Halts_Set(Halts *h, Look *look, Arena *arena, String8 edit, String8 text, String8 *undo, String8 *message) {
    String8 rest = Str8Skip(edit, sizeof(EDIT_ID) - 1);
    WhenKind kind = (WhenKind)Str8ToU64(Str8Eat(&rest, ':'), 10);
    String8 id = rest;
    *message = Str8(0, 0);
    text = Str8Trim(text);
    b32 off = !text.size || Str8Match(text, Str8Lit("no")) || Str8Match(text, Str8Lit("-"));
    u64 most = 0;
    if (kind == When_MoreLive && !off) {
        for (usize i = 0; i < text.size; i++) { /* (`1,000`, as it is shown) */
            u8 c = text.str[i];
            if (c == ',' && i)
                continue;
            if (c < '0' || c > '9' || most > ~0ull / 100) {
                *message = Str8Lit("a number, or `no`");
                return b_false;
            }
            most = most * 10 + (u64)(c - '0');
        }
    } else if (!off && !Str8Match(text, Str8Lit("yes"))) {
        *message = Str8Lit("`yes` or `no`");
        return b_false;
    }
    u64 addr = 0, born_ns = 0;
    if (kind == When_Freed) {
        addr = Str8ToU64(Str8Skip(id, 2), 16);
        i64 at = Look_ChunkAt(look->chunks, look->count, addr);
        if (!off && (at < 0 || look->chunks[at].addr != addr || look->chunks[at].allocator)) {
            *message = Str8Lit("it isn't there any more, or isn't malloc's");
            return b_false;
        }
        born_ns = at < 0 ? 0 : look->chunks[at].born_ns;
    }
    Asked *a = asked_of(h, kind, id);
    String8 before = !a                      ? Str8Lit("no")
                     : kind == When_MoreLive ? Str8F(arena, "%llu", (unsigned long long)a->most)
                                             : Str8Lit("yes");
    for (u32 i = 0; i < WHEN_MOST && !a && !off; i++)
        if (!h->asked[i].on)
            a = &h->asked[i];
    if ((!a && !off) || id.size > sizeof(h->asked[0].id)) {
        *message = Str8F(arena, "no more than %u at once", (u32)WHEN_MOST);
        return b_false;
    }
    if (a) {
        if (a->kept)
            ArenaRelease(a->kept);
        *a =
            (Asked){ .on = !off, .kind = kind, .addr = addr, .born_ns = born_ns, .most = most, .id_len = (u32)id.size };
        MemCopy(a->id, id.str, id.size);
    }
    h->changed = b_true;
    *undo = Str8F(arena, "write\t%.*s\t\t%.*s", Str8Expand(edit), Str8Expand(before));
    return b_true;
}

/* a box's name as a sentence has it: a type's without where it is declared, a function's */
internal String8 short_name(String8 id) {
    String8 name = Str8Skip(id, 5);
    usize end = Str8FindByte(name, '/');
    if (Str8HasPrefix(id, Str8Lit("type/")) && end != STR8_NOT_FOUND)
        name = Str8Prefix(name, end);
    return Str8Prefix(name, Min(name.size, (usize)48));
}

Stack Halts_Calls(Look const *look, Proc *p, Stack const *stack) {
    ArenaTemp t = ScratchGet(0, 0);
    u32 from = 0;
    while (from < stack->nframes && Str8HasPrefix(Proc_Symbol(p, look->maps, stack->frames[from] - 1, t.arena).module,
                                                  Str8Lit("libheappopotamus")))
        from++;
    ScratchRelease(t);
    Stack out = { .nframes = stack->nframes - from };
    MemCopy(out.frames, stack->frames + from, out.nframes * sizeof(u64));
    return out;
}

String8 Halts_Unset(Halts *h, u32 tag, Arena *arena) {
    Asked *a = tag < WHEN_MOST && h->asked[tag].on ? &h->asked[tag] : 0;
    if (!a)
        return Str8(0, 0);
    a->on = b_false;
    h->changed = b_true;
    return Str8Copy(arena, Str8(a->id, a->id_len));
}

u32 Halts_Another(Halts *h) {
    u32 n = 0;
    for (u32 i = 0; i < WHEN_MOST; i++) {
        Asked *a = &h->asked[i];
        if (!a->on || a->kind == When_FreedTwice) /* (that is asked of whichever program it is) */
            continue;
        a->on = b_false;
        n++;
    }
    h->changed = b_true;
    return n;
}

void Halts_Met(Halts *h, WhenMet const *met, Arena *arena, String8 *why, String8 *place) {
    Asked *a = met->tag < WHEN_MOST && h->asked[met->tag].on ? &h->asked[met->tag] : 0;
    *place = a ? Str8Copy(arena, Str8(a->id, a->id_len)) : Str8Lit(".");
    String8 of = a && (met->kind == When_Allocated || met->kind == When_MoreLive) ? short_name(*place) : Str8(0, 0);
    unsigned long long addr = (unsigned long long)met->addr;
    switch (met->kind) {
    case When_Allocated:
        *why = Str8F(arena, "one more is allocated: %.*s, %.*s", Str8Expand(of),
                     Str8Expand(Rt_SizeText(arena, met->size)));
        break;
    case When_MoreLive:
        *why = Str8F(arena, "%.*s live: %.*s, more than %.*s", Str8Expand(Types_Number(arena, met->live)),
                     Str8Expand(of), Str8Expand(Types_Number(arena, a ? a->most : 0)));
        if (a)
            a->high = met->live;
        break;
    case When_Freed:
        *why = Str8F(arena, "the block at 0x%llx is about to be freed", addr);
        if (a) { /* (its address may be another's then) */
            a->on = b_false;
            h->changed = b_true;
        }
        break;
    case When_FreedTwice:
        *why = met->freed_before ? Str8F(arena, "0x%llx is freed a second time", addr)
                                 : Str8F(arena, "0x%llx is freed, and malloc has no such block out", addr);
        break;
    }
}
