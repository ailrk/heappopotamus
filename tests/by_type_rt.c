/*
 * A made-up runtime for tests/by_type.py: it says a heap by type without looking at any, another at each asking.
 * $FAKE_TYPES is the file with the number of the answer to give, so that a test decides when it changes.
 */
#include "heap_rt.h"

#pragma GCC diagnostic ignored "-Wmissing-field-initializers"

#include <stdio.h>
#include <stdlib.h>

internal u32 step_now(void) {
    unsigned step = 0;
    char const *path = getenv("FAKE_TYPES");
    FILE *f = path ? fopen(path, "r") : 0;
    if (f) {
        if (fscanf(f, "%u", &step) != 1)
            step = 0;
        fclose(f);
    }
    return step;
}

#define PLACED                                                                                                         \
    94 /* the step at which it is known what line made what: 150 nodes and two leaves here, 250 nodes elsewhere */
#define PLACES_FILE Str8Lit("/none/lib.hs")
internal u64 place_here(void) {
    return Rt_PlaceId(Str8Lit("Main"), Str8Lit("grow"), Str8Lit(__FILE__), 12);
}
internal u64 place_there(void) {
    return Rt_PlaceId(Str8Lit("Lib"), Str8(0, 0), PLACES_FILE, 7);
}
internal u64 node_place(u32 i, u32 step) {
    return step != PLACED || i >= 400 ? 0 : i < 150 ? place_here() : place_there();
}

/* as many as a big program has: `n` types in 200 modules, four links from each */
internal void many_types(Arena *arena, u32 n, u32 step, HeapTypes *out) {
    out->types = PushArray(arena, HeapType, n);
    out->links = PushArray(arena, HeapTypeLink, n * 4);
    out->count = n;
    out->link_count = n * 4;
    for (u32 i = 0; i < n; i++) {
        String8 module = Str8F(arena, "Lib.M%u", i % 200), name = Str8F(arena, "T%u", i);
        out->types[i] = (HeapType){ Str8F(arena, "%.*s.%.*s", Str8Expand(module), Str8Expand(name)),
                                    module,
                                    name,
                                    Str8(0, 0),
                                    i % 7 ? Whose_Library : Whose_Own,
                                    i % 5 ? Type_Value : Type_Thunk,
                                    i + step,
                                    i % 200 < 100 ? (u64)(i + step) * 24 : 8,
                                    0,
                                    0 };
        for (u32 k = 0; k < 4; k++)
            out->links[i * 4 + k] = (HeapTypeLink){ i, (i * 31 + k * 977) % n, i % 200 < 100 ? k + 1 : 0 };
    }
}

/* a server of 40 modules with a few bytes each, and the libraries' types beside them, more of them the more it is used */
internal void a_server(Arena *arena, u32 used, HeapTypes *out) {
    enum {
        OWN = 40,
        LIBRARY = 90
    };
    out->types = PushArray(arena, HeapType, OWN + LIBRARY);
    out->count = OWN + LIBRARY;
    for (u32 i = 0; i < OWN + LIBRARY; i++) {
        b32 own = i < OWN;
        String8 module = Str8F(arena, own ? "Server.Part%u" : "Lib.M%u", own ? i : i % 9);
        String8 name = Str8F(arena, "T%u", i);
        u64 count = own ? 1 : 1 + (u64)(i % 7) * 50 * (1 + 200ull * used);
        out->types[i] = (HeapType){ Str8F(arena, "%.*s.%.*s", Str8Expand(module), Str8Expand(name)),
                                    module,
                                    name,
                                    Str8(0, 0),
                                    own ? Whose_Own : Whose_Library,
                                    Type_Value,
                                    count,
                                    count * 32,
                                    0,
                                    0 };
    }
}

/* a server as it starts, so many seconds in: three modules at first, two more each second up to 24, five types in each; the
 * libraries' come with the fourth second */
