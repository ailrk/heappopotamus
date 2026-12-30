/*
 * Going through a program's heap by its debug info, to tell which type each chunk is of.
 *
 * First all that is said of each chunk is gathered (Evidence): who made it (heap_dwarf_makers.c); and from the program's
 * variables on, what each typed pointer that leads to it, or into it, says it is. What such a pointer leads to is gone on
 * from in turn. Then each chunk is judged by all that was heard of it. That may lead further (an array is one: now its
 * other elements are gone on from), so it goes round until nothing new comes. At last every chunk is read once more, for
 * who points to whom.
 *
 * A pointer to a struct says how the memory there begins, and no more: half of a program's pointers may be to a header
 * that all its objects share. What contradicts itself isn't known, and is told so: a wrong type is worse than none.
 */

#include "heap_dwarf_heap.h"

#define BATCH      256       /* pieces of memory read at once */
#define PTRS_MOST  (1 << 17) /* pointers in one object that are followed: a table of a hash has many */
#define AT_ONCE    MB(16)    /* and so much of it */
#define BIG_MOST   MB(64)    /* so much of objects bigger than READ_MOST; of the others only their beginning */
#define EDGES_MOST (1 << 25) /* pointers kept, for who holds what */
#define ROUNDS     12

/* ---- types ---- */

/* what tells two structs of one name apart: their members' names, places and types */
internal u64 shape_of(DwGlobals const *all, DwType const *is) {
    u64 h = is->kind;
    for (u32 f = 0; f < is->field_count; f++) {
        DwField const *field = &is->fields[f];
        h = (h ^ Str8Hash(field->name) ^ field->off << 32) * 0x9e3779b97f4a7c15ull;
        h = (h ^ (field->type == DW_NONE ? 1 : Str8Hash(all->types[field->type].name))) * 0x94d049bb133111ebull;
    }
    return h ^ h >> 32;
}

internal b32 has_open_end(DwGlobals const *all, DwType const *is) {
    for (u32 guard = 0; guard < 8 && is->kind == DwType_Struct && is->field_count; guard++) {
        DwField const *last = &is->fields[is->field_count - 1];
        if (last->type == DW_NONE)
            return b_false;
        u64 const size = is->size;
        is = &all->types[all->types[last->type].bare];
        if (is->kind == DwType_Array)
            return !is->count;
        if (is->size && last->off >= size)
            return b_true; /* (one of a row that begins where the struct ends) */
    }
    return b_false;
}

internal u32 kind_add(Census *c, Kind made) {
    b32 found;
    u64 *slot = Rt_CacheSlot(&c->by_key, Str8Hash(made.key), &found);
    if (!slot)
        return NO_KIND;
    if (found)
        return (u32)*slot;
    if (c->kind_count == c->kinds_cap) {
        u32 cap = c->kinds_cap ? c->kinds_cap * 2 : 256;
        Kind *more = PushArrayNoZero(c->data, Kind, cap);
        if (c->kind_count)
            MemCopy(more, c->kinds, c->kind_count * sizeof(Kind));
        c->kinds = more;
        c->kinds_cap = cap;
    }
    c->kinds[c->kind_count] = made;
    *slot = c->kind_count;
    return c->kind_count++;
}

/* Do others inherit from a class, by its name? Then a pointer to it says how an object begins, and a chunk of ten times its
 * size isn't ten of them, but one of those others */
internal b32 is_base(Census *c, DwState *s, u32 file, String8 name) {
    b32 found;
    if (!c->bases[file].cap) {
        DwFile *df = &s->files[file];
        u32 count = 0, cap = 64;
        for (u32 i = 0; i < df->count; i++)
            count += df->dies[i].tag == T_inheritance;
        while (cap < count * 2 + 16)
            cap *= 2;
        c->bases[file] = Rt_CacheMake(c->data, cap);
        for (u32 i = 0; i < df->count; i++) {
            i64 of =
                df->dies[i].tag == T_inheritance && df->dies[i].type ? Dw_Strip(df, Dw_At(df, df->dies[i].type)) : -1;
            if (of >= 0 && df->dies[of].name.size)
                (void)Rt_CacheSlot(&c->bases[file], Str8Hash(df->dies[of].name) | 1, &found);
        }
    }
    (void)Kept_Has(&c->bases[file], Str8Hash(name) | 1, &found);
    return found;
}

/* `a::Item`, `a::State[]`: what a type is called if another has its name, or the name of what it is a row of */
internal String8 told_apart(Census *c, DwFile *df, i64 die, String8 name) {
    for (u32 guard = 0; die >= 0 && guard < 8; guard++) {
        Die const *d = &df->dies[die];
        usize at = Dw_HasNamesake(df, die) ? Str8FindSubstr(name, d->name) : STR8_NOT_FOUND;
        if (at != STR8_NOT_FOUND) {
            String8 full = Dw_FullName(c->data, df, die, Lang_Of(d)->crates);
            return Str8Cat3(c->data, Str8Prefix(name, at), Lang_ShortName(Lang_Of(d), c->data, full),
                            Str8Skip(name, at + d->name.size));
        }
        die = d->tag == T_array || d->tag == T_pointer ? Dw_Strip(df, d->type ? Dw_At(df, d->type) : -1) : -1;
    }
    return name;
}

/* the kind of a file's type; NO_KIND if it says nothing of memory */
internal u32 kind_of(Census *c, DwState *s, u32 file, u32 type) {
    if (type == DW_NONE)
        return NO_KIND;
    if (type >= c->kind_cap[file]) {
        u32 cap = Max(c->types[file].type_count, type + 1) * 2;
        u32 *more = PushArray(c->data, u32, cap);
        if (c->kind_cap[file])
            MemCopy(more, c->kind_of[file], c->kind_cap[file] * sizeof(u32));
        c->kind_of[file] = more;
        c->kind_cap[file] = cap;
    }
    if (c->kind_of[file][type])
        return c->kind_of[file][type] - 1;
    DwGlobals const *all = &c->types[file];
    DwType const *named = &all->types[type], *is = &all->types[named->bare];
    if (!is->size || is->kind == DwType_Function || is->kind == DwType_Other)
        return NO_KIND;

    /* a struct by its own name, else by a typedef's */
    b32 record = is->kind == DwType_Struct || is->kind == DwType_Union;
    u32 bare = named->bare, other = Dw_TreeNamesakes(&c->trees[file], bare);
    if (record && other & NAMESAKE_OPEN) {
        bare = Dw_TreeKnown(&c->trees[file], type);
        other = Dw_TreeNamesakes(&c->trees[file], bare);
        /* (it may have taken more types: they are in another place then) */
        named = &all->types[type], is = &all->types[bare];
    }
    Die const *die = &s->files[file].dies[c->trees[file].die_of[bare]];
    String8 name = !record ? is->name : die->name.size ? die->name : named->name;
    Kind made = { .file = file, .type = bare, .size = is->size, .kind = Type_Value, .lang = Lang_Of(die) };
    if (record) {
        made.open_end = has_open_end(all, is);
        made.header = !die->c && is_base(c, s, file, name);
        made.node = made.lang->is_node && made.lang->is_node(name);
        made.key = Str8F(c->data, "%.*s/%llu/%08x", Str8Expand(name), (unsigned long long)is->size,
                         (u32)shape_of(all, is) ^ other);
    } else {
        made.row = b_true;
        made.kind =
            is->kind == DwType_Letter && is->size == 1 ? Type_Bytes : Type_Array; /* (wider ones are no bytes) */
        name = Str8F(c->data, "%.*s[]", Str8Expand(name));
        made.key = Str8F(c->data, "%.*s/%llu", Str8Expand(name), (unsigned long long)is->size);
        if (other)
            made.key = Str8F(c->data, "%.*s/%08x", Str8Expand(made.key), other);
    }
    if (!die->c) {
        String8 node =
            made.node ? made.lang->node_name(c->data, &s->files[file], c->trees[file].die_of[bare]) : Str8(0, 0);
        name = node.size ? node : Lang_ShortName(made.lang, c->data, name);
        if (record && !die->name.size && (Str8Match(name, Str8Lit("struct")) || Str8Match(name, Str8Lit("class"))))
            /* (a lambda, mostly: clang calls it a class) */
            name = Str8F(c->data, "unnamed, line %u", die->decl_line);
    }
    made.name = made.plain = name;
    if (!die->c && !made.node && !Str8HasPrefix(name, Str8Lit("_")))
        made.name = told_apart(c, &s->files[file], c->trees[file].die_of[bare], name);
    if (made.lang->whose && !made.row)
        made.lang->whose(c, s, file, c->trees[file].die_of[bare], &made);
    u32 kind = kind_add(c, made);
    if (kind != NO_KIND)
        c->kind_of[file][type] = kind + 1;
    return kind;
}

