/*
 * What a chunk of a C++ program is, by what C++ and its library put into it.
 *
 * An object of a class with virtual functions says itself which it is: its first word leads into that class' table of them,
 * and the table has a symbol with the class' name. That is no guess, and no pointer to the object is needed: one to its base
 * class says less.
 */

#include "heap_dwarf_heap.h"

/* the tables that objects of the heap lead to */
typedef struct {
    u64 word;      /* the address an object has */
    String8 path;  /* its class, `zoo::Dog`: without what a template is made for */
    String8 last;  /* the last of that, `Dog` */
    u32 file;      /* where its types are looked for: in DwState.files */
    u32 kinds[16]; /* those called so: a template made for several, or classes of different units that share a name */
    u32 kind_count;
    u32 kind; /* the one it is; NO_KIND: nobody can say */
} Table;

typedef struct {
    Table *items;
    u32 count;
    RtCache by_word; /* a word -> its table + 1; 0: it leads to none */
    RtCache by_last; /* the last of a table's names: is there one? */
} Tables;

#define TABLES (1 << 14)

/* a name without what a template is made for */
internal String8 without_args(String8 name) {
    usize at = Str8FindByte(name, '<');
    return at == STR8_NOT_FOUND ? name : Str8Prefix(name, at);
}

/* the class a table is of, by the table's symbol: `_ZTVN3zoo3DogE`, `_ZTVSt9exception`; empty if it is none */
internal String8 class_of(Arena *arena, String8 symbol) {
    String8 const mark = Str8Lit("_ZTV"), in_std = Str8Lit("St");
    if (!Str8HasPrefix(symbol, mark))
        return Str8(0, 0);
    String8 rest = Str8Skip(symbol, mark.size);
    b32 std = Str8HasPrefix(rest, in_std);
    rest = Str8F(arena, "_Z%.*s", Str8Expand(std ? Str8Skip(rest, in_std.size) : rest));
    String8 name = Sym_Readable(arena, rest);
    if (Str8Match(name, rest))
        return Str8(0, 0); /* (a class within a function, or a name that isn't read) */
    return std ? Str8F(arena, "std::%.*s", Str8Expand(name)) : name;
}

internal b32 ends_with(String8 s, String8 end) {
    return s.size >= end.size && Str8Match(Str8Skip(s, s.size - end.size), end);
}

/* is an entry of that path? `path` ends with its name, before that is what it is in */
internal b32 has_path(DwFile const *df, i64 i, String8 path) {
    for (i64 at = i; at >= 0 && df->dies[at].tag != T_compile_unit; at = Dw_Parent(df, at)) {
        String8 name = without_args(df->dies[at].name);
        if (df->dies[at].tag == T_namespace && !name.size)
            name = Str8Lit("_GLOBAL__N_1");
        if (!ends_with(path, name))
            return b_false;
        path = Str8Prefix(path, path.size - name.size);
        if (!path.size)
            return Dw_Parent(df, at) < 0 || df->dies[Dw_Parent(df, at)].tag == T_compile_unit;
        if (!ends_with(path, Str8Lit("::")))
            return b_false;
        path = Str8Prefix(path, path.size - 2);
    }
    return b_false;
}

