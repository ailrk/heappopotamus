/*
 * Where code is in the source, as debug info says it: for an address the line, and the functions around it as they were
 * written, each with the line it is called on (Dwarf_Places); and for a file's lines whether the program has code from there
 * (Dwarf_Lines). A line table is read whole when its first address is asked about, and what was found of an address is kept: a
 * program's code doesn't change, and the same few thousand addresses are asked about at every click.
 */

#define _GNU_SOURCE
#include "heap_dwarf.h"

#define PLACES_KEPT (1 << 16) /* addresses */
#define ROWS_NAMED  256       /* of the lines asked about, in a unit: whose code they are */

/* a unit's line table, read whole */
typedef struct {
    b32 files_read, rows_read;
    String8 *files; /* by their number; whole, without `.` and `..` */
    u32 file_count;
    LineStretch *rows;
    u32 row_count;
} UnitLines;

typedef struct {
    CodePlace *places;
    u32 count;
} PlacesAt;

typedef struct {
    UnitLines *units[DW_FILES]; /* of each of DwState.files, by unit */
    RtCache at;                 /* a file's number and an address in it -> its PlacesAt */
    b32 root_asked;
    String8 root; /* the folder of the program's own code; empty: not known */
} PlacesKept;

internal PlacesKept *places_kept(Proc *p) {
    b32 fresh;
    PlacesKept *kept = Rt_Kept(p, "places", sizeof(PlacesKept), &fresh);
    if (fresh)
        kept->at = Rt_CacheMake(Rt_KeptArena(p), PLACES_KEPT);
    return kept;
}

/* a path without `.` and `..` */
internal String8 path_plain(Arena *arena, String8 path) {
    b32 from_root = path.size && path.str[0] == '/';
    ArenaTemp t = ScratchGet(&arena, 1);
    String8 plain = Str8PathResolve(t.arena, Str8(0, 0), path);
    /* (more `..` than there are folders: as it is said) */
    String8 out = !plain.size ? Str8Copy(arena, path)
                  : from_root ? Str8F(arena, "/%.*s", Str8Expand(plain))
                              : Str8Copy(arena, plain);
    ScratchRelease(t);
    return out;
}

internal UnitLines *lines_of(Proc *p, PlacesKept *kept, DwState *s, DwFile *df, Unit const *unit, b32 rows) {
    Arena *arena = Rt_KeptArena(p);
    u32 file = (u32)(df - s->files);
    if (!kept->units[file])
        kept->units[file] = PushArray(arena, UnitLines, df->unit_count);
    UnitLines *lines = &kept->units[file][unit - df->units];
    b32 has = unit->lines != ~0ull;
    if (!lines->files_read) {
        lines->files_read = b_true;
        ArenaTemp t = ScratchGet(&arena, 1);
        u32 count = 0;
        String8 *files = has ? Lines_Files(Dw_LinesOf(p, df, unit), unit->lines, unit->dir, t.arena, &count) : 0;
        lines->files = PushArray(arena, String8, count + 1);
        lines->file_count = count;
        for (u32 i = 0; i < count; i++)
            if (files[i].size)
                lines->files[i] = path_plain(arena, files[i]);
        ScratchRelease(t);
    }
    if (rows && !lines->rows_read) {
        lines->rows_read = b_true;
        if (has)
            lines->rows = Lines_All(Dw_LinesOf(p, df, unit), unit->lines, arena, &lines->row_count);
    }
    return lines;
}

internal String8 file_of(UnitLines const *lines, u32 number) {
    return number < lines->file_count ? lines->files[number] : Str8(0, 0);
}

/* ---- a function ---- */

/* the entry that i is in; -1: none */
internal i64 entry_around(DwFile const *df, i64 i) {
    u8 deep = df->dies[i].depth;
    while (i >= 0 && df->dies[i].depth >= deep)
        i--;
    return i;
}

internal b32 is_letter(u8 c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c >= 0x80;
}

internal String8 without_made_for(String8 name, usize from) {
    usize at = Str8FindByte(Str8Skip(name, from), '<');
    return at == STR8_NOT_FOUND ? name : Str8Prefix(name, from + at);
}

