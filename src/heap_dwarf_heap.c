/*
 * All of a program's malloc'd memory by type, from its debug info: how many there are of each struct, what points to
 * what, and single ones with their fields. It answers what a runtime answers of its own heap (Runtime.types and what
 * comes with it), so that to the map a C program is one more source of types.
 *
 * Which chunk is of which type is found by going through the heap (heap_dwarf_census.c). Of a big one that takes a while:
 * a piece of it is done at each asking, on the list of chunks of the first (HeapTypes.working).
 *
 * An object is one struct: a chunk of ten has ten. Letters and numbers one after another are one object, a text or a row
 * of numbers. What has no known type is told by the function that made it, and never guessed at.
 */

#include "heap_dwarf_heap.h"
#include "heap_spread.h"

#define PIECE_MS 250 /* of the work, at one asking */

/* the last whole answer, and the one that is being made */
typedef struct {
    b32 has;               /* file_has, */
    char const *elsewhere; /* and why nothing is to be had of it all the same; 0: it is */
    u64 of;                /* of this file, by its path: a program may start another in its place */
    Tally proven;          /* Census_Begin */
    Census rooms[2];
    Census *done, *going; /* in those; 0: none */
} HeapKept;

internal u64 mark_of(Known const *k, u64 at) {
    u64 x = (k->addr + at) ^ k->born * 0x9e3779b97f4a7c15ull;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
    x ^= x >> 31;
    return x ? x : 1;
}

/* ---- what it came to ---- */

/* the program's own, or what came with the system: by where it is declared. *module: that file, `dict.h`, as C has no
 * other name for what belongs together */
internal u8 kind_whose(Census const *c, DwState *s, Proc *p, Kind const *k, Arena *arena, String8 *module) {
    *module = Str8(0, 0);
    static char const *const systems[] = { "/usr/", "/nix/store/", "/opt/", "/lib/" };
    if (k->row) {
        *module = Str8Lit("texts and rows");
        return Whose_Library; /* the language's: letters, numbers */
    }
    if (k->module.size) {
        *module = Str8Copy(arena, k->module);
        return k->whose;
    }
    ArenaTemp t = ScratchGet(&arena, 1);
    String8 path = Dw_DeclaredIn(p, &s->files[k->file], c->trees[k->file].die_of[k->type], t.arena);
    u8 whose = Whose_Own;
    for (u32 i = 0; i < ArrayCount(systems); i++)
        if (Str8HasPrefix(path, Str8C(systems[i])))
            whose = Whose_Library;
    usize name = path.size;
    while (name && path.str[name - 1] != '/')
        name--;
    *module = Str8Copy(arena, Str8Skip(path, name));
    ScratchRelease(t);
    return whose;
}

/* Is a kind C's? Its objects are shown and changed as chunks are, by the bytes. What C++'s and Rust's libraries put into a chunk
 * reads as nobody wrote it there: those are shown as objects, with their values as the language has them */
internal b32 is_c(Census const *c, DwState const *s, Kind const *kind) {
    return s->files[kind->file].dies[c->trees[kind->file].die_of[kind->type]].c;
}

/* As many bytes as were asked of malloc for a chunk, if it is one object: of one that was there before, only malloc's own size is
 * known, and its type says better (a C++ object of 32 bytes, for which malloc has 40) */
internal u64 asked_for(Known const *x, Kind const *is) {
    b32 one = x->many == 1 && !x->off && !x->slots && !x->marked && !is->row && !is->open_end;
    b32 rounded = x->born == BORN_BEFORE && x->size > is->size && x->size - is->size < ROUNDED_BY;
    return one && rounded ? is->size : x->size;
}

/* how tight the chunks of each type lie: they are by address. of_kind, of_name: the type each kind became, and each function of
 * those not known */
internal Spread *census_tight(Census const *c, Arena *arena, u32 const *of_kind, u32 const *of_name, u32 types) {
    ArenaTemp t = ScratchGet(&arena, 1);
    SpreadUnits units = Spread_Units();
    SpreadCount *all = PushArray(t.arena, SpreadCount, types + 1);
    for (u32 i = 0; i < c->count; i++) {
        Known const *x = &c->all[i];
        u32 of = x->kind == NO_KIND ? of_name[x->name] : of_kind[x->kind];
        if (of < types)
            Spread_Add(&all[of], units, x->addr, x->kind != NO_KIND ? asked_for(x, &c->kinds[x->kind]) : x->size);
    }
    Spread *out = PushArray(arena, Spread, types + 1);
    for (u32 i = 0; i < types; i++)
        out[i] = Spread_Told(&all[i], units);
    ScratchRelease(t);
    return out;
}

