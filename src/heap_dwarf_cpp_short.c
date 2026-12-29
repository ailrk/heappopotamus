/*
 * How the values and types of C++'s library read: a text as its letters, a container as how many of what, a variant and an
 * optional as what is in them, a pointer that owns something as a pointer; a type's name without what goes without saying.
 */

#include "heap_lang_cpp.h"

/* ---- one of several ---- */

/* the type of a member; -1: there is none */
internal i64 member_type(DwFile *df, i64 i, char const *name) {
    i64 member = i >= 0 ? Dw_Member(df, i, name) : -1;
    return member >= 0 && df->dies[member].type ? Dw_At(df, df->dies[member].type) : -1;
}

/* what one of a variant's is wrapped in, taken off */
internal i64 unwrapped(DwFile *df, i64 type) {
    i64 core = type >= 0 ? Dw_Strip(df, type) : -1;
    if (core < 0)
        return type;
    String8 name = df->dies[core].name;
    i64 in = Str8HasPrefix(name, Str8Lit("_Uninitialized<")) ? Dw_TypeFor(df, core, Str8Lit("_Type"))
             : Str8HasPrefix(name, Str8Lit("__alt<"))        ? member_type(df, core, "__value")
                                                             : -1;
    i64 room = in >= 0 ? Dw_Strip(df, in) : -1;
    room = room >= 0 ? Cpp_RoomFor(df, room) : -1;
    return room >= 0 ? room : in >= 0 ? in : type;
}

u32 Cpp_VariantsOf(DwFile *df, i64 i, i64 *types, u32 most) {
    enum {
        MOST = 256
    };
    /* (one in another: the first, and a union of the rest. GCC's names, and clang's library's) */
    static struct {
        char const *name, *first, *rest;
    } const known[] = { { "_Variadic_union<", "_M_first", "_M_rest" }, { "__union<", "__head", "__tail" } };
    for (u32 k = 0; k < ArrayCount(known); k++) {
        u32 count = 0;
        for (i64 in = i; in >= 0 && df->dies[in].tag == T_union && count < MOST; count++) {
            i64 first =
                Str8HasPrefix(df->dies[in].name, Str8C(known[k].name)) ? member_type(df, in, known[k].first) : -1;
            if (first < 0)
                break;
            if (count < most)
                types[count] = unwrapped(df, first);
            i64 rest = member_type(df, in, known[k].rest);
            in = rest >= 0 ? Dw_Strip(df, rest) : -1;
        }
        if (count)
            return count;
    }
    return 0;
}

b32 Cpp_OneOf(DwFile *df, i64 i, OneOf *out) {
    Die const *d = &df->dies[i];
    if (!Cpp_Is(d) || (d->tag != T_struct && d->tag != T_class))
        return b_false;
    b32 maybe = Str8HasPrefix(d->name, Str8Lit("_Optional_payload_base<"));
    b32 gcc = Str8HasPrefix(d->name, Str8Lit("_Variant_storage<")), clang = Str8HasPrefix(d->name, Str8Lit("__base<"));
    if (Str8HasPrefix(d->name, Str8Lit("__optional_destruct_base<"))) {
        /* (clang's optional: a union without a name, of what is in it and a letter for none) */
        u64 off = 0;
        i64 flag = Dw_Member(df, i, "__engaged_"), its = Libcxx_OptionalOf(df, i, &off);
        if (flag < 0 || its < 0 || df->dies[flag].value < 0)
            return b_false;
        *out = (OneOf){ .off = off, .at = (u64)df->dies[flag].value, .first = 1, .count = 1, .at_size = 1 };
        out->type[0] = its;
        return b_true;
    }
    if (!maybe && !gcc && !clang)
        return b_false;
    i64 them = Dw_Member(df, i, maybe ? "_M_payload" : gcc ? "_M_u" : "__data");
    i64 which = Dw_Member(df, i, maybe ? "_M_engaged" : gcc ? "_M_index" : "__index");
    if (them < 0 || which < 0 || df->dies[them].value < 0 || df->dies[which].value < 0 || !df->dies[them].type ||
        !df->dies[which].type)
        return b_false;
    i64 in = Dw_Strip(df, Dw_At(df, df->dies[them].type));
    *out = (OneOf){ .off = (u64)df->dies[them].value,
                    .at = (u64)df->dies[which].value,
                    .at_size = (u32)Dw_Size(df, Dw_At(df, df->dies[which].type)) };
    if (maybe) {
        out->type[0] = unwrapped(df, member_type(df, in, "_M_value"));
        out->first = 1;
        out->count = 1;
    } else {
        out->count = Cpp_VariantsOf(df, in, out->type, ArrayCount(out->type));
    }
    for (u32 k = 0; k < Min(out->count, (u32)ArrayCount(out->type)); k++)
        if (out->type[k] < 0)
            return b_false;
    return out->count && out->count <= ArrayCount(out->type) && out->at_size && out->at_size <= 8;
}

