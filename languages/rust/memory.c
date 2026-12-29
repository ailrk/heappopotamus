/*
 * What a chunk of a Rust program is, by the function of Rust's library that asked for it. All of a list's room is made by
 * RawVec<T>, all that is alone by Box<T>, and the debug info says of both what T is. That is no guess: whatever the program
 * does, it gets its memory through them, and in a program made fast they are still named, among the functions put into others
 * (Dw_Scopes). A pointer says less: a list has its items as one to letters, whatever they are.
 */

#include "rust.h"

/* what is kept while a census lasts */
typedef struct {
    u32 letters;    /* the kind of Rust's letters, + 2; 1: the program has none; 0: not looked for yet */
    RtCache crates; /* by their names, hashed: whose (Rust_Whose); no room: not looked for yet */
    RtCache found;  /* what was found out of functions and types (KeptOf) */
} Kept;

internal Kept *kept(Census *c) {
    return Census_Kept(c, &Language_Rust, sizeof(Kept));
}

/* the type a function makes room for, one or a list of them; -1: it says nothing, and who called it may */
internal i64 made_for(DwFile *df, i64 fn, Room *room) {
    String8 const t = Str8Lit("T"), name = Die_Name(df, fn);
    i64 in = Dw_Parent(df, fn);
    if (in < 0)
        return -1;
    if (Str8HasPrefix(Die_Name(df, in), Str8Lit("RawVec<"))) {
        *room = Room_List;
        return Dw_TypeFor(df, in, t);
    }
    if (Str8HasPrefix(Die_Name(df, in), Str8Lit("RawTable<"))) {
        *room = Room_Table;
        return Dw_TypeFor(df, in, t);
    }
    /* (Box's are in blocks without a name: alloc::boxed::{impl#0}::new<T>) */
    i64 module = Die_Tag(df, in) == T_namespace ? Dw_Parent(df, in) : -1;
    if (module < 0 || !Str8Match(Die_Name(df, module), Str8Lit("boxed")) ||
        !(Str8HasPrefix(name, Str8Lit("new")) || Str8HasPrefix(name, Str8Lit("try_new"))))
        return -1;
    *room = Str8FindSubstr(name, Str8Lit("slice")) != STR8_NOT_FOUND ? Room_List : Room_One;
    return Dw_TypeFor(df, fn, t);
}

/* Rust's library itself comes without its types in the debug info: what of it is known are its functions' names. These make a
 * text, and nothing else */
internal b32 makes_text(String8 name) {
    static char const *const known[] = { "alloc::fmt::format::format_inner", "std::path::Path::join",
                                         "std::path::Path::_join",           "std::path::Path::to_path_buf",
                                         "std::path::PathBuf::_push",        "std::fs::ReadDir::next",
                                         "alloc::string::String::clone" };
    for (u32 i = 0; i < ArrayCount(known); i++)
        if (Str8Match(name, Str8C(known[i])))
            return b_true;
    return b_false;
}

/* the kind of Rust's letters, from any file of the program's that has them */
internal u32 letters(Census *c, DwState *s) {
    Kept *k = kept(c);
    u32 kind = NO_KIND;
    for (u32 f = 0; f < Dw_FileCount(s) && !k->letters; f++) {
        DwFile *df = Dw_FileAt(s, f);
        for (i64 i = Die_From(df, 0, T_base, 0); i >= 0 && kind == NO_KIND; i = Die_From(df, i + 1, T_base, 0))
            if (Die_Is(df, i, &Language_Rust) && Str8Match(Die_Name(df, i), Str8Lit("u8")))
                kind = Kind_OfDie(c, s, f, i);
    }
    if (!k->letters)
        k->letters = kind + 1 ? kind + 2 : 1;
    return k->letters > 1 ? k->letters - 2 : NO_KIND;
}

/* Is a function of Rust's own library, or not Rust at all? Past one that isn't nobody is asked: a list may have an allocator of
 * its own, and what that asks for is no list */
internal b32 of_library(DwFile const *df, i64 fn) {
    return !Die_Is(df, fn, &Language_Rust) || Rust_IsLibrary(df, fn);
}