internal void census_told(Census *c, DwState *s, Proc *p, Arena *arena, HeapTypes *out, Spread **tight) {
    HeapType *types = PushArray(arena, HeapType, c->kind_count + c->name_count + 1);
    u32 *of_kind = PushArrayNoZero(arena, u32, c->kind_count + 1), count = 0;
    HeapType *unknown = PushArray(arena, HeapType, c->name_count + 1);
    u32 *of_name = PushArrayNoZero(arena, u32, c->name_count + 1);
    for (u32 k = 0; k < c->kind_count; k++)
        c->kinds[k].count = c->kinds[k].bytes = c->kinds[k].chunks = 0;
    for (u32 i = 0; i < c->count; i++) {
        Known const *x = &c->all[i];
        out->malloc_bytes += x->size;
        if (x->kind == NO_KIND) {
            unknown[x->name].count++;
            unknown[x->name].chunks++;
            unknown[x->name].bytes += x->size;
            continue;
        }
        Kind *k = &c->kinds[x->kind];
        k->count += k->row ? 1 : x->many;
        k->chunks++;
        k->bytes += x->size;
    }
    out->malloc_count = c->count;
    for (u32 k = 0; k < c->kind_count; k++) {
        Kind const *is = &c->kinds[k];
        of_kind[k] = NO_KIND;
        if (!is->count)
            continue;
        of_kind[k] = count;
        String8 module;
        u8 whose = kind_whose(c, s, p, is, arena, &module);
        types[count++] = (HeapType){ .key = Str8Copy(arena, is->key),
                                     .name = Str8Copy(arena, is->name),
                                     .module = module,
                                     .whose = whose,
                                     .whose_unsaid = is->whose_unsaid,
                                     .kind = is->kind,
                                     .count = is->count,
                                     .bytes = is->bytes,
                                     .chunks = is_c(c, s, is) ? is->chunks : 0 };
    }
    for (u32 i = 0; i < c->name_count; i++) {
        of_name[i] = NO_KIND;
        if (!unknown[i].count)
            continue;
        of_name[i] = count;
        HeapType *u = &types[count++];
        *u = unknown[i];
        u->kind = Type_Unknown;
        u->name = Str8Match(c->names[i], Str8Lit("(found)")) ? Str8Lit("not seen being allocated")
                                                             : Str8Copy(arena, c->names[i]);
        u->key = Str8F(arena, "?/%.*s", Str8Expand(c->names[i]));
    }
    out->types = types;
    out->count = count;
    if (tight)
        *tight = census_tight(c, arena, of_kind, of_name, count);

    /* which points to which: by pairs */
    ArenaTemp t = ScratchGet(&arena, 1);
    enum {
        LINKS = HEAP_LINKS_MOST
    };
    RtCache pairs = Rt_CacheMake(t.arena, LINKS * 2);
    out->links = PushArrayNoZero(arena, HeapTypeLink, LINKS);
    for (u32 i = 0; i < c->edge_count; i++) {
        Edge e = c->edge[i];
        if (e.from & FROM_ROOT || c->all[e.from].kind == NO_KIND || c->all[e.to].kind == NO_KIND)
            continue;
        u32 from = of_kind[c->all[e.from].kind], to = of_kind[c->all[e.to].kind];
        b32 found;
        u64 *slot = Rt_CacheSlot(&pairs, ((u64)from << 32 | to) + 1, &found);
        if (!slot)
            continue;
        if (!found) {
            *slot = out->link_count;
            out->links[out->link_count++] = (HeapTypeLink){ from, to, 0 };
        }
        out->links[*slot].count++;
    }
    ScratchRelease(t);
    out->by_file = b_true;
    out->counted = b_true; /* (what was not freed is there, whether anybody uses it or not) */
    out->told = Census_WhoseTold(c, arena);
    String8 missing = Lang_Missing(arena);
    if (missing.size)
        out->told = Str8F(arena, "%.*s. %.*s", Str8Expand(out->told), Str8Expand(missing));
    b32 stacks = Rt_StacksCut(p)->cut;
    String8 array =
        Str8Lit("Of an array with very many pointers only the beginning is followed, at most 131,072 of them: "
                "what the others lead to may be here.");
    String8 stack =
        Str8Lit("Of a deep stack, or of very many threads, only a part is read: what only the variables in the rest "
                "lead to may be here.");
    if (c->cut || stacks)
        out->hint = Str8F(arena, "%.*s%s%.*s", Str8Expand(c->cut ? array : Str8(0, 0)), c->cut && stacks ? " " : "",
                          Str8Expand(stacks ? stack : Str8(0, 0)));
}