/* the kind of what only begins with one of these */
internal u32 tail_of(Census *c, u32 kind) {
    if (!c->kinds[kind].tail) {
        Kind made = c->kinds[kind];
        made.key = Str8F(c->data, "%.*s+", Str8Expand(made.key));
        made.name = Str8F(c->data, "begins with %.*s", Str8Expand(made.name));
        made.begins = b_true;
        u32 tail = kind_add(c, made);
        c->kinds[kind].tail = tail == NO_KIND ? kind + 1 : tail + 1;
    }
    return c->kinds[kind].tail - 1;
}

/* the kind of what has room for some, nobody knows how many there are */
internal u32 vacant_of(Census *c, u32 kind) {
    if (!c->kinds[kind].vacant) {
        Kind made = c->kinds[kind];
        made.key = Str8F(c->data, "%.*s room", Str8Expand(made.key));
        /* (`u64[]` is a row of them) */
        made.name = Str8F(c->data, "room for %.*s",
                          Str8Expand(made.row ? Str8Prefix(made.name, made.name.size - 2) : made.name));
        made.is_vacant = made.looked = b_true;
        made.ptr_count = made.tail = 0;
        u32 vacant = kind_add(c, made);
        c->kinds[kind].vacant = vacant == NO_KIND ? kind + 1 : vacant + 1;
    }
    return c->kinds[kind].vacant - 1;
}

/* where the pointers of a type are looked for */
typedef struct {
    Census *c;
    DwState *s;
    u32 file, count;
    KindPtr *out;
    b32 more; /* there are more than PTRS_MOST */
} PtrsOf;

/* the pointers in one of a type, at `off` */
internal void ptrs_add(PtrsOf *o, u32 type, u64 off, u32 depth, b32 maybe, PtrIf const *when) {
    Census *c = o->c;
    if (type == DW_NONE || depth > 24 || o->more)
        return;
    u32 before = o->count, bare = c->types[o->file].types[type].bare;
    DwType const is = c->types[o->file].types[bare]; /* (a copy: taking another type may move them) */
    if (is.kind == DwType_Pointer) {
        if (o->count >= PTRS_MOST) {
            o->more = b_true;
            return;
        }
        u32 to = kind_of(c, o->s, o->file, is.element);
        o->out[o->count++] = (KindPtr){ .off = (u32)off, .to = to, .maybe = maybe, .when = when };
    } else if (is.kind == DwType_Struct || is.kind == DwType_Union) {
        for (u32 f = 0; f < is.field_count; f++) {
            DwField const *field = &is.fields[f];
            PtrIf const *its = when;
            if (field->bits)
                continue;
            if (field->when && field->when->size) {
                PtrIf *made = PushStruct(c->data, PtrIf);
                *made = (PtrIf){
                    .too = when, .off = (u32)(off + field->when->off), .size = field->when->size, .is = *field->when
                };
                its = made;
            }
            ptrs_add(o, field->type, off + field->off, depth + 1, maybe || is.kind == DwType_Union, its);
        }
    } else if (is.kind == DwType_Array && is.element != DW_NONE) {
        u64 each = c->types[o->file].types[c->types[o->file].types[is.element].bare].size;
        for (u64 i = 0; i < is.count && each; i++) {
            ptrs_add(o, is.element, off + i * each, depth + 1, maybe, when);
            if (o->count == before || o->more)
                break; /* (none in the first: none in any) */
        }
    }
    if (is.kind == DwType_Union && o->more)
        o->count = before; /* (what else may be there isn't known: then none of it is) */
    if ((is.kind != DwType_Struct && is.kind != DwType_Union) || o->count == before)
        return;

    Language const *lang = Lang_Of(&o->s->files[o->file].dies[c->trees[o->file].die_of[bare]]);
    if (lang->pointers)
        o->count = lang->pointers(c, o->s, o->file, bare, off, o->out, before, o->count);
}

b32 Ptr_Holds(KindPtr const *ptr, u8 const *bytes, u64 at, u64 len) {
    for (PtrIf const *w = ptr->when; w; w = w->too) {
        if (at + w->off + w->size > len || w->size > 8)
            return b_false;
        u64 v = GetLE(bytes + at + w->off, w->size), mask = w->size == 8 ? ~0ull : (1ull << w->size * 8) - 1;
        if (w->bits) {
            if (!(v & w->bits))
                return b_false;
            continue;
        }
        if (w->below) {
            if (w->below > v)
                return b_false;
            continue;
        }
        if (!w->is.not && v != (w->is.is & mask))
            return b_false;
        for (u32 i = 0; i < w->is.not_count; i++)
            if (v == (w->is.not[i] & mask))
                return b_false;
    }
    return b_true;
}

/* Each pointer in a union knows the next one at its place, the last the first: far from it, where the members are tables */
internal void same_places(KindPtr *ptrs, u32 count) {
    u32 maybes = 0, cap = 64;
    for (u32 i = 0; i < count; i++) {
        ptrs[i].same = i;
        maybes += ptrs[i].maybe;
    }
    if (!maybes)
        return;
    while (cap < maybes * 2 + 2)
        cap *= 2;
    ArenaTemp t = ScratchGet(0, 0);
    RtCache last = Rt_CacheMake(t.arena, cap);
    for (u32 i = 0; i < count; i++) {
        b32 found;
        u64 *at = ptrs[i].maybe ? Rt_CacheSlot(&last, (u64)ptrs[i].off + 1, &found) : 0;
        if (!at)
            continue;
        if (found) {
            ptrs[i].same = ptrs[*at].same;
            ptrs[*at].same = i;
        }
        *at = i;
    }
    ScratchRelease(t);
}

/* so far an object has to be read for its pointers, and for what says whether they are some */
internal u64 ptrs_reach(KindPtr const *ptrs, u32 count, u64 size) {
    u64 to = 8;
    for (u32 i = 0; i < count; i++) {
        KindPtr const *ptr = &ptrs[i];
        u64 own = ptr->blocks ? ptr->queue : 8;
        to = Max(to, ptr->off + own);
        /* (they are + 1, and 0 where there is none) */
        to = Max(to, (u64)Max(ptr->len_at, Max(ptr->head_at, ptr->cap_at)) + 7);
        for (PtrIf const *w = ptr->when; w; w = w->too)
            to = Max(to, (u64)w->off + w->size);
    }
    return Min(to, size);
}

internal b32 is_node_base(Kind const *is) {
    return is->lang->is_node_base && is->lang->is_node_base(is);
}

Kind *Kind_WithPtrs(Census *c, DwState *s, u32 kind) {
    if (!c->kinds[kind].looked) {
        ArenaTemp t = ScratchGet(&c->data, 1);
        KindPtr *found = PushArrayNoZero(t.arena, KindPtr, PTRS_MOST);
        PtrsOf of = { .c = c, .s = s, .file = c->kinds[kind].file, .out = found };
        ptrs_add(&of, c->kinds[kind].type, 0, 0, b_false, 0);
        u32 count = of.count;
        for (u32 i = 0; i < count; i++)
            if (found[i].to != NO_KIND && is_node_base(&c->kinds[found[i].to]))
                found[i].to = NO_KIND;
        /* (making kinds may have moved them: only now is this one's place taken) */
        Kind *k = &c->kinds[kind];
        k->ptrs = PushArrayNoZero(c->data, KindPtr, count + 1);
        if (count)
            MemCopy(k->ptrs, found, count * sizeof(KindPtr));
        k->ptr_count = count;
        same_places(k->ptrs, count);
        k->reach = ptrs_reach(k->ptrs, count, k->size);
        c->cut = c->cut || of.more || k->reach > ONE_MOST;
        k->looked = b_true;
        ScratchRelease(t);
    }
    return &c->kinds[kind];
}

/* (its tree is begun with the first) */
u32 Kind_OfDie(Census *c, DwState *s, u32 file, i64 die) {
    if (die < 0)
        return NO_KIND;
    if (!c->trees[file].df)
        c->trees[file] = Dw_TreeMake(c->data, &s->files[file], &c->types[file]);
    return kind_of(c, s, file, Dw_TreeType(&c->trees[file], die));
}