b32 Rust_IsLibrary(DwFile const *df, i64 i) {
    static char const *const known[] = { "alloc", "core", "std", "hashbrown" };
    i64 at = i;
    for (i64 up = Dw_Parent(df, at); up >= 0 && Die_Tag(df, up) != T_compile_unit; up = Dw_Parent(df, at))
        at = up;
    for (u32 k = 0; k < ArrayCount(known); k++)
        if (Die_Tag(df, at) == T_namespace && Str8Match(Die_Name(df, at), Str8C(known[k])))
            return b_true;
    return b_false;
}

/* Whose a crate is, by where it lies on the disk: cargo keeps what it fetched in places of its own. Two things say it:
 *   a function under the crate's name: the file it is written in. All builds have it, but a crate of types alone has none;
 *   a unit, `src/main.rs/@/shop.1b2c-cgu.0`: the crate's first file, and its name. `cargo build` leaves the name out
 *   (it builds incrementally), and a crate whose functions were all put into others has no unit.
 * One place that is the user's is enough: nobody writes into a crate that was fetched */
enum {
    Crate_Own = 1,
    Crate_Fetched = 2,
};

/* a crate's or a folder's name as both have it: `md-5` is md5 */
internal String8 bare_name(Arena *arena, String8 name) {
    String8 out = { PushArrayNoZero(arena, u8, name.size + 1), 0 };
    for (usize i = 0; i < name.size; i++)
        if (name.str[i] != '-' && name.str[i] != '_')
            out.str[out.size++] = name.str[i];
    return out;
}

/* What a file says of the crate that a function in it stands under; 0: nothing. A macro of another crate writes functions, too,
 * and those lie in that one's file: so a fetched file has to be in a folder of the crate's name */
internal u64 place_says(String8 path, String8 crate, b32 by_function) {
    static char const *const fetched[] = { "/registry/src/", "/git/checkouts/",    "vendor/",
                                           "/rustlib/src/",  "/cargo-vendor-dir/", "/rustc/",
                                           "/rust/deps/",    "/nix/store/",        "/usr/" };
    usize built = Str8FindSubstr(path, Str8Lit("/build/"));
    if (!path.size ||
        (built != STR8_NOT_FOUND && Str8FindSubstr(Str8Skip(path, built), Str8Lit("/out/")) != STR8_NOT_FOUND))
        return 0; /* (a build script wrote it, into the workspace, whosever it is) */
    for (u32 k = 0; k < ArrayCount(fetched); k++) {
        usize at = Str8FindSubstr(path, Str8C(fetched[k]));
        if (at == STR8_NOT_FOUND)
            continue;
        ArenaTemp t = ScratchGet(0, 0);
        b32 its = !by_function || Str8FindSubstr(bare_name(t.arena, Str8Skip(path, at + Str8C(fetched[k]).size)),
                                                 bare_name(t.arena, crate)) != STR8_NOT_FOUND;
        ScratchRelease(t);
        return its ? Crate_Fetched : 0;
    }
    return Crate_Own;
}

internal void crates_read(Census *c, DwState *s) {
    ArenaTemp t = ScratchGet(0, 0);
    RtCache *crates = &kept(c)->crates;
    *crates = Rt_CacheMake(Census_Arena(c), 1 << 12);
    RtCache asked = Rt_CacheMake(t.arena, 1 << 17); /* a crate, and a file: many functions are in one */
    for (u32 f = 0; f < Dw_FileCount(s); f++) {
        DwFile *df = Dw_FileAt(s, f);
        String8 crate = { 0 };
        i64 unit = 0;
        for (i64 i = 0; i < Die_Count(df); i++) {
            b32 found, known;
            if (!Die_Is(df, i, &Language_Rust))
                continue;
            if (Die_Tag(df, i) == T_compile_unit) {
                unit = i;
                usize at = Str8FindSubstr(Die_Name(df, i), Str8Lit("/@/"));
                String8 its = at == STR8_NOT_FOUND ? Str8(0, 0) : Str8Skip(Die_Name(df, i), at + 3);
                usize end = Str8FindSubstr(its, Str8Lit("."));
                u64 *slot =
                    end == STR8_NOT_FOUND ? 0 : Rt_CacheSlot(crates, Str8Hash(Str8Prefix(its, end)) | 1, &found);
                if (slot)
                    *slot |= place_says(Str8Prefix(Die_Name(df, i), at), Str8Prefix(its, end), b_false);
            }
            if (Die_Depth(df, i) <= 1)
                crate = Die_Tag(df, i) == T_namespace ? Die_Name(df, i) : Str8(0, 0);
            if (Die_Tag(df, i) != T_subprogram || !crate.size)
                continue;
            u32 line, in_file = Die_DeclaredAt(df, i, &line);
            if (!line)
                continue;
            u64 *slot = Rt_CacheSlot(crates, Str8Hash(crate) | 1, &found);
            if (!slot || *slot & Crate_Own)
                continue;
            u64 file = (Str8Hash(crate) ^ ((u64)unit << 32 | in_file)) * 0x9e3779b97f4a7c15ull + f;
            if (Rt_CacheSlot(&asked, file | 1, &known) && known)
                continue;
            ArenaTemp of = ScratchGet(&t.arena, 1);
            *slot |= place_says(Dw_DeclaredIn(Census_Proc(c), df, i, of.arena), crate, b_true);
            ScratchRelease(of);
        }
    }
    ScratchRelease(t);
}