internal HeapKept *heap_kept(Proc *p) {
    b32 fresh;
    return Rt_Kept(p, "dwarf heap", sizeof(HeapKept), &fresh);
}

/* A file's units, by the kind of the first: 4, their contents are in files of their own (.dwo). *types: one of them has
 * nothing but a type */
internal u32 units_of(String8 info, b32 *types) {
    u32 first = 0;
    *types = b_false;
    for (u64 at = 0; at + 12 < info.size;) {
        u64 length = GetLE(info.str + at, 4);
        u32 version = (u32)GetLE(info.str + at + 4, 2), kind = version >= 5 ? info.str[at + 6] : 1;
        first = first ? first : kind;
        *types = *types || kind == 2;
        if (!length || length >= 0xfffffff0u)
            break;
        at += 4 + length;
    }
    return first;
}

/* has a file of the program's, by its path, debug info? Looked at once */
internal b32 file_has(Proc *p, String8 path) {
    HeapKept *kept = heap_kept(p);
    u64 of = Str8Hash(path) | 1;
    if (path.size && kept->of != of) {
        kept->of = of;
        ArenaTemp t = ScratchGet(0, 0);
        ElfFile file = Dw_Open(t.arena, p, path);
        String8 info = Elf_Section(t.arena, &file, ".debug_info");
        b32 types;
        u32 kind = units_of(info, &types);
        kept->has = info.size > 0;
        kept->elsewhere = kind == 4 ? "its debug info is in files of its own (-gsplit-dwarf), and those aren't read"
                          : types || Elf_HasSection(&file, ".debug_types")
                              ? "its debug info keeps its types apart (-fdebug-types-section), and those aren't read"
                              : 0;
        Elf_Close(&file);
        ScratchRelease(t);
    }
    return path.size && kept->has;
}

b32 Dwarf_Has(Proc *p, Mappings maps) {
    return file_has(p, Census_Program(maps));
}

internal b32 knows_a_struct(Census const *c) {
    for (u32 i = 0; i < c->count; i++)
        if (c->all[i].kind != NO_KIND && !c->kinds[c->all[i].kind].row)
            return b_true;
    return b_false;
}

b32 Dwarf_HeapAnew(Proc *p) {
    HeapKept *kept = heap_kept(p);
    if (!kept->going)
        return b_false;
    Census_Free(kept->going);
    kept->going = 0;
    return b_true;
}

b32 Dwarf_HeapTypes(DwHeap const *heap, Arena *arena, HeapTypes *out, Spread **tight) {
    Proc *p = heap->p;
    HeapKept *kept = heap_kept(p);
    DwState *s = Dw_State(p);
    MemZero(out, sizeof(*out));
    if (!kept->going) {
        kept->going = &kept->rooms[kept->done == &kept->rooms[0]];
        if (!kept->proven.all.cap)
            kept->proven = Tally_Make(Rt_KeptArena(p), 1 << 16);
        Census_Begin(kept->going, p, s, heap, &kept->proven);
        kept->going->before = kept->done;
    }
    Census *c = kept->going;
    b32 whole = s->file_count && Census_Continue(c, s, heap, PIECE_MS, &out->working);
    if (s->file_count && !whole)
        return b_false;
    /* (what is missing may be a library's alone) */
    if (!whole || (kept->elsewhere && !kept->done && !knows_a_struct(c))) {
        out->never = !Dwarf_Has(p, heap->maps) ? Str8Lit("it has no debug info (cc -g)")
                     : kept->elsewhere         ? Str8C(kept->elsewhere)
                                               : Str8Lit("its debug info can't be read");
        Census_Free(c);
        kept->going = 0;
        return b_false;
    }
    if (kept->done)
        Census_Free(kept->done);
    kept->done = c;
    kept->going = 0;
    census_told(c, s, p, arena, out, tight);
    return b_true;
}

/* ---- single objects ---- */

/* the chunk of the census an address is in, if it is still the one it was; NO_KIND if none */
internal u32 still_known(Census const *c, DwHeap const *heap, u64 addr) {
    u32 at = SortedAfter(c->all, c->count, addr, addr);
    if (!at || addr >= c->all[at - 1].addr + Max(c->all[at - 1].size, 1ull))
        return NO_KIND;
    Known const *k = &c->all[at - 1];
    u32 now = SortedFrom(heap->chunks, heap->count, addr, k->addr);
    b32 same = now < heap->count && heap->chunks[now].addr == k->addr && heap->chunks[now].size == k->size &&
               heap->chunks[now].born_ns == k->born;
    return same ? at - 1 : NO_KIND;
}