internal void a_start(Arena *arena, u32 second, HeapTypes *out) {
    enum {
        EACH = 5
    };
    u32 own = Min(3 + 2 * second, 24u) * EACH, library = second < 4 ? 1 : 400;
    out->types = PushArray(arena, HeapType, own + library);
    out->count = own + library;
    for (u32 i = 0; i < own + library; i++) {
        String8 module = Str8F(arena, i < own ? "Server.Part%u" : "Lib.M%u", i < own ? i / EACH : (i - own) % 9);
        String8 name = Str8F(arena, "T%u", i < own ? i : i - own);
        out->types[i] = (HeapType){ Str8F(arena, "%.*s.%.*s", Str8Expand(module), Str8Expand(name)),
                                    module,
                                    name,
                                    Str8(0, 0),
                                    i < own ? Whose_Own : Whose_Library,
                                    Type_Value,
                                    1 + i % 9,
                                    (1 + i % 9) * (i < own ? 4800 : 480),
                                    0,
                                    0 };
    }
}

internal b32 fake_types(Proc *p, Chunk const *chunks, u32 n, Arena *arena, HeapTypes *out) {
    Unused(p), Unused(chunks), Unused(n);
    u32 step = step_now();
    if (step == 96) { /* a part at each asking, whole at the fourth */
        static u32 parts;
        parts++;
        if (parts % 4) {
            out->working = parts % 4 * 25;
            return b_false;
        }
        step = 3;
    }
    if (step == PLACED)
        step = 1;
    if (step == 97) {
        out->never = Str8Lit("a Fake of this age is not read by type");
        return b_false;
    }
    if (step == 99)
        return b_false; /* it can't say now */
    if (step >= 3000) {
        a_start(arena, step - 3000, out);
        return b_true;
    }
    if (step >= 2000) {
        a_server(arena, step - 2000, out);
        return b_true;
    }
    if (step >= 1000) {
        many_types(arena, 5000, step, out);
        return b_true;
    }
    if (step == 95) { /* nothing has outlived a collection yet, and of the library's one */
        HeapType young[] = {
            { Str8Lit("Main.Node"), Str8Lit("Main"), Str8Lit("Node"), Str8(0, 0), Whose_Own, Type_Value, 0, 0, 2003,
              64096 },
            { Str8Lit("GHC.Types.:"), Str8Lit("GHC.Types"), Str8Lit(":"), Str8(0, 0), Whose_Library, Type_Value, 0, 0,
              50000, 1200000 },
        };
        out->types = PushArray(arena, HeapType, 2);
        MemCopy(out->types, young, sizeof(young));
        out->count = 2;
        return b_true;
    }
    HeapType all[] = {
        { Str8Lit("Main.Node"), Str8Lit("Main"), Str8Lit("Node"), Str8Lit("insert, Toy.hs:41"), Whose_Own, Type_Value,
          40000, 1280000, 3000, 96000 },
        { Str8Lit("Main.Leaf"), Str8Lit("Main"), Str8Lit("Leaf"), Str8(0, 0), Whose_Own, Type_Value, 41000, 656000, 0,
          0 },
        { Str8Lit("Shop.Till.Item"), Str8Lit("Shop.Till"), Str8Lit("Item"), Str8(0, 0), Whose_Own, Type_Value, 120,
          4800, 0, 0 },
        { Str8Lit("Shop.Till.Receipt"), Str8Lit("Shop.Till"), Str8Lit("Receipt"), Str8(0, 0), Whose_Own, Type_Value, 0,
          0, 40, 1600 },
        { Str8Lit("thunk/Main/0"), Str8Lit("Main"), Str8Lit("sat_s1a2"), Str8Lit("total, Toy.hs:77"), Whose_Own,
          Type_Thunk, 12000, 288000, 0, 0 },
        { Str8Lit("thunk/Data.Map/0"), Str8Lit("Data.Map.Internal"), Str8Lit("sat_x9"), Str8(0, 0), Whose_Library,
          Type_Thunk, 500, 16000, 0, 0 },
        { Str8Lit("GHC.Types.:"), Str8Lit("GHC.Types"), Str8Lit(":"), Str8(0, 0), Whose_Library, Type_Value, 200000,
          4800000, 70000, 1680000 },
        { Str8Lit("GHC.Types.I#"), Str8Lit("GHC.Types"), Str8Lit("I#"), Str8(0, 0), Whose_Library, Type_Value, 90000,
          1440000, 0, 0 },
        { Str8Lit("Data.Map.Bin"), Str8Lit("Data.Map.Internal"), Str8Lit("Bin"), Str8(0, 0), Whose_Library, Type_Value,
          30000, 1440000, 0, 0 },
        /* with what a record must not be broken by */
        { Str8Lit("odd\tkey\n\\"), Str8(0, 0), Str8Lit("a\tb\\"), Str8(0, 0), Whose_Library, Type_Bytes, 3, 300, 0, 0 },
        { Str8Lit("STACK"), Str8(0, 0), Str8Lit("STACK"), Str8(0, 0), Whose_Runtime, Type_Other, 4, 131072, 0, 0 },
        { Str8Lit("Main.Never"), Str8Lit("Main"), Str8Lit("Never"), Str8(0, 0), Whose_Own, Type_Value, 0, 0, 0, 0 },
        /* only in some answers */
        { Str8Lit("Main.Late"), Str8Lit("Main"), Str8Lit("Late"), Str8(0, 0), Whose_Own, Type_Value, 10, 400, 0, 0 },
    };
    u32 count = ArrayCount(all) - (step == 0);
    if (step >= 1)
        all[0].young_count += 1000 * step, all[0].young_bytes += 32000 * step; /* a nursery fills: no news */
    if (step == 2)
        all[1].count += 10000, all[1].bytes += 160000; /* a leak */
    if (step >= 10)                                    /* a leak, and a type of which there are a few more each time */
        all[2].count += step - 10, all[2].bytes += (step - 10) * 40, all[7].bytes += (step - 10) * 2000000,
            all[1].count += (step - 10) * 20000, all[1].bytes += (step - 10) * 320000;
    if (step == 3)
        all[2] = all[1], all[2].key = Str8Lit("Main.Leaf"), all[2].count = 5,
        all[2].bytes = 80; /* a key twice; Item gone */
    out->types = PushArray(arena, HeapType, count);
    MemCopy(out->types, all, count * sizeof(HeapType));
    out->count = count;
    HeapTypeLink links[] = { { 1, 6, 500 }, /* a list in each leaf, and in the list numbers */
                             { 0, 0, 39999 }, { 0, 1, 41000 }, { 6, 7, 90000 }, { 6, 77, 5 }, /* no such type */
                             { 0, 11, 5 } /* one there is none of */ };
    out->link_count = ArrayCount(links);
    out->links = PushArray(arena, HeapTypeLink, out->link_count);
    MemCopy(out->links, links, sizeof(links));
    u64 more = step >= 10 ? (step - 10) * 5000000ull : 0;
    HeapRoom rooms[] = { { Str8Lit("kept for later"), Str8Lit("what the last collection gave back"), 3000000 + more },
                         { Str8Lit("not filled yet"), Str8Lit("the nursery's rest"), 1000000 } };
    out->room_count = ArrayCount(rooms);
    out->rooms = PushArray(arena, HeapRoom, out->room_count);
    MemCopy(out->rooms, rooms, sizeof(rooms));
    out->unread = 4096;
    out->values_told = Str8Lit("A Letter looks like a number here.");
    out->told = Str8Lit("The program's own are the modules of the package main.");
    out->hint = step ? Str8(0, 0) : Str8Lit("Built with -places it says where.");
    return b_true;
}