/* the crate a module is in, and whose that is (Crate_); 0: the debug info doesn't say */
internal u64 crate_of(Census *c, String8 module, String8 *crate) {
    usize end = Str8FindSubstr(module, Str8Lit("::"));
    *crate = end == STR8_NOT_FOUND ? module : Str8Prefix(module, end);
    b32 found;
    u64 *says = Kept_Has(&kept(c)->crates, Str8Hash(*crate) | 1, &found);
    return found ? *says : 0;
}

internal void Rust_Whose(Census *c, DwState *s, u32 file, i64 die, Kind *kind) {
    DwFile const *df = Dw_FileAt(s, file);
    ArenaTemp t = Census_Scratch(c);
    String8 full = Dw_FullName(t.arena, df, die, b_false), name = Die_Name(df, die);
    usize own = name.size;
    /* (of a `Box<dyn T>` the path stands in its name) */
    b32 bare = full.size == name.size;
    for (usize i = 0;
         bare && i + 1 < name.size && Str8FindSubstr(Str8Lit("<([&* "), Str8Substr(name, i, i + 1)) == STR8_NOT_FOUND;
         i++)
        if (name.str[i] == ':' && name.str[i + 1] == ':')
            own = name.size - i - 2;
    if (!kept(c)->crates.cap)
        crates_read(c, s);
    /* (numbers and tuples are the language's: they are written nowhere) */
    kind->whose = Whose_Library;
    kind->module = Str8Lit("core");
    if (full.size > own + 2) {
        kind->module = Str8Copy(Census_Arena(c), Str8Prefix(full, full.size - own - 2));
        /* (one that nobody tells of is taken for the program's: one's own types are missed sooner than a library's. Rust_Told) */
        String8 crate;
        u64 says = crate_of(c, kind->module, &crate);
        if (!Rust_IsLibrary(df, die) && (says & Crate_Own || !says)) {
            kind->whose = Whose_Own;
            kind->whose_unsaid = !says;
        }
    }
    ScratchRelease(t);
}

internal String8 Rust_Told(Census *c, Arena *arena) {
    enum {
        NAMED = 5
    };
    if (!kept(c)->crates.cap)
        return Str8(0, 0);
    String8 names[NAMED], crate;
    u32 count = 0;
    ArenaTemp t = ScratchGet(&arena, 1);
    String8 all = { 0 };
    for (u32 k = 0; k < Kind_Count(c); k++) {
        Kind const *is = Kind_At(c, k);
        if (!is->whose_unsaid || !is->count)
            continue;
        crate_of(c, is->module, &crate);
        b32 had = b_false;
        for (u32 i = 0; i < Min(count, (u32)NAMED); i++)
            had = had || Str8Match(names[i], crate);
        if (had)
            continue;
        if (count < NAMED) {
            names[count] = crate;
            all = Str8F(t.arena, "%.*s%s%.*s", Str8Expand(all), count ? ", " : "", Str8Expand(crate));
        } else if (count == NAMED)
            all = Str8F(t.arena, "%.*s and others", Str8Expand(all));
        count++;
    }
    String8 told =
        Str8F(arena, "the program's own are the crates that lie elsewhere than where cargo keeps what it fetched%s%.*s",
              count ? ". Where these lie the debug info doesn't say, they may be a library's: " : "", Str8Expand(all));
    ScratchRelease(t);
    return told;
}