b32 Dwarf_HeapBlock(DwHeap const *heap, u64 addr, b32 *before) {
    Census const *c = heap_kept(heap->p)->done;
    u32 at = c ? still_known(c, heap, addr) : NO_KIND;
    if (at == NO_KIND || c->all[at].kind == NO_KIND)
        return b_false;
    Known const *k = &c->all[at];
    *before = k->born == BORN_BEFORE;
    return b_true;
}

/* where in a chunk the object begins that a place in it is in */
internal u64 object_begin(Known const *k, Kind const *kind, u64 in) {
    return in < k->off || kind->row || !kind->size ? k->off : k->off + (in - k->off) / kind->size * kind->size;
}

/* object number `e` of a chunk: how far it is from the first place */
internal u64 object_at(Known const *k, Kind const *kind, u32 e) {
    return (k->slots ? k->slots[e] : e) * kind->size;
}

/* how many places a hash table has, full or empty: they lie before its marks */
internal u64 table_places(Known const *k, Kind const *kind) {
    return (k->marked - k->off) / kind->size;
}

/* Is there an object at a place in a chunk now? In a hash table a place may be empty, and one that was taken out leaves its bytes
 * there: only its mark says so, the last place's first */
internal b32 is_filled(DwHeap const *heap, Known const *k, Kind const *kind, u64 begin) {
    if (!k->marked) {
        /* (a queue round its end: from the first on, or from the beginning up to the last) */
        u64 at = begin < k->off ? 0 : (begin - k->off) / kind->size;
        return !k->slots || at >= k->slots[0] || at <= k->slots[k->many - 1];
    }
    u64 places = table_places(k, kind);
    u64 place = begin < k->off ? places : (begin - k->off) / kind->size;
    if (place >= places)
        return b_false;
    ArenaTemp t = ScratchGet(0, 0);
    u8 const *mark = Rt_ReadBytes(heap->p, t.arena, k->addr + k->marked + places - 1 - place, 1);
    b32 filled = mark && !(*mark & 0x80);
    ScratchRelease(t);
    return filled;
}

internal u32 kind_by_key(Census *c, String8 key) {
    for (u32 k = 0; k < c->kind_count; k++)
        if (Str8Match(c->kinds[k].key, key))
            return k;
    return NO_KIND;
}

/* does a pointer lead to an object of the very type it is declared to? */
internal b32 points_to_its_type(Census const *c, DwHeap const *heap, TypedField const *part) {
    u64 to = part->kind == Value_Pointer && part->bytes ? GetLE(part->bytes, 8) : 0;
    u32 in = to ? still_known(c, heap, to) : NO_KIND;
    if (in == NO_KIND || c->all[in].kind == NO_KIND)
        return b_false;
    Kind const *its = &c->kinds[c->all[in].kind];
    if (its->row || (to - c->all[in].addr) % its->size)
        return b_false;
    /* (`struct Node *`: one of its words is the name) */
    for (String8 rest = part->type; rest.size;)
        if (Str8Match(Str8Eat(&rest, ' '), its->plain))
            return b_true;
    return b_false;
}