/* a function's last name, without what it is made for: `find`, not `find<int>`; empty: it has none of its own (a closure, `{closure#0}`; a
 * lambda, the `operator()` of a class without a name) */
internal String8 last_name(DwFile const *df, i64 fn) {
    String8 name = df->dies[fn].name;
    if (!name.size || (!is_letter(name.str[0]) && name.str[0] != '~'))
        return Str8(0, 0);
    if (Str8HasPrefix(name, Str8Lit("operator")) && (name.size == 8 || !is_letter(name.str[8]))) {
        i64 in = Str8Match(name, Str8Lit("operator()")) ? entry_around(df, fn) : -1;
        b32 nameless = in >= 0 && (df->dies[in].tag == T_struct || df->dies[in].tag == T_class) &&
                       (!df->dies[in].name.size || !is_letter(df->dies[in].name.str[0]));
        /* (`operator<` and `operator<<` have some of their own) */
        usize sign = 8;
        while (sign < name.size && name.str[sign] != ' ' && !is_letter(name.str[sign]) &&
               (name.str[sign] != '<' || sign == 8 || name.str[sign - 1] == '<'))
            sign++;
        return nameless ? Str8(0, 0) : without_made_for(name, sign);
    }
    return without_made_for(name, 0);
}

b32 Dw_DeclaredPlace(Proc *p, DwFile *df, i64 i, CodePlace *out) {
    *out = (CodePlace){ 0 };
    Die const *d = i >= 0 ? &df->dies[i] : 0;
    Unit const *unit = d && d->decl_line ? Dw_UnitOf(df, d->off) : 0;
    if (!unit)
        return b_false;
    out->file = file_of(lines_of(p, places_kept(p), Dw_State(p), df, unit, b_false), d->decl_file);
    out->line = d->decl_line;
    out->name = d->name.size && is_letter(d->name.str[0]) ? without_made_for(d->name, 0) : Str8(0, 0);
    return out->file.size > 0;
}

/* the name of the function at fn, or of the one around it */
internal String8 function_name(DwFile *df, i64 fn) {
    /* of one without a name, the function around it: a function, or the module that is called as one, as `{closure#0}` is in. (A
     * lambda isn't: of one in no function the module says nothing) */
    b32 module = fn >= 0 && Str8HasPrefix(df->dies[Dw_Origin(df, fn)].name, Str8Lit("{"));
    for (u32 guard = 0; fn >= 0 && guard < 16; guard++) {
        fn = Dw_Origin(df, fn);
        u16 tag = df->dies[fn].tag;
        if (tag == T_subprogram || (guard && module && tag == T_namespace)) {
            String8 name = last_name(df, fn);
            if (name.size)
                return name;
        }
        if (tag == T_compile_unit || tag == T_partial_unit)
            break;
        fn = entry_around(df, fn);
    }
    return Str8(0, 0);
}

/* what a function returns: a pointer, and that to whatever its caller asks for: a `void *` (Rust's is `*mut u8`), or a pointer to
 * the type that it or its class is made for */
internal void returns(DwFile *df, i64 fn, b32 *pointer, b32 *anything) {
    Die const *d = &df->dies[fn];
    i64 is = d->type ? Dw_Strip(df, Dw_At(df, d->type)) : -1;
    *pointer = is >= 0 && df->dies[is].tag == T_pointer;
    *anything = *pointer && !df->dies[is].type;
    i64 to = *pointer && df->dies[is].type ? Dw_Strip(df, Dw_At(df, df->dies[is].type)) : -1;
    if (to < 0)
        return;
    *anything = df->dies[to].tag == T_base && Str8Match(df->dies[to].name, Str8Lit("u8"));
    for (i64 of = fn, guard = 0; of >= 0 && guard < 2 && !*anything; of = entry_around(df, of), guard++)
        for (u32 k = (u32)of + 1; k < df->count && df->dies[k].depth > df->dies[of].depth; k++) {
            Die const *made_for = &df->dies[k];
            if (made_for->tag == T_type_param && made_for->depth == df->dies[of].depth + 1 && made_for->type &&
                Dw_Strip(df, Dw_At(df, made_for->type)) == to) {
                *anything = b_true;
                break;
            }
            if (guard && df->dies[of].tag != T_struct && df->dies[of].tag != T_class)
                return;
        }
}

