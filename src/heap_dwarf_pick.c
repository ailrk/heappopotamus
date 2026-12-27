/*
 * A type the reader picks ("read these bytes as Account"): the types there are to pick from, the best first; and what was
 * picked, for a chunk or for all of a call site's.
 */

#include "heap_dwarf.h"

Choice *Dw_ChoiceOf(DwState *s, Chunk const *c, u64 site_pc) {
    Choice *of_site = 0;
    for (u32 i = 0; i < s->choice_count; i++) {
        Choice *x = &s->choices[i];
        b32 mine = !x->site && x->place == c->addr && x->born == c->born_ns;
        if (x->type < 0 || Dw_Size(&s->files[x->file], x->type) > c->size)
            continue; /* (one of a site's may be too small for it) */
        if (mine)
            return x;
        if (x->site && site_pc && x->place == site_pc)
            of_site = x;
    }
    return of_site;
}

u64 Dw_ChoiceCount(u64 chunk, u64 size) {
    return size && chunk % size == 0 ? chunk / size : 1;
}

typedef struct {
    DwFile *df;
    u32 type;
    u64 size;
} Pick;

internal int type_cmp(void const *a, void const *b, void *ctx) {
    Die const *dies = ctx;
    PickType const *x = a, *y = b;
    String8 nx = dies[x->die].name, ny = dies[y->die].name;
    int by_name = MemCmp(nx.str, ny.str, Min(nx.size, ny.size));
    if (by_name)
        return by_name;
    if (nx.size != ny.size)
        return nx.size < ny.size ? -1 : 1;
    if (x->size != y->size)
        return x->size < y->size ? -1 : 1;
    return x->die < y->die ? -1 : x->die > y->die;
}

internal b32 is_record(u16 tag) {
    return tag == T_struct || tag == T_class || tag == T_union;
}

/* a file's types that can be picked: its structs, classes and unions with a name of their own or a typedef's,
 * and its numbers. (A big C++ program has some hundred thousand: nothing here looks through all of them for one, as
 * dw_strip does for a struct that is only declared) */
internal void dw_types(Proc *p, DwFile *df) {
    if (df->types)
        return;
    Arena *kept = Rt_KeptArena(p);
    ArenaTemp t = ScratchGet(&kept, 1);
    PickType *all = PushArrayNoZero(t.arena, PickType, df->count + 1);
    u32 n = 0;
    for (u32 i = 0; i < df->count; i++) {
        Die *d = &df->dies[i];
        if (!d->name.size || d->decl || Str8Match(d->name, Str8Lit("__ARRAY_SIZE_TYPE__")))
            continue; /* (clang's, for how an array is counted) */
        Die *of = is_record(d->tag) || d->tag == T_base ? d : 0;
        if (d->tag == T_typedef) {
            i64 core = d->type ? Dw_At(df, d->type) : -1;
            of = core >= 0 && is_record(df->dies[core].tag) && !df->dies[core].name.size ? &df->dies[core] : 0;
        }
        if (of && of->size && of->size != ~0ull)
            all[n++] = (PickType){ i, of->size };
    }
    Sort(all, n, sizeof(PickType), type_cmp, df->dies);
    df->types = PushArrayNoZero(kept, PickType, n + 1);
    for (u32 i = 0; i < n; i++) {
        /* (each unit that includes a header has its types once more) */
        PickType *last = df->type_count ? &df->types[df->type_count - 1] : 0;
        if (!last || last->size != all[i].size || !Str8Match(df->dies[last->die].name, df->dies[all[i].die].name))
            df->types[df->type_count++] = all[i];
    }
    ScratchRelease(t);
}

/* how well a type fits a chunk of so many bytes: it alone, several of it, a part of it; numbers after structs */
internal u32 pick_rank(Pick const *x, u64 chunk) {
    u32 fit = x->size == chunk ? 0 : chunk % x->size == 0 ? 1 : 2;
    return fit + (x->df->dies[x->type].tag == T_base ? 3 : 0);
}

internal int pick_cmp(void const *a, void const *b, void *ctx) {
    Pick const *x = a, *y = b;
    u64 chunk = *(u64 *)ctx;
    u32 rx = pick_rank(x, chunk), ry = pick_rank(y, chunk);
    if (rx != ry)
        return rx < ry ? -1 : 1;
    if (x->size != y->size)
        return x->size > y->size ? -1 : 1;
    if (x->df != y->df)
        return x->df < y->df ? -1 : 1;
    return x->type < y->type ? -1 : x->type > y->type; /* (dw_types keeps the first of a name) */
}

/* the types that fit in a chunk, the best first: of the file it was allocated in, and of the program's own */
internal u32 dw_picks(Proc *p, Mappings maps, u64 site_pc, u64 size, Arena *arena, Pick **out) {
    DwState *s = Dw_State(p);
    String8 path = Str8(0, 0), program = Str8(0, 0);
    u64 vaddr;
    for (u32 i = 0; i < maps.count && !program.size; i++)
        if (maps.maps[i].executable && maps.maps[i].path.size && maps.maps[i].path.str[0] == '/')
            program = maps.maps[i].path;
    DwFile *files[2] = { 0 };
    if (site_pc && Proc_FileAddress(p, maps, site_pc - 1, &path, &vaddr))
        files[0] = Dw_File(p, s, path);
    if (program.size && !Str8Match(program, path))
        files[1] = Dw_File(p, s, program);
    u32 n = 0, most = 0;
    for (u32 f = 0; f < 2; f++)
        if (files[f]) {
            dw_types(p, files[f]);
            most += files[f]->type_count;
        }
    Pick *picks = PushArrayNoZero(arena, Pick, most + 1);
    for (u32 f = 0; f < 2; f++)
        for (u32 i = 0; files[f] && i < files[f]->type_count; i++) {
            PickType *x = &files[f]->types[i];
            if (x->size <= size)
                picks[n++] = (Pick){ files[f], x->die, x->size };
        }
    Sort(picks, n, sizeof(Pick), pick_cmp, &size);
    *out = picks;
    return n;
}

