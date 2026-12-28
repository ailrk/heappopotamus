/*
 * What a chunk of a Rust program is, by the function of Rust's library that asked for it. All of a list's room is made by
 * RawVec<T>, all that is alone by Box<T>, and the debug info says of both what T is. That is no guess: whatever the program
 * does, it gets its memory through them, and in a program made fast they are still named, among the functions put into others
 * (Dw_Scopes). A pointer says less: a list has its items as one to letters, whatever they are.
 */

#include "heap_dwarf_heap.h"

/* the type a function makes room for, one or a list of them; -1: it says nothing, and who called it may */
internal i64 made_for(DwFile *df, i64 fn, RustRoom *room) {
    String8 const t = Str8Lit("T"), name = df->dies[fn].name;
    i64 in = Dw_Parent(df, fn);
    if (in < 0)
        return -1;
    if (Str8HasPrefix(df->dies[in].name, Str8Lit("RawVec<"))) {
        *room = Rust_List;
        return Dw_TypeFor(df, in, t);
    }
    if (Str8HasPrefix(df->dies[in].name, Str8Lit("RawTable<"))) {
        *room = Rust_Table;
        return Dw_TypeFor(df, in, t);
    }
    /* (Box's are in blocks without a name: alloc::boxed::{impl#0}::new<T>) */
    i64 module = df->dies[in].tag == T_namespace ? Dw_Parent(df, in) : -1;
    if (module < 0 || !Str8Match(df->dies[module].name, Str8Lit("boxed")) ||
        !(Str8HasPrefix(name, Str8Lit("new")) || Str8HasPrefix(name, Str8Lit("try_new"))))
        return -1;
    *room = Str8FindSubstr(name, Str8Lit("slice")) != STR8_NOT_FOUND ? Rust_List : Rust_One;
    return Dw_TypeFor(df, fn, t);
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
    for (i64 up = Dw_Parent(df, at); up >= 0 && df->dies[up].tag != T_compile_unit; up = Dw_Parent(df, at))
        at = up;
    for (u32 k = 0; k < ArrayCount(known); k++)
        if (df->dies[at].tag == T_namespace && Str8Match(df->dies[at].name, Str8C(known[k])))
            return b_true;
    return b_false;
}

/* The program's own crates. A unit is called `src/main.rs/@/shop.1b2c-cgu.0`: the crate's first file, and its name. Cargo builds
 * what is the user's by a path from the workspace, or where it lies on their disk, and what it fetched from its own places. (One
 * without a unit has no code, or no debug info, as many have it for what they fetch: it isn't taken for the program's) */
internal void crates_read(Census *c, DwState *s) {
    static char const *const fetched[] = { "/registry/src/", "/git/checkouts/", "vendor/", "/cargo-vendor-dir/",
                                           "/rustc/",        "/nix/store/",     "/usr/" };
    c->crates = Rt_CacheMake(c->data, 1 << 12);
    for (u32 f = 0; f < s->file_count; f++)
        for (u32 i = 0; i < s->files[f].count; i++) {
            Die const *d = &s->files[f].dies[i];
            usize at = d->rust && d->tag == T_compile_unit ? Str8FindSubstr(d->name, Str8Lit("/@/")) : STR8_NOT_FOUND;
            if (at == STR8_NOT_FOUND)
                continue;
            String8 path = Str8Prefix(d->name, at), crate = Str8Skip(d->name, at + 3);
            usize end = Str8FindSubstr(crate, Str8Lit("."));
            b32 own = end != STR8_NOT_FOUND, found;
            for (u32 k = 0; k < ArrayCount(fetched); k++)
                own = own && Str8FindSubstr(path, Str8C(fetched[k])) == STR8_NOT_FOUND;
            c->has_crates = c->has_crates || own;
            if (own)
                (void)Rt_CacheSlot(&c->crates, Str8Hash(Str8Prefix(crate, end)) | 1, &found);
        }
}