/* ---- one function for several types ----
 *
 * Whose a function of generic code really is, in an optimized Rust program. `RawVec<Sent>::grow_one` and
 * `RawVec<Cut>::grow_one` are the same to the byte if a Sent is as big as a Cut: then the compiler keeps one of the two,
 * and the debug info has the name of that one only. Who asked for memory through it may have asked for the other.
 *
 * Who called it knows: code that isn't made for that type has no such twin, and what was put into it from generic code stands
 * there under its own type. So the stack is gone up to the first such code; each on the way that says a type of the same size
 * in that one's place is believed over what lies further in. If nobody says anything, and the program has another type that
 * might be meant, nobody knows.
 *
 * Not seen: two functions that are written out, each for its type, and still come out the same, `fn a() -> Box<A>` and
 * `fn b() -> Box<B>`. Nothing in the program tells of the one that is gone.
 */

enum {
    PARAMS = 12
};

/* a type with its path; of a row, what it is a row of */
internal String8 path_of(Arena *arena, DwFile *df, i64 *type) {
    *type = Dw_Strip(df, *type);
    for (u32 guard = 0; *type >= 0 && Die_Tag(df, *type) == T_array && Die_Type(df, *type) >= 0 && guard < 8; guard++)
        *type = Dw_Strip(df, Die_Type(df, *type));
    return *type < 0 ? Str8(0, 0) : Dw_FullName(arena, df, *type, b_false);
}

/* what a function is made for: its own parameters, and those of the type it is written in */
typedef struct {
    i64 type[PARAMS];
    String8 path[PARAMS];
    b32 is_t[PARAMS]; /* it is called T */
    u32 count;
} Params;

internal void params_add(Params *out, Arena *arena, DwFile *df, i64 of) {
    for (i64 k = Die_Child(df, of); k >= 0; k = Die_Next(df, k)) {
        if (Die_Tag(df, k) != T_type_param || Die_Type(df, k) < 0 || out->count == PARAMS)
            continue;
        i64 type = Die_Type(df, k);
        String8 path = path_of(arena, df, &type);
        if (!path.size)
            continue;
        out->type[out->count] = type;
        out->path[out->count] = path;
        out->is_t[out->count++] = Str8Match(Die_Name(df, k), Str8Lit("T"));
    }
}

/* What is kept of an entry of a file: one number for each question */
typedef enum {
    Kept_Optimized = 1, /* a unit: is it? */
    Kept_Merged,        /* a generic type: may functions of it be several's? */
    Kept_Params,        /* a function: what it is made for */
    Kept_Rival,         /* a type: is there one that may be meant in its place? */
    Kept_RivalList,
} KeptOf;
internal u64 *kept_of(Census *c, DwState *s, DwFile *df, KeptOf what, i64 of, b32 *found) {
    RtCache *all = &kept(c)->found;
    if (!all->cap)
        *all = Rt_CacheMake(Census_Arena(c), 1 << 16);
    return Rt_CacheSlot(all, ((u64)what << 8 | (u64)Dw_FileNumber(s, df)) << 40 | (u64)of, found);
}

internal Params const *params_of(Census *c, DwState *s, DwFile *df, i64 fn) {
    b32 found;
    u64 *slot = kept_of(c, s, df, Kept_Params, fn, &found);
    if (found)
        return (Params const *)*slot;
    Params *out = PushStruct(Census_Arena(c), Params);
    params_add(out, Census_Arena(c), df, fn);
    for (i64 in = Dw_Parent(df, fn); in >= 0 && Die_Tag(df, in) != T_compile_unit; in = Dw_Parent(df, in))
        if (Die_Tag(df, in) != T_namespace)
            params_add(out, Census_Arena(c), df, in); /* (a closure's is the function it is written in) */
    if (slot)
        *slot = (u64)out;
    return out;
}

/* is a name in another one, whole: `a::Item` in `Vec<a::Item, Global>`, and not in `Vec<a::Items>`? */
internal b32 has_word(String8 all, String8 word) {
    for (usize from = 0; word.size && from + word.size <= all.size;) {
        usize at = Str8FindSubstr(Str8Skip(all, from), word);
        if (at == STR8_NOT_FOUND)
            return b_false;
        at += from;
        u8 before = at ? all.str[at - 1] : ' ', after = at + word.size < all.size ? all.str[at + word.size] : ' ';
        b32 inside = before == ':' || before == '_' || (before >= '0' && before <= '9') ||
                     ((before | 32) >= 'a' && (before | 32) <= 'z') || after == ':' || after == '_' || after == '<' ||
                     (after >= '0' && after <= '9') || ((after | 32) >= 'a' && (after | 32) <= 'z');
        if (!inside)
            return b_true;
        from = at + 1;
    }
    return b_false;
}

