/*
 * Which type a chunk is of. What the reader picked for it goes first (heap_dwarf_pick.c). Then two are heard: a typed
 * pointer to it, followed from the program's globals and its threads' frames from chunk to chunk; and the function that
 * allocated it: of the pointers declared in it, the one type of the chunk's size (or dividing it: an array). The second is
 * a guess by the size, and a thousand pointers are as big as 250 structs of four words: see found_type.
 */

#include "heap_dwarf.h"

i64 Dw_SiteType(DwFile *df, i64 fn, u64 size, b32 inlined, u64 *count) {
    i64 exact = -1, divides = -1;
    b32 exact_many = b_false, divides_many = b_false;
    u64 div_n = 0;
    for (u32 k = (u32)fn + 1; k < df->count && df->dies[k].depth > df->dies[fn].depth; k++) {
        Die *v = &df->dies[k];
        if (v->tag == T_inlined && !inlined) {
            while (k + 1 < df->count && df->dies[k + 1].depth > v->depth)
                k++;
            continue;
        }
        if (v->tag != T_variable && v->tag != T_param)
            continue;
        u32 type = v->type;
        if (!type && v->origin) {
            i64 o = Dw_At(df, v->origin);
            type = o >= 0 ? df->dies[o].type : 0;
        }
        i64 t = type ? Dw_Strip(df, Dw_At(df, type)) : -1;
        if (t < 0 || df->dies[t].tag != T_pointer || !df->dies[t].type)
            continue;
        i64 pointee = Dw_At(df, df->dies[t].type), core = Dw_Strip(df, pointee);
        if (core < 0)
            continue;
        u16 tag = df->dies[core].tag;
        if (tag != T_struct && tag != T_class && tag != T_union)
            continue; /* a struct's: a pointer to char or int says too little */
        u64 tsize = Dw_Size(df, pointee);
        if (!tsize)
            continue;
        if (tsize == size) {
            if (exact >= 0 && Dw_Strip(df, exact) != core)
                exact_many = b_true;
            exact = pointee;
        } else if (size % tsize == 0 && size / tsize >= 2) {
            if (divides >= 0 && Dw_Strip(df, divides) != core)
                divides_many = b_true;
            divides = pointee;
            div_n = size / tsize;
        }
    }
    if (exact >= 0 && !exact_many) {
        *count = 1;
        return exact;
    }
    if (exact < 0 && divides >= 0 && !divides_many) {
        *count = div_n;
        return divides;
    }
    return -1;
}

/* the chunk starting at addr, if one does: its index */
internal i64 chunk_starting(Chunk const *chunks, u32 n, u64 addr) {
    u32 lo = SortedFrom(chunks, n, addr, addr);
    return lo < n && chunks[lo].addr == addr ? (i64)lo : -1;
}

i64 Dw_ChunkHolding(Chunk const *chunks, u32 n, u64 addr) {
    u32 lo = SortedAfter(chunks, n, addr, addr);
    return lo && addr < chunks[lo - 1].addr + chunks[lo - 1].size ? (i64)lo - 1 : -1;
}

/* the pointers in an object of type t at addr (bytes b, n of them): each (where, its pointee type) */
typedef struct {
    u64 target;
    i64 pointee;
} DwRef;

internal void dw_refs(DwFile *df, i64 t, u8 const *b, u64 n, u64 off, DwRef *out, u32 *count, u32 max, u32 depth) {
    t = Dw_Strip(df, t);
    if (t < 0 || depth > 8 || *count >= max)
        return;
    Die *d = &df->dies[t];
    if (d->tag == T_pointer && d->type && off + 8 <= n) {
        u64 v = GetLE(b + off, 8);
        if (v)
            out[(*count)++] = (DwRef){ v, Dw_At(df, d->type) };
    } else if (d->tag == T_struct || d->tag == T_class) {
        for (u32 k = (u32)t + 1; k < df->count && df->dies[k].depth > d->depth && *count < max; k++)
            if ((df->dies[k].tag == T_member || df->dies[k].tag == T_inheritance) &&
                df->dies[k].depth == d->depth + 1 && df->dies[k].value >= 0)
                dw_refs(df, Dw_At(df, df->dies[k].type), b, n, off + (u64)df->dies[k].value, out, count, max,
                        depth + 1);
    } else if (d->tag == T_array && d->type) {
        i64 e = Dw_At(df, d->type);
        u64 es = Dw_Size(df, e), c = Dw_Count(df, t);
        for (u64 i = 0; es && i < c && off + i * es < n && *count < max; i++)
            dw_refs(df, e, b, n, off + i * es, out, count, max, depth + 1);
    }
}