/* ---- names ---- */

/* where a template's argument that begins at `at` ends: at its `,` or `>` */
internal usize argument_end(String8 s, usize at) {
    u32 deep = 0;
    for (; at < s.size; at++) {
        u8 c = s.str[at];
        if (!deep && (c == ',' || c == '>'))
            break;
        deep += c == '<' || c == '(';
        deep -= c == '>' || c == ')';
    }
    return at;
}

internal b32 has_at(String8 s, usize at, String8 what) {
    return at + what.size <= s.size && Str8Match(Str8(s.str + at, what.size), what);
}

String8 Cpp_ShortName(Arena *arena, String8 name) {
    static char const *const unsaid[] = { ", std::allocator<", ", std::default_delete<", ", std::char_traits<",
                                          ", std::less<",      ", std::hash<",           ", std::equal_to<" };
    static char const *const abi[] = { "std::__cxx11::" };
    static char const *const texts[] = { "std::basic_string<char>", "basic_string<char>" };
    u8 *out = PushArrayNoZero(arena, u8, name.size + 1);
    usize n = 0;
    /* (clang's library is in a namespace of its own in std) */
    String8 const own = Str8Lit("std::__1::");
    if (Str8FindSubstr(name, own) != STR8_NOT_FOUND) {
        u8 *bare = PushArrayNoZero(arena, u8, name.size + 1);
        for (usize at = 0; at < name.size;) {
            b32 here = has_at(name, at, own);
            usize len = here ? 5 : 1;
            MemCopy(bare + n, name.str + at, len);
            n += len;
            at += here ? own.size : 1;
        }
        name = Str8(bare, n);
        n = 0;
    }
    for (usize at = 0; at < name.size;) {
        b32 left = b_false;
        for (u32 k = 0; k < ArrayCount(unsaid) && !left; k++)
            if (has_at(name, at, Str8C(unsaid[k]))) {
                at = argument_end(name, at + 2);
                left = b_true;
            }
        for (u32 k = 0; k < ArrayCount(abi) && !left; k++)
            if (has_at(name, at, Str8C(abi[k]))) {
                at += Str8C(abi[k]).size;
                MemCopy(out + n, "std::", 5);
                n += 5;
                left = b_true;
            }
        if (left)
            continue;
        String8 const places = Str8Lit("__hash_node_base<");
        if (has_at(name, at, places)) { /* (clang's: where a hash table's places lead; of what, its nodes say) */
            MemCopy(out + n, places.str, places.size - 1);
            n += places.size - 1;
            at = argument_end(name, at + places.size);
            while (at < name.size && name.str[at] == ',')
                at = argument_end(name, at + 1);
            at++;
            continue;
        }
        if (name.str[at] == ' ' && at + 1 < name.size && name.str[at + 1] == '>') {
            at++; /* (`<long, std::allocator<long> >` is `<long>`) */
            continue;
        }
        out[n++] = name.str[at++];
    }
    String8 rest = Str8(out, n), is = Str8(0, 0);
    /* (only now, as what goes without saying is gone from them, too) */
    u8 *said = PushArrayNoZero(arena, u8, n * 2 + 1);
    usize to = 0;
    for (usize at = 0; at < rest.size;) {
        b32 text = b_false;
        for (u32 k = 0; k < ArrayCount(texts) && !text; k++)
            if (has_at(rest, at, Str8C(texts[k]))) {
                at += Str8C(texts[k]).size;
                MemCopy(said + to, "std::string", 11);
                to += 11;
                text = b_true;
            }
        if (!text)
            said[to++] = rest.str[at++];
    }
    is = Str8(said, to);
    return is;
}