/* the object of a chunk that begins at `at` in it: its fields said by the type, each pointer with what it leads to */
internal b32 object_said(Census *c, DwState *s, DwHeap const *heap, u32 chunk, u64 at, Arena *arena, HeapObject *out) {
    enum {
        FIELDS = 200,
        TEXT = 80
    };
    Known const *k = &c->all[chunk];
    Kind const *kind = &c->kinds[k->kind];
    u64 size = kind->row ? kind->size * k->many : kind->size;
    at += k->off;
    MemZero(out, sizeof(*out));
    u32 len = (u32)Min(size, (u64)READ_MOST);
    u8 *bytes = Rt_ReadBytes(heap->p, arena, k->addr + at, len);
    b32 filled = bytes && is_filled(heap, k, kind, at);
    if (heap->model)
        Model_CatchUp(heap->model);
    if (!filled || !Known_Lives(heap->model, k))
        return b_false; /* (taken out or freed since the look, and maybe another's: that isn't it) */
    *out = (HeapObject){ .addr = k->addr + at,
                         .mark = mark_of(k, at),
                         .size = (u32)Min(size, (u64)0xffffffff),
                         .key = Str8Copy(arena, kind->key) };
    if (kind->is_vacant) {
        u64 places = k->size / kind->size;
        out->says = places == 1
                        ? Str8Lit("1 place, and nobody knows whether it is used")
                        : Str8F(arena, "%llu places, and nobody knows how many are used", (unsigned long long)places);
        return b_true;
    }
    if (kind->kind == Type_Bytes) {
        u64 text = 0;
        while (text < len && bytes[text])
            text++;
        u64 shown = Min(text, (u64)TEXT);
        out->says = Str8F(arena, "\"%.*s\"", Str8Expand(Rt_Text(arena, bytes, shown, TEXT)));
        out->full = shown < text ? text : 0;
        out->data = out->addr;
        out->data_len = size;
        return b_true;
    }
    DwFile *df = &s->files[kind->file];
    u32 die = c->trees[kind->file].die_of[kind->type];
    PageView view = { bytes, len, 0, 0, len };
    Emit e = {
        .p = heap->p, .df = df, .arena = arena, .pg = &view, .typed = b_true, .alone = b_true, .keep_to = FIELDS
    };
    e.chunks = heap->chunks;
    e.chunk_count = heap->count;
    e.maps = &heap->maps;
    for (u32 i = 0; i < (kind->row ? k->many : 1u) && e.part_count < FIELDS && i * kind->size < len; i++)
        Dw_EmitType(&e, die, i * kind->size, kind->row ? Str8F(arena, "[%u]", i) : Str8(0, 0), 0);
    out->fields = PushArray(arena, ObjectField, e.part_count + 1);
    b32 *plain = PushArray(arena, b32, e.part_count + 1);
    for (u32 i = 0; i < e.part_count; i++) {
        TypedField const *part = &e.parts[i];
        if (part->kind == Value_Group)
            continue; /* (its members follow it) */
        /* Of a union the first; but if another is a pointer to just what lies there, it is that one that was meant */
        b32 instead = part->other && out->field_count && points_to_its_type(c, heap, part) &&
                      out->fields[out->field_count - 1].off == (u32)part->off;
        if (part->other && !instead)
            continue;
        ObjectField *f = &out->fields[instead ? out->field_count - 1 : out->field_count++];
        *f = (ObjectField){
            .name = part->path, .off = (u32)part->off, .len = part->len, .says = part->value, .full = part->full
        };
        /* what a container's node has for the container, its neighbours and its colour, is told beside the row */
        b32 own = kind->node && kind->lang->is_own && kind->lang->is_own(f->name);
        if (own)
            f->name = Str8F(arena, "(%.*s)", Str8Expand(f->name));
        plain[f - out->fields] = part->kind != Value_Pointer && !own;
        if (part->kind != Value_Pointer)
            continue;
        u64 to = part->bytes ? GetLE(part->bytes, 8) : 0;
        u32 in = to ? still_known(c, heap, to) : NO_KIND;
        f->says = !to && !part->said ? Str8Lit("NULL") : part->leads;
        if (in != NO_KIND && c->all[in].kind != NO_KIND) {
            Kind const *its = &c->kinds[c->all[in].kind];
            u64 first = object_begin(&c->all[in], its, to - c->all[in].addr);
            if (c->all[in].marked && to == c->all[in].addr + c->all[in].marked)
                first = c->all[in].off + object_at(&c->all[in], its, 0); /* (a map's own pointer: its first item) */
            b32 there = is_filled(heap, &c->all[in], its, first);
            f->to = there ? c->all[in].addr + first : 0;
            f->to_mark = there ? mark_of(&c->all[in], first) : 0;
            f->to_key = there ? Str8Copy(arena, its->key) : Str8(0, 0);
            /* (C++'s pointer to a base class, or to what a container's nodes begin with: what is really there says more) */
            i64 real = c->trees[its->file].die_of[its->type];
            if (there && part->one && !its->row && !its->begins && !its->is_vacant &&
                !s->files[its->file].dies[real].c) {
                ShortIn at_it = { .p = heap->p, .df = &s->files[its->file], .arena = arena };
                at_it.chunks = heap->chunks;
                at_it.chunk_count = heap->count;
                f->says = Short_Leads(&at_it, real, f->to, 0);
            }
            if (!there && !part->said)
                f->says = Str8(0, 0); /* (what was taken out of a table) */
            else if (there && !its->row && f->says.size && !part->said)
                f->says = Str8F(arena, "{%.*s}", Str8Expand(f->says));
        }
        if (to && !f->says.size && !f->to_key.size)
            f->says = Str8F(arena, "0x%llx", (unsigned long long)to);
    }
    u32 told = 0;
    for (u32 i = 0; i < out->field_count && told < 3; i++)
        if (plain[i] && out->fields[i].says.size)
            out->says =
                Str8F(arena, "%.*s%s%.*s", Str8Expand(out->says), told++ ? ", " : "", Str8Expand(out->fields[i].says));
    /* (in braces, as C writes one) */
    out->says = Str8F(arena, "{%.*s%s}", Str8Expand(Str8Prefix(out->says, Min(out->says.size, (usize)TEXT))),
                      out->says.size && out->says.size <= TEXT ? "" : "...");
    ShortIn in = {
        .p = heap->p, .df = df, .arena = arena, .chunks = heap->chunks, .chunk_count = heap->count, .maps = &heap->maps
    };
    Short whole;
    if (kind->row) {
        /* (letters of two or four bytes: what they read as, up to their end) */
        u64 letters = 0;
        String8 text = c->types[kind->file].types[kind->type].kind == DwType_Letter
                           ? Short_Wide(arena, bytes, len, (u32)kind->size, TEXT, &letters)
                           : Str8(0, 0);
        out->says = letters ? Str8F(arena, "\"%.*s\"%s", Str8Expand(text), letters > TEXT ? "..." : "")
                            : Str8F(arena, "%u of them", k->many);
    } else if (!df->dies[Dw_Strip(df, die)].c && Dw_Short(&in, die, bytes, len, 0, &whole)) {
        out->says = Short_Cut(arena, whole.says, TEXT);
        out->full = whole.full;
        if (!out->field_count) /* (`None`: it has nothing in it, and says so) */
            out->fields[out->field_count++] =
                (ObjectField){ .name = Str8Lit("value"), .len = len, .says = out->says, .full = out->full };
    }
    /* (what it points to was read after it, and is its own only if it is there still) */
    if (heap->model)
        Model_CatchUp(heap->model);
    return Known_Lives(heap->model, k);
}