/* has a type a part of that kind at that place, itself or in what it is made of? */
internal b32 holds_at(Census *c, DwState *s, u32 file, u32 type, u64 off, u32 part, u32 depth) {
    if (type == DW_NONE || depth > 8)
        return b_false;
    if (!off && kind_of(c, s, file, type) == part)
        return b_true;
    DwType const is = c->types[file].types[c->types[file].types[type].bare];
    if (is.kind == DwType_Array && is.element != DW_NONE) {
        u64 each = c->types[file].types[c->types[file].types[is.element].bare].size;
        return each && holds_at(c, s, file, is.element, off % each, part, depth + 1);
    }
    if (is.kind != DwType_Struct && is.kind != DwType_Union)
        return b_false;
    for (u32 f = 0; f < is.field_count; f++) {
        DwField const *field = &is.fields[f];
        if (field->bits || field->type == DW_NONE || off < field->off)
            continue;
        DwType const *its = &c->types[file].types[c->types[file].types[field->type].bare];
        b32 open = its->kind == DwType_Array && !its->count; /* (an array without a length has them all) */
        if ((open || off < field->off + its->size) &&
            holds_at(c, s, file, field->type, off - field->off, part, depth + 1))
            return b_true;
    }
    return b_false;
}

internal b32 kind_holds(Census *c, DwState *s, u32 whole, u64 off, u32 part) {
    return holds_at(c, s, c->kinds[whole].file, c->kinds[whole].type, off, part, 0);
}

b32 Kind_BeginsWith(Census *c, DwState *s, u32 whole, u32 part) {
    if (whole == part || kind_holds(c, s, whole, 0, part))
        return b_true;
    /* the same members written out in each (a macro, often) */
    Kind const *w = &c->kinds[whole], *p = &c->kinds[part];
    DwType const *of = &c->types[w->file].types[w->type], *head = &c->types[p->file].types[p->type];
    if (of->kind != DwType_Struct || head->kind != DwType_Struct || !head->field_count ||
        head->field_count > of->field_count)
        return b_false;
    for (u32 f = 0; f < head->field_count; f++) {
        DwField const *a = &of->fields[f], *b = &head->fields[f];
        if (a->off != b->off || a->type == DW_NONE || b->type == DW_NONE || !Str8Match(a->name, b->name) ||
            !Str8Match(c->types[w->file].types[a->type].name, c->types[p->file].types[b->type].name))
            return b_false;
    }
    return b_true;
}

/* ---- what is heard ---- */

internal void follow_add(Census *c, DwState *s, u64 addr, u32 kind, u32 many, u32 root) {
    if (!many || !Kind_WithPtrs(c, s, kind)->ptr_count)
        return;
    u64 size = c->kinds[kind].size;
    u32 most = (u32)Max(READ_MOST / size, 1ull);
    for (u32 at = 0; at < many; at += Min(most, many - at)) {
        Follow *f = PushArrayNoZero(c->queue, Follow, 1); /* (one behind the other: an array) */
        if (!c->follow_count)
            c->follow = f;
        *f = (Follow){ addr + at * size, kind, Min(most, many - at), root, 0 };
        c->follow_count++;
    }
}

u32 Known_Run(Known const *k, u64 size, u32 from, u64 *at) {
    u32 most = (u32)Min(Max(READ_MOST / size, 1ull), (u64)(k->many - from)), run = 1;
    *at = k->off + (k->slots ? k->slots[from] : from) * size;
    if (!k->slots)
        return most;
    while (run < most && k->slots[from + run] == k->slots[from] + run)
        run++;
    return run;
}

/* the chunk an address is in; NO_KIND if none */
internal u32 chunk_of(Census const *c, u64 addr) {
    u32 at = SortedAfter(c->all, c->count, addr, addr);
    return at && addr < c->all[at - 1].addr + Max(c->all[at - 1].size, 1ull) ? at - 1 : NO_KIND;
}

/* is a chunk just as big as so many bytes; or as so many times as many? */
internal b32 fits(Known const *k, u64 size) {
    return k->size == size || (k->born == BORN_BEFORE && k->size > size && k->size - size < ROUNDED_BY);
}
internal b32 fits_many(Known const *k, u64 size) {
    u64 rest = k->size % size;
    return !rest || (k->born == BORN_BEFORE && rest < ROUNDED_BY);
}

/* may a chunk be one of a kind: is it just as big, or at least, where the type has an open end? */
internal b32 may_be(Known const *k, Kind const *is) {
    return fits(k, is->size) || (is->open_end && k->size >= is->size);
}

/* A value read out of an object at ptrs[at], as a pointer: marks in its lowest bits taken off, where one to such a thing has
 * none. 0: it is none that can be believed. In a union, the one member whose type the chunk may be; if it may be
 * another too, or several of it, nobody can say which is there */
internal u64 believed(Census const *c, KindPtr const *ptrs, u32 at, u64 v) {
    enum {
        MARKS = 7
    };
    u32 to = ptrs[at].to;
    if (v & MARKS && to != NO_KIND && !c->kinds[to].row && !(c->kinds[to].size & MARKS))
        v &= ~(u64)MARKS;
    if (!ptrs[at].maybe)
        return v;
    u32 chunk = to == NO_KIND ? NO_KIND : chunk_of(c, v);
    if (chunk == NO_KIND || c->all[chunk].addr != v || !may_be(&c->all[chunk], &c->kinds[to]))
        return 0;
    for (u32 i = ptrs[at].same; i != at; i = ptrs[i].same) {
        if (ptrs[i].to == to || ptrs[i].to == NO_KIND)
            continue;
        Kind const *other = &c->kinds[ptrs[i].to];
        if (may_be(&c->all[chunk], other) || fits_many(&c->all[chunk], other->size))
            return 0;
    }
    return v;
}

/* A marked pointer, its marks off, to the beginning of a chunk that isn't as big as its type, nor so many of it: the mark
 * may be what says that something else is there. Such a one says who holds it, and not what it is. (Of a chunk that was
 * there before only malloc's own size is known: several of a small type go into that too easily) */
internal b32 told_by_mark(Census const *c, u64 v, u32 to) {
    u32 chunk = v && to != NO_KIND && !c->kinds[to].row ? chunk_of(c, v) : NO_KIND;
    if (chunk == NO_KIND || c->all[chunk].addr != v || may_be(&c->all[chunk], &c->kinds[to]))
        return b_false;
    return c->all[chunk].born == BORN_BEFORE || c->all[chunk].size % c->kinds[to].size;
}

b32 Known_Lives(Model *model, Known const *k) {
    Chunk of = { .addr = k->addr, .size = k->size, .born_ns = k->born };
    return !model || Model_Lives(model, &of);
}

/* ---- answers counted ---- */

Tally Tally_Make(Arena *arena, u32 cap) {
    return (Tally){ Rt_CacheMake(arena, cap), Rt_CacheMake(arena, cap), Rt_CacheMake(arena, cap) };
}

internal u64 question_with(u64 question, u64 answer) {
    return (question ^ answer * 0xbf58476d1ce4e5b9ull) | 1;
}

internal void tally_add(Tally *t, u64 question, u64 answer) {
    b32 found;
    u64 *all = Rt_CacheSlot(&t->all, question, &found), *most = Rt_CacheSlot(&t->most, question, &found),
        *its = Rt_CacheSlot(&t->each, question_with(question, answer), &found);
    if (!all || !its || !most)
        return;
    ++*all;
    ++*its;
    if (!*most || *its > *Kept_Has(&t->each, question_with(question, *most), &found))
        *most = answer;
}

/* how often it was asked at all, and *so: how often it was answered so */
internal u64 tally_of(Tally const *t, u64 question, u64 answer, u64 *so) {
    b32 found;
    u64 all = *Kept_Has(&t->all, question, &found);
    if (!found)
        all = 0;
    *so = *Kept_Has(&t->each, question_with(question, answer), &found);
    if (!found)
        *so = 0;
    return all;
}

/* the answer that so many of a hundred were, and at least so many; 0: none */
internal u64 tally_says(Tally const *t, u64 question, u64 least, u64 percent) {
    b32 found;
    u64 most = *Kept_Has(&t->most, question, &found), so;
    if (!found || !most)
        return 0;
    u64 all = tally_of(t, question, most, &so);
    return so >= least && so * 100 >= all * percent ? most : 0;
}

/* a kind as an answer: the same in every census */
internal u64 kind_said(Kind const *is) {
    return Str8Hash(is->key) | 2;
}

/* siblings: made at the same place, and so big */
internal u64 sibling_key(Census const *c, Known const *k, u64 size) {
    return (Str8Hash(c->names[k->name]) ^ (size ^ (u64)k->from << 32) * 0x9e3779b97f4a7c15ull) | 1;
}

/* Hearsay: a pointer to a `to` was read, and the chunk it leads to, or the one it stood in, isn't of the list any more. Any
 * one of these may be wrong, as others may have moved in since, and none counts for a chunk. But if of a program that frees
 * faster than one can read nothing better is known, those made at one place, of one size, are what nearly all of it says;
 * unless the same is heard of those of another place: then addresses go to and fro between the two, and it may be either
 * (siblings_take). It is told of who is there now: at the list's time others were */