/* Its objects: of Node 40,000 in a tree, of Leaf two that say the same and are not to be told apart. All of them are
 * elsewhere at each step, as after a collection */
#define NODES 40000u
internal u64 node_addr(u32 i, u32 step) {
    return 0x100000000ull * (step + 1) + (u64)(i + 1) * 32;
}
internal u64 node_mark(u32 i) {
    return 0x5000 + i;
}

internal void a_node(Arena *arena, u32 i, u32 step, HeapObject *out) {
    MemZero(out, sizeof(*out));
    out->addr = node_addr(i, step);
    out->mark = node_mark(i);
    out->when = step;
    out->size = 32;
    out->key = Str8Lit("Main.Node");
    out->says = Str8F(arena, "Node %u", i);
    out->place = node_place(i, step);
    out->field_count = 4;
    out->fields = PushArray(arena, ObjectField, 4);
    b32 inner = i < NODES / 2;
    out->fields[0] = (ObjectField){ .name = Str8Lit("left"),
                                    .off = 8,
                                    .len = 8,
                                    .says = inner ? Str8F(arena, "Node %u", i * 2 + 1) : Str8Lit("Leaf"),
                                    .to = inner ? node_addr(i * 2 + 1, step) : 0,
                                    .to_mark = inner ? node_mark(i * 2 + 1) : 0,
                                    .to_place = inner ? node_place(i * 2 + 1, step) : 0,
                                    .to_key = inner ? Str8Lit("Main.Node") : Str8(0, 0) };
    out->fields[1] = (ObjectField){ .name = Str8Lit("number"),
                                    .off = 16,
                                    .len = 8,
                                    .says = i == 7 ? Str8Lit("7 of them") : Str8F(arena, "%u", i),
                                    .full = i == 7 ? 7 : 0 };
    out->fields[2] = (ObjectField){
        .name = Str8Lit("title"),
        .off = 24,
        .len = 4,
        .says = i == 3   ? Str8Lit("\"a title that is much longer than its column is wide, \xc3\xa9\"")
                : i == 4 ? Str8Lit("\"first line\nand then a second one of which not all is said here...\"")
                : i == 5 ? Str8Lit("\"one that is said whole, and longer than there is room for in the panel's "
                                   "table of fields\"")
                : i == 6 ? Str8Lit("[0, 1, 2, 3, 4...")
                         : Str8F(arena, "\"no. %u\"", i),
        .full = i == 4 ? 30000 : 0
    };
    out->fields[3] = (ObjectField){ .off = 28,
                                    .len = 4,
                                    .kind = i % 2 ? Type_Thunk : Type_Value,
                                    .made = i % 2 ? Str8Lit("total, Toy.hs:77") : Str8(0, 0),
                                    .says = i % 2 ? Str8(0, 0) : Str8Lit("0.5"),
                                    .to = i % 2 ? 0x7000 : 0,
                                    .to_key = i % 2 ? Str8Lit("thunk/Main/0") : Str8(0, 0) };
}