HeapSays Dw_HeapSays(Proc *p, Chunk const *chunk, DwFile **file, i64 *type, u64 *many) {
    Census *c = heap_kept(p)->done;
    DwState *s = Dw_State(p);
    u32 at = c ? SortedAfter(c->all, c->count, addr, chunk->addr) : 0;
    Known const *k = at ? &c->all[at - 1] : 0;
    if (!k || k->addr != chunk->addr || k->size != chunk->size || k->born != chunk->born_ns)
        return HeapSays_Nothing;
    if (k->kind == NO_KIND)
        return HeapSays_Unknown;
    Kind const *kind = &c->kinds[k->kind];
    if (kind->is_vacant || k->off || k->slots || k->marked)
        return is_c(c, s, kind) ? HeapSays_Unknown
                                : HeapSays_Room; /* (not one behind the other from its beginning on) */
    *file = &s->files[kind->file];
    *type = c->trees[kind->file].die_of[kind->type];
    *many = Max(k->many, 1u);
    return HeapSays_Type;
}

u32 Dwarf_HeapValues(DwHeap const *heap, Arena *arena, String8 key, u64 skip, u32 max, HeapObject *out) {
    Census *c = heap_kept(heap->p)->done;
    u32 kind = c ? kind_by_key(c, key) : NO_KIND, count = 0;
    for (u32 i = 0; kind != NO_KIND && i < c->count && count < max; i++) {
        Known const *k = &c->all[i];
        if (k->kind != kind)
            continue;
        u32 many = c->kinds[kind].row ? 1 : k->many;
        if (skip >= many) {
            skip -= many;
            continue;
        }
        if (still_known(c, heap, k->addr) == NO_KIND) {
            skip = 0;
            continue;
        }
        for (u32 e = (u32)skip; e < many && count < max; e++)
            count += object_said(c, Dw_State(heap->p), heap, i, object_at(k, &c->kinds[kind], e), arena, &out[count]);
        skip = 0;
    }
    return count;
}

String8 Dwarf_HeapKeyOf(DwHeap const *heap, u64 chunk) {
    Census const *c = heap_kept(heap->p)->done;
    u32 at = c ? still_known(c, heap, chunk) : NO_KIND;
    return at == NO_KIND || c->all[at].kind == NO_KIND ? Str8(0, 0) : c->kinds[c->all[at].kind].key;
}

u32 Dwarf_HeapStacks(DwHeap const *heap, Arena *arena, TypeStack **out) {
    Census const *c = heap_kept(heap->p)->done;
    u32 count = 0, cap = 1024;
    *out = 0;
    if (!c || !heap->model)
        return 0;
    ArenaTemp t = ScratchGet(&arena, 1);
    u32 pairs = 1 << 12;
    while (pairs < c->count * 2ull + 16 && pairs < 1u << 22)
        pairs *= 2;
    RtCache by = Rt_CacheMake(t.arena, pairs);
    TypeStack *all = PushArrayNoZero(t.arena, TypeStack, cap);
    for (u32 i = 0; i < c->count; i++) {
        Known const *k = &c->all[i];
        b32 known = k->kind != NO_KIND, found;
        u64 *slot = Rt_CacheSlot(&by, (((u64)(known ? k->kind : k->name) << 32 | k->stack) << 1 | known) + 1, &found);
        if (!slot)
            break;
        if (!found) {
            if (count == cap) {
                TypeStack *more = PushArrayNoZero(t.arena, TypeStack, 2 * (usize)cap);
                MemCopy(more, all, cap * sizeof(*all));
                all = more;
                cap *= 2;
            }
            *slot = count;
            all[count++] = (TypeStack){ .key = known ? Str8Copy(arena, c->kinds[k->kind].key)
                                                     : Str8F(arena, "?/%.*s", Str8Expand(c->names[k->name])),
                                        .stack = k->stack };
        }
        all[*slot].bytes += k->size;
    }
    *out = PushArrayNoZero(arena, TypeStack, count + 1);
    MemCopy(*out, all, count * sizeof(*all));
    ScratchRelease(t);
    return count;
}

