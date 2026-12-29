/*
 * Clang's library of C++ (libc++): what its containers are made of, told by the names of its own types and members, which no
 * program may use. In all versions tried (19, 20, 21, 23) the same things lie at the same places, and only what they are wrapped
 * in differs: a pair of a value and an allocator without a size, a struct without a name, or nothing. What isn't where it is
 * looked for is no container of this library's, and is told as any struct is.
 */

#include "heap_lang_cpp.h"

/* a member by its name, in a struct, in what it inherits from and in its members without a name: its type, and where it is from
 * there; -1: none */
internal i64 named(DwFile *df, i64 t, char const *name, u64 *off, u32 depth) {
    i64 core = t >= 0 ? Dw_Strip(df, t) : -1;
    if (core < 0 || depth > 12 ||
        (Die_Tag(df, core) != T_struct && Die_Tag(df, core) != T_class && Die_Tag(df, core) != T_union))
        return -1;
    for (i64 k = Die_Child(df, core); k >= 0; k = Die_Next(df, k)) {
        if ((Die_Tag(df, k) != T_member && Die_Tag(df, k) != T_inheritance) || Die_Type(df, k) < 0)
            continue;
        u64 at = Die_Value(df, k) > 0 ? (u64)Die_Value(df, k) : 0, in = 0;
        i64 type = Die_Type(df, k);
        b32 it = Die_Tag(df, k) == T_member && Str8Match(Die_Name(df, k), Str8C(name));
        if (Die_Value(df, k) < 0 && Die_Tag(df, core) != T_union)
            continue; /* (one of the class' own, or some bits) */
        i64 is = it                                                         ? type
                 : Die_Tag(df, k) == T_inheritance || !Die_Name(df, k).size ? named(df, type, name, &in, depth + 1)
                                                                            : -1;
        if (is >= 0) {
            *off = at + in;
            return is;
        }
    }
    return -1;
}

/* the same, by one of two names, if it lies at that place */
internal i64 named_at(DwFile *df, i64 t, char const *name, char const *or, u64 place) {
    u64 off = 0;
    i64 is = named(df, t, name, &off, 0);
    if (is < 0 && or)
        is = named(df, t, or, &off, 0);
    return is >= 0 && off == place ? is : -1;
}

internal b32 is_called(DwFile const *df, i64 i, char const *name) {
    return i >= 0 && Str8HasPrefix(Die_Name(df, i), Str8C(name));
}

/* what a container's allocator is for, which stands by itself or as the second of a pair */
internal i64 allocated(DwFile *df, i64 t, char const *pair) {
    u64 off;
    i64 is = named(df, t, "__node_alloc_", &off, 0);
    if (is < 0) {
        is = named(df, t, pair, &off, 0);
        is = is >= 0 ? Dw_Strip(df, is) : -1;
        is = is_called(df, is, "__compressed_pair<") ? Dw_TypeFor(df, is, Str8Lit("_T2")) : -1;
    }
    is = is >= 0 ? Dw_Strip(df, is) : -1;
    is = is_called(df, is, "allocator<") ? Dw_TypeFor(df, is, Str8Lit("_Tp")) : -1;
    return is >= 0 ? Dw_Strip(df, is) : -1;
}

/* a map's pair, without what older versions have around it */
internal i64 without_wrap(DwFile *df, i64 t) {
    i64 core = t >= 0 ? Dw_Strip(df, t) : -1;
    u64 off;
    if (!is_called(df, core, "__value_type<") && !is_called(df, core, "__hash_value_type<"))
        return core;
    i64 in = named(df, core, "__cc_", &off, 0);
    in = in >= 0 ? in : named(df, core, "__cc", &off, 0);
    return in >= 0 ? Dw_Strip(df, in) : core;
}

b32 Libcxx_IsNode(String8 name) {
    return Str8HasPrefix(name, Str8Lit("__tree_node<")) || Str8HasPrefix(name, Str8Lit("__list_node<")) ||
           Str8HasPrefix(name, Str8Lit("__hash_node<")) || Str8HasPrefix(name, Str8Lit("__shared_ptr_emplace<"));
}

b32 Libcxx_IsNodeBase(String8 name) {
    return Str8HasPrefix(name, Str8Lit("__tree_node_base<")) || Str8HasPrefix(name, Str8Lit("__tree_end_node<")) ||
           Str8HasPrefix(name, Str8Lit("__list_node_base<")) || Str8HasPrefix(name, Str8Lit("__hash_node_base<"));
}