/* some memory of the program's, whose bytes a test knows: where its own file begins */
internal u64 data_at(Proc *p, Arena *arena) {
    Mappings maps = Proc_Maps(p, arena);
    return maps.count ? maps.maps[0].lo : 0;
}

/* what is its bytes: the first has them in it, after 16 of its own, the others elsewhere */
internal void a_buffer(Arena *arena, u32 i, u32 step, u64 at, HeapObject *out) {
    *out =
        (HeapObject){ .addr = at + i * 64, .size = 64, .when = step, .mark = 0x88 + i, .key = Str8Lit("odd\tkey\n\\") };
    out->data = i ? at : out->addr + 16;
    out->data_len = i ? 600 * i : 48;
    out->bytes = i == 2 ? 200 : 0; /* (one has a block of its own besides, that isn't read) */
    /* (and objects of one class that have different fields) */
    out->field_count = 2;
    out->fields = PushArray(arena, ObjectField, 2);
    out->fields[0] = (ObjectField){ .name = Str8Lit("all"), .says = Str8F(arena, "%u", i) };
    out->fields[1] = (ObjectField){ .name = Str8F(arena, "only%u", i), .says = Str8F(arena, "%u", 100 + i) };
    out->says = i ? Str8(0, 0) : Str8F(arena, "\"a text\"");
}