/* whether a type may hold a pointer (its members', its elements') */
internal b32 dw_has_pointers(DwFile *df, i64 t, u32 depth) {
    t = Dw_Strip(df, t);
    if (t < 0 || depth > 8)
        return b_false;
    Die *d = &df->dies[t];
    if (d->tag == T_pointer || d->tag == T_reference || d->tag == T_rvalue_ref)
        return b_true;
    if (d->tag == T_array)
        return d->type && dw_has_pointers(df, Dw_At(df, d->type), depth + 1);
    if (d->tag == T_struct || d->tag == T_class || d->tag == T_union)
        for (u32 k = (u32)t + 1; k < df->count && df->dies[k].depth > d->depth; k++)
            if ((df->dies[k].tag == T_member || df->dies[k].tag == T_inheritance) &&
                df->dies[k].depth == d->depth + 1 && dw_has_pointers(df, Dw_At(df, df->dies[k].type), depth + 1))
                return b_true;
    return b_false;
}

/* What a pointer said of a chunk, as it is kept: (file << 48) | these | die */
#define SAID_BY_FRAME (1ull << 47) /* only a variable of a function under way leads to it */
#define SAID_BYTES    (1ull << 46) /* a pointer to letters, or to bytes: to anything */

/* what a chunk's word is kept by: another that comes to its place was born later */
internal u64 chunk_key(Chunk const *c) {
    return (c->addr ^ (c->born_ns * 0x9e3779b97f4a7c15ull)) | 1;
}

/* the chunks typed by a pointer to them, from the globals through the chunks typed so: breadth first,
 * all that can be reached in a while, kept (later pages find them) */
