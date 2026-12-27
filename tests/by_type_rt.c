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
    if (step == 97) {
        out->never = Str8Lit("a Fake of this age is not read by type");
        return b_false;
    }
    if (step == 99)
        return b_false; /* it can't say now */
    if (step >= 2000) {
        a_server(arena, step - 2000, out);
        return b_true;
    }
    if (step >= 1000) {
        many_types(arena, 5000, step, out);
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
        { Str8Lit("odd\tkey\n\\"), Str8(0, 0), Str8Lit("a\tb\\"), Str8(0, 0), Whose_Library, Type_Array, 3, 300, 0, 0 },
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
    out->told = Str8Lit("The program's own are the modules of the package main.");
    out->hint = step ? Str8(0, 0) : Str8Lit("Built with -places it says where.");
    return b_true;
}

internal Runtime const Runtime_Fake = { .name = "fake", .language = "Fake", .types = fake_types };
HEAP_RUNTIME_EXPORT(Runtime_Fake);