/* Does a function made for these say a type: is it one of them or in one, or is all that it is made for? Counter<Channel<Sent>>
 * is said by who is made for Sent */
internal b32 is_said(String8 type, Params const *by, u32 depth) {
    for (u32 i = 0; i < by->count; i++)
        if (has_word(by->path[i], type))
            return b_true;
    usize open = Str8FindByte(type, '<');
    if (open == STR8_NOT_FOUND || depth > 8)
        return b_false;
    b32 any = b_false;
    i32 deep = 0;
    for (usize i = open + 1, from = i; i < type.size; i++) {
        u8 ch = type.str[i];
        b32 ends = !deep && (ch == ',' || ch == '>');
        if (ends) {
            String8 its = Str8Trim(Str8Substr(type, from, i));
            /* (who makes its room, and hashes, goes without saying) */
            if (!Str8HasPrefix(its, Str8Lit("alloc::alloc::")) && !Str8HasPrefix(its, Str8Lit("std::hash::"))) {
                if (!is_said(its, by, depth + 1))
                    return b_false;
                any = b_true;
            }
            from = i + 1;
        }
        if (ch == '>' && type.str[i - 1] != '-' && deep-- == 0)
            break;
        deep += ch == '<' || ch == '(' || ch == '[';
        deep -= ch == ')' || ch == ']';
    }
    return any;
}

/* another type of the same generic one, as big: the one that `by` says, or (0) any; -1: none */
internal i64 rival_of(Arena *arena, DwFile *df, i64 type, Params const *by) {
    usize open = Str8FindByte(Die_Name(df, type), '<');
    if (open == STR8_NOT_FOUND || Die_Tag(df, type) != T_struct)
        return -1;
    String8 begins = Str8Prefix(Die_Name(df, type), open + 1);
    for (i64 i = Die_From(df, 0, T_struct, 0); i >= 0; i = Die_From(df, i + 1, T_struct, 0)) {
        if (Die_Size(df, i) == Die_Size(df, type) && !Die_IsDeclared(df, i) && Str8HasPrefix(Die_Name(df, i), begins) &&
            !Str8Match(Die_Name(df, i), Die_Name(df, type)) &&
            (!by || is_said(Dw_FullName(arena, df, i, b_false), by, 0)))
            return i;
    }
    return -1;
}

/* May a function be one of several? Of one that is written in a generic type, `push` of Worker<Message>, not if the program has
 * no other Worker of something as big */
internal b32 may_be_merged(Census *c, DwState *s, DwFile *df, i64 fn) {
    i64 in = Dw_Parent(df, fn);
    usize open = in >= 0 && Die_Tag(df, in) == T_struct ? Str8FindByte(Die_Name(df, in), '<') : STR8_NOT_FOUND;
    u64 size = open == STR8_NOT_FOUND ? 0 : Dw_Size(df, Dw_TypeFor(df, in, Str8Lit("T")));
    if (!size)
        return b_true;
    b32 found;
    u64 unkept, *slot = kept_of(c, s, df, Kept_Merged, in, &found);
    if (found)
        return (b32)*slot;
    slot = slot ? slot : &unkept;
    *slot = 0;
    String8 begins = Str8Prefix(Die_Name(df, in), open + 1);
    for (i64 i = Die_From(df, 0, T_struct, 0); i >= 0 && !*slot; i = Die_From(df, i + 1, T_struct, 0))
        *slot = Str8HasPrefix(Die_Name(df, i), begins) && !Str8Match(Die_Name(df, i), Die_Name(df, in)) &&
                Dw_Size(df, Dw_TypeFor(df, i, Str8Lit("T"))) == size;
    return (b32)*slot;
}