String8 Cpp_Entry(Arena *arena, DwFile *df, i64 pair) {
    i64 is = Dw_Strip(df, pair);
    if (is < 0 || !Str8HasPrefix(df->dies[is].name, Str8Lit("pair<")))
        return Str8(0, 0);
    i64 key = Dw_TypeFor(df, is, Str8Lit("_T1")), value = Dw_TypeFor(df, is, Str8Lit("_T2"));
    if (key < 0 || value < 0 || df->dies[key].tag != T_const)
        return Str8(0, 0); /* (a set of pairs: a map's key can't be changed) */
    return Str8F(arena, "%.*s -> %.*s", Str8Expand(Cpp_ShortName(arena, Dw_Name(arena, df, key))),
                 Str8Expand(Cpp_ShortName(arena, Dw_Name(arena, df, value))));
}

/* ---- a value in one line ---- */

internal b32 is_word(DwFile *df, i64 t) {
    i64 core = Dw_Strip(df, t);
    return core >= 0 && (df->dies[core].tag == T_pointer || df->dies[core].tag == T_base) && Dw_Size(df, core) == 8;
}

/* a member by its name, in a struct or in whatever that is made of: its type, and where it is from there; -1: none.
 * word: only a pointer or a number of 8 bytes */
internal i64 found_in(DwFile *df, i64 t, char const *name, b32 word, u32 depth, u64 *off) {
    i64 core = t >= 0 ? Dw_Strip(df, t) : -1;
    if (core < 0 || depth > 8 || (df->dies[core].tag != T_struct && df->dies[core].tag != T_class))
        return -1;
    for (u32 k = (u32)core + 1; k < df->count && df->dies[k].depth > df->dies[core].depth; k++) {
        Die const *m = &df->dies[k];
        if (m->depth != df->dies[core].depth + 1 || (m->tag != T_member && m->tag != T_inheritance) || !m->type ||
            m->value < 0)
            continue;
        i64 type = Dw_At(df, m->type);
        u64 in = 0;
        b32 it = Str8Match(m->name, Str8C(name)) && (!word || is_word(df, type));
        i64 is = it ? type : found_in(df, type, name, word, depth + 1, &in);
        if (is >= 0) {
            *off = (u64)m->value + in;
            return is;
        }
    }
    return -1;
}