u8 Rust_Whose(Census *c, DwState *s, u32 file, i64 die, Arena *arena, String8 *module) {
    DwFile const *df = &s->files[file];
    ArenaTemp t = ScratchGet(&arena, 1);
    String8 full = Dw_FullName(t.arena, df, die, b_false), name = df->dies[die].name;
    usize own = name.size;
    /* (of a `Box<dyn T>` the path stands in its name) */
    b32 bare = full.size == name.size;
    for (usize i = 0;
         bare && i + 1 < name.size && Str8FindSubstr(Str8Lit("<([&* "), Str8Substr(name, i, i + 1)) == STR8_NOT_FOUND;
         i++)
        if (name.str[i] == ':' && name.str[i + 1] == ':')
            own = name.size - i - 2;
    if (!c->crates.cap)
        crates_read(c, s);
    /* (numbers and tuples are the language's: they are written nowhere) */
    b32 found = b_false;
    *module = Str8Lit("core");
    if (full.size > own + 2) {
        *module = Str8Copy(arena, Str8Prefix(full, full.size - own - 2));
        usize end = Str8FindSubstr(*module, Str8Lit("::"));
        (void)Kept_Has(&c->crates, Str8Hash(end == STR8_NOT_FOUND ? *module : Str8Prefix(*module, end)) | 1, &found);
        found = found || (!c->has_crates && !Rust_IsLibrary(df, die));
    }
    ScratchRelease(t);
    return found ? Whose_Own : Whose_Library;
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
            if (is >= 0) {
                /* (`vec![a, b, c]` asks for its room as for one [T; 3]. It is a list from then on, and may get shorter) */
                i64 row = *room == Rust_One ? Dw_Strip(df, is) : -1;
                if (row >= 0 && df->dies[row].tag == T_array && df->dies[row].type) {
                    is = Dw_At(df, df->dies[row].type);
                    *room = Rust_List;
                }
                return Kind_OfDie(c, s, (u32)(df - s->files), is);
            }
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

internal DwField const *field_of(DwType const *is, char const *name) {
    for (u32 f = 0; f < is->field_count; f++)
        if (Str8Match(is->fields[f].name, Str8C(name)))
            return &is->fields[f];
    return 0;
}

/* a type without its other names; good until another is taken */
internal DwType const *bare_of(Census const *c, u32 file, u32 type) {
    DwType const *types = c->types[file].types;
    return &types[types[type].bare];
}

void Rust_Pointers(Census *c, DwState *s, u32 file, u32 type, u64 off, KindPtr *out, u32 before, u32 count) {
    DwFile *df = &s->files[file];
    i64 die = c->trees[file].die_of[type];
    DwType const is = c->types[file].types[type]; /* (a copy: making a kind may move them) */
    DwField const *len = field_of(&is, "len");
    b32 node = Str8HasPrefix(is.name, Str8Lit("LeafNode<"));
    if (len && bare_of(c, file, len->type)->size != (node ? 2 : 8))
        return; /* (another's, of the same name) */
    if (Str8HasPrefix(is.name, Str8Lit("RawVec<"))) {
        i64 item = Dw_TypeFor(df, die, Str8Lit("T"));
        u32 to = Kind_OfDie(c, s, file, item);
        for (u32 i = before; i < count; i++)
            out[i].to = to;
    } else if (len && (Str8HasPrefix(is.name, Str8Lit("Vec<")) || Str8HasPrefix(is.name, Str8Lit("VecDeque<")))) {
        DwField const *head = field_of(&is, "head");
        u64 cap = 0;
        b32 has_cap = head && Rust_CapAt(df, die, &cap);
        for (u32 i = before; i < count; i++) {
            out[i].len_at = (u32)(off + len->off) + 1;
            out[i].head_at = head ? (u32)(off + head->off) + 1 : 0;
            out[i].cap_at = has_cap ? (u32)(off + cap) + 1 : 0;
        }
    } else if (Str8HasPrefix(is.name, Str8Lit("IntoIter<")) && field_of(&is, "buf") && field_of(&is, "ptr") &&
               field_of(&is, "end")) {
        /* a list that is being used up: from `ptr` to `end` are those that are left */
        for (u32 i = before; i < count; i++) {
            if (out[i].off != off + field_of(&is, "buf")->off) {
                out[i].to = NO_KIND;
                continue;
            }
            out[i].by_places = b_true;
            out[i].len_at = (u32)(off + field_of(&is, "end")->off) + 1;
            out[i].head_at = (u32)(off + field_of(&is, "ptr")->off) + 1;
        }
    } else if (field_of(&is, "strong") && field_of(&is, "weak") && Rust_IsLibrary(df, die)) {
        /* what Rc and Arc lead to: once nobody has it any more, its pointers lead to what may be another's */
        for (u32 i = before; i < count; i++) {
            PtrIf *made = PushStruct(c->data, PtrIf);
            *made =
                (PtrIf){ .too = out[i].when, .off = (u32)(off + field_of(&is, "strong")->off), .size = 4, .bits = ~0u };
            out[i].when = made;
        }
    } else if (Str8HasPrefix(is.name, Str8Lit("RawTable<")) && field_of(&is, "table")) {
        /* a hash table: its pointer is to the marks of its places, and the items lie before those, the first last */
        DwField const *in = field_of(&is, "table");
        DwType const inner = *bare_of(c, file, in->type);
        DwField const *marks = field_of(&inner, "ctrl"), *items = field_of(&inner, "items"),
                      *mask = field_of(&inner, "bucket_mask");
        i64 item = Dw_TypeFor(df, die, Str8Lit("T"));
        u32 to = Kind_OfDie(c, s, file, item);
        for (u32 i = before; i < count; i++) {
            if (!marks || !items || !mask || out[i].off != off + in->off + marks->off)
                continue;
            out[i].to = to;
            out[i].table = b_true;
            out[i].len_at = (u32)(off + in->off + items->off) + 1;
            out[i].head_at = (u32)(off + in->off + mask->off) + 1;
        }
    } else if (Str8HasPrefix(is.name, Str8Lit("alloc::boxed::Box<[")) && field_of(&is, "length")) {
        for (u32 i = before; i < count; i++)
            out[i].len_at = (u32)(off + field_of(&is, "length")->off) + 1;
    } else if (Str8HasPrefix(is.name, Str8Lit("MaybeUninit<"))) {
        for (u32 i = before; i < count; i++)
            out[i].left = b_true;
    } else if (Str8HasPrefix(is.name, Str8Lit("OnceLock<")) && Rust_IsLibrary(df, die)) {
        /* (what is in it stays there) */
        for (u32 i = before; i < count; i++)
            out[i].left = b_false;
    } else if (Str8HasPrefix(is.name, Str8Lit("Slot<")) && field_of(&is, "msg") && field_of(&is, "state") &&
               field_of(&is, "state")->off % 8 == 0 && Rust_IsLibrary(df, die)) {
        /* a channel's: it says whether something was written there, and whether it was received since */
        enum {
            WRITTEN = 1 /* (and 2: received; 4: to be freed) */
        };
        for (u32 i = before; i < count; i++) {
            PtrIf *made = PushStruct(c->data, PtrIf);
            *made = (PtrIf){
                .too = out[i].when, .off = (u32)(off + field_of(&is, "state")->off), .size = 8, .is = { .is = WRITTEN }
            };
            out[i].when = made;
            out[i].left = b_false;
            /* (and `maybe` stays: of two channels whose messages are the same in memory a compiler may make one, and then this
             * may be the other's type. Who asked for a list's memory knows its own) */
        }
    } else if (len && node) {
        /* a node of a map's tree: only so many of its keys and values are there */
        for (u32 i = before; i < count; i++)
            for (u32 f = 0; f < is.field_count; f++) {
                DwType const *row = bare_of(c, file, is.fields[f].type);
                u64 from = off + is.fields[f].off;
                if (row->kind != DwType_Array || !row->count || out[i].off < from || out[i].off >= from + row->size)
                    continue;
                PtrIf *made = PushStruct(c->data, PtrIf);
                *made = (PtrIf){ .too = out[i].when,
                                 .off = (u32)(off + len->off),
                                 .size = 2,
                                 .below = (u32)((out[i].off - from) / (row->size / row->count)) + 1 };
                out[i].when = made;
                out[i].maybe = out[i].left = b_false;
            }
    }
}