/* a boxed number: a header, the number, and room that is free */
internal void a_box(Arena *arena, u32 i, u32 step, u64 at, HeapObject *out) {
    *out =
        (HeapObject){ .addr = at + i * 32, .size = 24, .when = step, .mark = 0x99 + i, .key = Str8Lit("GHC.Types.I#") };
    out->says = Str8F(arena, "I# %u", i);
    out->fields = PushArray(arena, ObjectField, 4);
    out->fields[0] = (ObjectField){ .off = 8, .len = 8, .says = Str8F(arena, "%u", i) };
    /* a record unpacked into it, and one into that */
    out->fields[1] = (ObjectField){ .name = Str8Lit("at.x"), .says = Str8Lit("1") };
    out->fields[2] = (ObjectField){ .name = Str8Lit("at.to.a"), .says = Str8Lit("2") };
    out->fields[3] = (ObjectField){ .name = Str8Lit("at.to.b"), .says = Str8Lit("3") };
    out->field_count = 4;
}

/* the first two say the same, the others nothing. Each step they are where another was before */
internal void a_leaf(Arena *arena, u32 i, u32 step, u64 at, HeapObject *out) {
    *out = (HeapObject){ .addr = 0x9000 + (i + step) % 4 * 16,
                         .size = 16,
                         .when = step,
                         .mark = i < 2 ? 0x77 : 0,
                         .key = Str8Lit("Main.Leaf"),
                         .place = i < 2 && step == PLACED ? place_here() : 0,
                         .says = i < 2 ? Str8Lit("two\nlines\tand a tab") : Str8(0, 0) };
    out->fields = PushArray(arena, ObjectField, 3);
    out->fields[0] =
        (ObjectField){ .name = Str8Lit("which\n"), .off = 8, .len = 8, .says = Str8F(arena, "leaf\n%u", i) };
    out->fields[1] = (ObjectField){ .name = Str8Lit("(free)"), .off = 0, .len = 8, .says = Str8Lit("kept") };
    out->fields[2] = (ObjectField){ .off = 8, .len = 0, .says = Str8Lit("last") };
    out->field_count = 3;
    if (i == 3) { /* one with a content, which lies elsewhere */
        out->data = at;
        out->data_len = 600;
    }
}

internal u32 fake_values(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, u64 skip, u32 max,
                         HeapObject *out) {
    Unused(p), Unused(chunks), Unused(n);
    u32 step = step_now(), count = 0;
    if (step == 98)
        return 0; /* it is being collected */
    if (Str8Match(key, Str8Lit("Main.Node")))
        for (u64 i = skip; i < NODES && count < max; i++)
            a_node(arena, (u32)i, step, &out[count++]);
    /* (two that say the same, with one mark; and two that say nothing) */
    if (Str8Match(key, Str8Lit("Main.Leaf")))
        for (u64 i = skip; i < 4 && count < max; i++)
            a_leaf(arena, (u32)i, step, data_at(p, arena), &out[count++]);
    if (Str8Match(key, Str8Lit("odd\tkey\n\\")))
        for (u64 i = skip; i < 3 && count < max; i++)
            a_buffer(arena, (u32)i, step, data_at(p, arena), &out[count++]);
    if (Str8Match(key, Str8Lit("GHC.Types.I#")))
        for (u64 i = skip; i < 2 && count < max; i++)
            a_box(arena, (u32)i, step, data_at(p, arena), &out[count++]);
    return count;
}

/* the same, gone through whole for those of one place */
internal u32 fake_values_made(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, u64 place, u64 skip,
                              u32 max, HeapObject *out) {
    u32 count = 0;
    HeapObject one;
    for (u64 i = 0; count < max && fake_values(p, chunks, n, arena, key, i, 1, &one); i++)
        if (one.place == place) {
            if (skip)
                skip--;
            else
                out[count++] = one;
        }
    return count;
}