internal void dw_by_pointers(Proc *p, Mappings maps, DwState *s, u32 fi, DwFile *df, Chunk const *chunks, u32 nchunks,
                             Arena *arena) {
    typedef struct {
        u64 addr, size;
        i64 type;
    } Item;
    u32 cap = 1 << 20, head = 0, tail = 0;
    Item *q = PushArrayNoZero(arena, Item, cap);
    for (u32 g = 0; g < df->global_count && tail < cap; g++) {
        Die *v = &df->dies[df->globals[g]];
        i64 t = v->type ? Dw_At(df, v->type) : -1;
        u64 size = t >= 0 ? Dw_Size(df, t) : 0;
        u64 at = Proc_RuntimeAddress(p, maps, df->path, v->addr);
        if (size && size <= 65536 && at)
            q[tail++] = (Item){ at, size, t };
    }
    DwRef *refs = PushArrayNoZero(arena, DwRef, 4096);
    /* in this walk: of each chunk, whether bytes (1) or more (2) was said of it; the places inside of some */
    u8 *heard = PushArray(arena, u8, nchunks + 1);
    RtCache inside = Rt_CacheMake(arena, 1 << 14);
    if (s->typed.count * 2 >= s->typed.cap) { /* full, much of it of what is gone */
        MemZero(s->typed.keys, s->typed.cap * sizeof(u64));
        MemZero(s->typed.vals, s->typed.cap * sizeof(u64));
        s->typed.count = 0;
    }
    s->walked_whole = b_true;
    s->walked_born = 0;
    for (u32 i = 0; i < nchunks; i++)
        if (chunks[i].born_ns != BORN_BEFORE)
            s->walked_born = Max(s->walked_born, chunks[i].born_ns);
    u64 start = OS_NowMs();
    u32 visits = 0;
    b32 frames_in = b_false;
    for (;; visits++) {
        if (head == tail && !frames_in) {
            /* all that the globals reach is typed: now from the variables of the functions on the threads'
             * stacks (RtFrames), for what only they point to. After the globals, since a frame's variable
             * may be one not set yet, or one of a scope left: what it says is trusted less */
            frames_in = b_true;
            b32 fresh;
            RtFrames *frames = Rt_Kept(p, "frames", sizeof(RtFrames), &fresh);
            for (u32 f = 0; f < frames->count && tail < cap; f++) {
                String8 path;
                u64 vaddr, base;
                if (!Proc_FileAddress(p, maps, frames->pc[f], &path, &vaddr) || !Str8Match(path, df->path))
                    continue;
                i64 fn = Dw_Function(df, vaddr);
                if (fn < 0 ||
                    !Dw_FrameBase(p, maps, df, fn, frames->pc[f], frames->fp[f], frames->sp[f], frames->base[f], &base))
                    continue;
                for (u32 k = (u32)fn + 1; k < df->count && df->dies[k].depth > df->dies[fn].depth && tail < cap; k++) {
                    Die *v = &df->dies[k];
                    if (Dw_Elsewhere(df, k, vaddr)) {
                        while (k + 1 < df->count && df->dies[k + 1].depth > v->depth)
                            k++;
                        continue;
                    }
                    u64 at = Dw_VarAt(v, base, frames->fp[f], frames->sp[f]);
                    i64 t = at ? Dw_VarType(df, v) : -1;
                    u64 size = t >= 0 ? Dw_Size(df, t) : 0;
                    if (size && size <= 65536 && dw_has_pointers(df, t, 0))
                        q[tail++] = (Item){ at, size, t };
                }
            }
        }
        if (head == tail)
            break;
        if (visits >= 1000000 || (!(visits & 1023) && OS_NowMs() - start > 400)) {
            s->walked_whole = b_false;
            break; /* enough for one page */
        }
        Item it = q[head++];
        u8 *b = Rt_ReadBytes(p, arena, it.addr, (u32)Min(it.size, (u64)65536));
        if (!b)
            continue;
        u32 nref = 0;
        dw_refs(df, it.type, b, Min(it.size, (u64)65536), 0, refs, &nref, 4096, 0);
        for (u32 r = 0; r < nref; r++) {
            u64 ts = refs[r].pointee >= 0 ? Dw_Size(df, refs[r].pointee) : 0;
            if (!ts)
                continue;
            i64 c = chunk_starting(chunks, nchunks, refs[r].target);
            u64 n = 1;
            if (c >= 0 && chunks[c].size >= ts) {
                u8 says = ts == 1 ? 1 : 2;
                if (heard[c] >= says)
                    continue;
                heard[c] = says;
                n = chunks[c].size / ts;
                b32 found;
                u64 *slot = Rt_CacheSlot(&s->typed, chunk_key(&chunks[c]), &found);
                if (slot)
                    *slot = ((u64)fi << 48) | (frames_in ? SAID_BY_FRAME : 0) | (says == 1 ? SAID_BYTES : 0) |
                            (u64)refs[r].pointee;
                else
                    s->walked_whole = b_false;
            } else if (c >= 0) {
                continue; /* smaller than what it would be: not one */
            } else {
                /* into a chunk, past its start (after a header of its allocator's, or an element of an
                 * array): as many as fit from there on, each followed; the chunk itself is not typed */
                i64 in = Dw_ChunkHolding(chunks, nchunks, refs[r].target);
                if (in >= 0)
                    n = (chunks[in].addr + chunks[in].size - refs[r].target) / ts;
                b32 seen;
                u64 *mark = in >= 0 ? Rt_CacheSlot(&inside, refs[r].target, &seen) : 0;
                if (in >= 0 && !mark)
                    s->walked_whole = b_false;
                if (in >= 0 && (!mark || seen))
                    continue; /* followed from here before */
            }
            /* followed even if not a chunk of the snapshot (made since: the program goes on); it and each
             * element of it, if they may hold pointers */
            if (!dw_has_pointers(df, refs[r].pointee, 0))
                continue;
            for (u64 e = 0; e < n && e < 65536 && tail < cap; e++)
                q[tail++] = (Item){ refs[r].target + e * ts, ts, refs[r].pointee };
        }
    }
    if (tail == cap)
        s->walked_whole = b_false;
}

/* what a pointer to a chunk said of it, and how (SAID_*); -1: none was found */
internal i64 said_by_pointer(DwState *s, Chunk const *c, DwFile **file, u64 *how) {
    b32 found;
    u64 *slot = Rt_CacheSlot(&s->typed, chunk_key(c), &found);
    if (!found || !*slot || (*slot >> 48) >= s->file_count)
        return -1; /* (a slot of 0: looked up, never typed) */
    DwFile *df = &s->files[*slot >> 48];
    i64 type = (i64)(*slot & 0xffffffff);
    if (Dw_Size(df, type) > c->size)
        return -1;
    *file = df;
    *how = *slot & (SAID_BY_FRAME | SAID_BYTES);
    return type;
}

