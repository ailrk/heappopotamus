/*
 * Which lines chunks come from, and which chunks come from a line (heap_code.h). What a return address means in the source is debug
 * info's to say (Dwarf_Places); here a stack is put together from it, and stacks are weighed against each other.
 */

#define _GNU_SOURCE
#include "heap_code.h"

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

/* the places of a stack, from the allocator out; at most DEEP */
internal u32 stack_places(Look const *look, Proc *p, u32 id, Arena *arena, StackPlace *out) {
    Stack stack = Model_Stack(look->model, id);
    u32 count = 0;
    b32 handed_on = b_true;
    for (u32 i = 0; i < stack.nframes; i++) {
        CodePlace const *at;
        /* (a return address: the call is before it) */
        u32 n = stack.frames[i] ? Dwarf_Places(p, look->maps, stack.frames[i] - 1, arena, &at) : 0;
        if (n && is_tap(look, p, stack.frames[i] - 1))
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
        deep[i] = stack_places(look, p, stacks[i].id, t.arena, all);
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

void Code_From(Look const *look, Proc *p, CodeLines const *of, Arena *arena, CodeFrom *out) {
    MemZero(out, sizeof(*out));
    for (u32 i = 0; i < look->count; i++)
        if (has_stack(look, i))
            out->stack_count = Max(out->stack_count, look->chunks[i].stack + 1);
    out->by = PushArray(arena, u8, out->stack_count + 1);
    b32 by_name = b_false;
    if (of->name.size) {
        Dwarf_Lines(p, look->maps, of, &out->known);
        out->moved = !out->known.named_there && !out->known.inside && out->known.elsewhere && !out->known.several;
        /* (with others of that name in the file, the lines say which) */
        by_name = out->moved || (out->known.named_there && !out->known.elsewhere);
    }
    ArenaTemp t = ScratchGet(&arena, 1);
    u8 *asked = PushArray(t.arena, u8, out->stack_count + 1);
    for (u32 i = 0; i < look->count; i++) {
        u32 id = look->chunks[i].stack;
        if (!has_stack(look, i) || asked[id])
            continue;
        asked[id] = 1;
        StackPlace all[DEEP];
        u32 deep = stack_places(look, p, id, t.arena, all);
        b32 nearer = b_false;
        for (u32 k = 0; k < deep && !out->by[id]; k++) {
            CodePlace const *is = &all[k].is;
            b32 here = by_name ? Str8Match(is->name, of->name)
                               : !of->line0 || (is->line >= of->line0 && is->line <= of->line1);
            if (here && Dwarf_SameFile(is->file, of->file)) {
                out->by[id] = nearer ? CodeBy_Through : CodeBy_Here;
                out->any = b_true;
            }
            nearer = nearer || (is->own && !all[k].wrapper);
        }
    }
    ScratchRelease(t);
    if (!out->any && !of->name.size)
        Dwarf_Lines(p, look->maps, of, &out->known);
}

CodeBy Code_ChunkBy(Look const *look, CodeFrom const *from, u32 chunk) {
    return has_stack(look, chunk) ? (CodeBy)from->by[look->chunks[chunk].stack] : CodeBy_No;
}

b32 Code_SameFile(String8 a, String8 b) {
    return Dwarf_SameFile(a, b);
}

/* a file of the program with code in it; heappopotamus' own isn't */
internal b32 has_code(Mapping const *m) {
    return m->inode && m->executable && !Str8HasPrefix(Str8PathBase(m->path), TAP_NAME);
}

String8 *Code_Files(Look const *look, Proc *p, Arena *arena, u32 *count) {
    Mappings maps = { .maps = PushArray(arena, Mapping, look->maps.count + 1) };
    for (u32 i = 0; i < look->maps.count; i++) {
        Mapping const *m = &look->maps.maps[i];
        b32 again = !has_code(m);
        for (u32 k = 0; k < maps.count && !again; k++)
            again = maps.maps[k].inode == m->inode && Str8Match(maps.maps[k].path, m->path);
        if (!again)
            maps.maps[maps.count++] = *m;
    }
    return Dwarf_SourceFiles(p, maps, arena, count);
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