u32 Dwarf_Types(Proc *p, Mappings maps, u64 site_pc, u64 size, Arena *arena, TypeName **out) {
    Pick *picks;
    u32 n = dw_picks(p, maps, site_pc, size, arena, &picks);
    *out = PushArrayNoZero(arena, TypeName, n + 1);
    for (u32 i = 0; i < n; i++)
        (*out)[i] = (TypeName){ Dw_Name(arena, picks[i].df, picks[i].type), picks[i].size };
    return n;
}

/* does what was typed name this type: whole (2), or its beginning (1); `struct` may be left out, and capitals */
internal u32 type_named(Arena *arena, Pick const *x, String8 typed) {
    String8 names[2] = { x->df->dies[x->type].name, Dw_Name(arena, x->df, x->type) };
    u32 best = 0;
    for (u32 i = 0; i < 2; i++) {
        if (typed.size > names[i].size)
            continue;
        b32 same = b_true;
        for (usize k = 0; k < typed.size && same; k++) {
            u8 a = typed.str[k], b = names[i].str[k];
            same = (a >= 'A' && a <= 'Z' ? a + 32 : a) == (b >= 'A' && b <= 'Z' ? b + 32 : b);
        }
        if (same)
            best = Max(best, typed.size == names[i].size ? 2u : 1u);
    }
    return best;
}

String8 Dwarf_Chosen(Proc *p, Chunk const *c, u64 site_pc, b32 *of_site, Arena *arena) {
    DwState *s = Dw_State(p);
    Choice *x = Dw_ChoiceOf(s, c, site_pc);
    *of_site = x && x->site;
    return x ? Dw_Name(arena, &s->files[x->file], x->type) : Str8(0, 0);
}

b32 Dwarf_Choose(Proc *p, Mappings maps, Chunk const *c, u64 site_pc, b32 site, String8 typed, Arena *arena,
                 String8 *before, String8 *message) {
    enum {
        SAID = 8
    };
    DwState *s = Dw_State(p);
    Choice *old = 0;
    u64 place = site ? site_pc : c->addr;
    for (u32 i = 0; i < s->choice_count && !old; i++) {
        Choice *x = &s->choices[i];
        if (x->site == site && x->place == place && (site || x->born == c->born_ns))
            old = x;
    }
    *before = old && old->type >= 0 ? Dw_Name(arena, &s->files[old->file], old->type) : Str8Lit("-");
    *message = Str8(0, 0);

    typed = Str8Trim(typed);
    Pick const *chosen = 0;
    if (!Str8Match(typed, Str8Lit("-"))) {
        Pick *picks;
        u32 n = dw_picks(p, maps, site_pc, c->size, arena, &picks), begin = 0;
        if (!n) {
            *message = Str8Lit("the program has no debug info with a type that fits (cc -g)");
            return b_false;
        }
        b32 number = typed.size > 0 && typed.size < 6;
        for (usize i = 0; i < typed.size; i++)
            number = number && typed.str[i] >= '0' && typed.str[i] <= '9';
        u64 which = number ? Str8ToU64(typed, 10) : 0;
        if (which && which <= n)
            chosen = &picks[which - 1];
        String8 several = Str8(0, 0), numbers = Str8(0, 0);
        Pick const *only = 0;
        u32 whole = 0; /* of this very name: there may be two, of two namespaces */
        for (u32 i = 0; i < n && typed.size && !number; i++) {
            u32 named = type_named(arena, &picks[i], typed);
            /* (the same one may be in both files' debug info) */
            b32 again = chosen && chosen->df != picks[i].df && chosen->size == picks[i].size;
            if (named == 2 && !again) {
                chosen = &picks[i];
                numbers = Str8F(arena, "%.*s%s%u", Str8Expand(numbers), whole++ ? ", " : "", i + 1);
            }
            if (named != 1)
                continue;
            only = &picks[i];
            if (begin++ < SAID)
                several = Str8F(arena, "%.*s%s%.*s", Str8Expand(several), several.size ? ", " : "",
                                Str8Expand(Dw_Name(arena, picks[i].df, picks[i].type)));
        }
        if (whole > 1) {
            *message = Str8F(arena, "%u types are called so: type the number of one in the list, %.*s", whole,
                             Str8Expand(numbers));
            return b_false;
        }
        if (!chosen && begin == 1)
            chosen = only;
        if (!chosen) {
            *message = begin ? Str8F(arena, "%u types begin so: %.*s%s", begin, Str8Expand(several),
                                     begin > SAID ? ", ..." : "")
                             : Str8F(arena,
                                     "no type of the program's that fits in %llu bytes is called so: a name, its "
                                     "beginning, or a number of the list; - takes it back",
                                     (unsigned long long)c->size);
            return b_false;
        }
    }
    if (!old) {
        if (s->choice_count == s->choice_cap) {
            u32 cap = s->choice_cap ? s->choice_cap * 2 : 16;
            Choice *more = PushArrayNoZero(Rt_KeptArena(p), Choice, cap);
            if (s->choice_count)
                MemCopy(more, s->choices, s->choice_count * sizeof(Choice));
            s->choices = more;
            s->choice_cap = cap;
        }
        old = &s->choices[s->choice_count++];
    }
    *old = (Choice){ place, site ? 0 : c->born_ns, site, chosen ? (u32)(chosen->df - s->files) : 0,
                     chosen ? (i64)chosen->type : -1 };
    return b_true;
}
