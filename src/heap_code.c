/*
 * Which lines chunks come from, and which chunks come from a line (heap_code.h). What a return address means in the source is debug
 * info's to say (Dwarf_Places); here a stack is put together from it, and stacks are weighed against each other.
 */

#define _GNU_SOURCE
#include "heap_code.h"
#include "heap_rt.h"

#include <stdlib.h>

#define TAP_NAME Str8Lit("libheappopotamus")
#define DEEP     256 /* places of one stack: its frames, each with what was put into it */

/* a place on a stack */
typedef struct {
    CodePlace is;
    b32 wrapper; /* nothing but functions that hand memory on is between it and the allocator, and it is one, too */
} StackPlace;

/* is this heappopotamus' own code, which it brought into the program? */
internal b32 is_tap(Look const *look, Proc *p, u64 pc) {
    String8 path;
    u64 vaddr;
    return Proc_FileAddress(p, look->maps, pc, &path, &vaddr) && Str8HasPrefix(Str8PathBase(path), TAP_NAME);
}

/* a file of the program with code in it; heappopotamus' own isn't */
internal b32 has_code(Mapping const *m) {
    return m->inode && m->executable && !Str8HasPrefix(Str8PathBase(m->path), TAP_NAME);
}

/* the places of a stack, from the allocator out; at most DEEP */
internal u32 stack_places(Look const *look, Proc *p, Stack const *stack, Arena *arena, StackPlace *out) {
    u32 count = 0;
    b32 handed_on = b_true;
    for (u32 i = 0; i < stack->nframes; i++) {
        CodePlace const *at;
        /* (a return address: the call is before it) */
        u32 n = stack->frames[i] ? Dwarf_Places(p, look->maps, stack->frames[i] - 1, arena, &at) : 0;
        if (n && is_tap(look, p, stack->frames[i] - 1))
            continue;
        for (u32 k = 0; k < n && count < DEEP; k++) {
            out[count++] = (StackPlace){ at[k], handed_on && (at[k].wraps || Alloc_RuntimeFunction(at[k].name)) };
            handed_on = handed_on && at[k].hands_on;
        }
    }
    return count;
}

/* the stacks some chunks are from, and how many bytes each has */
typedef struct {
    u32 id;
    u64 bytes;
    u32 at;
} Weighed;

internal int weighed_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    Weighed const *x = a, *y = b;
    return x->bytes != y->bytes ? (x->bytes > y->bytes ? -1 : 1) : x->id < y->id ? -1 : x->id > y->id;
}

internal b32 has_stack(Look const *look, u32 chunk) {
    return look->model && !look->chunks[chunk].allocator;
}

internal b32 same_place(CodePlace const *a, CodePlace const *b) {
    return a->line == b->line && Str8Match(a->file, b->file) && Str8Match(a->name, b->name);
}

u32 Code_Of(Look const *look, Proc *p, u32 const *chunks, u32 count, Arena *arena, CodePlace **out) {
    enum {
        STACKS = 256, /* (those with the most bytes) */
        Way_Own = 0,
        Way_Library,
        Way_Wrapper,
        WAYS
    };
    ArenaTemp t = ScratchGet(&arena, 1);
    *out = PushArray(arena, CodePlace, CODE_PLACES);
    u32 most = 0, n = 0;
    for (u32 i = 0; i < count; i++)
        if (has_stack(look, chunks[i]))
            most = Max(most, look->chunks[chunks[i]].stack + 1);
    Weighed *stacks = PushArray(t.arena, Weighed, most + 1);
    for (u32 i = 0; i < most; i++)
        stacks[i].id = i;
    for (u32 i = 0; i < count; i++)
        if (has_stack(look, chunks[i]))
            stacks[look->chunks[chunks[i]].stack].bytes += Max(look->chunks[chunks[i]].size, 1ull);
    for (u32 i = 0; i < most; i++)
        if (stacks[i].bytes)
            stacks[n++] = stacks[i];
    Sort(stacks, n, sizeof(*stacks), weighed_cmp, 0);
    n = Min(n, (u32)STACKS);

    StackPlace **places = PushArray(t.arena, StackPlace *, n + 1);
    u32 *deep = PushArray(t.arena, u32, n + 1);
    for (u32 i = 0; i < n; i++) {
        StackPlace all[DEEP];
        Stack stack = Model_Stack(look->model, stacks[i].id);
        deep[i] = stack_places(look, p, &stack, t.arena, all);
        places[i] = PushArray(t.arena, StackPlace, deep[i] + 1);
        MemCopy(places[i], all, deep[i] * sizeof(*all));
    }
    u32 said = 0;
    for (u32 way = 0; way < WAYS && said < CODE_PLACES; way++) {
        for (u32 i = 0; i < n; i++)
            stacks[i].at = 0;
        for (b32 more = b_true; more && said < CODE_PLACES;) {
            more = b_false;
            for (u32 i = 0; i < n && said < CODE_PLACES; i++) {
                /* the stack's next one of this sort */
                u32 *at = &stacks[i].at;
                while (*at < deep[i]) {
                    StackPlace const *one = &places[i][*at];
                    if ((one->wrapper ? Way_Wrapper : one->is.own ? Way_Own : Way_Library) == (i32)way)
                        break;
                    (*at)++;
                }
                if (*at == deep[i])
                    continue;
                more = b_true;
                CodePlace const *is = &places[i][(*at)++].is;
                b32 there = b_false;
                for (u32 k = 0; k < said && !there; k++)
                    there = same_place(&(*out)[k], is);
                if (!there)
                    (*out)[said++] = *is;
            }
        }
    }
    ScratchRelease(t);
    return said;
}

