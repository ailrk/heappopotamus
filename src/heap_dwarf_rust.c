/*
 * What a chunk of a Rust program is, by the function of Rust's library that asked for it. All of a list's room is made by
 * RawVec<T>, all that is alone by Box<T>, and the debug info says of both what T is. That is no guess: whatever the program
 * does, it gets its memory through them, and in a program made fast they are still named, among the functions put into others
 * (Dw_Scopes). A pointer says less: a list has its items as one to letters, whatever they are.
 */

#include "heap_dwarf_heap.h"

/* what an entry is written in: a struct for its functions, the module of a struct; -1: none */
internal i64 parent_of(DwFile const *df, i64 i) {
    u32 depth = df->dies[i].depth;
    while (depth && --i >= 0)
        if (df->dies[i].depth < depth)
            return i;
    return -1;
}

i64 Rust_TypeFor(DwFile *df, i64 i, String8 param) {
    for (u32 k = (u32)i + 1; k < df->count && df->dies[k].depth > df->dies[i].depth; k++)
        if (df->dies[k].tag == T_type_param && df->dies[k].depth == df->dies[i].depth + 1 && df->dies[k].type &&
            Str8Match(df->dies[k].name, param))
            return Dw_At(df, df->dies[k].type);
    return -1;
}

/* the type a function makes room for, one or a list of them; -1: it says nothing, and who called it may */
internal i64 made_for(DwFile *df, i64 fn, RustRoom *room) {
    String8 const t = Str8Lit("T"), name = df->dies[fn].name;
    i64 in = parent_of(df, fn);
    if (in < 0)
        return -1;
    if (Str8HasPrefix(df->dies[in].name, Str8Lit("RawVec<"))) {
        *room = Rust_List;
        return Rust_TypeFor(df, in, t);
    }
    if (Str8HasPrefix(df->dies[in].name, Str8Lit("RawTable<"))) {
        *room = Rust_Table;
        return Rust_TypeFor(df, in, t);
    }
    /* (Box's are in blocks without a name: alloc::boxed::{impl#0}::new<T>) */
    i64 module = df->dies[in].tag == T_namespace ? parent_of(df, in) : -1;
    if (module < 0 || !Str8Match(df->dies[module].name, Str8Lit("boxed")) ||
        !(Str8HasPrefix(name, Str8Lit("new")) || Str8HasPrefix(name, Str8Lit("try_new"))))
        return -1;
    *room = Str8FindSubstr(name, Str8Lit("slice")) != STR8_NOT_FOUND ? Rust_List : Rust_One;
    return Rust_TypeFor(df, fn, t);
}

/* Rust's library itself comes without its types in the debug info: what of it is known are its functions' names. These make a
 * text, and nothing else */
internal b32 makes_text(String8 name) {
    static char const *const known[] = { "alloc::fmt::format::format_inner", "std::path::Path::join",
                                         "std::path::Path::_join", "std::path::Path::to_path_buf",
                                         "alloc::string::String::clone" };
    for (u32 i = 0; i < ArrayCount(known); i++)
        if (Str8Match(name, Str8C(known[i])))
            return b_true;
    return b_false;
}

/* the kind of Rust's letters, from any file of the program's that has them */
internal u32 letters(Census *c, DwState *s) {
    u32 kind = NO_KIND;
    for (u32 f = 0; f < s->file_count && !c->letters; f++)
        for (u32 i = 0; i < s->files[f].count && kind == NO_KIND; i++)
            if (s->files[f].dies[i].rust && s->files[f].dies[i].tag == T_base &&
                Str8Match(s->files[f].dies[i].name, Str8Lit("u8")))
                kind = Kind_OfDie(c, s, f, i);
    if (!c->letters)
        c->letters = kind + 1 ? kind + 2 : 1;
    return c->letters > 1 ? c->letters - 2 : NO_KIND;
}

/* Is a function of Rust's own library, or not Rust at all? Past one that isn't nobody is asked: a list may have an allocator of
 * its own, and what that asks for is no list */
internal b32 of_library(DwFile const *df, i64 fn) {
    return !df->dies[fn].rust || Rust_IsLibrary(df, fn);
}

b32 Rust_IsLibrary(DwFile const *df, i64 i) {
    static char const *const known[] = { "alloc", "core", "std", "hashbrown" };
    i64 at = i;
    for (i64 up = parent_of(df, at); up >= 0 && df->dies[up].tag != T_compile_unit; up = parent_of(df, at))
        at = up;
    for (u32 k = 0; k < ArrayCount(known); k++)
        if (df->dies[at].tag == T_namespace && Str8Match(df->dies[at].name, Str8C(known[k])))
            return b_true;
    return b_false;
}

u32 Rust_MadeAt(Census *c, DwState *s, DwHeap const *heap, u32 chunk, RustRoom *room) {
    enum {
        FRAMES = 16,
        SCOPES = 64
    };
    Stack frames = { .nframes = 1, .frames = { heap->sites[heap->site[chunk]].pc } };
    if (heap->model)
        frames = Model_Stack(heap->model, heap->chunks[chunk].stack);
    for (u32 up = 0; up < Min(frames.nframes, (u32)FRAMES); up++) {
        DwFile *df;
        i64 scopes[SCOPES];
        u32 deep = Makers_FunctionsAt(s, heap, frames.frames[up], &df, scopes, SCOPES);
        for (u32 i = 0; i < deep; i++) {
            i64 is = made_for(df, scopes[i], room);
            if (is >= 0)
                return Kind_OfDie(c, s, (u32)(df - s->files), is);
            if (!of_library(df, scopes[i]))
                return NO_KIND;
        }
        /* (the library as Rust's own releases have it says its lines, and no types; as Linux distributions build it, nothing) */
        ArenaTemp t = ScratchGet(&c->data, 1);
        b32 text = makes_text(Proc_Symbol(heap->p, heap->maps, frames.frames[up], t.arena).name);
        ScratchRelease(t);
        if (text) {
            *room = Rust_List;
            return letters(c, s);
        }
    }
    return NO_KIND;
}