i64 Libcxx_InNode(DwFile *df, i64 node, u64 *off) {
    i64 core = node >= 0 ? Dw_Strip(df, node) : -1;
    if (core < 0 || !Libcxx_IsNode(Die_Name(df, core)))
        return -1;
    if (!is_called(df, core, "__shared_ptr_emplace<"))
        return without_wrap(df, named(df, core, "__value_", off, 0));
    i64 in = named(df, core, "__storage_", off, 0);
    in = in >= 0 ? in : named(df, core, "__buffer_", off, 0);
    return in >= 0 ? Dw_TypeFor(df, core, Str8Lit("_Tp")) : -1;
}

i64 Libcxx_OptionalOf(DwFile *df, i64 i, u64 *off) {
    return named(df, i, "__val_", off, 0);
}

i64 Libcxx_RoomFor(DwFile *df, i64 i) {
    u64 off = 0;
    if (Str8HasPrefix(Die_Name(df, i), Str8Lit("__value_type<")) ||
        Str8HasPrefix(Die_Name(df, i), Str8Lit("__hash_value_type<"))) {
        i64 in = without_wrap(df, i);
        return in != i ? in : -1;
    }
    b32 nameless = Die_Tag(df, i) == T_union && !Die_Name(df, i).size;
    i64 around = nameless || Str8Match(Die_Name(df, i), Str8Lit("_Storage")) ? Dw_Parent(df, i) : -1;
    if (around < 0 || !Libcxx_IsNode(Die_Name(df, around)))
        return -1;
    return nameless ? without_wrap(df, named(df, i, "__value_", &off, 0))
                    : (is_called(df, around, "__shared_ptr_emplace<") ? Dw_TypeFor(df, around, Str8Lit("_Tp")) : -1);
}

i64 Libcxx_MemberType(DwFile *df, i64 of, i64 m) {
    if (!Die_Is(df, of, &Language_Cpp) || !Libcxx_IsNode(Die_Name(df, of)))
        return -1;
    if (is_called(df, of, "__shared_ptr_emplace<"))
        return Str8Match(Die_Name(df, m), Str8Lit("__buffer_")) ? Dw_TypeFor(df, of, Str8Lit("_Tp")) : -1;
    return Str8Match(Die_Name(df, m), Str8Lit("__value_")) ? without_wrap(df, Die_Type(df, m)) : -1;
}