internal b32 fake_value_at(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, u64 addr, u64 mark, u64 when,
                           HeapObject *out) {
    Unused(p), Unused(chunks), Unused(n);
    if (Str8Match(key, Str8Lit("Main.Node")) && mark >= node_mark(0) && mark < node_mark(NODES)) {
        a_node(arena, (u32)(mark - node_mark(0)), step_now(), out);
        return b_true;
    }
    if (Str8Match(key, Str8Lit("GHC.Types.:")) && addr == 4ull << 60) {
        *out = (HeapObject){ .addr = addr, .size = 24, .when = when, .mark = mark, .key = Str8Lit("GHC.Types.:") };
        return b_true;
    }
    u64 at = data_at(p, arena);
    if (Str8Match(key, Str8Lit("odd\tkey\n\\")) && mark >= 0x88 && mark < 0x8b) {
        a_buffer(arena, (u32)mark - 0x88, step_now(), at, out);
        return b_true;
    }
    if (Str8Match(key, Str8Lit("GHC.Types.I#")) && mark >= 0x99 && mark < 0x9b) {
        a_box(arena, (u32)mark - 0x99, step_now(), at, out);
        return b_true;
    }
    if (Str8Match(key, Str8Lit("Main.Leaf")) && when == step_now())
        for (u32 i = 0; i < 4; i++) {
            a_leaf(arena, i, (u32)when, at, out);
            if (out->addr == addr && out->mark == mark)
                return b_true;
        }
    return b_false;
}

internal u32 fake_held_by(Proc *p, Chunk const *chunks, u32 n, Arena *arena, u64 addr, u32 max, HeapObject *out,
                          ObjectField *field_of) {
    Unused(p), Unused(chunks), Unused(n), Unused(max);
    u32 step = step_now(), i = (u32)((addr & 0xffffffff) / 32) - 1;
    if (addr < 0x100000000ull)
        return 0;
    if (addr >> 60 == 4) { /* a library's cell, which the tree's root holds */
        a_node(arena, 0, step, &out[0]);
        field_of[0] = out[0].fields[1];
        return 1;
    }
    if (i == 5) { /* held by such a cell alone */
        out[0] = (HeapObject){ .addr = 4ull << 60,
                               .size = 24,
                               .when = step,
                               .mark = 0x99,
                               .key = Str8Lit("GHC.Types.:"),
                               .says = Str8Lit("[1]") };
        field_of[0] = (ObjectField){ .off = 8, .len = 8 };
        return 1;
    }
    if (!i) { /* the tree's root */
        out[0] = (HeapObject){ .says = Str8Lit("a thread's stack") };
        return 1;
    }
    a_node(arena, (i - 1) / 2, step, &out[0]);
    field_of[0] = out[0].fields[0];
    return 1;
}

/* the fourth node's title: 30,000 letters in lines, of which as many are given as are asked for */
internal String8 fake_whole(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, u64 addr, u64 mark,
                            u64 when, u32 field, u64 most, u64 *all) {
    Unused(p), Unused(chunks), Unused(n), Unused(addr), Unused(when);
    if (!Str8Match(key, Str8Lit("Main.Node")) || mark != node_mark(4) || field != 2)
        return Str8(0, 0);
    *all = 30000;
    u8 *out = PushArray(arena, u8, most);
    String8 first = Str8Lit("first line\n\nthird  \xc3\xa9 ");
    MemSet(out, 'x', most);
    MemCopy(out, first.str, first.size);
    return Str8(out, most);
}