internal void hearsay(Census *c, u64 v, u32 to) {
    Chunk now = c->model && to != NO_KIND ? Model_At(c->model, v) : (Chunk){ 0 };
    b32 found = b_false;
    u64 made = now.size ? *Kept_Has(&c->by_stack, (u64)now.stack + 1, &found) : 0;
    if (!found)
        return;
    Known const is_now = { .size = now.size, .born = now.born_ns };
    Kind const *is = &c->kinds[to];
    if (!(is->open_end ? now.size >= is->size : fits_many(&is_now, is->size)))
        return;
    u64 key = sibling_key(c, &c->all[made], now.size);
    tally_add(&c->heard_of, key, kind_said(is));
    tally_add(&c->heard_of, question_with(kind_said(is), now.size), key);
}

/* Does a chunk begin there that was made after the list? It isn't counted, but what is behind it may be of the list, and
 * found by no other way: a new one is put before the others, often */
internal void made_since(Census *c, DwState *s, u64 v, u32 to) {
    if (!c->model || c->kinds[to].row || !Kind_WithPtrs(c, s, to)->ptr_count)
        return;
    Chunk now = Model_At(c->model, v);
    if (!now.size || now.size < c->kinds[to].size)
        return;
    b32 seen;
    u64 *slot = Rt_CacheSlot(&c->inside, v, &seen);
    if (slot && !seen) {
        follow_add(c, s, v, to, 1, 0);
        c->follow[c->follow_count - 1].since = now.born_ns;
    }
}

/* Room for a list in Rust, and a pointer to such a one, a [T; N] that is as big as all of it: then it is that, and full */
internal b32 is_all_of_it(Census *c, DwState *s, Known const *k, Evidence const *e, u32 row) {
    if (!e->list || !c->kinds[e->made].lang->owners || row == NO_KIND || row == e->made || !fits(k, c->kinds[row].size))
        return b_false;
    u32 file = c->kinds[row].file;
    DwType const *is = &c->types[file].types[c->kinds[row].type];
    return is->kind == DwType_Array && kind_of(c, s, file, is->element) == e->made;
}

/* a pointer to a `to` was read */
internal void pointer_met(Census *c, DwState *s, u64 v, u32 to) {
    enum {
        HEADER = 24 /* before a text: how long it is, and the like */
    };
    u32 chunk = to == NO_KIND ? NO_KIND : chunk_of(c, v);
    if (to == NO_KIND)
        return;
    b32 begins = chunk != NO_KIND && c->all[chunk].addr == v, ring;
    (void)Kept_Has(&c->rings, v, &ring);
    if (ring && c->kinds[to].node)
        return;
    b32 asked = begins && (c->said[chunk].claim[0] == to || c->said[chunk].row == to);
    if (begins && !asked && !Known_Lives(c->model, &c->all[chunk])) {
        hearsay(c, v, to);
        made_since(c, s, v, to);
        return;
    }
    if (chunk == NO_KIND) {
        hearsay(c, v, to);
        made_since(c, s, v, to);
        return;
    }
    Known const *k = &c->all[chunk];
    Evidence *e = &c->said[chunk];
    u64 off = v - k->addr;
    if (c->kinds[to].node && off)
        return; /* (a list's end is where its owner is) */
    if (c->kinds[to].size > k->size - off)
        return;
    if (c->kinds[to].row) {
        /* (letters are how anything is handed on: numbers and pointers say more) */
        b32 better = e->row == NO_KIND || (c->kinds[e->row].kind == Type_Bytes && c->kinds[to].kind != Type_Bytes) ||
                     (!off && is_all_of_it(c, s, k, e, to));
        if (off <= HEADER && better && Known_Lives(c->model, k)) {
            e->row = to;
            e->row_off = (u32)off;
        }
        return;
    }
    if (!off) {
        for (u32 i = 0; i < ArrayCount(e->claim); i++) {
            if (e->claim[i] == to)
                return;
            if (e->claim[i] == NO_KIND) {
                if (!Known_Lives(c->model, k))
                    return;
                e->claim[i] = to;
                follow_add(c, s, v, to, 1, 0);
                return;
            }
        }
        e->more_claims = e->more_claims || Known_Lives(c->model, k);
        return;
    }
    for (u32 i = 0; i < ArrayCount(e->into); i++) {
        if (e->into[i] == to && e->at_off[i] == off)
            break;
        if (e->into[i] == NO_KIND) {
            if (!Known_Lives(c->model, k))
                return;
            e->into[i] = to;
            e->at_off[i] = (u32)off;
            break;
        }
    }
    b32 seen;
    u64 *slot = Rt_CacheSlot(&c->inside, v, &seen);
    if (slot && !seen)
        follow_add(c, s, v, to, 1, 0);
}

String8 Census_Program(Mappings maps) {
    for (u32 i = 0; i < maps.count; i++)
        if (maps.maps[i].executable && maps.maps[i].path.size && maps.maps[i].path.str[0] == '/')
            return maps.maps[i].path;
    return Str8(0, 0);
}

internal u32 root_add(Census *c, String8 name) {
    if (c->root_count == c->root_cap) {
        u32 cap = c->root_cap ? c->root_cap * 2 : 256;
        String8 *more = PushArrayNoZero(c->data, String8, cap);
        if (c->root_count)
            MemCopy(more, c->roots, c->root_count * sizeof(String8));
        c->roots = more;
        c->root_cap = cap;
    }
    c->roots[c->root_count] = name;
    return FROM_ROOT | c->root_count++;
}

/* a variable's name, its own or that of what it is an instance of */
internal String8 name_of(DwFile *df, Die const *v) {
    i64 origin = !v->name.size && v->origin ? Dw_At(df, v->origin) : -1;
    return origin >= 0 ? df->dies[origin].name : v->name;
}

internal void globals_in(Census *c, DwState *s, Proc *p, Mappings maps) {
    String8 path = Census_Program(maps);
    DwFile *df = path.size ? Dw_File(p, s, path) : 0;
    if (!df)
        return;
    for (u32 g = 0; g < df->global_count; g++) {
        Die *v = &df->dies[df->globals[g]];
        u32 kind = Kind_OfDie(c, s, (u32)(df - s->files), Dw_VarType(df, v));
        u64 at =
            kind != NO_KIND && Kind_WithPtrs(c, s, kind)->ptr_count ? Proc_RuntimeAddress(p, maps, path, v->addr) : 0;
        if (at)
            follow_add(c, s, at, kind, 1, root_add(c, name_of(df, v)));
    }
}

/* the variables of the functions on the threads' stacks: after all that the globals reach, as one may not be set yet */
internal void frames_in(Census *c, DwState *s, Proc *p, Mappings maps) {
    b32 fresh;
    RtFrames *frames = Rt_Kept(p, "frames", sizeof(RtFrames), &fresh);
    for (u32 f = 0; f < frames->count; f++) {
        String8 path;
        u64 vaddr, base;
        DwFile *df = Proc_FileAddress(p, maps, frames->pc[f], &path, &vaddr) ? Dw_File(p, s, path) : 0;
        i64 fn = df ? Dw_Function(df, vaddr) : -1;
        if (fn < 0 ||
            !Dw_FrameBase(p, maps, df, fn, frames->pc[f], frames->fp[f], frames->sp[f], frames->base[f], &base))
            continue;
        for (u32 i = (u32)fn + 1; i < df->count && df->dies[i].depth > df->dies[fn].depth; i++) {
            Die *v = &df->dies[i];
            if (Dw_Elsewhere(df, i, vaddr)) {
                while (i + 1 < df->count && df->dies[i + 1].depth > v->depth)
                    i++;
                continue;
            }
            u64 at = Dw_VarAt(v, base, frames->fp[f], frames->sp[f]);
            u32 kind = at ? Kind_OfDie(c, s, (u32)(df - s->files), Dw_VarType(df, v)) : NO_KIND;
            if (kind != NO_KIND && Kind_WithPtrs(c, s, kind)->ptr_count)
                follow_add(c, s, at, kind, 1,
                           root_add(c, Str8F(c->data, "%.*s in %.*s", Str8Expand(name_of(df, v)),
                                             Str8Expand(df->dies[fn].name))));
        }
    }
}

/* From where malloc was called for a chunk, as a number: the first calls of its stack, as a program may have a function of
 * its own before malloc; without stacks its call site */