internal b32 line_of(DwFile *df, i64 i, Line *out) {
    static struct {
        char const *name;
        LineKind kind;
        b32 keys;
        char const *first, *count, *in, *param; /* (in: the member whose type has the parameter that says of what) */
    } const known[] = {
        { "basic_string<char,", Line_Text, b_false, "_M_p", "_M_string_length", 0, 0 },
        { "vector<", Line_Row, b_false, "_M_start", "_M_finish", 0, "_Tp" },
        { "deque<", Line_Queue, b_false, "_M_map", "_M_map_size", 0, "_Tp" },
        { "list<", Line_List, b_false, "_M_next", "_M_size", 0, "_Tp" },
        { "map<", Line_Tree, b_true, "_M_left", "_M_node_count", "_M_t", "_Val" },
        { "multimap<", Line_Tree, b_true, "_M_left", "_M_node_count", "_M_t", "_Val" },
        { "set<", Line_Tree, b_true, "_M_left", "_M_node_count", "_M_t", "_Val" },
        { "multiset<", Line_Tree, b_true, "_M_left", "_M_node_count", "_M_t", "_Val" },
        { "unordered_map<", Line_Hash, b_true, "_M_nxt", "_M_element_count", "_M_h", "_Value" },
        { "unordered_multimap<", Line_Hash, b_true, "_M_nxt", "_M_element_count", "_M_h", "_Value" },
        { "unordered_set<", Line_Hash, b_true, "_M_nxt", "_M_element_count", "_M_h", "_Value" },
        { "unordered_multiset<", Line_Hash, b_true, "_M_nxt", "_M_element_count", "_M_h", "_Value" },
        { "unique_ptr<", Line_Pointer, b_false, "_M_head_impl", 0, 0, 0 },
        { "shared_ptr<", Line_Pointer, b_false, "_M_ptr", 0, 0, 0 },
        { "weak_ptr<", Line_Pointer, b_false, "_M_ptr", 0, 0, 0 },
    };
    Die const *d = &df->dies[i];
    if (!Cpp_Is(d) || (d->tag != T_struct && d->tag != T_class))
        return b_false;
    if (Libcxx_Line(df, i, out))
        return b_true;
    for (u32 k = 0; k < ArrayCount(known); k++) {
        if (!Str8HasPrefix(d->name, Str8C(known[k].name)))
            continue;
        *out = (Line){ .kind = known[k].kind, .keys = known[k].keys, .of = -1 };
        /* (another's, of the same name, has no such members: they are called as no program may call its own) */
        i64 first = found_in(df, i, known[k].first, b_true, 0, &out->at);
        if (first < 0 || (known[k].count && found_in(df, i, known[k].count, b_true, 0, &out->count_at) < 0))
            return b_false;
        if (known[k].kind == Line_Pointer) {
            first = Dw_Strip(df, first);
            out->of = df->dies[first].type ? Dw_Strip(df, Dw_At(df, df->dies[first].type)) : -1;
            return b_true;
        }
        if (!known[k].param)
            return b_true;
        u64 at;
        i64 in = known[k].in ? found_in(df, i, known[k].in, b_false, 0, &at) : i;
        in = in >= 0 ? Dw_Strip(df, in) : -1;
        out->of = in >= 0 ? Dw_TypeFor(df, in, Str8C(known[k].param)) : -1;
        out->each = out->of >= 0 ? Dw_Size(df, out->of) : 0;
        return out->each > 0;
    }
    return b_false;
}

/* a number, a letter or a pointer of 16 bytes in it: then it lies at a multiple of that */
internal b32 is_wide(DwFile *df, i64 t, u32 depth) {
    i64 core = Dw_Strip(df, t);
    if (core < 0 || depth > 6)
        return b_false;
    Die const *d = &df->dies[core];
    if (d->tag == T_base)
        return Dw_Size(df, core) == 16;
    if (d->tag == T_array)
        return d->type && is_wide(df, Dw_At(df, d->type), depth + 1);
    if (d->tag != T_struct && d->tag != T_class && d->tag != T_union)
        return b_false;
    for (u32 k = (u32)core + 1; k < df->count && df->dies[k].depth > d->depth; k++)
        if ((df->dies[k].tag == T_member || df->dies[k].tag == T_inheritance) && df->dies[k].depth == d->depth + 1 &&
            df->dies[k].type && is_wide(df, Dw_At(df, df->dies[k].type), depth + 1))
            return b_true;
    return b_false;
}