/* what C calls a struct without a name of its own: `typedef struct {...} user;` */
internal b32 is_plain_name(String8 name) {
    for (usize i = 0; i < name.size; i++) {
        u8 c = name.str[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || (i && c >= '0' && c <= '9')))
            return b_false;
    }
    return name.size > 0;
}

u32 Dwarf_HeapDeclared(DwHeap const *heap, Arena *arena, TypeDeclared **out) {
    Census *c = heap_kept(heap->p)->done;
    DwState *s = Dw_State(heap->p);
    u32 count = 0;
    *out = PushArray(arena, TypeDeclared, c ? c->kind_count + 1 : 1);
    for (u32 k = 0; c && k < c->kind_count; k++) {
        Kind const *is = &c->kinds[k];
        CodePlace at;
        if (is->count && !is->row &&
            Dw_DeclaredPlace(heap->p, &s->files[is->file], c->trees[is->file].die_of[is->type], &at)) {
            if (!at.name.size && is_plain_name(is->name))
                at.name = Str8Copy(arena, is->name);
            (*out)[count++] = (TypeDeclared){ .key = Str8Copy(arena, is->key), .at = at };
        }
    }
    return count;
}

u32 Dwarf_HeapChunks(DwHeap const *heap, Arena *arena, String8 key, u32 **out) {
    Census *c = heap_kept(heap->p)->done;
    u32 kind = c ? kind_by_key(c, key) : NO_KIND, name = NO_KIND, count = 0;
    String8 maker = Str8Lit("?/");
    if (c && kind == NO_KIND && Str8HasPrefix(key, maker))
        for (u32 i = 0; i < c->name_count && name == NO_KIND; i++)
            if (Str8Match(c->names[i], Str8Skip(key, maker.size)))
                name = i;
    *out = PushArrayNoZero(arena, u32, heap->count + 1);
    if ((kind == NO_KIND && name == NO_KIND) || (kind != NO_KIND && !is_c(c, Dw_State(heap->p), &c->kinds[kind])))
        return 0;
    /* (both by address: once through) */
    for (u32 i = 0, at = 0; i < c->count; i++) {
        Known const *k = &c->all[i];
        if (k->kind != kind || (kind == NO_KIND && k->name != name))
            continue;
        while (at < heap->count && heap->chunks[at].addr < k->addr)
            at++;
        if (at < heap->count && heap->chunks[at].addr == k->addr && heap->chunks[at].size == k->size &&
            heap->chunks[at].born_ns == k->born)
            (*out)[count++] = at;
    }
    return count;
}

b32 Dwarf_HeapObjectAt(DwHeap const *heap, Arena *arena, u64 addr, HeapObject *out) {
    Census *c = heap_kept(heap->p)->done;
    MemZero(out, sizeof(*out));
    u32 at = c ? still_known(c, heap, addr) : NO_KIND;
    if (at == NO_KIND || c->all[at].kind == NO_KIND)
        return b_false;
    Known const *k = &c->all[at];
    Kind const *kind = &c->kinds[k->kind];
    u64 in = addr - k->addr;
    in = object_begin(k, kind, in);
    if (!is_filled(heap, k, kind, in))
        return b_false;
    *out = (HeapObject){ .addr = k->addr + in, .mark = mark_of(k, in), .key = Str8Copy(arena, kind->key) };
    return b_true;
}

b32 Dwarf_HeapInUnion(DwHeap const *heap, Arena *arena, u64 addr, String8 *around) {
    Census *c = heap_kept(heap->p)->done;
    u32 at = c ? still_known(c, heap, addr) : NO_KIND;
    *around = Str8(0, 0);
    if (at == NO_KIND || c->all[at].kind == NO_KIND)
        return b_false;
    Known const *k = &c->all[at];
    Kind const *kind = &c->kinds[k->kind];
    if (kind->kind == Type_Bytes || kind->is_vacant || !kind->size || addr < k->addr + k->off)
        return b_false;
    return Dw_InUnion(&Dw_State(heap->p)->files[kind->file], arena, c->trees[kind->file].die_of[kind->type],
                      (addr - k->addr - k->off) % kind->size, around);
}