/* the table a word leads into, if it is one of a class that the debug info may have; 0: none */
internal Table *table_of(Tables *all, DwState *s, DwHeap const *heap, Arena *arena, u64 word) {
    Mapping const *in = !word || word & 7 ? 0 : Maps_Find(heap->maps, word);
    if (!in || !in->path.size || in->path.str[0] != '/')
        return 0;
    b32 found;
    u64 *slot = Rt_CacheSlot(&all->by_word, word, &found);
    if (found || !slot)
        return slot && *slot ? &all->items[*slot - 1] : 0;
    *slot = 0;
    String8 path = class_of(arena, Proc_DataSymbol(heap->p, heap->maps, word, arena).name);
    if (!path.size || all->count == TABLES)
        return 0;
    /* (a library without debug info may have the table of a class that the program was told of) */
    DwFile *df = Dw_File(heap->p, s, in->path);
    df = df ? df : Dw_File(heap->p, s, Census_Program(heap->maps));
    if (!df)
        return 0;
    usize colon = Str8FindByteRev(path, ':');
    Table *t = &all->items[all->count++];
    *slot = all->count;
    *t = (Table){ .word = word,
                  .path = path,
                  .last = colon == STR8_NOT_FOUND ? path : Str8Skip(path, colon + 1),
                  .file = (u32)(df - s->files),
                  .kind = NO_KIND };
    (void)Rt_CacheSlot(&all->by_last, Str8Hash(t->last) | 1, &found);
    return t;
}

internal void table_kind_add(Table *t, u32 kind) {
    for (u32 i = 0; i < t->kind_count; i++)
        if (t->kinds[i] == kind)
            return;
    if (kind != NO_KIND && t->kind_count < ArrayCount(t->kinds))
        t->kinds[t->kind_count++] = kind;
}

/* the class whose own a function is; NO_KIND: none's */
internal u32 owner_of(Census *c, DwState *s, DwHeap const *heap, u32 file, u64 fn_at) {
    String8 path;
    u64 vaddr;
    DwFile *df = Proc_FileAddress(heap->p, heap->maps, fn_at, &path, &vaddr) ? Dw_File(heap->p, s, path) : 0;
    i64 fn = df == &s->files[file] ? Dw_Function(df, vaddr) : -1, is;
    if (fn < 0 || df->dies[fn].low != vaddr || !Dw_Scopes(df, fn, vaddr, &is, 1))
        return NO_KIND;
    /* (Dw_Scopes says the innermost first; the function itself is what its origins lead to) */
    is = Dw_Origin(df, fn);
    i64 in = Dw_Parent(df, is);
    return in >= 0 && (df->dies[in].tag == T_class || df->dies[in].tag == T_struct) ? Kind_OfDie(c, s, file, in)
                                                                                    : NO_KIND;
}

/* Of several classes with a table's name: the one of which there are functions in the table. A class has its own there, and
 * those of the classes it is made of, and none of another that is only called the same */
internal u32 told_by_functions(Census *c, DwState *s, DwHeap const *heap, Table const *t) {
    enum {
        FUNCTIONS = 64
    };
    u64 slots[FUNCTIONS] = { 0 };
    u32 is = NO_KIND, got = 0, len = sizeof(slots);
    u8 *to = (u8 *)slots;
    Mapping const *in = Maps_Find(heap->maps, t->word);
    len = in ? (u32)Min(in->hi - t->word, (u64)len) : 0;
    Proc_ReadMany(heap->p, &t->word, &to, &len, &got, 1);
    for (u32 i = 0; i < got / 8; i++) {
        /* (another table begins where a word leads into no code; a function not defined is no function's place) */
        Mapping const *code = slots[i] ? Maps_Find(heap->maps, slots[i]) : 0;
        if (!code || !code->executable) {
            if (slots[i])
                break;
            continue;
        }
        u32 owner = owner_of(c, s, heap, t->file, slots[i]);
        for (u32 k = 0; k < t->kind_count; k++)
            if (t->kinds[k] == owner) {
                if (is != NO_KIND && is != owner)
                    return NO_KIND;
                is = owner;
            }
    }
    return is;
}