/* does a struct begin with one of the second type? A pointer to that may be one to the whole */
internal b32 begins_with(DwFile *df, i64 t, i64 first) {
    first = Dw_Strip(df, first);
    t = Dw_Strip(df, t);
    for (u32 depth = 0; t >= 0 && depth < 8; depth++) {
        if (t == first)
            return b_true;
        i64 in = -1;
        for (u32 k = (u32)t + 1; k < df->count && df->dies[k].depth > df->dies[t].depth && in < 0; k++)
            if ((df->dies[k].tag == T_member || df->dies[k].tag == T_inheritance) &&
                df->dies[k].depth == df->dies[t].depth + 1 && !df->dies[k].value && df->dies[k].type)
                in = Dw_Strip(df, Dw_At(df, df->dies[k].type));
        t = in;
    }
    return b_false;
}

/* which words of a value of this type are pointers (1), or may be, in a union (2); of `count` words */
internal void pointer_words(DwFile *df, i64 t, u64 off, b32 in_union, u8 *is, u64 count, u32 depth) {
    t = Dw_Strip(df, t);
    if (t < 0 || depth > 8 || off / 8 >= count)
        return;
    Die *d = &df->dies[t];
    if (d->tag == T_pointer) {
        is[off / 8] = in_union ? 2 : 1;
    } else if (d->tag == T_struct || d->tag == T_class || d->tag == T_union) {
        b32 either = in_union || d->tag == T_union;
        for (u32 k = (u32)t + 1; k < df->count && df->dies[k].depth > d->depth; k++) {
            Die *m = &df->dies[k];
            if ((m->tag == T_member || m->tag == T_inheritance) && m->depth == d->depth + 1 && m->value >= 0)
                pointer_words(df, Dw_At(df, m->type), off + (u64)m->value, either, is, count, depth + 1);
        }
    } else if (d->tag == T_array && d->type) {
        i64 e = Dw_At(df, d->type);
        u64 es = Dw_Size(df, e), n = Dw_Count(df, t);
        for (u64 i = 0; es && i < n && (off + i * es) / 8 < count; i++)
            pointer_words(df, e, off + i * es, in_union, is, count, depth + 1);
    }
}

typedef enum {
    Bytes_Nothing, /* all zero, not to be read, or as well the one as the other */
    Bytes_For,
    Bytes_Against,
} BytesSay;

/* What the bytes of a chunk say of a guess that it is several of a struct. For it: where that has a pointer there is one, or 0,
 * and somewhere else there is something that is none. A row of pointers has them everywhere, a row of numbers nowhere. A struct
 * of nothing but pointers, or whose numbers are still 0, looks like both */
internal BytesSay bytes_say(Proc *p, Mappings maps, DwFile *df, i64 type, Chunk const *c) {
    enum {
        READ = 65536,
        ENOUGH = 4096 /* so much is looked at, or one of them */
    };
    u64 size = Dw_Size(df, type);
    if (!size || size > READ || size % 8 || (c->addr & 7))
        return Bytes_Nothing;
    ArenaTemp t = ScratchGet(0, 0);
    u64 words = size / 8, len = Min(c->size, Max((u64)ENOUGH, size)) / size * size;
    u8 *is = PushArray(t.arena, u8, words), *bytes = Rt_ReadBytes(p, t.arena, c->addr, (u32)len);
    pointer_words(df, type, 0, b_false, is, words, 0);
    b32 fits = b_true, speaks = b_false, strange = b_false;
    for (u64 at = 0; bytes && fits && at < len; at += 8) {
        u64 v = GetLE(bytes + at, 8);
        b32 leads = v && Maps_Find(maps, v & ~7ull) != 0;
        u8 member = is[at % size / 8];
        fits = member != 1 || !v || leads;
        speaks = speaks || (!member && v && !leads);
        strange = strange || (!member && leads); /* (a pointer where the struct has none) */
    }
    ScratchRelease(t);
    return !fits || (strange && !speaks) ? Bytes_Against : speaks ? Bytes_For : Bytes_Nothing;
}

/* A chunk's type by what is known of it alone: a pointer that leads to it, and the line that allocated it. The same type
 * whichever page was opened before: so the pointers are followed first, and where they couldn't all be, a guess needs the
 * chunk's own bytes for it */