/* does it take a size: a number as long as an address? */
internal b32 takes_size(DwFile *df, i64 fn) {
    for (u32 k = (u32)fn + 1; k < df->count && df->dies[k].depth > df->dies[fn].depth; k++) {
        Die const *d = &df->dies[k];
        i64 is =
            d->tag == T_param && d->depth == df->dies[fn].depth + 1 && d->type ? Dw_Strip(df, Dw_At(df, d->type)) : -1;
        if (is >= 0 && df->dies[is].tag == T_base && df->dies[is].encoding == 0x07 && df->dies[is].size == 8)
            return b_true;
    }
    return b_false;
}

/* ---- the program's own code ---- */

internal b32 is_under(String8 path, String8 folder) {
    return folder.size && path.size > folder.size && Str8HasPrefix(path, folder) && path.str[folder.size] == '/';
}

#define ANY_SIZE (~(u64)0)

/* The folder that has the program's own code: what the folder its `main` was compiled in and the one of that file have in common. (Built
 * in a folder of its own, that is `src` and `build` side by side). Of a file with more debug info than `most` nothing is read, and it
 * isn't known this time */
internal String8 own_root(Proc *p, PlacesKept *kept, DwState *s, Mappings maps, u64 most) {
    if (kept->root_asked)
        return kept->root;
    kept->root_asked = b_true;
    String8 asked = Str8(0, 0);
    u32 files = 0;
    for (u32 i = 0; i < maps.count && files < 2 && !kept->root.size; i++) {
        if (!maps.maps[i].inode || Str8Match(asked, maps.maps[i].path))
            continue;
        asked = maps.maps[i].path;
        files++; /* (the program's; or the loader's, if that was asked to run it) */
        if (most != ANY_SIZE && Dw_InfoSize(p, asked) > most) {
            kept->root_asked = b_false;
            break;
        }
        DwFile *df = Dw_File(p, s, asked);
        for (u32 k = 0; df && k < df->fn_count && !kept->root.size; k++) {
            i64 fn = Dw_Origin(df, df->fns[k]);
            Die const *d = &df->dies[fn];
            if (!Str8Match(d->name, Str8Lit("main")) || !d->decl_line)
                continue;
            Unit const *unit = Dw_UnitOf(df, d->off);
            String8 file = unit ? file_of(lines_of(p, kept, s, df, unit, b_false), d->decl_file) : Str8(0, 0);
            if (!file.size || file.str[0] != '/')
                continue;
            ArenaTemp t = ScratchGet(0, 0);
            String8 in = path_plain(t.arena, unit->dir), root = Str8PathDir(file);
            while (root.size && !Str8Match(in, root) && !is_under(in, root))
                root = Str8PathDir(root);
            /* (`/home` or `/build` is no project's) */
            if (Str8PathDir(root).size > 1 || Str8Match(in, root))
                kept->root = root;
            ScratchRelease(t);
        }
    }
    return kept->root;
}

String8 Dwarf_Folder(Proc *p, Mappings maps, u64 most) {
    return own_root(p, places_kept(p), Dw_State(p), maps, most);
}

/* ---- an address ---- */

internal u32 places_read(Proc *p, PlacesKept *kept, DwState *s, DwFile *df, u64 vaddr, String8 root, CodePlace *out) {
    i64 fn = Dw_Function(df, vaddr);
    Unit const *unit = fn >= 0 ? Dw_UnitOf(df, df->dies[fn].off) : 0;
    if (!unit)
        return 0;
    UnitLines *lines = lines_of(p, kept, s, df, unit, b_true);
    u32 after = SortedAfter(lines->rows, lines->row_count, low, vaddr);
    LineStretch const *row = after && vaddr < lines->rows[after - 1].high ? &lines->rows[after - 1] : 0;
    u32 file = row ? row->file : 0, line = row ? row->line : 0;

    i64 scopes[SCOPES_DEEP];
    u32 deep = Dw_ScopesAsPut(df, fn, vaddr, scopes, SCOPES_DEEP), count = 0;
    for (u32 i = 0; i < deep; i++) {
        i64 is = Dw_Origin(df, scopes[i]);
        String8 path = file_of(lines, file);
        if (line && path.size) {
            CodePlace *place = &out[count++];
            b32 anything;
            *place =
                (CodePlace){ .file = path, .line = line, .name = function_name(df, is), .own = is_under(path, root) };
            returns(df, is, &place->hands_on, &anything);
            place->wraps = anything && takes_size(df, is);
        }
        /* the next one out calls this one there */
        file = df->dies[scopes[i]].decl_file;
        line = df->dies[scopes[i]].decl_line;
    }
    return count;
}