/* each table's class, looked for in all of them at once: a big program has millions of entries */
internal void tables_find(Tables *all, Census *c, DwState *s, DwHeap const *heap) {
    for (u32 f = 0; f < s->file_count; f++) {
        DwFile *df = &s->files[f];
        b32 any = b_false, found;
        for (u32 i = 0; i < all->count; i++)
            any = any || all->items[i].file == f;
        for (u32 k = 0; any && k < df->count; k++) {
            Die const *d = &df->dies[k];
            if ((d->tag != T_class && d->tag != T_struct) || d->decl || !d->name.size)
                continue;
            String8 last = without_args(d->name);
            (void)Kept_Has(&all->by_last, Str8Hash(last) | 1, &found);
            for (u32 i = 0; found && i < all->count; i++)
                if (all->items[i].file == f && Str8Match(all->items[i].last, last) &&
                    has_path(df, k, all->items[i].path))
                    table_kind_add(&all->items[i], Kind_OfDie(c, s, f, k));
        }
    }
    for (u32 i = 0; i < all->count; i++) {
        Table *t = &all->items[i];
        t->kind = t->kind_count == 1 ? t->kinds[0] : t->kind_count ? told_by_functions(c, s, heap, t) : NO_KIND;
    }
}

/* so many of a class lie in a chunk, one behind the other: each begins with the word of the first; 0: they don't */
internal u32 so_many(Proc *p, Chunk const *of, u64 word, u64 size) {
    enum {
        BATCH = 64
    };
    u64 many = of->size / size;
    for (u64 at = 1; at < many;) {
        u64 src[BATCH], word_of[BATCH] = { 0 };
        u8 *dst[BATCH];
        u32 len[BATCH], got[BATCH], n = 0;
        for (; n < BATCH && at < many; n++, at++) {
            src[n] = of->addr + at * size;
            dst[n] = (u8 *)&word_of[n];
            len[n] = 8;
        }
        Proc_ReadMany(p, src, dst, len, got, n);
        for (u32 i = 0; i < n; i++)
            if (word_of[i] != word)
                return 0;
    }
    return (u32)Min(many, (u64)0xffffffff);
}

void Cpp_SayThemselves(Census *c, DwState *s, DwHeap const *heap) {
    enum {
        BATCH = 512
    };
    ArenaTemp t = ScratchGet(&c->data, 1);
    Tables all = { .items = PushArrayNoZero(t.arena, Table, TABLES),
                   .by_word = Rt_CacheMake(t.arena, 1 << 18),
                   .by_last = Rt_CacheMake(t.arena, TABLES * 2) };
    u32 *of = PushArray(t.arena, u32, heap->count + 1); /* a chunk's table + 1 */
    for (u32 at = 0; at < heap->count;) {
        u64 src[BATCH], word[BATCH] = { 0 };
        u8 *dst[BATCH];
        u32 len[BATCH], got[BATCH], chunk[BATCH], n = 0;
        for (; at < heap->count && n < BATCH; at++) {
            if (heap->chunks[at].size < 8 || c->said[at].chosen)
                continue;
            src[n] = heap->chunks[at].addr;
            dst[n] = (u8 *)&word[n];
            len[n] = 8;
            chunk[n++] = at;
        }
        Proc_ReadMany(heap->p, src, dst, len, got, n);
        if (heap->model)
            Model_CatchUp(heap->model);
        for (u32 i = 0; i < n; i++) {
            Table const *is = got[i] == 8 && Known_Lives(heap->model, &c->all[chunk[i]])
                                  ? table_of(&all, s, heap, t.arena, word[i])
                                  : 0;
            of[chunk[i]] = is ? (u32)(is - all.items) + 1 : 0;
        }
    }
    if (all.count)
        tables_find(&all, c, s, heap);
    for (u32 i = 0; all.count && i < heap->count; i++) {
        Table const *is = of[i] ? &all.items[of[i] - 1] : 0;
        Chunk const *chunk = &heap->chunks[i];
        if (!is || is->kind == NO_KIND || c->kinds[is->kind].size > chunk->size)
            continue;
        u64 size = c->kinds[is->kind].size, rest = chunk->size % size;
        b32 whole = !rest || (chunk->born_ns == BORN_BEFORE && rest < ROUNDED_BY);
        c->said[i].itself = is->kind;
        c->said[i].itself_many = whole ? so_many(heap->p, chunk, is->word, size) : 0;
    }
    ScratchRelease(t);
}