internal u32 place_of(DwHeap const *heap, u32 chunk) {
    enum {
        CALLS = 3
    };
    u64 h = heap->sites[heap->site[chunk]].pc;
    if (heap->model) {
        Stack stack = Model_Stack(heap->model, heap->chunks[chunk].stack);
        for (u32 i = 0; i < Min(stack.nframes, (u32)CALLS); i++)
            h = (h ^ stack.frames[i]) * 0x9e3779b97f4a7c15ull;
    }
    return (u32)(h * 0x9e3779b97f4a7c15ull >> 32);
}

String8 Census_WhoseTold(Census *c, Arena *arena) {
    for (u32 i = 1; i <= Lang_Count(); i++) {
        String8 told = Lang_At(i)->told ? Lang_At(i)->told(c, arena) : Str8(0, 0);
        if (told.size)
            return told;
    }
    return Str8Lit("what is declared under /usr, /nix/store, /opt or /lib came with the system or a library");
}

void Census_Begin(Census *c, Proc *p, DwState *s, DwHeap const *heap, Tally *proven) {
    MemZero(c, sizeof(*c));
    c->proven = proven;
    c->p = p;
    c->model = heap->model;
    c->data = ArenaAlloc(GB(8)); /* reserved, not used */
    c->queue = ArenaAlloc(GB(8));
    c->heard = ArenaAlloc(GB(8));
    c->edges = ArenaAlloc((u64)EDGES_MOST * sizeof(Edge) + MB(1));
    c->by_key = Rt_CacheMake(c->data, 1 << 18);
    u32 cap = 1 << 12;
    while (cap < heap->count && cap < 1u << 22)
        cap *= 2;
    c->inside = Rt_CacheMake(c->heard, cap * 2);
    c->rings = Rt_CacheMake(c->heard, 1 << 16);
    c->heard_of = Tally_Make(c->heard, 1 << 15);
    c->by_stack = Rt_CacheMake(c->heard, 1 << 17);
    c->borne_out = Rt_CacheMake(c->heard, 1 << 16);
    c->words = Rt_CacheMake(c->heard, 1 << 16);
    c->count = heap->count;
    c->all = PushArrayNoZero(c->data, Known, heap->count + 1);
    c->said = PushArrayNoZero(c->heard, Evidence, heap->count + 1);
    for (u32 i = 0; i < heap->count; i++) {
        Chunk const *of = &heap->chunks[i];
        c->all[i] =
            (Known){ .addr = of->addr, .size = of->size, .born = of->born_ns, .kind = NO_KIND, .stack = of->stack };
        b32 found = b_false;
        u64 *slot = c->model ? Rt_CacheSlot(&c->by_stack, (u64)of->stack + 1, &found) : 0;
        c->all[i].from = found ? c->all[*slot].from : place_of(heap, i);
        if (slot && !found)
            *slot = i;
        c->said[i] = (Evidence){ .claim = { NO_KIND, NO_KIND },
                                 .into = { NO_KIND, NO_KIND },
                                 .row = NO_KIND,
                                 .made = NO_KIND,
                                 .weak = NO_KIND,
                                 .itself = NO_KIND };
    }
    globals_in(c, s, p, heap->maps);
    Makers_Ask(c, s, heap);
    for (u32 i = 1; i <= Lang_Count(); i++)
        if (Lang_At(i)->say_themselves)
            Lang_At(i)->say_themselves(c, s, heap);
    for (u32 i = 0; i < heap->count; i++) {
        Chunk const *of = &heap->chunks[i];
        Evidence *e = &c->said[i];
        Choice *choice = s->choice_count ? Dw_ChoiceOf(s, of, heap->sites[heap->site[i]].pc) : 0;
        u32 kind = choice ? Kind_OfDie(c, s, choice->file, choice->type) : NO_KIND;
        if (kind != NO_KIND && c->kinds[kind].size <= of->size) {
            e->made = kind;
            e->chosen = 1;
            e->list = 0;
        }
        if (e->chosen && !e->list)
            follow_add(c, s, of->addr, e->made, 1, 0);
        else if (!e->chosen && e->itself != NO_KIND)
            follow_add(c, s, of->addr, e->itself, Max(e->itself_many, 1u), 0);
    }
}

void Census_Free(Census *c) {
    Arena *all[] = { c->data, c->queue, c->edges, c->heard };
    for (u32 i = 0; i < ArrayCount(all); i++)
        if (all[i])
            ArenaRelease(all[i]);
    MemZero(c, sizeof(*c));
}

/* ---- and what it comes to ---- */

typedef struct {
    u32 kind, many, off;
} Verdict;

/* do the pointers into a chunk fit one that has so many of a kind, one behind the other? */
internal b32 fits_inside(Census *c, DwState *s, Evidence const *e, u32 kind) {
    u64 size = c->kinds[kind].size;
    for (u32 i = 0; i < ArrayCount(e->into); i++) {
        if (e->into[i] == NO_KIND)
            continue;
        u64 at = e->at_off[i] % size;
        if (!(e->into[i] == kind && !at) && !kind_holds(c, s, kind, at, e->into[i]))
            return b_false;
    }
    return b_true;
}

/* the struct that all pointers to a chunk's beginning are to, or to the beginning of; NO_KIND if they don't agree */
internal u32 claimed(Census *c, DwState *s, Evidence const *e) {
    u32 a = e->claim[0], b = e->claim[1];
    if (e->more_claims)
        return NO_KIND;
    if (b == NO_KIND || Kind_BeginsWith(c, s, a, b))
        return a;
    return Kind_BeginsWith(c, s, b, a) ? b : NO_KIND;
}

/* one of a kind in a chunk that is bigger: what the rest is, isn't known, unless the type itself says so */
internal Verdict with_tail(Census *c, u32 kind) {
    return (Verdict){ c->kinds[kind].open_end ? kind : tail_of(c, kind), 1, 0 };
}

/* does what the maker says of a chunk go together with all pointers to it, and into it? */
internal b32 made_agrees(Census *c, DwState *s, Evidence const *e) {
    if (e->more_claims || !fits_inside(c, s, e, e->made))
        return b_false;
    if (e->claim[0] == NO_KIND && e->row != NO_KIND && !e->row_off)
        return b_false; /* (letters: the maker makes a text as well, by chance as big as the struct) */
    for (u32 i = 0; i < ArrayCount(e->claim); i++)
        if (e->claim[i] != NO_KIND && !Kind_BeginsWith(c, s, e->made, e->claim[i]))
            return b_false;
    return b_true;
}

/* one maker's word on chunks of one type, made at one place: a key */
internal u64 maker_word(Known const *k, Evidence const *e) {
    return (((u64)k->name + 1) << 32 | e->made) ^ k->from * 0x9e3779b97f4a7c15ull;
}

/* does one of the two begin with the other? */
internal b32 one_of_two(Census *c, DwState *s, u32 a, u32 b) {
    return Kind_BeginsWith(c, s, a, b) || Kind_BeginsWith(c, s, b, a);
}

/* One pointer may be an old one, to what was there before: so many of all have to say something for it to count against
 * the others */
internal b32 enough(u32 some, u32 all) {
    enum {
        SHARE = 50
    };
    return some && some * SHARE >= all;
}

/* were those made where this one was mostly something else, by what was proven or else by hearsay? */
internal b32 mostly_otherwise(Census const *c, Known const *k, u32 kind) {
    u64 key = sibling_key(c, k, k->size), said = kind_said(&c->kinds[kind]), so,
        all = tally_of(c->proven, key, said, &so);
    if (!all)
        all = tally_of(&c->heard_of, key, said, &so);
    return so * 2 < all;
}

/* All pointers to a chunk are to such a one, and it is bigger than that: they say how it begins. If who made it says
 * otherwise, the pointers are declared to what isn't there (a table of entries that has other things in it, too, told apart
 * by a mark in the pointer): it is what was made, if that is sure, or else nobody can say */
internal Verdict begins_or_made(Census *c, DwState *s, Evidence const *e, u32 kind) {
    u32 by = e->made != NO_KIND ? e->made : e->weak_several ? NO_KIND : e->weak;
    if (by == NO_KIND || c->kinds[by].row || one_of_two(c, s, by, kind))
        return with_tail(c, kind);
    return e->made != NO_KIND && e->made_sure && fits_inside(c, s, e, by) ? (Verdict){ by, 1, 0 }
                                                                          : (Verdict){ NO_KIND, 0, 0 };
}

/* Two of one generic type in Rust, for different ones, and just as big: of the functions that make them a compiler may have
 * made one, if they are the same in memory, and that has the name of only one of them */