/* does a place count as what is asked about? */
typedef struct {
    CodeLines const *of;
    b32 by_name;
} Asked;

internal b32 is_asked(Asked const *a, CodePlace const *is) {
    b32 here = a->by_name ? Str8Match(is->name, a->of->name)
                          : !a->of->line0 || (is->line >= a->of->line0 && is->line <= a->of->line1);
    return here && Dwarf_SameFile(is->file, a->of->file);
}

internal Asked asked_make(Proc *p, Mappings maps, CodeLines const *of, CodeKnown *known, b32 *moved) {
    Asked out = { .of = of };
    if (of->name.size) {
        Dwarf_Lines(p, maps, of, known);
        *moved = !known->named_there && !known->inside && known->elsewhere && !known->several;
        /* (with others of that name in the file, the lines say which) */
        out.by_name = *moved || (known->named_there && !known->elsewhere);
    }
    return out;
}

/* The one rule of what comes from a line, from the allocator out: every place counts up to the first that is the program's own
 * and no wrapper, that one, too. What is further out comes from there only through it */
void Code_From(Look const *look, Proc *p, CodeLines const *of, Arena *arena, CodeFrom *out) {
    MemZero(out, sizeof(*out));
    for (u32 i = 0; i < look->count; i++)
        if (has_stack(look, i))
            out->stack_count = Max(out->stack_count, look->chunks[i].stack + 1);
    out->by = PushArray(arena, u8, out->stack_count + 1);
    Asked asked = asked_make(p, look->maps, of, &out->known, &out->moved);
    ArenaTemp t = ScratchGet(&arena, 1);
    u8 *done = PushArray(t.arena, u8, out->stack_count + 1);
    for (u32 i = 0; i < look->count; i++) {
        u32 id = look->chunks[i].stack;
        if (!has_stack(look, i) || done[id])
            continue;
        done[id] = 1;
        StackPlace all[DEEP];
        Stack stack = Model_Stack(look->model, id);
        u32 deep = stack_places(look, p, &stack, t.arena, all);
        out->before = out->before || !stack.nframes;
        b32 nearer = b_false;
        for (u32 k = 0; k < deep && !out->by[id]; k++) {
            if (is_asked(&asked, &all[k].is)) {
                out->by[id] = nearer ? CodeBy_Through : CodeBy_Here;
                out->any = b_true;
            }
            nearer = nearer || (all[k].is.own && !all[k].wrapper);
        }
        if (stack.nframes && !Stack_IsWhole(&stack)) {
            out->unsure = out->unsure || stack.cut || !nearer;
            out->far = b_true;
        }
    }
    ScratchRelease(t);
    if (!out->any && !of->name.size)
        Dwarf_Lines(p, look->maps, of, &out->known);
}