u32 Dwarf_Places(Proc *p, Mappings maps, u64 pc, Arena *arena, CodePlace const **out) {
    String8 path;
    u64 vaddr;
    *out = 0;
    DwState *s = Dw_State(p);
    DwFile *df = Proc_FileAddress(p, maps, pc, &path, &vaddr) ? Dw_File(p, s, path) : 0;
    if (!df)
        return 0;
    PlacesKept *kept = places_kept(p);
    b32 found;
    u64 *slot = Rt_CacheSlot(&kept->at, ((u64)(df - s->files) + 1) << 56 | vaddr, &found);
    if (found) {
        PlacesAt const *had = (PlacesAt const *)*slot;
        *out = had->places;
        return had->count;
    }
    CodePlace all[SCOPES_DEEP];
    u32 count = places_read(p, kept, s, df, vaddr, own_root(p, kept, s, maps, ANY_SIZE), all);
    Arena *into = slot ? Rt_KeptArena(p) : arena;
    CodePlace *own = PushArray(into, CodePlace, count + 1);
    MemCopy(own, all, count * sizeof(*own));
    if (slot) {
        PlacesAt *keep = PushArray(into, PlacesAt, 1);
        *keep = (PlacesAt){ own, count };
        *slot = (u64)keep;
    }
    *out = own;
    return count;
}

/* ---- all addresses of a file ---- */

/* what a place is by its function alone, by its entry */
typedef struct {
    String8 name;
    b32 hands_on, wraps;
} FunctionIs;
/* what was put into a function, and into what of that */
typedef struct {
    u32 die, in; /* in: the one around it, + 1; 0: the function itself */
    FunctionIs is;
} PutIn;
typedef struct {
    Proc *p;
    PlacesKept *kept;
    DwState *s;
    DwFile *df;
    String8 root;
    CodeLines const *only;
    StretchSay *say;
    void *ctx;
    Arena *arena;
    u32 *known; /* by entry: its FunctionIs in `all`, + 1 */
    FunctionIs *all;
    u32 all_count;
    /* the unit it is at */
    Unit const *unit;
    UnitLines *lines;
    LineStretch const *rows;
    u32 row_count;
    b32 *own; /* by file */
    b32 wanted;
} Stretches;

internal FunctionIs function_is(Stretches *w, i64 die) {
    i64 is = Dw_Origin(w->df, die);
    if (!w->known[is]) {
        FunctionIs *out = &w->all[w->all_count++];
        b32 anything;
        out->name = function_name(w->df, is);
        returns(w->df, is, &out->hands_on, &anything);
        out->wraps = anything && takes_size(w->df, is);
        w->known[is] = w->all_count;
    }
    return w->all[w->known[is] - 1];
}

/* false: nothing of that unit is asked about */
internal b32 stretches_unit(Stretches *w, Unit const *unit, Arena *arena) {
    if (w->unit == unit)
        return w->wanted;
    w->unit = unit;
    w->lines = lines_of(w->p, w->kept, w->s, w->df, unit, b_false);
    w->wanted = !w->only;
    for (u32 i = 0; i < w->lines->file_count && !w->wanted; i++)
        w->wanted = w->lines->files[i].size && Dwarf_SameFile(w->lines->files[i], w->only->file);
    if (!w->wanted)
        return b_false;
    ArenaClear(arena);
    w->row_count = w->lines->row_count;
    w->rows = w->lines->rows_read    ? w->lines->rows
              : unit->lines == ~0ull ? 0
                                     : Lines_All(Dw_LinesOf(w->p, w->df, unit), unit->lines, arena, &w->row_count);
    w->own = PushArray(arena, b32, w->lines->file_count + 1);
    for (u32 i = 0; i < w->lines->file_count; i++)
        w->own[i] = is_under(w->lines->files[i], w->root);
    return b_true;
}