/* has the program lists of another type that is as big? */
internal b32 has_rival_list(DwFile *df, i64 type) {
    u64 size = Dw_Size(df, type);
    for (i64 i = Die_From(df, 0, T_struct, 0); i >= 0; i = Die_From(df, i + 1, T_struct, 0)) {
        if (!Str8HasPrefix(Die_Name(df, i), Str8Lit("RawVec<")))
            continue;
        i64 of = Dw_Strip(df, Dw_TypeFor(df, i, Str8Lit("T")));
        if (of >= 0 && of != type && Dw_Size(df, of) == size && !Str8Match(Die_Name(df, of), Die_Name(df, type)))
            return b_true;
    }
    return b_false;
}

/* Is a function's unit optimized? If not, each parameter has a place on the stack that it keeps, and nothing was merged */
internal b32 is_optimized(Census *c, DwState *s, DwFile *df, i64 fn) {
    i64 unit = fn;
    while (unit >= 0 && Die_Tag(df, unit) != T_compile_unit)
        unit = Dw_Parent(df, unit);
    if (unit < 0)
        return b_false;
    b32 found;
    u64 unkept, *slot = kept_of(c, s, df, Kept_Optimized, unit, &found);
    if (found)
        return (b32)*slot;
    slot = slot ? slot : &unkept;
    *slot = Dw_IsOptimized(df, unit);
    return (b32)*slot;
}

/* has it another type that may be meant? */
internal b32 has_rival(Census *c, DwState *s, DwFile *df, i64 type, b32 list) {
    b32 found;
    u64 unkept, *slot = kept_of(c, s, df, list ? Kept_RivalList : Kept_Rival, type, &found);
    slot = slot ? slot : &unkept;
    if (!found)
        *slot = list ? has_rival_list(df, type) : rival_of(Census_Arena(c), df, type, 0) >= 0;
    return (b32)*slot;
}

/* where the question stands, going up the stack */
typedef struct {
    i64 is; /* the type, as far as is known */
    String8 path;
    b32 told; /* it is sure: what says it stands in code that is made for no type, or not for this one */
    b32 lost; /* somebody who isn't made for it called, and says nothing */
} Asked;

/* The functions of one frame, from `from` out. In it `said`: it was already named further in, in the same code */
internal void ask_frame(Census *c, DwState *s, Arena *arena, DwFile *df, Asked *ask, i64 const *scopes, u32 from,
                        u32 deep, b32 said) {
    for (u32 i = from; i < deep && !ask->told && !ask->lost; i++) {
        Params const *by = params_of(c, s, df, scopes[i]);
        b32 library = Rust_IsLibrary(df, scopes[i]);
        if (by->count && is_said(ask->path, by, 0)) {
            said = b_true;
            continue;
        }
        if (!by->count || !library) {
            ask->told = said;
            ask->lost = !said;
            continue;
        }
        if (said)
            continue; /* (`collect<Map<..>>`, around what makes the list) */
        i64 other = -1;
        for (u32 k = 0; k < by->count && other < 0; k++)
            if (by->is_t[k] && Dw_Size(df, by->type[k]) == Dw_Size(df, ask->is))
                other = by->type[k];
        other = other < 0 && has_rival(c, s, df, ask->is, b_false) ? rival_of(arena, df, ask->is, by) : other;
        if (other < 0)
            continue;
        ask->is = other;
        ask->path = path_of(arena, df, &ask->is);
        said = b_true;
    }
    ask->told = ask->told || (said && deep && !may_be_merged(c, s, df, scopes[deep - 1]));
}

/* The type that memory was asked for, where a function of frame `at` says `made`. list: it is room for some. -1: nobody knows */
internal i64 meant_by(Census *c, DwState *s, DwHeap const *heap, Stack const *frames, u32 at, i64 made, b32 list) {
    enum {
        FRAMES = 24,
        SCOPES = 64
    };
    DwFile *df, *in;
    i64 scopes[SCOPES];
    u32 deep = Makers_FunctionsAt(s, heap, frames->frames[at], &df, scopes, SCOPES), named = 0;
    if (!deep || made < 0)
        return made;
    ArenaTemp t = Census_Scratch(c);
    Asked ask = { .is = made };
    ask.path = path_of(t.arena, df, &ask.is);
    i64 const was = ask.is;
    while (ask.is >= 0 && named < deep && !is_said(ask.path, params_of(c, s, df, scopes[named]), 0))
        named++;
    if (ask.is >= 0 && is_optimized(c, s, df, scopes[deep - 1])) {
        ask_frame(c, s, t.arena, df, &ask, scopes, named, deep, b_true);
        for (u32 up = at + 1; !ask.told && !ask.lost && up < Min(frames->nframes, (u32)FRAMES); up++) {
            deep = Makers_FunctionsAt(s, heap, frames->frames[up], &in, scopes, SCOPES);
            if (in == df) /* (Rust's library may have no debug info) */
                ask_frame(c, s, t.arena, df, &ask, scopes, 0, deep, b_false);
        }
        if (!ask.told && has_rival(c, s, df, ask.is, list))
            ask.is = made = -1;
    }
    i64 out = ask.is == was ? made : ask.is;
    ScratchRelease(t);
    return out;
}