b32 Code_AsksMalloc(Look const *look, CodeMemory memory) {
    if (memory != CodeMemory_Unknown)
        return memory == CodeMemory_Malloc;
    for (u32 id = 1; id < Alloc_Count(); id++) {
        Runtime const *rt = look->runtimes >> id & 1 ? Look_RuntimeOf(look, id) : 0;
        if (rt && rt->walk && !rt->regions_first)
            return b_false;
    }
    return b_true;
}

/* (as has_code: heappopotamus' own is C in any program) */
internal Mappings code_files(Look const *look, Arena *arena) {
    Mappings maps = { .maps = PushArray(arena, Mapping, look->maps.count + 1) };
    for (u32 i = 0; i < look->maps.count; i++) {
        Mapping const *m = &look->maps.maps[i];
        b32 again = !has_code(m);
        for (u32 k = 0; k < maps.count && !again; k++)
            again = maps.maps[k].inode == m->inode && Str8Match(maps.maps[k].path, m->path);
        if (!again)
            maps.maps[maps.count++] = *m;
    }
    return maps;
}

CodeMemory Code_Memory(Look const *look, Proc *p) {
    ArenaTemp t = ScratchGet(0, 0);
    CodeMemory memory = Dwarf_Memory(p, code_files(look, t.arena));
    ScratchRelease(t);
    return memory;
}

/* one of the lines; with a name the function's, wherever it is by now */
internal b32 is_on(CodePlace const *is, CodeLines const *of) {
    return Dwarf_SameFile(is->file, of->file) &&
           (of->name.size ? Str8Match(is->name, of->name)
                          : !of->line0 || (is->line >= of->line0 && is->line <= of->line1));
}

b32 Code_Nearest(Look const *look, Proc *p, Stack const *stack, CodeLines const *of, Arena *arena, CodePlace *out) {
    StackPlace all[DEEP];
    u32 deep = stack_places(look, p, stack, arena, all);
    for (u32 k = 0; k < deep; k++)
        if ((of && is_on(&all[k].is, of)) || (all[k].is.own && !all[k].wrapper)) {
            *out = all[k].is;
            return b_true;
        }
    return b_false;
}

b32 Code_PlaceOn(Proc *p, Mappings maps, CodeLines const *of, u64 pc, Arena *arena, CodePlace *out) {
    CodePlace const *at;
    u32 n = Dwarf_Places(p, maps, pc, arena, &at);
    for (u32 i = 0; i < n; i++)
        if (is_on(&at[i], of)) {
            *out = at[i];
            return b_true;
        }
    return b_false;
}

/* ---- the same as numbers ---- */

typedef struct {
    Asked const *asked; /* 0: what ends the walk */
    CodeRange *at;
    u32 count, cap;
} RangesMade;

/* the rule, of one stretch: for a walk that came through nothing but what hands memory on, and for any other */
internal void range_add(void *ctx, u64 low, u64 high, CodePlace const *places, u32 count) {
    RangesMade *made = ctx;
    u8 is = 0;
    for (u32 way = 0; way < 2; way++) {
        b32 handed_on = way == 0, stops = b_false, on = b_false;
        for (u32 i = 0; i < count && !stops; i++) {
            on = on || (made->asked && is_asked(made->asked, &places[i]));
            stops = places[i].own && !(handed_on && (places[i].wraps || Alloc_RuntimeFunction(places[i].name)));
            handed_on = handed_on && places[i].hands_on;
        }
        if (made->asked)
            is |= on ? (way ? CodeRange_On : CodeRange_OnHanded) : 0;
        else
            is |= stops ? (way ? CodeRange_Stops : CodeRange_StopsHanded) : !way && !handed_on ? CodeRange_Ends : 0;
    }
    CodeRange *last = made->count ? &made->at[made->count - 1] : 0;
    if (last && last->high == low && last->is == is) {
        last->high = high;
        return;
    }
    if (!is)
        return;
    if (made->count == made->cap) {
        made->cap = Max(2 * made->cap, 1024u);
        made->at = realloc(made->at, made->cap * sizeof(CodeRange));
    }
    made->at[made->count++] = (CodeRange){ low, high, is };
}

/* what ends the walk, of one file, by its own addresses: read once */
typedef struct {
    u64 path;
    CodeRange *at;
    u32 count;
} OwnOf;
typedef struct {
    OwnOf files[64];
    u32 count;
} OwnKept;