internal int address_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = *(u64 const *)a, y = *(u64 const *)b;
    return x < y ? -1 : x > y;
}

/* a function's stretches: cut wherever a line begins, or something that was put into it */
internal void stretches_function(Stretches *w, u32 fn) {
    DwFile *df = w->df;
    Die const *f = &df->dies[fn];
    ArenaTemp t = ScratchGet(&w->arena, 1);
    u32 puts = 0, pieces = 0, end = fn + 1;
    for (; end < df->count && df->dies[end].depth > f->depth; end++)
        if (df->dies[end].tag == T_inlined) {
            puts++;
            pieces += (u32)df->dies[end].high;
        }
    u32 row0 = SortedAfter(w->rows, w->row_count, low, f->low), row1 = row0;
    row0 -= row0 > 0;
    while (row1 < w->row_count && w->rows[row1].low < f->high)
        row1++;
    u64 *cuts = PushArrayNoZero(t.arena, u64, 2 * (usize)(pieces + row1 - row0) + 2);
    u32 count = 0, n = 0;
    cuts[count++] = f->low;
    cuts[count++] = f->high;
    for (u32 i = row0; i < row1; i++)
        for (u32 k = 0; k < 2; k++) {
            u64 at = k ? w->rows[i].high : w->rows[i].low;
            if (at > f->low && at < f->high)
                cuts[count++] = at;
        }
    PutIn *put = PushArray(t.arena, PutIn, puts + 1);
    u32 in[SCOPES_DEEP], deep = 0; /* those around the entry it is at */
    for (u32 i = fn + 1; i < end; i++) {
        Die const *d = &df->dies[i];
        /* (any entry ends those beside it: a block may be what holds the next one put in) */
        while (deep && df->dies[put[in[deep - 1]].die].depth >= d->depth)
            deep--;
        if (d->tag != T_inlined)
            continue;
        put[n] = (PutIn){ i, deep ? in[deep - 1] + 1 : 0, function_is(w, i) };
        if (deep < SCOPES_DEEP)
            in[deep++] = n;
        n++;
        for (u64 k = d->low; k < d->low + d->high; k++)
            for (u32 e = 0; e < 2; e++) {
                u64 at = e ? df->pieces[k].high : df->pieces[k].low;
                if (at > f->low && at < f->high)
                    cuts[count++] = at;
            }
    }
    Sort(cuts, count, sizeof(u64), address_cmp, 0);
    u32 kept = 1;
    for (u32 i = 1; i < count; i++)
        if (cuts[i] != cuts[kept - 1])
            cuts[kept++] = cuts[i];
    /* the innermost at each cut: those around come first, and one counts only where they are, too */
    u32 *innermost = PushArray(t.arena, u32, kept);
    for (u32 i = 0; i < n; i++) {
        Die const *d = &df->dies[put[i].die];
        for (u64 k = d->low; k < d->low + d->high; k++)
            for (u32 at = SortedFromKeys(cuts, kept, df->pieces[k].low); at + 1 < kept && cuts[at] < df->pieces[k].high;
                 at++)
                innermost[at] = innermost[at] == put[i].in ? i + 1 : innermost[at];
    }
    FunctionIs own = function_is(w, fn);
    u32 row = row0;
    for (u32 i = 0; i + 1 < kept; i++) {
        while (row < row1 && w->rows[row].high <= cuts[i])
            row++;
        b32 has = row < row1 && w->rows[row].low <= cuts[i];
        u32 file = has ? w->rows[row].file : 0, line = has ? w->rows[row].line : 0, places = 0;
        CodePlace all[SCOPES_DEEP];
        for (u32 at = innermost[i], last = 0; !last && places < SCOPES_DEEP;) {
            FunctionIs const *is = at ? &put[at - 1].is : &own;
            String8 path = file_of(w->lines, file);
            if (line && path.size)
                all[places++] = (CodePlace){ .file = path,
                                             .line = line,
                                             .name = is->name,
                                             .own = w->own[file],
                                             .hands_on = is->hands_on,
                                             .wraps = is->wraps };
            last = !at;
            if (at) {
                file = df->dies[put[at - 1].die].decl_file;
                line = df->dies[put[at - 1].die].decl_line;
                at = put[at - 1].in;
            }
        }
        if (places)
            w->say(w->ctx, cuts[i], cuts[i + 1], all, places);
    }
    ScratchRelease(t);
}