internal b32 are_twins(Census const *c, u32 a, u32 b) {
    Kind const *one = &c->kinds[a], *two = &c->kinds[b];
    u64 at = Str8FindSubstr(one->name, Str8Lit("<"));
    return a != b && one->lang->owners && one->lang == two->lang && one->size == two->size && at != STR8_NOT_FOUND &&
           Str8HasPrefix(two->name, Str8Prefix(one->name, at + 1));
}

/* In a program that goes on, a list can end in the middle of the reading: its first one was freed, and is another by now. Then nothing
 * leads to the others. But a block that a pointer said the kind of just before is that still, if it is the very same one: by its place
 * and its birth. For some looks only, as that pointer may have been an old one. How many are left */
enum {
    POINTED = 4
};
internal u32 pointed_before(Census const *c, Known const *k, u32 kind) {
    Census const *b = c->before;
    u32 at = b && k->born != BORN_BEFORE ? SortedFrom(b->all, b->count, addr, k->addr) : 0;
    Known const *was = b && k->born != BORN_BEFORE && at < b->count ? &b->all[at] : 0;
    b32 same = was && was->addr == k->addr && was->size == k->size && was->born == k->born && was->pointed &&
               kind_said(&b->kinds[was->kind]) == kind_said(&c->kinds[kind]);
    return same ? was->pointed - 1 : 0;
}

internal Verdict judged(Census *c, DwState *s, u32 chunk) {
    Known const *k = &c->all[chunk];
    Evidence const *e = &c->said[chunk];
    Verdict const none = { NO_KIND, 0, 0 };
    if (e->list) {
        if (!e->counted && !e->row_off && is_all_of_it(c, s, k, e, e->row))
            return (Verdict){ e->made, (u32)Min(k->size / c->kinds[e->made].size, (u64)0xffffffff), 0 };
        if (!e->counted || !e->items || e->unsure)
            return (Verdict){ vacant_of(c, e->made), 1, 0 };
        return (Verdict){ e->made, e->items, e->items_at };
    }
    for (u32 i = 0; e->chosen && i < ArrayCount(e->claim); i++)
        if (e->claim[i] != NO_KIND && are_twins(c, e->claim[i], e->made))
            return none;
    if (e->chosen)
        return (Verdict){ e->made, (u32)Max(k->size / c->kinds[e->made].size, 1ull), 0 };

    /* It says itself what it is. (One that is gone may have left its first word to what came after it: then who knows that
     * one by a pointer says otherwise) */
    if (e->itself != NO_KIND) {
        for (u32 i = 0; i < ArrayCount(e->claim); i++)
            if (e->claim[i] != NO_KIND && fits(k, c->kinds[e->claim[i]].size) &&
                !Kind_BeginsWith(c, s, e->itself, e->claim[i]))
                return none;
        return e->itself_many ? (Verdict){ e->itself, e->itself_many, 0 } : with_tail(c, e->itself);
    }

    /* a pointer to a struct that is just as big as the chunk; and all else that is said goes together with it. If not, one of
     * them is an old pointer, to what was there before, or a type was wrong that led here: nobody can say which */
    u32 just = NO_KIND;
    for (u32 i = 0; i < ArrayCount(e->claim); i++)
        if (e->claim[i] != NO_KIND && fits(k, c->kinds[e->claim[i]].size) &&
            (just == NO_KIND || e->claim[i] == e->made))
            just = e->claim[i];
    if (just != NO_KIND) {
        b32 agreed = fits_inside(c, s, e, just) && (e->made == NO_KIND || one_of_two(c, s, just, e->made));
        for (u32 i = 0; i < ArrayCount(e->claim); i++)
            agreed = agreed && (e->claim[i] == NO_KIND || one_of_two(c, s, just, e->claim[i]));
        return agreed ? (Verdict){ just, 1, 0 } : none;
    }

    /* who made it says so, and no pointer says otherwise */
    b32 any = e->claim[0] != NO_KIND;
    if (e->made != NO_KIND) {
        b32 known;
        u64 of = *Kept_Has(&c->words, maker_word(k, e), &known);
        b32 doubted = !known || enough((u32)(of >> 32), (u32)of);
        /* (without any pointer only of one that lives: what was freed might have been told otherwise, siblings_take) */
        b32 alone = !any && !doubted && (e->made_sure || pointed_before(c, k, e->made)) &&
                    !mostly_otherwise(c, k, e->made) && Known_Lives(c->model, k);
        if (made_agrees(c, s, e) && (any || alone))
            return (Verdict){ e->made, 1, 0 };
    }
    if (any) {
        u32 kind = claimed(c, s, e);
        if (kind == NO_KIND)
            return none;
        if (c->kinds[kind].open_end)
            return with_tail(c, kind);
        if (!fits_inside(c, s, e, kind))
            return none; /* others lie in it, too: somebody cuts it into pieces */
        u64 many = k->size / c->kinds[kind].size;
        if (many > 1 && c->kinds[kind].lang->owners && fits_many(k, c->kinds[kind].size))
            return (Verdict){ vacant_of(c, kind), 1, 0 };
        if (fits_many(k, c->kinds[kind].size) && !c->kinds[kind].header)
            return (Verdict){ kind, (u32)Min(many, (u64)0xffffffff), 0 };
        return begins_or_made(c, s, e, kind);
    }
    /* No struct lies in a text; and one that a `char *` leads to is none if others that were made there are structs: then it
     * may be one, too, handed on as letters */
    b32 known = b_false;
    u64 structs = e->made != NO_KIND ? *Kept_Has(&c->borne_out, maker_word(k, e), &known) : 0;
    if (e->several || (e->row != NO_KIND && e->into[0] == NO_KIND && known && structs))
        return none;
    if (e->row != NO_KIND && e->into[0] == NO_KIND) {
        u64 each = c->kinds[e->row].size, room = k->size - e->row_off;
        if (c->kinds[e->row].lang->owners && room / each > 1)
            return (Verdict){ vacant_of(c, e->row), 1, 0 };
        return (Verdict){ e->row, (u32)Min(room / each, (u64)0xffffffff), e->row_off };
    }
    if (c->weak_too && e->weak != NO_KIND && e->into[0] == NO_KIND) {
        Kind const *is = &c->kinds[e->weak];
        if (e->weak_several || is->row)
            return (Verdict){ e->weak, (u32)Min(k->size / is->size, (u64)0xffffffff), 0 };
        /* (just as big: there is nothing behind it) */
        return fits(k, is->size) ? (Verdict){ e->weak, 1, 0 } : with_tail(c, e->weak);
    }
    return none;
}

/* every chunk judged by what was heard so far, and gone on from where that says more of it than was known */
internal void judge_all(Census *c, DwState *s) {
    /* what others begin with; and whose word is wrong of some: then it is not to be taken for the others either */
    MemZero(c->words.vals, c->words.cap * sizeof(u64));
    MemZero(c->borne_out.vals, c->borne_out.cap * sizeof(u64));
    for (u32 k = 0; k < c->kind_count; k++)
        c->kinds[k].whole = c->kinds[k].part = 0;
    for (u32 i = 0; i < c->count; i++) {
        Evidence const *e = &c->said[i];
        b32 known;
        u64 *word = e->made != NO_KIND && !e->chosen ? Rt_CacheSlot(&c->words, maker_word(&c->all[i], e), &known) : 0;
        if (word)
            *word += 1 + ((u64)!made_agrees(c, s, e) << 32);
        u64 *borne = word && (e->claim[0] == e->made || e->claim[1] == e->made)
                         ? Rt_CacheSlot(&c->borne_out, maker_word(&c->all[i], e), &known)
                         : 0;
        if (borne)
            ++*borne;
        for (u32 q = 0; q < ArrayCount(e->claim); q++) {
            u32 kind = e->claim[q];
            if (kind == NO_KIND || c->kinds[kind].open_end || !fits_inside(c, s, e, kind))
                continue;
            if (fits_many(&c->all[i], c->kinds[kind].size))
                c->kinds[kind].whole++;
            else
                c->kinds[kind].part++;
        }
    }
    for (u32 k = 0; k < c->kind_count; k++)
        c->kinds[k].header = c->kinds[k].header || enough(c->kinds[k].part, c->kinds[k].whole);
    for (u32 i = 0; i < c->count; i++) {
        Verdict v = judged(c, s, i);
        Known *k = &c->all[i];
        k->kind = v.kind;
        k->many = v.many;
        k->off = v.off;
        k->slots = v.kind != NO_KIND && !c->kinds[v.kind].is_vacant ? c->said[i].slots : 0;
        k->marked = k->slots ? c->said[i].marked : 0;
        Evidence *e = &c->said[i];
        if (v.kind == NO_KIND || c->kinds[v.kind].is_vacant || e->followed >= v.many)
            continue; /* (of room for some none is gone through: how many they are may be said later) */
        for (u32 o = e->followed, run; o < v.many; o += run) {
            u64 at;
            run = Known_Run(k, c->kinds[v.kind].size, o, &at);
            follow_add(c, s, k->addr + at, v.kind, run, 0);
        }
        e->followed = v.many;
    }
}