b32 Libcxx_Line(DwFile *df, i64 i, Line *out) {
    static struct {
        char const *name;
        LineKind kind;
        b32 keys;
    } const known[] = {
        { "basic_string<char,", Line_Text, b_false },
        { "vector<", Line_Row, b_false },
        { "deque<", Line_Queue, b_false },
        { "list<", Line_List, b_false },
        { "map<", Line_Tree, b_true },
        { "multimap<", Line_Tree, b_true },
        { "set<", Line_Tree, b_true },
        { "multiset<", Line_Tree, b_true },
        { "unordered_map<", Line_Hash, b_true },
        { "unordered_multimap<", Line_Hash, b_true },
        { "unordered_set<", Line_Hash, b_true },
        { "unordered_multiset<", Line_Hash, b_true },
        { "unique_ptr<", Line_Pointer, b_false },
        { "shared_ptr<", Line_Pointer, b_false },
        { "weak_ptr<", Line_Pointer, b_false },
    };
    u32 k = 0;
    while (k < ArrayCount(known) && !is_called(df, i, known[k].name))
        k++;
    if (k == ArrayCount(known))
        return b_false;
    *out = (Line){ .kind = known[k].kind, .keys = known[k].keys, .of = -1, .node = -1, .clang = b_true };
    u64 off = 0;
    switch (known[k].kind) {
    case Line_Text: {
        /* its letters are elsewhere, or, if they are few, in itself: a bit says which. (Apple's has it all the other way round) */
        i64 rep = named(df, i, "__rep_", &off, 0);
        rep = rep >= 0 ? rep : named(df, i, "__r_", &off, 0);
        rep = rep >= 0 ? Dw_Strip(df, rep) : -1;
        if (is_called(df, rep, "__compressed_pair<"))
            rep = Dw_TypeFor(df, rep, Str8Lit("_T1"));
        i64 far = off == 0 ? named(df, rep, "__l", &off, 0) : -1;
        if (far < 0 || off || named(df, far, "__data_", &out->at, 0) < 0 || named_at(df, far, "__size_", 0, 8) < 0 ||
            Dw_Size(df, i) != 24 || (out->at != 16 && out->at != 0))
            return b_false;
        out->count_at = 8;
        return b_true;
    }
    case Line_Row: {
        i64 in = named(df, i, "__layout_", &off, 0);
        in = in >= 0 && !off ? in : i;
        if (named_at(df, in, "__begin_", 0, 0) < 0 || named_at(df, in, "__end_", 0, 8) < 0)
            return b_false;
        out->count_at = 8;
        out->of = Dw_TypeFor(df, i, Str8Lit("_Tp"));
        break;
    }
    case Line_Queue: {
        i64 blocks = named_at(df, i, "__map_", 0, 0);
        if (blocks < 0 || named_at(df, blocks, "__first_", "__front_cap_", 0) < 0 ||
            named_at(df, blocks, "__begin_", 0, 8) < 0 || named_at(df, blocks, "__end_", 0, 16) < 0 ||
            named_at(df, i, "__start_", 0, 32) < 0 || named_at(df, i, "__size_", 0, 40) < 0)
            return b_false;
        out->count_at = 40;
        out->of = Dw_TypeFor(df, i, Str8Lit("_Tp"));
        break;
    }
    case Line_List:
        if (named_at(df, i, "__end_", 0, 0) < 0 || named_at(df, i, "__size_", "__size_alloc_", 16) < 0)
            return b_false;
        out->at = 8;
        out->count_at = 16;
        out->next = 8;
        out->node = allocated(df, i, "__size_alloc_");
        break;
    case Line_Tree: {
        i64 tree = named_at(df, i, "__tree_", 0, 0);
        if (tree < 0 || named_at(df, tree, "__begin_node_", 0, 0) < 0 ||
            named_at(df, tree, "__end_node_", "__pair1_", 8) < 0 || named_at(df, tree, "__size_", "__pair3_", 16) < 0)
            return b_false;
        out->count_at = 16;
        out->node = allocated(df, tree, "__pair1_");
        break;
    }
    case Line_Hash: {
        i64 table = named_at(df, i, "__table_", 0, 0);
        i64 places = table >= 0 ? named_at(df, table, "__bucket_list_", 0, 0) : -1;
        if (places < 0 || Dw_Size(df, places) != 16 || named_at(df, table, "__first_node_", "__p1_", 16) < 0 ||
            named_at(df, table, "__size_", "__p2_", 24) < 0)
            return b_false;
        out->at = 16;
        out->count_at = 24;
        out->node = allocated(df, table, "__p1_");
        break;
    }
    case Line_Pointer: {
        i64 to = named_at(df, i, "__ptr_", 0, 0);
        to = to >= 0 ? Dw_Strip(df, to) : -1;
        if (is_called(df, to, "__compressed_pair<"))
            to = Dw_TypeFor(df, to, Str8Lit("_T1"));
        to = to >= 0 ? Dw_Strip(df, to) : -1;
        if (to < 0 || Die_Tag(df, to) != T_pointer)
            return b_false;
        out->of = Die_Type(df, to) >= 0 ? Dw_Strip(df, Die_Type(df, to)) : -1;
        return b_true;
    }
    }
    if (out->node >= 0)
        out->of = Libcxx_InNode(df, out->node, &out->before);
    out->each = out->of >= 0 ? Dw_Size(df, out->of) : 0;
    /* (a node that the program never made is only declared: then there is none in it) */
    return out->each > 0 || (known[k].kind != Line_Row && known[k].kind != Line_Queue);
}

b32 Libcxx_Text(Line const *line, u8 const *b, u64 *at, u64 *count) {
    b32 turned = !line->at; /* (its number and the bit are in the last byte) */
    u8 said = turned ? b[23] : b[0];
    if (turned ? said & 0x80 : said & 1) {
        *at = GetLE(b + line->at, 8);
        *count = GetLE(b + line->count_at, 8);
        return b_true;
    }
    *at = turned ? 0 : 1;
    *count = Min(turned ? said & 0x7f : said >> 1, 22);
    return b_false;
}

/* how many there are in a block of a queue's */
internal u64 block_of(u64 each) {
    return each < 256 ? 4096 / each : 16;
}

String8 Libcxx_QueueSaid(ShortIn const *in, Line const *line, u8 const *b, u32 deep) {
    u64 begin = GetLE(b + 8, 8), end = GetLE(b + 16, 8), start = GetLE(b + 32, 8), count = GetLE(b + 40, 8),
        each = line->each, room = block_of(each);
    if (end < begin || (end - begin) % 8 || start + count > (end - begin) / 8 * room)
        return Str8(0, 0);
    String8 says = Str8Lit("[");
    u32 said = 0;
    for (; said < Min(count, (u64)SHORT_ITEMS) && each <= SHORT_READ; said++) {
        u64 at = start + said;
        u8 const *block = Short_Read(in, begin + at / room * 8, 8, 8);
        u8 const *one = block ? Short_Read(in, GetLE(block, 8) + at % room * each, each, each) : 0;
        if (!one)
            break;
        says = Str8F(in->arena, "%.*s%s%.*s", Str8Expand(says), said ? ", " : "",
                     Str8Expand(Short_Item(in, line->of, one, each, deep)));
    }
    return Str8F(in->arena, "%.*s%s]", Str8Expand(says), said < count ? said ? ", ..." : "..." : "");
}