void Dwarf_Stretches(Proc *p, Mappings maps, String8 path, CodeLines const *only, StretchSay *say, void *ctx) {
    DwState *s = Dw_State(p);
    DwFile *df = Dw_File(p, s, path);
    if (!df)
        return;
    PlacesKept *kept = places_kept(p);
    Arena *arena = ArenaAlloc(GB(4)), *of_unit = ArenaAlloc(GB(4));
    Stretches w = { .p = p,
                    .kept = kept,
                    .s = s,
                    .df = df,
                    .root = own_root(p, kept, s, maps, ANY_SIZE),
                    .only = only,
                    .say = say,
                    .ctx = ctx,
                    .arena = of_unit };
    w.known = PushArray(arena, u32, df->count + 1);
    w.all = PushArray(arena, FunctionIs, df->count + 1);
    u64 done = 0; /* (several functions may have the same code: it is one's, as for a single address) */
    for (u32 i = 0; i < df->fn_count; i++) {
        Die const *d = &df->dies[df->fns[i]];
        if (d->low < done || d->high <= d->low)
            continue;
        i64 fn = Dw_Function(df, d->low);
        Unit const *unit = fn >= 0 ? Dw_UnitOf(df, df->dies[fn].off) : 0;
        if (!unit)
            continue;
        done = df->dies[fn].high;
        if (stretches_unit(&w, unit, of_unit))
            stretches_function(&w, (u32)fn);
    }
    ArenaRelease(of_unit);
    ArenaRelease(arena);
}

/* ---- a file's lines ---- */

b32 Dwarf_SameFile(String8 a, String8 b) {
    if (Str8Match(a, b))
        return b_true;
    /* one whose beginning isn't known: the end of the other */
    String8 whole = a.size > b.size ? a : b, part = a.size > b.size ? b : a;
    return part.size && part.str[0] != '/' && whole.size > part.size &&
           Str8Match(Str8Skip(whole, whole.size - part.size), part) && whole.str[whole.size - part.size - 1] == '/';
}

/* one of the program's files: of which functions it has one of that name, and whether it has code from the lines */
internal void lines_asked(Proc *p, PlacesKept *kept, DwState *s, DwFile *df, CodeLines const *of, CodeKnown *out) {
    for (u32 u = 0; u < df->unit_count; u++) {
        UnitLines *lines = lines_of(p, kept, s, df, &df->units[u], b_false);
        b32 *is = 0;
        ArenaTemp t = ScratchGet(0, 0);
        for (u32 i = 0; i < lines->file_count; i++)
            if (lines->files[i].size && Dwarf_SameFile(lines->files[i], of->file)) {
                is = is ? is : PushArray(t.arena, b32, lines->file_count);
                is[i] = b_true;
            }
        out->file = out->file || is;
        if (is)
            out->memory = Max(out->memory, Lang_Memory(df->units[u].language));
        if (is && (!out->code || (of->name.size && !out->inside))) {
            u32 count = lines->row_count;
            LineStretch const *rows = lines->rows_read              ? lines->rows
                                      : df->units[u].lines == ~0ull ? 0
                                                                    : Lines_All(Dw_LinesOf(p, df, &df->units[u]),
                                                                                df->units[u].lines, t.arena, &count);
            u32 looked = 0;
            for (u32 i = 0; rows && i < count; i++) {
                if (!rows[i].line || rows[i].file >= lines->file_count || !is[rows[i].file] ||
                    (of->line0 && (rows[i].line < of->line0 || rows[i].line > of->line1)))
                    continue;
                out->code = b_true;
                if (!of->name.size || out->inside || looked++ == ROWS_NAMED)
                    break;
                i64 fn = Dw_Function(df, rows[i].low), innermost;
                out->inside = fn >= 0 && Dw_ScopesAsPut(df, fn, rows[i].low, &innermost, 1) &&
                              Str8Match(function_name(df, innermost), of->name);
            }
        }
        if (is && of->name.size) {
            u32 end = u + 1 < df->unit_count ? df->units[u + 1].off : ~0u;
            u32 at = SortedFrom(df->dies, df->count, off, df->units[u].off);
            for (; at < df->count && df->dies[at].off < end; at++) {
                Die const *d = &df->dies[at];
                if (d->tag != T_subprogram || !d->decl_line || d->decl_file >= lines->file_count || !is[d->decl_file])
                    continue;
                /* (a member defined outside of its class has its name there) */
                i64 named = d->name.size ? (i64)at : Dw_Origin(df, at);
                if (!Str8HasPrefix(df->dies[named].name, of->name) || !Str8Match(last_name(df, named), of->name))
                    continue;
                if (!of->line0 || (d->decl_line >= of->line0 && d->decl_line <= of->line1)) {
                    out->named_there = b_true;
                } else if (out->elsewhere != d->decl_line) {
                    out->several = out->elsewhere != 0;
                    out->elsewhere = d->decl_line;
                }
            }
        }
        ScratchRelease(t);
    }
}