/* Of a program that makes and frees all the time many chunks are gone before anything of them could be read. Such a one is
 * what its siblings are, made at the same place and just as big: what most of them were that lived as they were read,
 * now and at the looks before; if hardly any ever was, what is heard of them, unless one of those was something else */
internal void siblings_take(Census *c) {
    enum {
        UNCLEAR = 1, /* (no kind_said) */
        PROVEN = 3,  /* so many, at least */
        HEARD = 8
    };
    ArenaTemp t = ScratchGet(&c->data, 1);
    RtCache kinds = Rt_CacheMake(t.arena, 1 << 18);
    b32 found;
    for (u32 i = 0; i < c->count; i++) {
        /* (what its maker says is no proof) */
        Known const *k = &c->all[i];
        Evidence const *e = &c->said[i];
        if (e->claim[0] != NO_KIND || e->into[0] != NO_KIND || e->row != NO_KIND)
            tally_add(c->proven, sibling_key(c, k, k->size),
                      k->kind == NO_KIND || k->off ? UNCLEAR : kind_said(&c->kinds[k->kind]));
    }
    for (u32 k = 0; k < c->kind_count; k++) {
        u64 *slot = Rt_CacheSlot(&kinds, kind_said(&c->kinds[k]), &found);
        if (slot)
            *slot = k;
    }
    for (u32 i = 0; i < c->count; i++) {
        Known *k = &c->all[i];
        if (k->kind != NO_KIND || Known_Lives(c->model, k))
            continue;
        u64 key = sibling_key(c, k, k->size), said = tally_says(c->proven, key, PROVEN, 75);
        if (!said) {
            u64 heard = tally_says(&c->heard_of, key, HEARD, 90), so, proven = tally_of(c->proven, key, heard, &so);
            if (heard && proven == so && tally_says(&c->heard_of, question_with(heard, k->size), HEARD, 90) == key)
                said = heard;
        }
        u64 kind = said > UNCLEAR ? *Kept_Has(&kinds, said, &found) : 0;
        if (said <= UNCLEAR || !found)
            continue;
        Kind const *its = &c->kinds[kind];
        k->kind = (u32)kind;
        k->slots = 0;
        k->marked = 0;
        k->many = its->begins || its->open_end ? 1 : (u32)Min(Max(k->size / its->size, 1ull), 0xffffffffull);
    }
    ScratchRelease(t);
}

/* ---- going on ---- */

void List_Met(Census *c, u64 v, u32 to, ListSays says) {
    u32 chunk = to == NO_KIND ? NO_KIND : chunk_of(c, v);
    if (chunk == NO_KIND || c->all[chunk].addr != v || !Known_Lives(c->model, &c->all[chunk]))
        return;
    Evidence *e = &c->said[chunk];
    u64 each = c->kinds[to].size, room = c->all[chunk].size / each, items = says.items, first = says.first,
        cap = says.cap;
    if (e->chosen && !e->list)
        return;
    b32 twice = first + items > (cap ? cap : room);
    if (items > room || first > room || cap > room ||
        (twice && (!cap || first >= cap || items > cap || c->kinds[to].row)) || items > 0xffffffff ||
        (says.maybe && (!e->list || e->made != to))) /* (who asked for the memory knows better what for) */
        return;
    /* (what may not have been written yet may be an old owner's: it counts until one is met that is there for certain) */
    b32 known = e->counted == 2 || (e->counted && says.maybe);
    if (e->counted == 2 && !says.maybe && says.owner && e->owner && says.owner != e->owner) {
        /* Two have it, and one of them has it no more: `let w = v` leaves in v's place what was there. If one is in the heap, it is
         * that one: a variable is what it was made in. But out of a box it may have been moved to a variable */
        b32 differ = e->made != to || e->items != items || e->first != first;
        if (e->by_variable == !!says.variable || e->movable || says.movable)
            e->unsure = e->unsure || differ;
        else if (e->by_variable)
            known = b_false;
    }
    if (known)
        return;
    e->made = to;
    e->chosen = e->list = 1;
    e->counted = says.maybe ? 1 : 2;
    e->items = (u32)items;
    e->items_at = twice ? 0 : (u32)(first * each);
    e->first = (u32)first;
    e->owner = says.owner;
    e->by_variable = says.variable != 0;
    e->movable = says.movable != 0;
    e->unsure = b_false;
    u32 *slots = twice ? PushArrayNoZero(c->data, u32, items) : 0;
    for (u64 i = 0; slots && i < items; i++)
        slots[i] = (u32)((first + i) % cap);
    e->slots = slots;
    e->marked = 0;
}

/* A hash table's owner was read. `v` is the marks of its places, a byte each, its highest bit set if nothing is there; the
 * item of place 0 ends where they begin, the next lies before it */
internal void table_met(Census *c, Proc *p, u64 v, u32 to, u64 items, u64 mask, b32 maybe) {
    u32 chunk = to == NO_KIND ? NO_KIND : chunk_of(c, v);
    u64 places = mask + 1;
    if (chunk == NO_KIND || !mask || places & mask || places > c->all[chunk].size || !items || items > mask)
        return;
    Known const *k = &c->all[chunk];
    Evidence *e = &c->said[chunk];
    u64 each = c->kinds[to].size, before = v - k->addr, aligned = 16;
    /* The marks begin at a multiple of as many as the library compares at once, and so many more stand behind the last: 16 on
     * x86-64, 8 on arm64 */
    while (aligned >= 8 &&
           (before != ((places * each + aligned - 1) & ~(aligned - 1)) || before + places + aligned > k->size))
        aligned /= 2;
    b32 known = e->counted == 2 || (e->counted && maybe) || (maybe && e->list && e->made != to);
    if (known || (e->chosen && !e->list) || aligned < 8)
        return;
    ArenaTemp t = ScratchGet(&c->data, 1);
    u8 *marks = Rt_ReadBytes(p, t.arena, v, (u32)places);
    u32 count = 0;
    for (u64 i = 0; marks && i < places; i++)
        count += !(marks[i] & 0x80);
    if (c->model)
        Model_CatchUp(c->model);
    if (count == items && Known_Lives(c->model, k)) { /* (else it was changed meanwhile) */
        u32 *slots = PushArrayNoZero(c->data, u32, count), at = 0;
        for (u64 i = places; i-- > 0;)
            if (!(marks[i] & 0x80))
                slots[at++] = (u32)(places - 1 - i);
        e->made = to;
        e->chosen = e->list = 1;
        e->counted = maybe ? 1 : 2;
        e->items = count;
        e->items_at = (u32)(before - places * each);
        e->slots = slots;
        e->marked = (u32)before;
    }
    ScratchRelease(t);
}

/* A list's owner was read: at `at` in it is where the last node leads back to. If that was taken for a node, as the last one
 * was read before the owner, it is none */
internal void ring_met(Census *c, u64 at) {
    b32 found;
    (void)Rt_CacheSlot(&c->rings, at, &found);
    u32 chunk = found ? NO_KIND : chunk_of(c, at);
    if (chunk == NO_KIND || c->all[chunk].addr != at)
        return;
    Evidence *e = &c->said[chunk];
    for (u32 i = 0; i < ArrayCount(e->claim); i++)
        if (e->claim[i] != NO_KIND && c->kinds[e->claim[i]].node) {
            e->claim[i] = i ? NO_KIND : e->claim[1];
            e->claim[1] = NO_KIND;
        }
}

/* is it a pointer in what is there only as long as somebody counts it (Rust's Rc)? */
internal b32 is_counted(KindPtr const *ptr) {
    for (PtrIf const *w = ptr->when; w; w = w->too)
        if (w->bits)
            return b_true;
    return b_false;
}