b32 Dwarf_HeapValueAt(DwHeap const *heap, Arena *arena, String8 key, u64 addr, u64 mark, HeapObject *out) {
    Census *c = heap_kept(heap->p)->done;
    u32 kind = c ? kind_by_key(c, key) : NO_KIND;
    if (kind == NO_KIND)
        return b_false;
    if (!addr) { /* where it was isn't known any more: nothing moves, so it is where that mark comes from */
        for (u32 i = 0; i < c->count && !addr; i++)
            for (u32 e = 0; c->all[i].kind == kind && e < (c->kinds[kind].row ? 1 : c->all[i].many) && !addr; e++)
                if (mark_of(&c->all[i], c->all[i].off + object_at(&c->all[i], &c->kinds[kind], e)) == mark)
                    addr = c->all[i].addr + c->all[i].off + object_at(&c->all[i], &c->kinds[kind], e);
    }
    u32 at = addr ? still_known(c, heap, addr) : NO_KIND;
    if (at == NO_KIND || c->all[at].kind != kind || addr < c->all[at].addr + c->all[at].off ||
        (mark && mark_of(&c->all[at], addr - c->all[at].addr) != mark))
        return b_false;
    return object_said(c, Dw_State(heap->p), heap, at, addr - c->all[at].addr - c->all[at].off, arena, out);
}

u32 Dwarf_HeapHeldBy(DwHeap const *heap, Arena *arena, u64 addr, u32 max, HeapObject *out, ObjectField *field_of) {
    Census *c = heap_kept(heap->p)->done;
    DwState *s = Dw_State(heap->p);
    u32 target = c ? still_known(c, heap, addr) : NO_KIND, count = 0;
    if (target == NO_KIND)
        return 0;
    Known const *k = &c->all[target];
    u64 size = k->kind == NO_KIND || c->kinds[k->kind].row ? k->size : c->kinds[k->kind].size;
    u32 last = NO_KIND;
    for (u32 i = 0; i < c->edge_count; i++) {
        Edge e = c->edge[i];
        if (e.to != target || e.from == last)
            continue; /* (a chunk's pointers lie together) */
        last = e.from;
        if (e.from & FROM_ROOT) {
            if (count < max) {
                out[count] = (HeapObject){ .says = Str8F(arena, "the variable %.*s",
                                                         Str8Expand(c->roots[e.from & ~FROM_ROOT])) };
                field_of[count] = (ObjectField){ 0 };
            }
            count++;
            continue;
        }
        Known const *from = &c->all[e.from];
        if (from->kind == NO_KIND || still_known(c, heap, from->addr) == NO_KIND)
            continue;
        /* read again: which of its objects, and by which field, if it still does */
        Kind const *its = &c->kinds[from->kind];
        b32 met = b_false;
        for (u32 o = 0, run; o < from->many && !met; o += run) {
            ArenaTemp t = ScratchGet(&arena, 1);
            u64 begin;
            run = Known_Run(from, its->size, o, &begin);
            u32 len = Read_Most(its, run);
            u8 *bytes = Rt_ReadBytes(heap->p, t.arena, from->addr + begin, len);
            for (u32 r = 0; bytes && r < run && !met; r++)
                for (u32 q = 0; q < its->ptr_count && !met; q++) {
                    KindPtr const *ptr = &its->ptrs[q];
                    u64 at = r * its->size + ptr->off, v = at + 8 <= len ? GetLE(bytes + at, 8) : 0;
                    /* (a list's owner has all that are in it) */
                    b32 leads = ptr->len_at ? v >= k->addr && v < k->addr + k->size : v >= addr && v < addr + size;
                    if (!leads || !Ptr_Holds(ptr, bytes, r * its->size, len))
                        continue;
                    met = b_true;
                    if (count >= max)
                        break;
                    u64 first = its->row ? 0 : begin - from->off + r * its->size;
                    if (!object_said(c, s, heap, e.from, first, arena, &out[count]))
                        break;
                    u64 off = begin - from->off + at - first;
                    field_of[count] = (ObjectField){ .off = (u32)off };
                    for (u32 f = 0; f < out[count].field_count; f++)
                        if (out[count].fields[f].off == off)
                            field_of[count] = out[count].fields[f];
                    out[count].fields = 0;
                    out[count].field_count = 0;
                }
            ScratchRelease(t);
        }
        count += met;
    }
    return count;
}
