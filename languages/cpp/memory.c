/*
 * What a chunk of a C++ program is, by what C++ and its library put into it. The library is GCC's (libstdc++), told by the names
 * of its own types, which no program may use.
 *
 * An object of a class with virtual functions says itself which it is: its first word leads into that class' table of them,
 * and the table has a symbol with the class' name. That is no guess, and no pointer to the object is needed: one to its base
 * class says less.
 *
 * What the library makes for its containers, it asks for by an allocator that is made for just that type. Its nodes know each
 * other only as what they begin with, and the owner's type says what is in them.
 */

#include "cpp.h"

/* the tables that objects of the heap lead to */
typedef struct {
    u64 word;      /* the address an object has */
    String8 path;  /* its class, `zoo::Dog`: without what a template is made for */
    String8 last;  /* the last of that, `Dog` */
    u32 file;      /* where its types are looked for: in DwState.files */
    u32 kinds[16]; /* those called so: a template made for several, or classes of different units that share a name */
    u32 kind_count;
    b32 unsure; /* its path is only the beginning (class_before): its functions have to bear it out */
    u32 kind;   /* the one it is; NO_KIND: nobody can say */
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

/* The same from a symbol whose template is made for something that has no name, as a lambda: only what stands before that,
 * `std::__1::__function::__func`. It may go on behind it, so this alone says nothing for certain */
internal String8 class_before(Arena *arena, String8 symbol) {
    String8 const mark = Str8Lit("_ZTVN"), in_std = Str8Lit("St");
    if (!Str8HasPrefix(symbol, mark))
        return Str8(0, 0);
    String8 rest = Str8Skip(symbol, mark.size), path = Str8(0, 0);
    if (Str8HasPrefix(rest, in_std)) {
        rest = Str8Skip(rest, in_std.size);
        path = Str8Lit("std");
    }
    while (rest.size && rest.str[0] >= '1' && rest.str[0] <= '9') {
        u64 len = 0;
        while (rest.size && rest.str[0] >= '0' && rest.str[0] <= '9' && len < rest.size) {
            len = len * 10 + (u64)(rest.str[0] - '0');
            rest = Str8Skip(rest, 1);
        }
        if (len > rest.size)
            return Str8(0, 0);
        path = Str8F(arena, "%.*s%s%.*s", Str8Expand(path), path.size ? "::" : "", Str8Expand(Str8Prefix(rest, len)));
        rest = Str8Skip(rest, len);
    }
    return rest.size && rest.str[0] == 'I' ? path : Str8(0, 0);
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
    for (i64 at = i; at >= 0 && Die_Tag(df, at) != T_compile_unit; at = Dw_Parent(df, at)) {
        String8 name = without_args(Die_Name(df, at));
        if (Die_Tag(df, at) == T_namespace && !name.size)
            name = Str8Lit("_GLOBAL__N_1");
        if (!ends_with(path, name))
            return b_false;
        path = Str8Prefix(path, path.size - name.size);
        if (!path.size)
            return Dw_Parent(df, at) < 0 || Die_Tag(df, Dw_Parent(df, at)) == T_compile_unit;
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
    String8 symbol = Proc_DataSymbol(heap->p, heap->maps, word, arena).name, path = class_of(arena, symbol);
    /* (a class in a function, a lambda: what is read of such a name isn't the class) */
    b32 unsure = !path.size || Str8FindByte(path, '$') != STR8_NOT_FOUND || Str8FindByte(path, '{') != STR8_NOT_FOUND;
    path = unsure ? class_before(arena, symbol) : path;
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
                  .file = Dw_FileNumber(s, df),
                  .unsure = unsure,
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
    i64 is = df == Dw_FileAt(s, file) ? Dw_FunctionBegins(df, vaddr) : -1, in = is >= 0 ? Dw_Parent(df, is) : -1;
    return Die_Tag(df, in) == T_class || Die_Tag(df, in) == T_struct ? Kind_OfDie(c, s, file, in) : NO_KIND;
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
    for (u32 f = 0; f < Dw_FileCount(s); f++) {
        DwFile *df = Dw_FileAt(s, f);
        b32 any = b_false, found;
        for (u32 i = 0; i < all->count; i++)
            any = any || all->items[i].file == f;
        for (i64 k = any ? Die_From(df, 0, T_class, T_struct) : -1; k >= 0;
             k = Die_From(df, k + 1, T_class, T_struct)) {
            if (Die_IsDeclared(df, k) || !Die_Name(df, k).size)
                continue;
            String8 last = without_args(Die_Name(df, k));
            (void)Kept_Has(&all->by_last, Str8Hash(last) | 1, &found);
            for (u32 i = 0; found && i < all->count; i++)
                if (all->items[i].file == f && Str8Match(all->items[i].last, last) &&
                    has_path(df, k, all->items[i].path))
                    table_kind_add(&all->items[i], Kind_OfDie(c, s, f, k));
        }
    }
    for (u32 i = 0; i < all->count; i++) {
        Table *t = &all->items[i];
        t->kind = t->kind_count == 1 && !t->unsure ? t->kinds[0]
                  : t->kind_count                  ? told_by_functions(c, s, heap, t)
                                                   : NO_KIND;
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

internal void Cpp_SayThemselves(Census *c, DwState *s, DwHeap const *heap) {
    enum {
        BATCH = 512
    };
    ArenaTemp t = Census_Scratch(c);
    Tables all = { .items = PushArrayNoZero(t.arena, Table, TABLES),
                   .by_word = Rt_CacheMake(t.arena, 1 << 18),
                   .by_last = Rt_CacheMake(t.arena, TABLES * 2) };
    u32 *of = PushArray(t.arena, u32, heap->count + 1); /* a chunk's table + 1 */
    for (u32 at = 0; at < heap->count;) {
        u64 src[BATCH], word[BATCH] = { 0 };
        u8 *dst[BATCH];
        u32 len[BATCH], got[BATCH], chunk[BATCH], n = 0;
        for (; at < heap->count && n < BATCH; at++) {
            if (heap->chunks[at].size < 8 || Census_IsChosen(c, at))
                continue;
            src[n] = heap->chunks[at].addr;
            dst[n] = (u8 *)&word[n];
            len[n] = 8;
            chunk[n++] = at;
        }
        Proc_ReadMany(heap->p, src, dst, len, got, n);
        Census_CatchUp(c);
        for (u32 i = 0; i < n; i++) {
            Table const *is = got[i] == 8 && Census_Lives(c, chunk[i]) ? table_of(&all, s, heap, t.arena, word[i]) : 0;
            of[chunk[i]] = is ? (u32)(is - all.items) + 1 : 0;
        }
    }
    if (all.count)
        tables_find(&all, c, s, heap);
    for (u32 i = 0; all.count && i < heap->count; i++) {
        Table const *is = of[i] ? &all.items[of[i] - 1] : 0;
        Chunk const *chunk = &heap->chunks[i];
        if (!is || is->kind == NO_KIND || Kind_At(c, is->kind)->size > chunk->size)
            continue;
        u64 size = Kind_At(c, is->kind)->size, rest = chunk->size % size;
        b32 whole = !rest || (chunk->born_ns == BORN_BEFORE && rest < ROUNDED_BY);
        Census_SaysItself(c, i, is->kind, whole ? so_many(heap->p, chunk, is->word, size) : 0);
    }
    ScratchRelease(t);
}

/* ---- the library's containers ---- */

i64 Cpp_RoomFor(DwFile *df, i64 i) {
    String8 name = Die_Name(df, i);
    if (!Die_Is(df, i, &Language_Cpp))
        return -1;
    if (!Str8HasPrefix(name, Str8Lit("__aligned_membuf<")) && !Str8HasPrefix(name, Str8Lit("__aligned_buffer<")))
        return Libcxx_RoomFor(df, i);
    return Dw_TypeFor(df, i, Str8Lit("_Tp"));
}

/* nodes, and what in their name comes behind the type that is in them */
static struct {
    char const *name, *param;
    b32 flag; /* a yes or no is said behind that */
} const node_types[] = { { "_Rb_tree_node<", "_Val", b_false },
                         { "_List_node<", "_Tp", b_false },
                         { "_Hash_node<", "_Value", b_true },
                         { "_Sp_counted_ptr_inplace<", "_Tp",
                           b_false } }; /* (what a shared_ptr leads to, and its counts) */
enum {
    Node_Tree,
    Node_List,
    Node_Hash,
};

internal String8 Cpp_NodeName(Arena *arena, DwFile *df, i64 i) {
    String8 name = Die_Name(df, i);
    static char const *const in[] = { "a set", "a list", "a hash set", "a shared_ptr" };
    static char const *const clang[] = { "__tree_node<", "__list_node<", "__hash_node<", "__shared_ptr_emplace<" };
    u64 off;
    for (u32 k = 0; k < ArrayCount(node_types); k++) {
        i64 of = Str8HasPrefix(name, Str8C(node_types[k].name)) ? Dw_TypeFor(df, i, Str8C(node_types[k].param))
                 : Str8HasPrefix(name, Str8C(clang[k]))         ? Libcxx_InNode(df, i, &off)
                                                                : -1;
        if (of < 0)
            continue;
        String8 entry = k == Node_Tree || k == Node_Hash ? Cpp_Entry(arena, df, of) : Str8(0, 0);
        if (entry.size)
            return Str8F(arena, "%.*s in a %smap", Str8Expand(entry), k == Node_Hash ? "hash " : "");
        return Str8F(arena, "%.*s in %s", Str8Expand(Cpp_ShortName(arena, Dw_Name(arena, df, of))), in[k]);
    }
    return Str8(0, 0);
}

b32 Cpp_IsNode(String8 name) {
    for (u32 i = 0; i < ArrayCount(node_types); i++)
        if (Str8HasPrefix(name, Str8C(node_types[i].name)))
            return b_true;
    return Libcxx_IsNode(name);
}

/* the entries of the nodes in a file, each name once; 0: not looked for yet */
typedef struct {
    i64 *entries;
    u32 count;
} Nodes;

/* what is kept while a census lasts */
typedef struct {
    u32 chars; /* the kind of C++'s letters, + 2; 1: the program has none; 0: not looked for yet */
    u32 files;
    Nodes *of; /* by file */
} Kept;

internal Kept *kept(Census *c, DwState *s) {
    Kept *k = Census_Kept(c, &Language_Cpp, sizeof(Kept));
    if (Dw_FileCount(s) > k->files) { /* (more were read since) */
        Nodes *more = PushArray(Census_Arena(c), Nodes, Dw_FileCount(s));
        if (k->files)
            MemCopy(more, k->of, k->files * sizeof(Nodes));
        k->of = more;
        k->files = Dw_FileCount(s);
    }
    return k;
}

/* the entries of a file's nodes, looked for once */
internal Nodes nodes_read(Census *c, DwState *s, u32 file) {
    enum {
        NODES = 1 << 14
    };
    DwFile *df = Dw_FileAt(s, file);
    ArenaTemp t = Census_Scratch(c);
    RtCache names = Rt_CacheMake(t.arena, NODES * 2);
    i64 *found = PushArrayNoZero(t.arena, i64, NODES);
    u32 count = 0;
    for (i64 i = Die_From(df, 0, T_struct, T_class); i >= 0 && count < NODES;
         i = Die_From(df, i + 1, T_struct, T_class)) {
        if (Die_IsDeclared(df, i) || !Die_Is(df, i, &Language_Cpp) || !Cpp_IsNode(Die_Name(df, i)))
            continue;
        b32 seen;
        (void)Rt_CacheSlot(&names, Str8Hash(Die_Name(df, i)) | 1, &seen);
        if (!seen)
            found[count++] = i;
    }
    Nodes out = { PushArrayNoZero(Census_Arena(c), i64, count + 1), count };
    MemCopy(out.entries, found, count * sizeof(i64));
    ScratchRelease(t);
    return out;
}

/* The kind of a container's nodes: of those made for the very type that the container is made for. Its name alone may be
 * another's of another namespace: the container's own name has it whole */
internal u32 node_of(Census *c, DwState *s, u32 file, i64 container, String8 param, u32 which) {
    DwFile *df = Dw_FileAt(s, file);
    i64 of = Dw_TypeFor(df, container, param);
    of = of >= 0 ? Dw_Strip(df, of) : -1;
    if (of < 0)
        return NO_KIND;
    Nodes *nodes = &kept(c, s)->of[file];
    if (!nodes->entries)
        *nodes = nodes_read(c, s, file);
    String8 const name = Str8C(node_types[which].name);
    for (u32 i = 0; i < nodes->count; i++) {
        i64 node = nodes->entries[i];
        String8 its = Die_Name(df, node);
        if (!Str8HasPrefix(its, name))
            continue;
        i64 in = Dw_TypeFor(df, node, Str8C(node_types[which].param));
        in = in >= 0 ? Dw_Strip(df, in) : -1;
        if (in < 0 || Dw_Size(df, in) != Dw_Size(df, of) || !Str8Match(Die_Name(df, in), Die_Name(df, of)))
            continue;
        its = Str8Skip(its, name.size);
        usize end = Str8FindByteRev(its, node_types[which].flag ? ',' : '>');
        its = end == STR8_NOT_FOUND ? its : Str8Prefix(its, end);
        while (its.size && its.str[its.size - 1] == ' ')
            its = Str8Prefix(its, its.size - 1);
        if (Str8FindSubstr(Die_Name(df, container), its) != STR8_NOT_FOUND)
            return Kind_OfDie(c, s, file, node);
    }
    return NO_KIND;
}

internal b32 Cpp_IsOwn(String8 name) {
    return Str8HasPrefix(name, Str8Lit("_M_")) || Str8HasPrefix(name, Str8Lit("__"));
}

b32 Cpp_IsNodeBase(Kind const *is) {
    return !is->row && Str8HasPrefix(is->name, Str8Lit("_")) &&
           (ends_with(is->name, Str8Lit("_node_base")) || Libcxx_IsNodeBase(is->name));
}

internal u32 Cpp_Pointers(Census *c, DwState *s, u32 file, u32 type, u64 off, KindPtr *out, u32 before, u32 count) {
    if (Census_Type(c, file, type)->kind != DwType_Struct)
        return count;
    i64 die = Census_Entry(c, file, type);
    count = Libcxx_Pointers(c, s, file, die, off, out, before, count);
    String8 const name = Die_Name(Dw_FileAt(s, file), die);
    u32 its = count - before;
    KindPtr *own = &out[before];
    if (!Str8HasPrefix(name, Str8Lit("_")))
        return count;
    /* (which are the base's: a node begins with those) */
    u32 bases = 0;
    while (bases < its && own[bases].to != NO_KIND && Cpp_IsNodeBase(Kind_At(c, own[bases].to)))
        bases++;
    if (Str8HasPrefix(name, Str8Lit("_Rb_tree_node<")) && bases >= 3) {
        own[0].to = NO_KIND; /* the one above: the first's is where the owner is */
        own[1].to = own[2].to = Kind_OfDie(c, s, file, die);
    } else if (Str8HasPrefix(name, Str8Lit("_List_node<")) && bases >= 2) {
        own[0].to = own[1].to = Kind_OfDie(c, s, file, die);
    } else if (Str8HasPrefix(name, Str8Lit("_Hash_node<")) && bases >= 1) {
        own[0].to = Kind_OfDie(c, s, file, die);
    } else if (Str8HasPrefix(name, Str8Lit("_Rb_tree<")) && its >= 3) {
        /* the first node; and the leftmost and the rightmost: of an empty one, itself */
        u32 node = node_of(c, s, file, die, Str8Lit("_Val"), Node_Tree);
        if (node != NO_KIND) {
            own[its - 3].to = node;
            own[its - 2].to = own[its - 1].to = NO_KIND;
        }
    } else if (Str8HasPrefix(name, Str8Lit("_List_base<")) && its >= 2) {
        u32 node = node_of(c, s, file, die, Str8Lit("_Tp"), Node_List);
        if (node != NO_KIND) {
            own[its - 2].to = node;
            own[its - 2].ring = b_true;
            own[its - 1].to = NO_KIND;
        }
    } else if (Str8HasPrefix(name, Str8Lit("_Hashtable<"))) {
        u32 node = node_of(c, s, file, die, Str8Lit("_Value"), Node_Hash);
        for (u32 i = 0; i < its && node != NO_KIND; i++)
            if (own[i].to != NO_KIND && Str8Match(Kind_At(c, own[i].to)->name, Str8Lit("_Hash_node_base")))
                own[i].to = node;
        if (its && own[0].to != NO_KIND && Kind_At(c, own[0].to)->row)
            own[0].len_at = own[0].off + 8 + 1; /* (how many places it has: right behind it) */
    } else if (Str8HasPrefix(name, Str8Lit("_Vector_base<")) && its == 3 && own[0].to != NO_KIND) {
        /* the first, behind the last, behind the room */
        own[0].len_at = own[1].off + 1;
        own[0].by_end = b_true;
        return before + 1;
    } else if (Str8HasPrefix(name, Str8Lit("_Deque_base<")) && its == 9 && own[8].off == own[0].off + QUEUE_BYTES - 8) {
        /* its list of blocks, how many it has room for; then from where to where it is filled (Cpp_QueueMet) */
        u32 of = Kind_OfDie(c, s, file, Dw_TypeFor(Dw_FileAt(s, file), die, Str8Lit("_Tp")));
        if (of != NO_KIND && own[0].to != NO_KIND) {
            own[0].blocks = of + 1;
            own[0].queue = QUEUE_BYTES;
            own[0].len_at = own[0].off + 8 + 1;
            return before + 1;
        }
    }
    return count;
}

internal void Cpp_QueueMet(Census *c, Proc *p, u8 const *queue, KindPtr const *ptr) {
    u32 list = ptr->to, kind = ptr->blocks - 1;
    b32 maybe = ptr->maybe;
    if (ptr->queue == LIBCXX_QUEUE_BYTES) {
        Libcxx_QueueMet(c, p, queue, list, kind, maybe);
        return;
    }
    enum {
        BLOCKS = 1 << 16
    };
    /* the list and its room; two places: in a block, where that begins and ends, and which of the list it is */
    u64 w[QUEUE_BYTES / 8], each = Kind_At(c, kind)->size;
    for (u32 i = 0; i < ArrayCount(w); i++)
        w[i] = GetLE(queue + i * 8, 8);
    u64 from = w[2], from_begin = w[3], from_end = w[4], from_at = w[5], to = w[6], to_begin = w[7], to_at = w[9];
    if (from_at < w[0] || to_at < from_at || (from_at - w[0]) % 8 || (to_at - from_at) % 8 || from < from_begin ||
        from_end < from || to < to_begin || (from_end - from_begin) % each || (from - from_begin) % each ||
        (to - to_begin) % each)
        return;
    u64 count = (to_at - from_at) / 8 + 1, room = (from_end - from_begin) / each;
    if (count > BLOCKS)
        return;
    List_Met(c, w[0], list, (ListSays){ .items = count, .first = (from_at - w[0]) / 8, .maybe = maybe });
    ArenaTemp t = Census_Scratch(c);
    u8 *blocks = Rt_ReadBytes(p, t.arena, from_at, (u32)count * 8);
    Census_CatchUp(c);
    for (u64 i = 0; blocks && i < count; i++) {
        u64 first = i ? 0 : (from - from_begin) / each, end = i + 1 < count ? room : (to - to_begin) / each;
        if (end >= first)
            List_Met(c, GetLE(blocks + i * 8, 8), kind,
                     (ListSays){ .items = end - first, .first = first, .maybe = maybe });
    }
    ScratchRelease(t);
}

/* C++'s own, or C's, which it shares its letters and its allocator with? */
internal b32 not_others(DwFile const *df, i64 i) {
    return Die_IsC(df, i) || Die_Is(df, i, &Language_Cpp);
}

/* the kind of C++'s letters, from any file of the program's that has them */
internal u32 chars(Census *c, DwState *s) {
    Kept *k = kept(c, s);
    u32 kind = NO_KIND;
    for (u32 f = 0; f < Dw_FileCount(s) && !k->chars && kind == NO_KIND; f++) {
        DwFile *df = Dw_FileAt(s, f);
        for (i64 i = Die_From(df, 0, T_base, 0); i >= 0 && kind == NO_KIND; i = Die_From(df, i + 1, T_base, 0))
            if (not_others(df, i) && Str8Match(Die_Name(df, i), Str8Lit("char")))
                kind = Kind_OfDie(c, s, f, i);
    }
    if (!k->chars)
        k->chars = kind == NO_KIND ? 1 : kind + 2;
    return k->chars > 1 ? k->chars - 2 : NO_KIND;
}

/* Is a function of the library, or none of the program's C++? Past one that isn't nobody is asked: what a program's own
 * allocator asks for is no list */
internal b32 of_library(DwFile const *df, i64 fn) {
    if (Die_IsC(df, fn) || Str8HasPrefix(Die_Name(df, fn), Str8Lit("operator new")))
        return b_true; /* (malloc itself, and who counts it) */
    i64 at = fn;
    for (i64 up = Dw_Parent(df, at); up >= 0 && Die_Tag(df, up) != T_compile_unit; up = Dw_Parent(df, at))
        at = up;
    return Die_Tag(df, at) == T_namespace &&
           (Str8Match(Die_Name(df, at), Str8Lit("std")) || Str8Match(Die_Name(df, at), Str8Lit("__gnu_cxx")));
}

internal u32 Cpp_MadeAt(Census *c, DwState *s, DwHeap const *heap, u32 chunk, Room *room) {
    enum {
        FRAMES = 16,
        SCOPES = 64
    };
    /* (its call site alone says less: that is a function, and may have put several of the library's into it) */
    Stack frames;
    if (!Makers_Stack(heap, chunk, &frames))
        return NO_KIND;
    for (u32 up = 0; up < Min(frames.nframes, (u32)FRAMES); up++) {
        u64 pc = frames.frames[up];
        DwFile *df;
        i64 scopes[SCOPES];
        u32 deep = Makers_FunctionsAt(s, heap, pc, &df, scopes, SCOPES);
        if (!deep) {
            /* (the library itself comes without debug info: a text's functions are told by their names) */
            ArenaTemp t = Census_Scratch(c);
            String8 written = Proc_Symbol(heap->p, heap->maps, pc, t.arena).written;
            b32 text = Str8HasPrefix(written, Str8Lit("_ZNSt7__cxx1112basic_stringIc")) ||
                       Str8HasPrefix(written, Str8Lit("_ZNSt3__112basic_stringIc"));
            ScratchRelease(t);
            if (text)
                return chars(c, s);
        }
        b32 library = b_true;
        for (u32 i = 0; i < deep && library; i++) {
            if (!not_others(df, scopes[i]))
                return NO_KIND;
            i64 in = Str8Match(Die_Name(df, scopes[i]), Str8Lit("allocate")) ? Dw_Parent(df, scopes[i]) : -1;
            if (in >= 0 && (Str8HasPrefix(Die_Name(df, in), Str8Lit("__new_allocator<")) ||
                            Str8HasPrefix(Die_Name(df, in), Str8Lit("new_allocator<")) ||
                            (Str8HasPrefix(Die_Name(df, in), Str8Lit("allocator<")) && of_library(df, scopes[i])))) {
                i64 is = Dw_TypeFor(df, in, Str8Lit("_Tp"));
                u32 kind = Kind_OfDie(c, s, Dw_FileNumber(s, df), is);
                is = is >= 0 ? Dw_Strip(df, is) : -1;
                /* (clang's std::function has what it calls apart, one of it) */
                b32 one = is >= 0 && Str8HasPrefix(Die_Name(df, is), Str8Lit("__func<"));
                b32 list = kind != NO_KIND && !one && !Kind_At(c, kind)->node && Kind_At(c, kind)->kind != Type_Bytes;
                *room = list ? Room_List : Room_One;
                return kind;
            }
            /* (a text's own functions ask for nothing else, though the one that does may be the library's, not to be seen here) */
            in = Dw_Parent(df, scopes[i]);
            if (in >= 0 && Str8HasPrefix(Die_Name(df, in), Str8Lit("basic_string<char,")))
                return chars(c, s);
            /* (a std::function has what it calls apart, if that is big) */
            in = Str8HasPrefix(Die_Name(df, scopes[i]), Str8Lit("_M_create")) ? Dw_Parent(df, scopes[i]) : -1;
            if (in >= 0 && Str8HasPrefix(Die_Name(df, in), Str8Lit("_Base_manager<")))
                return Kind_OfDie(c, s, Dw_FileNumber(s, df), Dw_TypeFor(df, in, Str8Lit("_Functor")));
            library = of_library(df, scopes[i]);
        }
        if (!library)
            return NO_KIND;
    }
    return NO_KIND;
}

Language const Language_Cpp = {
    .name = "C++",
    .units = { 0x04, 0x19, 0x1a, 0x21, 0x2a, 0x2b, 0x3a }, /* (any, of 2003, 2011, 2014, 2017, 2020, 2023) */
    .others = b_true,
    .bases = b_true,
    .short_name = Cpp_ShortName,
    .in_short = Cpp_Short,
    .is_whole = Cpp_IsWhole,
    .path = Cpp_Path,
    .room_for = Cpp_RoomFor,
    .member_type = Libcxx_MemberType,
    .one_of = Cpp_OneOf,
    .variants_of = Cpp_VariantsOf,
    .variants = "std::variant",
    .is_node = Cpp_IsNode,
    .node_name = Cpp_NodeName,
    .is_node_base = Cpp_IsNodeBase,
    .is_own = Cpp_IsOwn,
    .pointers = Cpp_Pointers,
    .queue_met = Cpp_QueueMet,
    .made_at = Cpp_MadeAt,
    .say_themselves = Cpp_SayThemselves,
};
HEAP_LANGUAGE_EXPORT(Language_Cpp);