internal u32 Rust_MadeAt(Census *c, DwState *s, DwHeap const *heap, u32 chunk, Room *room) {
    enum {
        FRAMES = 16,
        SCOPES = 64
    };
    Stack frames = { .nframes = 1, .frames = { heap->sites[heap->site[chunk]].pc } };
    (void)Makers_Stack(heap, chunk, &frames);
    for (u32 up = 0; up < Min(frames.nframes, (u32)FRAMES); up++) {
        DwFile *df;
        i64 scopes[SCOPES];
        u32 deep = Makers_FunctionsAt(s, heap, frames.frames[up], &df, scopes, SCOPES);
        for (u32 i = 0; i < deep; i++) {
            i64 is = made_for(df, scopes[i], room);
            if (is >= 0) {
                /* (`vec![a, b, c]` asks for its room as for one [T; 3]. It is a list from then on, and may get shorter) */
                i64 row = *room == Room_One ? Dw_Strip(df, is) : -1;
                if (row >= 0 && Die_Tag(df, row) == T_array && Die_Type(df, row) >= 0) {
                    is = Die_Type(df, row);
                    *room = Room_List;
                }
                is = meant_by(c, s, heap, &frames, up, is, *room != Room_One);
                if (is < 0)
                    *room = Room_Several;
                return Kind_OfDie(c, s, Dw_FileNumber(s, df), is);
            }
            if (!of_library(df, scopes[i]))
                return NO_KIND;
        }
        /* (the library as Rust's own releases have it says its lines, and no types; as Linux distributions build it, nothing) */
        ArenaTemp t = Census_Scratch(c);
        b32 text = makes_text(Proc_Symbol(heap->p, heap->maps, frames.frames[up], t.arena).name);
        ScratchRelease(t);
        if (text) {
            *room = Room_List;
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
    return Census_Type(c, file, Census_Type(c, file, type)->bare);
}

internal u32 Rust_Pointers(Census *c, DwState *s, u32 file, u32 type, u64 off, KindPtr *out, u32 before, u32 count) {
    DwFile *df = Dw_FileAt(s, file);
    i64 die = Census_Entry(c, file, type);
    DwType const is = *Census_Type(c, file, type); /* (a copy: making a kind may move them) */
    DwField const *len = field_of(&is, "len");
    b32 node = Str8HasPrefix(is.name, Str8Lit("LeafNode<"));
    if (len && bare_of(c, file, len->type)->size != (node ? 2 : 8))
        return count; /* (another's, of the same name) */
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
            PtrIf *made = PushStruct(Census_Arena(c), PtrIf);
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
            PtrIf *made = PushStruct(Census_Arena(c), PtrIf);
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
                PtrIf *made = PushStruct(Census_Arena(c), PtrIf);
                *made = (PtrIf){ .too = out[i].when,
                                 .off = (u32)(off + len->off),
                                 .size = 2,
                                 .below = (u32)((out[i].off - from) / (row->size / row->count)) + 1 };
                out[i].when = made;
                out[i].maybe = out[i].left = b_false;
            }
    }
    return count;
}

Language const Language_Rust = {
    .name = "Rust",
    .units = { 0x1c },
    .letters = b_true,
    .tuples = b_true,
    .crates = b_true,
    .owners = b_true,
    .tables = b_true,
    .in_short = Rust_Short,
    .around = Rust_Around,
    .is_dropped = Rust_IsDropped,
    .is_tuple = Rust_IsTuple,
    .whose = Rust_Whose,
    .told = Rust_Told,
    .pointers = Rust_Pointers,
    .made_at = Rust_MadeAt,
};
HEAP_LANGUAGE_EXPORT(Language_Rust);