/* what a node of a tree has before what is in it */
typedef struct {
    u64 above, left, right;
} TreeNode;
internal b32 tree_node(ShortIn const *in, b32 clang, u64 at, TreeNode *out) {
    enum {
        BEGIN = 32 /* its colour, and those three */
    };
    u8 const *b = Short_Read(in, at, BEGIN, BEGIN);
    if (b && clang) /* (those three, and its colour) */
        *out = (TreeNode){ .left = GetLE(b, 8), .right = GetLE(b + 8, 8), .above = GetLE(b + 16, 8) };
    else if (b)
        *out = (TreeNode){ GetLE(b + 8, 8), GetLE(b + 16, 8), GetLE(b + 24, 8) };
    return b != 0;
}

/* the node behind one, in their order; 0: it can't be had */
internal u64 tree_next(ShortIn const *in, b32 clang, u64 at) {
    enum {
        LEVELS = 64
    };
    TreeNode n;
    if (!tree_node(in, clang, at, &n))
        return 0;
    if (n.right) {
        at = n.right;
        for (u32 i = 0; i < LEVELS && tree_node(in, clang, at, &n); i++) {
            if (!n.left)
                return at;
            at = n.left;
        }
        return 0;
    }
    for (u32 i = 0; i < LEVELS; i++) {
        u64 above = n.above;
        if (!tree_node(in, clang, above, &n))
            return 0;
        if (n.right != at)
            return above;
        at = above;
    }
    return 0;
}

/* one of a container's: a map's as `key: value`, as Rust's are written */
internal String8 item_said(ShortIn const *in, Line const *line, u8 const *b, u32 deep) {
    DwFile *df = in->df;
    i64 pair = line->keys ? Dw_Strip(df, line->of) : -1;
    if (pair >= 0 && Cpp_Entry(in->arena, df, pair).size) {
        i64 key = Dw_Member(df, pair, "first"), value = Dw_Member(df, pair, "second");
        if (key >= 0 && value >= 0 && df->dies[key].value >= 0 && df->dies[value].value >= 0) {
            i64 key_is = Dw_At(df, df->dies[key].type), value_is = Dw_At(df, df->dies[value].type);
            return Str8F(in->arena, "%.*s: %.*s",
                         Str8Expand(Short_Item(in, key_is, b + df->dies[key].value, Dw_Size(df, key_is), deep)),
                         Str8Expand(Short_Item(in, value_is, b + df->dies[value].value, Dw_Size(df, value_is), deep)));
        }
    }
    return Short_Item(in, line->of, b, line->each, deep);
}