void Dwarf_Lines(Proc *p, Mappings maps, CodeLines const *of, CodeKnown *out) {
    DwState *s = Dw_State(p);
    PlacesKept *kept = places_kept(p);
    MemZero(out, sizeof(*out));
    /* first the files that are read already; the others only if none of these knows it */
    for (u32 i = 0; i < s->file_count; i++)
        lines_asked(p, kept, s, &s->files[i], of, out);
    for (u32 i = 0; i < maps.count && !out->file; i++) {
        u32 had = s->file_count;
        DwFile *df = maps.maps[i].inode && maps.maps[i].executable ? Dw_File(p, s, maps.maps[i].path) : 0;
        if (df && s->file_count > had)
            lines_asked(p, kept, s, df, of, out);
    }
}

CodeMemory Dwarf_Memory(Proc *p, Mappings maps) {
    DwState *s = Dw_State(p);
    CodeMemory most = CodeMemory_None;
    for (u32 m = 0; m < maps.count; m++) {
        DwFile *df = maps.maps[m].inode && maps.maps[m].executable ? Dw_File(p, s, maps.maps[m].path) : 0;
        for (u32 u = 0; df && u < df->unit_count; u++)
            if (df->units[u].lines != ~0ull)
                most = Max(most, Lang_Memory(df->units[u].language));
    }
    return most;
}

internal int text_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    return Str8Cmp(*(String8 const *)a, *(String8 const *)b);
}

String8 *Dwarf_SourceFiles(Proc *p, Mappings maps, Arena *arena, u32 *count) {
    DwState *s = Dw_State(p);
    PlacesKept *kept = places_kept(p);
    ArenaTemp t = ScratchGet(&arena, 1);
    u32 all = 0, n = 0;
    for (u32 way = 0; way < 2; way++) {
        String8 *out = way ? PushArray(t.arena, String8, all + 1) : 0;
        for (u32 m = 0; m < maps.count; m++) {
            b32 code = maps.maps[m].inode && maps.maps[m].executable;
            DwFile *df = code ? Dw_File(p, s, maps.maps[m].path) : 0;
            for (u32 u = 0; df && u < df->unit_count; u++) {
                UnitLines *lines = lines_of(p, kept, s, df, &df->units[u], b_false);
                all += way ? 0 : lines->file_count;
                for (u32 i = 0; way && i < lines->file_count; i++)
                    if (lines->files[i].size)
                        out[n++] = lines->files[i];
            }
        }
        if (!way)
            continue;
        Sort(out, n, sizeof(*out), text_cmp, 0);
        String8 *each = PushArray(arena, String8, n + 1);
        *count = 0;
        for (u32 i = 0; i < n; i++)
            if (!i || !Str8Match(out[i], out[i - 1]))
                each[(*count)++] = out[i];
        ScratchRelease(t);
        return each;
    }
    return 0;
}