/* `count` pieces of memory read, and each pointer in them told to `meet` */
typedef void Meet(Census *c, DwState *s, u64 v, u32 to, u32 from);
internal void meet_said(Census *c, DwState *s, u64 v, u32 to, u32 from);
internal void read_all(Census *c, DwState *s, Proc *p, Follow const *items, u32 count, Meet *meet) {
    u64 src[BATCH], all = 0, *big = &c->big_read[meet == meet_said];
    u8 *dst[BATCH];
    u32 len[BATCH], got[BATCH];
    for (u32 i = 0; i < count; i++) {
        src[i] = items[i].addr;
        len[i] = Read_Most(&c->kinds[items[i].kind], items[i].many);
        all += len[i];
        if (all > AT_ONCE && i) { /* (big ones: in two goes) */
            read_all(c, s, p, items, i, meet);
            read_all(c, s, p, items + i, count - i, meet);
            return;
        }
    }
    ArenaTemp t = ScratchGet(0, 0);
    for (u32 i = 0; i < count; i++) {
        if (len[i] > READ_MOST && *big + len[i] > BIG_MOST)
            len[i] = READ_MOST, c->cut = b_true;
        *big += len[i] > READ_MOST ? len[i] : 0;
        dst[i] = PushArrayNoZero(t.arena, u8, len[i] + 8);
    }
    Proc_ReadMany(p, src, dst, len, got, count);
    if (c->model)
        Model_CatchUp(c->model);
    for (u32 i = 0; i < count; i++) {
        u32 in = items[i].root || items[i].since ? NO_KIND : chunk_of(c, items[i].addr);
        b32 gone = (items[i].since && Model_At(c->model, items[i].addr).born_ns != items[i].since) ||
                   (in != NO_KIND && !Known_Lives(c->model, &c->all[in]));
        if (gone && meet != meet_said)
            continue;
        Kind const *k = &c->kinds[items[i].kind];
        KindPtr const *ptrs = k->ptrs; /* (kinds may move, and their pointers not) */
        u32 ptr_count = k->ptr_count, many = items[i].many, from = items[i].root;
        u64 size = k->size;
        for (u32 e = 0; e < many && e * size < got[i]; e++)
            for (u32 q = 0; q < ptr_count; q++) {
                u64 at = e * size + ptrs[q].off, v = at + 8 <= got[i] ? GetLE(dst[i] + at, 8) : 0;
                u64 read = v;
                if (v && !Ptr_Holds(&ptrs[q], dst[i], e * size, got[i]))
                    continue;
                if (ptrs[q].ring && !gone && meet == meet_said)
                    ring_met(c, items[i].addr + at);
                if (v && c->kinds[items[i].kind].size > v - items[i].addr - e * size)
                    continue; /* (into the object itself: it says nothing new) */
                if (v && ptrs[q].blocks && meet == meet_said) {
                    if (!gone && at + ptrs[q].queue <= got[i] && k->lang->queue_met)
                        k->lang->queue_met(c, p, dst[i] + at, &ptrs[q]);
                    continue;
                }
                if (v && ptrs[q].len_at && ptrs[q].left && meet == meet_said)
                    continue;
                if (v && ptrs[q].len_at && meet == meet_said) {
                    u64 len_at = e * size + ptrs[q].len_at - 1, head_at = e * size + ptrs[q].head_at - 1;
                    if (gone || len_at + 8 > got[i] || (ptrs[q].head_at && head_at + 8 > got[i]))
                        continue;
                    u64 filled = GetLE(dst[i] + len_at, 8),
                        each = ptrs[q].to != NO_KIND ? c->kinds[ptrs[q].to].size : 1;
                    if (ptrs[q].by_end && (filled < v || (filled - v) % each))
                        continue;
                    filled = ptrs[q].by_end ? (filled - v) / each : filled;
                    u64 first = ptrs[q].head_at ? GetLE(dst[i] + head_at, 8) : 0;
                    if (ptrs[q].by_places) {
                        if (first < v || filled < first || (first - v) % each || (filled - first) % each)
                            continue;
                        filled = (filled - first) / each;
                        first = (first - v) / each;
                    }
                    u64 cap_at = e * size + ptrs[q].cap_at - 1;
                    u64 cap = ptrs[q].cap_at && cap_at + 8 <= got[i] ? GetLE(dst[i] + cap_at, 8) : 0;
                    if (ptrs[q].table)
                        table_met(c, p, v, ptrs[q].to, filled, first, ptrs[q].maybe);
                    else
                        List_Met(c, v, ptrs[q].to,
                                 (ListSays){ .items = filled,
                                             .first = first,
                                             .cap = cap,
                                             .maybe = ptrs[q].maybe,
                                             .owner = k->lang->owners ? items[i].addr + at : 0,
                                             .variable = from && c->frames_in,
                                             .movable = k->lang->owners && in != NO_KIND && c->said[in].chosen &&
                                                        !c->said[in].list && !is_counted(&ptrs[q]) });
                    continue;
                }
                if (v && ptrs[q].len_at && !gone) { /* the owner of what is in it, if that is what was found there */
                    u32 its = chunk_of(c, v);
                    if (its != NO_KIND && c->all[its].kind == ptrs[q].to)
                        meet(c, s, v, ptrs[q].to, from);
                    continue;
                }
                if (v)
                    v = believed(c, ptrs, q, v);
                if (v != read && meet == meet_said && told_by_mark(c, v, ptrs[q].to))
                    continue;
                if (v && !gone) {
                    meet(c, s, v, ptrs[q].to, from);
                } else if (v && ptrs[q].to != NO_KIND) {
                    hearsay(c, v, ptrs[q].to);
                    made_since(c, s, v, ptrs[q].to);
                }
            }
    }
    ScratchRelease(t);
}

internal void meet_said(Census *c, DwState *s, u64 v, u32 to, u32 from) {
    Unused(from);
    pointer_met(c, s, v, to);
}

internal void meet_link(Census *c, DwState *s, u64 v, u32 to, u32 from) {
    Unused(s);
    Unused(to);
    u32 chunk = chunk_of(c, v);
    if (chunk == NO_KIND || c->edge_count == EDGES_MOST || !Known_Lives(c->model, &c->all[chunk]))
        return;
    Edge *e = PushArrayNoZero(c->edges, Edge, 1);
    if (!c->edge_count)
        c->edge = e;
    *e = (Edge){ from, chunk };
    c->edge_count++;
}

/* nothing is left to go on from: what comes next. The threads' frames, then the weaker words, then once more all over
 * for the links */
internal void stage_next(Census *c, DwState *s, Proc *p, Mappings maps) {
    if (!c->frames_in) {
        c->frames_in = b_true;
        frames_in(c, s, p, maps);
        return;
    }
    u32 before = c->follow_count;
    judge_all(c, s);
    if (c->follow_count > before && ++c->rounds < ROUNDS)
        return;
    if (!c->weak_too) {
        c->weak_too = b_true;
        c->rounds = 0;
        return;
    }
    for (u32 i = 0; i < c->count; i++) {
        Known *k = &c->all[i];
        Evidence const *e = &c->said[i];
        if (k->kind != NO_KIND)
            k->pointed = e->claim[0] == k->kind || e->claim[1] == k->kind ? POINTED : pointed_before(c, k, k->kind);
    }
    siblings_take(c);
    c->stage = Walk_Links;
    c->head = 0;
    ArenaRelease(c->heard);
    c->heard = 0;
    c->said = 0;
}

b32 Census_Continue(Census *c, DwState *s, DwHeap const *heap, u64 ms, u32 *part) {
    Proc *p = heap->p;
    c->model = heap->model;
    u64 begun = OS_NowMs();
    while (c->stage != Walk_Done) {
        if (OS_NowMs() - begun > ms) {
            *part = c->stage == Walk_Links ? 70 + (u32)((u64)29 * c->linked / Max(c->count, 1u))
                                           : 1 + (u32)((u64)68 * c->head / Max(c->follow_count, 1u));
            return b_false;
        }
        if (c->stage == Walk_Follow) {
            u32 n = Min(c->follow_count - c->head, (u32)BATCH);
            if (!n) {
                stage_next(c, s, p, heap->maps);
                continue;
            }
            Follow items[BATCH];
            MemCopy(items, c->follow + c->head, n * sizeof(Follow));
            c->head += n;
            read_all(c, s, p, items, n, meet_said);
            continue;
        }
        /* the variables, then every chunk of a type with pointers */
        Follow items[BATCH];
        u32 n = 0;
        for (; c->head < c->follow_count && n < BATCH; c->head++)
            if (c->follow[c->head].root)
                items[n++] = c->follow[c->head];
        while (c->head == c->follow_count && c->linked < c->count && n < BATCH) {
            Known const *k = &c->all[c->linked];
            if (k->kind != NO_KIND && c->linked_at < k->many && Kind_WithPtrs(c, s, k->kind)->ptr_count) {
                u64 at;
                u32 run = Known_Run(k, c->kinds[k->kind].size, c->linked_at, &at);
                items[n++] = (Follow){ k->addr + at, k->kind, run, c->linked, 0 };
                c->linked_at += run;
                continue;
            }
            c->linked++;
            c->linked_at = 0;
        }
        if (n)
            read_all(c, s, p, items, n, meet_link);
        else if (c->linked == c->count)
            c->stage = Walk_Done;
    }
    return b_true;
}