/* what is in a container; false: it can't be */
internal b32 many_said(ShortIn const *in, Line const *line, u8 const *b, u32 deep, Short *out) {
    u64 first = GetLE(b + line->at, 8), count = GetLE(b + line->count_at, 8), each = line->each;
    out->ptr = first ? (i64)line->at : -1;
    if (!each && count)
        return b_false;
    if (line->kind == Line_Row) {
        if (count < first || (count - first) % each)
            return b_false;
        count = (count - first) / each;
        out->says = Short_List(in, line->of, first, count, deep);
        out->full = count > SHORT_ITEMS ? count : 0;
        return out->says.size > 0;
    }
    if (line->kind == Line_Queue && line->clang) {
        out->ptr = first ? 0 : -1;
        out->says = Libcxx_QueueSaid(in, line, b, deep);
        out->full = count > SHORT_ITEMS ? count : 0;
        return out->says.size > 0;
    }
    /* a queue: from a place in a block to one in another. Each is where it is, its block's begin and end, and which block that is */
    u64 w[8] = { 0 }, room = 0;
    if (line->kind == Line_Queue) {
        for (u32 i = 0; i < ArrayCount(w); i++)
            w[i] = GetLE(b + line->at + 16 + i * 8, 8);
        if (w[7] < w[3] || w[2] < w[0] || w[0] < w[1] || w[4] < w[5])
            return b_false;
        u64 blocks = (w[7] - w[3]) / 8;
        room = (w[2] - w[1]) / each;
        count = blocks ? (blocks - 1) * room + (w[2] - w[0]) / each + (w[4] - w[5]) / each : (w[4] - w[0]) / each;
    }
    out->ptr = count ? out->ptr : -1; /* (an empty one's leads to itself) */
    String8 says = line->keys ? Str8Lit("{") : Str8Lit("[");
    b32 wide = is_wide(in->df, line->of, 0);
    u64 before = line->kind == Line_Tree ? 32 : line->kind == Line_List || wide ? 16 : line->kind == Line_Hash ? 8 : 0;
    before = line->clang ? line->before : before;
    u64 at = line->kind == Line_Queue ? w[0] : first, block = w[3], end = w[2];
    u32 said = 0;
    for (; said < Min(count, (u64)SHORT_ITEMS) && each <= SHORT_READ - 32; said++) {
        u8 const *node = at ? Short_Read(in, at, before + each, before + each) : 0;
        if (!node)
            break;
        says = Str8F(in->arena, "%.*s%s%.*s", Str8Expand(says), said ? ", " : "",
                     Str8Expand(item_said(in, line, node + before, deep)));
        if (line->kind == Line_Tree) {
            at = said + 1 < Min(count, (u64)SHORT_ITEMS) ? tree_next(in, line->clang, at) : 0;
        } else if (line->kind != Line_Queue) {
            at = GetLE(node + line->next, 8);
        } else if ((at += each) >= end) {
            u8 const *next = Short_Read(in, block += 8, 8, 8);
            at = next ? GetLE(next, 8) : 0;
            end = at + room * each;
        }
    }
    out->says = Str8F(in->arena, "%.*s%s%s", Str8Expand(says), said < count ? said ? ", ..." : "..." : "",
                      line->keys ? "}" : "]");
    out->full = said < count ? count : 0;
    return b_true;
}

internal b32 text_said(ShortIn const *in, Line const *line, u8 const *b, u64 size, u32 deep, Short *out) {
    enum {
        ITSELF = 15 /* so many letters have room in the struct, behind their number */
    };
    u64 at = GetLE(b + line->at, 8), count = GetLE(b + line->count_at, 8), own = line->count_at + 8;
    b32 far = !line->clang || Libcxx_Text(line, b, &at, &count);
    u64 want = Min(count, (u64)(deep ? SHORT_TEXT_IN : SHORT_TEXT));
    u8 const *text = !far ? b + at : count ? Short_Read(in, at, count, want) : b;
    if (!text && !line->clang && count <= ITSELF && own + ITSELF < size && !b[own + count])
        text = b + own; /* (one in a variable) */
    if (!text)
        return b_false;
    b32 itself = !far || (!line->clang && count <= ITSELF && own + ITSELF < size && !b[own + count] &&
                          Str8Match(Str8((u8 *)text, count), Str8((u8 *)b + own, count)));
    while (want < count && want && (text[want - 1] & 0xc0) == 0x80)
        want--;
    if (want < count && want && text[want - 1] >= 0xc0)
        want--; /* (its last letter may be cut through) */
    out->ptr = count && !itself ? (i64)line->at : -1;
    out->full = want < count ? count : 0;
    out->says = Str8F(in->arena, "\"%.*s\"%s", Str8Expand(want ? Dw_TextShown(in->arena, text, want) : Str8(0, 0)),
                      want < count && deep ? "..." : "");
    return b_true;
}

/* a path without the names that C++'s library has for its own members: `nick._M_payload` is `nick`; `value` if nothing else is
 * left */
String8 Cpp_Path(String8 path) {
    for (;;) {
        usize dot = Str8FindByteRev(path, '.');
        String8 last = dot == STR8_NOT_FOUND ? path : Str8Skip(path, dot + 1);
        if (!path.size)
            return Str8Lit("value");
        if (!Str8HasPrefix(last, Str8Lit("_M_")) && !Str8HasPrefix(last, Str8Lit("__")) &&
            !Str8Match(last, Str8Lit("(anonymous)")))
            return path;
        path = dot == STR8_NOT_FOUND ? Str8(0, 0) : Str8Prefix(path, dot);
    }
}