/* where nodes are made: a line of this file, as its compiler was told it, and one that isn't here; and where leaves may be */
internal u32 fake_places(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, u32 max, HeapPlace *out,
                         String8 *told) {
    Unused(p), Unused(chunks), Unused(n), Unused(arena), Unused(max);
    if (!key.size && step_now() == PLACED) {
        HeapPlace all[] = {
            { .key = Str8Lit("Main.Node"), .count = 39600, .bytes = 39600 * 32 },
            { .key = Str8Lit("Main.Node"), .line = 7, .count = 250, .bytes = 8000, .id = place_there() },
            { .key = Str8Lit("Main.Node"), .line = 12, .count = 150, .bytes = 4800, .id = place_here() },
            { .key = Str8Lit("Main.Leaf"), .line = 12, .count = 2, .bytes = 32, .id = place_here() },
            { .key = Str8Lit("Main.Leaf"), .count = 40998, .bytes = 40998 * 16 },
        };
        for (u32 i = 0; i < ArrayCount(all); i++) {
            all[i].module = Str8C(all[i].line == 7 ? "Lib" : "Main");
            all[i].in = Str8C(all[i].line == 12 ? "grow" : "");
            all[i].file = all[i].line == 12 ? Str8Lit(__FILE__) : all[i].line == 7 ? PLACES_FILE : Str8(0, 0);
            out[i] = all[i];
        }
        return ArrayCount(all);
    }
    b32 node = Str8Match(key, Str8Lit("Main.Node")), leaf = Str8Match(key, Str8Lit("Main.Leaf"));
    if (Str8Match(key, Str8Lit("Main.Late")))
        *told = Str8Lit("Built with -places it says where.");
    if (!node && !leaf)
        return 0;
    out[0] = (HeapPlace){ .key = key, .module = Str8Lit("Main"), .in = Str8Lit("insert"), .file = Str8Lit(__FILE__) };
    out[0].line = __LINE__; /* here a node is made */
    out[1] = (HeapPlace){ .key = key, .module = Str8Lit("Lib"), .file = Str8Lit("/none/lib.hs"), .line = 7 };
    out[1].whose = Whose_Library;
    if (node)
        out[0].count = 39000, out[0].bytes = 39000 * 32, out[1].count = 1000, out[1].bytes = 32000;
    return 2;
}

#ifdef WITH_WALK /* (tests/type_look.py) */
enum {
    PAGE = 4096,
    EACH = 64 /* bytes of an object, and as many free behind it */
};

/* two pages of the program's own that no file has: there its heap is said to be */
internal u64 fake_heap(Mappings maps) {
    for (u32 i = 0; i < maps.count; i++) {
        Mapping const *m = &maps.maps[i];
        if (m->readable && m->writable && !m->path.size && m->hi - m->lo >= 2 * PAGE)
            return m->lo;
    }
    return 0;
}

internal Chunk *fake_walk(Proc *p, Mappings maps, u32 allocator, Arena *arena, u32 *count) {
    u64 at = fake_heap(maps);
    *count = at ? 2 * PAGE / (2 * EACH) : 0;
    u32 says[2] = { 0 }; /* a program made for it says how many there are (tests/type_pause.c) */
    u64 from = at + EACH;
    u8 *to = (u8 *)says;
    u32 len = sizeof(says), got = 0;
    if (at)
        Proc_ReadMany(p, &from, &to, &len, &got, 1);
    if (got == len && says[0] == 0x454b4146)
        *count = Min(*count, says[1]);
    Chunk *out = PushArray(arena, Chunk, *count + 1);
    for (u32 i = 0; i < *count; i++)
        out[i] = (Chunk){ at + (u64)i * 2 * EACH, EACH, BORN_BEFORE, 0, (u16)allocator, 0, 0 };
    return out;
}
#endif
#ifdef WITH_PAGES
internal Chunk *fake_walk_pages(Proc *p, Mappings maps, u32 allocator, Arena *arena, u32 *count) {
    Unused(p);
    u64 at = fake_heap(maps);
    *count = at ? 2 : 0;
    Chunk *out = PushArray(arena, Chunk, 3);
    for (u32 i = 0; i < *count; i++)
        out[i] = (Chunk){ at + (u64)i * PAGE, PAGE, BORN_BEFORE, 0, (u16)allocator, 0, 0 };
    return out;
}
#endif

internal Runtime const Runtime_Fake = { .name = "fake",
                                        .language = "Fake",
                                        .types = fake_types,
                                        .values = fake_values,
                                        .value_at = fake_value_at,
                                        .held_by = fake_held_by,
                                        .value_whole = fake_whole,
#ifndef WITHOUT_PLACES /* (then by call site is C's own map, with what nothing points to) */
                                        .places = fake_places,
                                        .values_made = fake_values_made,
#endif
#ifdef WITH_WALK
                                        .walk = fake_walk,
#endif
#ifdef WITH_PAGES
                                        .walk_pages = fake_walk_pages,
#endif
                                        .moves = b_true };
HEAP_RUNTIME_EXPORT(Runtime_Fake);