internal int range_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    CodeRange const *x = a, *y = b;
    return x->low < y->low ? -1 : x->low > y->low;
}

/* where they are in the program, of all files or of one */
internal CodeRanges ranges_mapped(Proc *p, Mappings maps, String8 only, Asked const *asked, Arena *arena) {
    RangesMade all = { 0 };
    b32 fresh;
    OwnKept *kept = Rt_Kept(p, "own-code", sizeof(OwnKept), &fresh);
    for (u32 i = 0; i < maps.count; i++) {
        Mapping const *m = &maps.maps[i];
        String8 path;
        u64 first;
        if (!has_code(m) || (only.size && !Str8Match(m->path, only)) ||
            !Proc_FileAddress(p, maps, m->lo, &path, &first))
            continue;
        RangesMade made = { .asked = asked };
        OwnOf *had = 0;
        for (u32 k = 0; k < kept->count && !asked; k++)
            had = kept->files[k].path == Str8Hash(path) ? &kept->files[k] : had;
        if (had) {
            made.at = had->at;
            made.count = had->count;
        } else {
            Dwarf_Stretches(p, maps, path, asked ? asked->of : 0, range_add, &made);
            if (!asked && kept->count < ArrayCount(kept->files)) {
                CodeRange *at = PushArrayNoZero(Rt_KeptArena(p), CodeRange, made.count + 1);
                MemCopy(at, made.at, made.count * sizeof(CodeRange));
                kept->files[kept->count++] = (OwnOf){ Str8Hash(path), at, made.count };
            }
        }
        u64 last = first + (m->hi - m->lo);
        for (u32 k = 0; k < made.count; k++) {
            CodeRange r = made.at[k];
            if (r.high <= first || r.low >= last)
                continue;
            if (all.count == all.cap) {
                all.cap = Max(2 * all.cap, 1024u);
                all.at = realloc(all.at, all.cap * sizeof(CodeRange));
            }
            all.at[all.count++] =
                (CodeRange){ Max(r.low, first) - first + m->lo, Min(r.high, last) - first + m->lo, r.is };
        }
        if (!had)
            free(made.at);
    }
    CodeRanges out = { PushArrayNoZero(arena, CodeRange, all.count + 1), all.count };
    MemCopy(out.at, all.at, all.count * sizeof(CodeRange));
    free(all.at);
    Sort(out.at, out.count, sizeof(CodeRange), range_cmp, 0);
    return out;
}

CodeRanges Code_OwnRanges(Proc *p, Mappings maps, String8 file, Arena *arena) {
    return ranges_mapped(p, maps, file, 0, arena);
}

CodeRanges Code_LineRanges(Proc *p, Mappings maps, String8 file, CodeLines const *of, Arena *arena, CodeKnown *known,
                           b32 *moved) {
    MemZero(known, sizeof(*known));
    *moved = b_false;
    Asked asked = asked_make(p, maps, of, known, moved);
    if (!of->name.size)
        Dwarf_Lines(p, maps, of, known);
    return known->file ? ranges_mapped(p, maps, file, &asked, arena) : (CodeRanges){ 0 };
}

CodeBy Code_ChunkBy(Look const *look, CodeFrom const *from, u32 chunk) {
    return has_stack(look, chunk) ? (CodeBy)from->by[look->chunks[chunk].stack] : CodeBy_No;
}

b32 Code_SameFile(String8 a, String8 b) {
    return Dwarf_SameFile(a, b);
}

String8 *Code_Files(Look const *look, Proc *p, Arena *arena, u32 *count) {
    return Dwarf_SourceFiles(p, code_files(look, arena), arena, count);
}

u64 Code_FilesMark(Look const *look, u32 named) {
    /* (in whatever order they lie, and a file only once however often it is mapped) */
    Mappings maps = look->maps;
    u64 mark = named * 0xd6e8feb86659fd93ull;
    for (u32 i = 0; i < maps.count; i++) {
        Mapping const *m = &maps.maps[i];
        b32 again = !has_code(m);
        for (u32 k = 0; k < i && !again; k++)
            again = maps.maps[k].executable && maps.maps[k].inode == m->inode && Str8Match(maps.maps[k].path, m->path);
        mark += again ? 0 : Str8Hash(m->path) ^ (m->inode * 0x9e3779b97f4a7c15ull);
    }
    return mark;
}