b32 Cpp_IsWhole(DwFile *df, i64 core) {
    Line line;
    return line_of(df, core, &line);
}

/* What says which of several there is, in an optional or a variant: a struct in it, and in that, each time the only one that has
 * any size. -1: there is none, and it is another's of that name */
internal i64 one_of_in(DwFile *df, i64 core, u64 *at) {
    enum {
        LEVELS = 12
    };
    *at = 0;
    for (u32 i = 0; i < LEVELS && core >= 0; i++) {
        i64 only = -1;
        u32 count = 0;
        for (u32 k = (u32)core + 1; k < df->count && df->dies[k].depth > df->dies[core].depth; k++) {
            Die const *m = &df->dies[k];
            if ((m->tag != T_inheritance && m->tag != T_member) || m->depth != df->dies[core].depth + 1 || !m->type ||
                m->value < 0 || Dw_Size(df, Dw_At(df, m->type)) <= 1)
                continue;
            only = k;
            count++;
        }
        if (count != 1)
            return -1;
        *at += (u64)df->dies[only].value;
        core = Dw_Strip(df, Dw_At(df, df->dies[only].type));
        OneOf of;
        if (core >= 0 && Cpp_OneOf(df, core, &of))
            return core;
    }
    return -1;
}

b32 Cpp_Short(ShortIn const *in, i64 core, u8 const *b, u64 size, u32 deep, Short *out) {
    DwFile *df = in->df;
    Die const *d = &df->dies[core];
    if (!Cpp_Is(d))
        return b_false;
    /* what is in it is all that it is: one of several, the room for one, a container's node */
    OneOf of;
    i64 its = Cpp_RoomFor(df, core);
    u64 at = 0;
    if (Cpp_OneOf(df, core, &of)) {
        u64 which = of.at + of.at_size <= size ? GetLE(b + of.at, of.at_size) : ~0ull;
        if (which < of.first || which - of.first >= of.count) {
            out->says = Str8Lit("none");
            return b_true;
        }
        its = of.type[which - of.first];
        at = of.off;
    } else if (its < 0 && Str8HasPrefix(d->name, Str8Lit("_")) && Cpp_IsNode(d->name)) {
        its = found_in(df, core, "_M_storage", b_false, 0, &at);
        its = its >= 0 ? its : Libcxx_InNode(df, core, &at);
    } else if (its < 0 &&
               (Str8HasPrefix(d->name, Str8Lit("optional<")) || Str8HasPrefix(d->name, Str8Lit("variant<")))) {
        its = one_of_in(df, core, &at);
    }
    if (its >= 0) {
        Short held;
        if (at + Dw_Size(df, its) > size || !Dw_Short(in, its, b + at, size - at, deep, &held))
            return b_false;
        *out = held;
        out->ptr += held.ptr >= 0 ? (i64)at : 0;
        return b_true;
    }
    Line line;
    if (!line_of(df, core, &line) || line.at + 8 > size || line.count_at + 8 > size ||
        (line.kind == Line_Queue && line.at + (line.clang ? LIBCXX_QUEUE_BYTES : QUEUE_BYTES) > size))
        return b_false;
    if (line.kind == Line_Text)
        return text_said(in, &line, b, size, deep, out);
    if (line.kind == Line_Pointer) {
        u64 to = GetLE(b + line.at, 8);
        out->ptr = to ? (i64)line.at : -1;
        out->one = b_true;
        out->says = !to ? Str8Lit("null") : line.of >= 0 ? Short_Leads(in, line.of, to, deep) : Str8Lit("...");
        return b_true;
    }
    return many_said(in, &line, b, deep, out);
}