/* ---- for the census: which pointers lead where ---- */

u32 Libcxx_Pointers(Census *c, DwState *s, u32 file, i64 die, u64 off, KindPtr *out, u32 before, u32 count) {
    DwFile *df = Dw_FileAt(s, file);
    if (Str8HasPrefix(Die_Name(df, die), Str8Lit("__"))) {
        /* a node's own: to others like it; a tree's to the one above may be to where the owner is */
        b32 tree = is_called(df, die, "__tree_node<");
        if (tree || is_called(df, die, "__list_node<") || is_called(df, die, "__hash_node<"))
            for (u32 i = before; i < count; i++)
                if (out[i].to != NO_KIND && Cpp_IsNodeBase(Kind_At(c, out[i].to)))
                    out[i].to = tree && out[i].off - off == 16 ? NO_KIND : Kind_OfDie(c, s, file, die);
        return count;
    }
    Line line;
    if (count == before || !Libcxx_Line(df, die, &line) || line.kind == Line_Pointer)
        return count;
    KindPtr first = { .to = NO_KIND };
    for (u32 i = before; i < count && first.to == NO_KIND; i++)
        first = out[i];
    KindPtr is = { .off = (u32)(off + line.at), .to = first.to, .maybe = out[before].maybe, .when = out[before].when };
    u32 const node = line.node >= 0 ? Kind_OfDie(c, s, file, line.node) : NO_KIND;
    switch (line.kind) {
    case Line_Text: {
        PtrIf *made = PushStruct(Census_Arena(c), PtrIf);
        *made =
            (PtrIf){ .too = is.when, .off = (u32)(off + (line.at ? 0 : 23)), .size = 1, .bits = line.at ? 1 : 0x80 };
        is.when = made;
        for (u32 i = before; i < count; i++)
            if (out[i].off == is.off)
                is.to = out[i].to;
        /* (its members are in a union: that alone made each a maybe) */
        is.maybe = b_false;
        break;
    }
    case Line_Row:
        is.len_at = is.off + 8 + 1;
        is.by_end = b_true;
        break;
    case Line_Queue:
        is.blocks = Kind_OfDie(c, s, file, line.of) + 1;
        is.queue = LIBCXX_QUEUE_BYTES;
        is.len_at = is.off + 8 + 1;
        if (!is.blocks)
            return count;
        break;
    case Line_List:
        is.off = (u32)off;
        is.to = node;
        is.ring = b_true;
        break;
    case Line_Tree:
        is.off = (u32)off + 8;
        is.to = node;
        break;
    case Line_Hash:
        if (count < before + 2)
            return count; /* (an object with more pointers than are followed was cut off here) */
        /* its places, and how many; then its first node */
        out[before] = (KindPtr){
            .off = (u32)off, .to = first.to, .len_at = (u32)off + 8 + 1, .maybe = is.maybe, .when = is.when
        };
        is.to = node;
        out[before + 1] = is;
        return before + 2;
    case Line_Pointer:
        break;
    }
    out[before] = is;
    return before + 1;
}

void Libcxx_QueueMet(Census *c, Proc *p, u8 const *queue, u32 list, u32 kind, b32 maybe) {
    enum {
        BLOCKS = 1 << 16
    };
    u64 first = GetLE(queue, 8), begin = GetLE(queue + 8, 8), end = GetLE(queue + 16, 8), start = GetLE(queue + 32, 8),
        size = GetLE(queue + 40, 8), room = block_of(Kind_At(c, kind)->size), count = (end - begin) / 8;
    if (begin < first || end < begin || (begin - first) % 8 || (end - begin) % 8 || count > BLOCKS ||
        start > count * room || size > count * room - start)
        return;
    List_Met(c, first, list, (ListSays){ .items = count, .first = (begin - first) / 8, .maybe = maybe });
    ArenaTemp t = Census_Scratch(c);
    u8 *blocks = count ? Rt_ReadBytes(p, t.arena, begin, (u32)count * 8) : 0;
    Census_CatchUp(c);
    for (u64 i = 0; blocks && i < count; i++) {
        /* (at both ends there may be blocks that have none) */
        u64 from = Max(start, i * room), to = Min(start + size, (i + 1) * room);
        if (from < to)
            List_Met(c, GetLE(blocks + i * 8, 8), kind,
                     (ListSays){ .items = to - from, .first = from - i * room, .maybe = maybe });
    }
    ScratchRelease(t);
}