internal i64 found_type(Proc *p, Mappings maps, Chunk const *c, u64 site_pc, Chunk const *chunks, u32 nchunks,
                        Arena *arena, DwFile **file, u64 *how_many) {
    DwState *s = Dw_State(p);
    DwFile *df = 0, *of = 0;
    u64 how = 0, many = 1;
    i64 type = said_by_pointer(s, c, &df, &how);
    /* from the program's globals: a short walk again soon, a long one once in a while */
    if (type < 0 && OS_NowMs() - s->walked_ms > Min(12 * s->walk_took_ms, 5000ull)) {
        String8 program = Str8(0, 0);
        for (u32 i = 0; i < maps.count && !program.size; i++)
            if (maps.maps[i].executable && maps.maps[i].path.size && maps.maps[i].path.str[0] == '/')
                program = maps.maps[i].path; /* the program's own file: its globals */
        DwFile *pf = program.size ? Dw_File(p, s, program) : 0;
        if (pf) {
            u64 start = OS_NowMs();
            dw_by_pointers(p, maps, s, (u32)(pf - s->files), pf, chunks, nchunks, arena);
            s->walked_ms = OS_NowMs();
            s->walk_took_ms = s->walked_ms - start + 1;
            type = said_by_pointer(s, c, &df, &how);
        }
    }
    b32 heard = s->walked_whole && (c->born_ns == BORN_BEFORE || c->born_ns <= s->walked_born);

    /* by where it was allocated */
    String8 path;
    u64 vaddr;
    i64 made = -1;
    if (site_pc && Proc_FileAddress(p, maps, site_pc - 1, &path, &vaddr) && (of = Dw_File(p, s, path)) != 0) {
        i64 fn = Dw_Function(of, vaddr);
        if (fn >= 0)
            made = Dw_SiteType(of, fn, c->size, b_true, &many);
    }

    if (type >= 0 && made >= 0) {
        i64 core = Dw_Strip(df, type);
        b32 row_of_pointers = core >= 0 && df->dies[core].tag == T_pointer;
        if (of == df && (Dw_Strip(of, made) == core || (many == 1 && begins_with(of, made, type))))
            type = -1; /* they agree: by the name that the line writes */
        else if ((how & SAID_BYTES) || (many == 1 && (!row_of_pointers || (how & SAID_BY_FRAME))))
            type = made = -1; /* one of them is wrong, and nobody knows which */
        else
            made = -1; /* several by their size is a guess, and of a row of pointers the line knows nothing */
    } else if (made >= 0 && many > 1) {
        BytesSay say = bytes_say(p, maps, of, made, c);
        if (say == Bytes_Against || (say == Bytes_Nothing && !heard)) /* (a pointer may say otherwise yet) */
            made = -1;
    }
    if (made >= 0) {
        *file = of;
        *how_many = many;
        return made;
    }
    *file = df;
    *how_many = type >= 0 ? c->size / Dw_Size(df, type) : 1;
    return type;
}

i64 Dw_ChunkType(Proc *p, Mappings maps, Chunk const *c, u64 site_pc, Chunk const *chunks, u32 nchunks, Arena *arena,
                 DwFile **file, u64 *how_many, b32 *chosen) {
    DwState *s = Dw_State(p);
    /* the reader's word goes before what is found */
    Choice *choice = Dw_ChoiceOf(s, c, site_pc);
    *chosen = choice != 0;
    if (choice) {
        *file = &s->files[choice->file];
        *how_many = Dw_ChoiceCount(c->size, Dw_Size(*file, choice->type));
        return choice->type;
    }
    /* What its box on the map by type says goes before what is found here, from this chunk alone */
    DwFile *said;
    i64 its;
    u64 many;
    HeapSays const says = Dw_HeapSays(p, c, &said, &its, &many);
    b32 of_c = says == HeapSays_Nothing || says == HeapSays_Unknown || (says == HeapSays_Type && said->dies[its].c);
    i64 type = of_c ? found_type(p, maps, c, site_pc, chunks, nchunks, arena, file, how_many) : -1;
    if (says == HeapSays_Type) {
        /* (the same by another name is the name that the line writes: a typedef's) */
        if (type < 0 || *file != said || Dw_Strip(said, type) != Dw_Strip(said, its) || *how_many != many) {
            type = its;
            *file = said;
            *how_many = many;
        }
    } else if (says == HeapSays_Unknown && type >= 0 && !(*file)->dies[type].c) {
        /* where all pointers of the program together didn't say it, a line of C++ or Rust or one pointer doesn't: their
         * libraries make memory for others */
        type = -1;
    }
    return type;
}
