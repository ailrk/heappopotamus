/*
 * The map by type: of a program whose runtime can say what its heap is made of (Runtime.types). Who allocated says
 * nothing there, as it is always the runtime; which types hold the memory is what one asks.
 *
 *   the program                        dir    its first line: what its memory is made of
 *     own/MODULE                       dir    the program's own modules, a box each
 *       type/KEY                       file   a type
 *     thunks                           dir    what was put off and not computed yet, by where it was made
 *       thunks/libraries               dir    those of the libraries
 *     libraries > libraries/MODULE     dir    the libraries' types
 *     runtime                          dir    the runtime's own: its types, its rooms, and what is C's
 *
 * There is no node for an object: there are millions, and a collector that copies moves them all. A type is known by
 * its key, so its box stays where it is; one that is gone keeps its box, which then says so. How big a box is goes by
 * its bytes, in steps with room between them, so that it does not change with every look.
 *
 * What is not the program's own is closed until the reader goes into it: the box is there, at the size it has with all
 * that is in it, and what is in it is said once the view is close, or something in it is selected.
 */

#define _GNU_SOURCE
#include "heap.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "heap_map.h"

#define SHUT_PX 375 /* a closed box is gone into when it is so big on the screen (lopan's OPEN is 150) */
#define GREW_LEAST                                                                                                     \
    KB(64)          /* less gained in a minute is no growth: a program at work has a little more of this and that */
#define ASK_REST 10 /* the runtime is asked again after so many times what the last answer cost */

/* A type once seen: kept as long as the map is. They stand in the order they came: the biggest first in the first answer,
 * new ones after */
typedef struct {
    u64 hash;
    HeapType is;
    i32 step;     /* how big its box is (size_step) */
    b32 answered; /* it was in the last answer */
} TypeRow;

/* what the program has in memory, as the kernel counts it (what `top` calls RES) */
typedef struct {
    u64 all;
    u64 files;    /* of the program's file and its libraries */
    u64 mallocs;  /* of the mappings malloc's chunks are in */
    u64 watching; /* heappopotamus's own, for the events */
} Resident;

typedef struct TypesKept {
    Arena *said_in[2]; /* the last answer, and the one before */
    u32 cur;
    HeapTypes said;
    u32 *row_of;  /* each of said.types: its row */
    b32 answered; /* there was an answer */
    b32 since;    /* and one before it: what is new since then is told as new */
    u32 allocator;
    u64 asked_ms, cost_ms, serial;
    Resident resident;
    u64 c_bytes;
    u32 c_chunks;

    TypeRow *rows;
    u32 count, cap;
    u32 *table, table_cap; /* row + 1 by hash */
    struct {
        u64 hash;
        i32 step;
    } rooms[32]; /* a room's box stays put as a type's does */
    u32 rooms_kept;
    f64 own_scale; /* how much bigger the program's own boxes are drawn */
} TypesKept;

/* ---- asking ---- */

/* the kernel's count of each mapping (smaps), put to whose it is */
internal Resident resident_read(i32 pid, Look const *look) {
    Resident r = { 0 };
    char path[64], *line = 0;
    snprintf(path, sizeof(path), "/proc/%d/smaps", pid);
    FILE *f = fopen(path, "re");
    if (!f)
        return r;
    size_t cap = 0;
    u64 *whose = 0;
    while (getline(&line, &cap, f) > 0) {
        unsigned long long lo, hi, kb;
        int at = 0;
        if (sscanf(line, "%llx-%llx %*s %*s %*s %*s %n", &lo, &hi, &at) >= 2 && at) {
            String8 name = Str8Trim(Str8C(line + at));
            u32 c = SortedFrom(look->chunks, look->count, addr, lo);
            b32 holds = c < look->count && look->chunks[c].addr < hi;
            if (Str8FindSubstr(name, Str8Lit("heappopotamus")) != STR8_NOT_FOUND)
                whose = &r.watching;
            else if (Str8HasPrefix(name, Str8Lit("/")))
                whose = &r.files;
            else if (Str8Match(name, Str8Lit("[heap]")) || (holds && !look->chunks[c].allocator))
                whose = &r.mallocs;
            else
                whose = 0;
        } else if (sscanf(line, "Rss: %llu kB", &kb) == 1) {
            r.all += kb * 1024;
            if (whose)
                *whose += kb * 1024;
        }
    }
    free(line);
    fclose(f);
    return r;
}

internal u32 *row_slot(TypesKept *k, u64 hash) {
    u32 mask = k->table_cap - 1, at = (u32)hash & mask;
    while (k->table[at] && k->rows[k->table[at] - 1].hash != hash)
        at = (at + 1) & mask;
    return &k->table[at];
}

internal b32 row_known(TypesKept *k, u64 hash) {
    return k->table_cap && *row_slot(k, hash);
}

internal TypeRow *row_of(Map *map, TypesKept *k, u64 hash) {
    if ((k->count + 1) * 2 > k->table_cap) {
        u32 cap = k->table_cap ? k->table_cap * 2 : 1024;
        TypeRow *rows = PushArray(map->keep, TypeRow, cap / 2);
        if (k->count)
            MemCopy(rows, k->rows, (usize)k->count * sizeof(TypeRow));
        k->rows = rows;
        k->cap = cap / 2;
        k->table = PushArray(map->keep, u32, cap);
        k->table_cap = cap;
        for (u32 i = 0; i < k->count; i++)
            *row_slot(k, rows[i].hash) = i + 1;
    }
    u32 *slot = row_slot(k, hash);
    if (!*slot) {
        TypeRow *row = &k->rows[k->count];
        *row = (TypeRow){ .hash = hash, .step = -1 };
        *slot = ++k->count;
    }
    return &k->rows[*slot - 1];
}

internal void keep_text(Arena *keep, String8 *was, String8 is) {
    if (!Str8Match(*was, is))
        *was = Str8Copy(keep, is);
}

internal u64 type_bytes(HeapType const *t) {
    return t->bytes + t->young_bytes;
}

internal int type_biggest(void const *a, void const *b, void *ctx) {
    HeapType const *types = (HeapType const *)ctx;
    HeapType const *x = &types[*(u32 const *)a], *y = &types[*(u32 const *)b];
    /* (by what outlived a collection: the young ones are another crowd at each look) */
    if (x->bytes != y->bytes)
        return x->bytes > y->bytes ? -1 : 1;
    if (x->young_bytes != y->young_bytes)
        return x->young_bytes > y->young_bytes ? -1 : 1;
    return Str8Cmp(x->key, y->key);
}

/* the answer, into the rows: a type's text is copied when it first comes, or is another */
internal void rows_take(Map *map, TypesKept *k, Arena *arena) {
    HeapTypes const *said = &k->said;
    for (u32 i = 0; i < k->count; i++) {
        HeapType *t = &k->rows[i].is;
        t->count = t->bytes = t->young_count = t->young_bytes = 0;
        k->rows[i].answered = b_false;
    }
    u32 *by_size = PushArrayNoZero(arena, u32, said->count + 1);
    for (u32 i = 0; i < said->count; i++)
        by_size[i] = i;
    Sort(by_size, said->count, sizeof(u32), type_biggest, said->types);
    k->row_of = PushArray(arena, u32, said->count + 1);
    for (u32 i = 0; i < said->count; i++) {
        HeapType const *t = &said->types[by_size[i]];
        u64 hash = Str8Hash(t->key);
        /* (one of which there is none, and never was here, gets no box) */
        b32 none = !t->count && !t->young_count;
        if (none && !row_known(k, hash)) {
            k->row_of[by_size[i]] = ~0u;
            continue;
        }
        TypeRow *row = row_of(map, k, hash);
        k->row_of[by_size[i]] = (u32)(row - k->rows);
        keep_text(map->keep, &row->is.key, t->key);
        keep_text(map->keep, &row->is.module, t->module);
        keep_text(map->keep, &row->is.name, t->name);
        keep_text(map->keep, &row->is.made, t->made);
        row->is.whose = t->whose;
        row->is.kind = t->kind;
        row->is.count += t->count; /* (added: two of one key are one type) */
        row->is.bytes += t->bytes;
        row->is.young_count += t->young_count;
        row->is.young_bytes += t->young_bytes;
        row->answered = row->answered || !none;
    }
}

/* both ends of a link are types that are there */
internal b32 link_holds(TypesKept const *k, HeapTypeLink const *l) {
    return l->count && l->from < k->said.count && l->to < k->said.count && k->row_of[l->from] != ~0u &&
           k->row_of[l->to] != ~0u;
}

/* What the runtime says now, if it is time to ask it: at a new look, and not so often that the asking is what the
 * program's processor is busy with. An answer it can't give now leaves the one before */
internal void types_ask(Map *map, TypesKept *k, Look const *look, Memory *memory) {
    if (!memory->live || k->serial == look->serial + 1 || !look->alive)
        return;
    if (k->answered && Map_Clock() - k->asked_ms < k->cost_ms * ASK_REST)
        return;
    u32 id = 0;
    Runtime const *rt = Look_TypesOf(look, &id);
    if (!rt)
        return;
    Arena *arena = k->said_in[k->cur ^ 1];
    ArenaClear(arena);
    ArenaTemp t = ScratchGet(&arena, 1);
    Chunk *mine = PushArrayNoZero(t.arena, Chunk, look->count + 1);
    u32 n = 0, c_chunks = 0;
    u64 c_bytes = 0;
    for (u32 i = 0; i < look->count; i++) {
        Chunk const *c = &look->chunks[i];
        if (c->allocator == id)
            mine[n++] = *c;
        else if (!c->allocator)
            c_chunks++, c_bytes += c->size;
    }
    HeapTypes said = { 0 };
    u64 t0 = Map_Clock();
    b32 answered = rt->types(memory->live, mine, n, arena, &said);
    k->serial = look->serial + 1;
    k->asked_ms = Map_Clock();
    k->cost_ms = k->asked_ms - t0;
    if (answered) {
        k->since = k->answered;
        k->answered = b_true;
        k->cur ^= 1;
        k->said = said;
        k->allocator = id;
        k->c_bytes = c_bytes;
        k->c_chunks = c_chunks;
        k->resident = resident_read(look->pid, look);
        rows_take(map, k, arena);
    }
    ScratchRelease(t);
}

/* ---- the tree ---- */

typedef struct {
    String8 id, name, what, label;
    u32 parent, order;
    i32 row; /* its type; -1: none */
    b32 leaf;
    b32 shut;  /* closed until the reader goes into it */
    b32 own;   /* drawn at the size of the program's own */
    u64 bytes; /* that outlived a collection, or are no type's */
    b32 young; /* there are some made since */
    f64 w, h;
    u32 first_kid, next; /* + 1 */
    u32 node;            /* its TNode */
} Item;

typedef struct {
    Arena *arena;
    Item *items;
    u32 count, cap;
    u32 orders; /* containers' places among their parents': as they came */
} Tree;

internal u32 tree_add(Tree *t, Item item) {
    if (t->count == t->cap) {
        u32 cap = Max(t->cap * 2, 256u);
        Item *more = PushArrayNoZero(t->arena, Item, cap);
        if (t->count)
            MemCopy(more, t->items, (usize)t->count * sizeof(Item));
        t->items = more;
        t->cap = cap;
    }
    t->items[t->count] = item;
    return t->count++;
}

/* `40,000` */
internal String8 number_text(Arena *arena, u64 n) {
    String8 digits = Str8F(arena, "%llu", (unsigned long long)n);
    u8 *out = PushArrayNoZero(arena, u8, digits.size * 2);
    usize len = 0;
    for (usize i = 0; i < digits.size; i++) {
        if (i && (digits.size - i) % 3 == 0)
            out[len++] = ',';
        out[len++] = digits.str[i];
    }
    return Str8(out, len);
}

/* `1.2 MB`: a type's bytes, to be compared with others' */
internal String8 size_text(Arena *arena, u64 n) {
    if (n < 1024)
        return Str8F(arena, "%llu B", (unsigned long long)n);
    f64 v = (f64)n / 1024;
    char const *unit = "KB";
    if (v >= 1024)
        v /= 1024, unit = "MB";
    if (v >= 1024)
        v /= 1024, unit = "GB";
    return Str8F(arena, v < 10 ? "%.1f %s" : "%.0f %s", v, unit);
}

/* A box's size goes in steps, a doubling of its bytes each. One that is there takes another step only once it is well
 * past its own, so bytes that go up and down around a step don't move the map */
internal i32 size_step(i32 was, u64 bytes) {
    f64 is = Clamp(0.0, log2(Max((f64)bytes, 1.0) / 256), 28.0);
    return was >= 0 && is > was - 0.5 && is < was + 1.5 ? was : (i32)is;
}

internal void item_size(Item *item, i32 step) {
    item->w = ceil(28 * pow(2, step / 4.0));
    item->h = ceil(item->w * 0.4);
}

/* the box of a module in one of the outer boxes, made when its first type comes */
internal u32 module_box(Tree *t, u32 parent, String8 under, String8 module, b32 own) {
    String8 name = module.size ? module : Str8Lit("(no module)");
    String8 id = Str8F(t->arena, "%.*s/%.*s", Str8Expand(under), Str8Expand(name));
    for (u32 i = t->items[parent].first_kid; i; i = t->items[i - 1].next)
        if (!t->items[i - 1].leaf && Str8Match(t->items[i - 1].id, id))
            return i - 1;
    u32 at = tree_add(t, (Item){ .id = id, .name = name, .what = Str8Lit("module"), .parent = parent, .row = -1 });
    t->items[at].own = own;
    t->items[at].order = t->orders++;
    t->items[at].next = t->items[parent].first_kid;
    t->items[parent].first_kid = at + 1;
    return at;
}

internal u32 box_add(Tree *t, u32 parent, String8 id, String8 name, String8 what, String8 label) {
    u32 at = tree_add(t, (Item){ .id = id, .name = name, .what = what, .label = label, .parent = parent, .row = -1 });
    t->items[at].order = t->orders++;
    t->items[at].next = t->items[parent].first_kid;
    t->items[parent].first_kid = at + 1;
    return at;
}

internal String8 type_name(Arena *arena, HeapType const *t) {
    /* a thunk has no name of its own: where it was made says which it is */
    String8 name = t->kind == Type_Thunk && t->made.size ? t->made : t->name.size ? t->name : t->key;
    if (t->count)
        return Str8F(arena, "%.*s  x%.*s  %.*s", Str8Expand(name), Str8Expand(number_text(arena, t->count)),
                     Str8Expand(size_text(arena, t->bytes)));
    return Str8F(arena, "%.*s  %s", Str8Expand(name), t->young_count ? "just made" : "none now");
}

/* what is said of a type beside its name. The young ones apart: what was made since the last collection is there
 * whether anybody uses it or not. (In one digit: exact, it would be another at every look) */
internal String8 type_label(Arena *arena, HeapType const *t) {
    String8 says = Str8(0, 0);
    if (t->count)
        says = Str8F(arena, "%.*s each. ", Str8Expand(size_text(arena, t->bytes / t->count)));
    if (t->young_count)
        says = Str8F(arena, "%.*s%s%.*s just made (about), %.*s: the next collection says which of them are in use. ",
                     Str8Expand(says), t->count ? "And " : "",
                     Str8Expand(number_text(arena, Map_Rounded(t->young_count, 1))),
                     Str8Expand(size_text(arena, Map_Rounded(t->young_bytes, 1))));
    if (t->made.size)
        says = Str8F(arena, "%.*sMade by %.*s.", Str8Expand(says), Str8Expand(t->made));
    return Str8Trim(says);
}

internal String8 kind_word(u8 kind) {
    switch (kind) {
    case Type_Thunk:
        return Str8Lit("not computed yet");
    case Type_Function:
        return Str8Lit("function");
    case Type_Array:
        return Str8Lit("array");
    default:
        return Str8Lit("type");
    }
}

/* What the program's memory is made of, so that it adds up to what the kernel says it has: what is missing is said, too */
internal void parts_make(Build *b, TypesKept const *k, String8 language) {
    Resident const *r = &k->resident;
    Arena *arena = b->arena;
    u64 types = 0, rooms = 0, sum = 0;
    for (u32 i = 0; i < k->count; i++)
        types += type_bytes(&k->rows[i].is);
    for (u32 i = 0; i < k->said.room_count; i++)
        rooms += k->said.rooms[i].bytes;
    MapRegion parts[] = {
        { .name = Str8Lit("by type"), .bytes = types, .id = Str8Lit(".") },
        { .name = Str8F(arena, "room %.*s keeps", Str8Expand(language)), .bytes = rooms, .id = Str8Lit("runtime") },
        { .name = Str8Lit("in use, not read"), .bytes = k->said.unread, .id = Str8Lit("runtime") },
        { .name = Str8Lit("C's"), .bytes = k->c_bytes, .id = Str8Lit("runtime") },
        { .name = Str8Lit("room malloc keeps"), .bytes = r->mallocs > k->c_bytes ? r->mallocs - k->c_bytes : 0 },
        { .name = Str8Lit("the program's file and its libraries"), .bytes = r->files },
        { .name = Str8Lit("heappopotamus's own"), .bytes = r->watching },
        { .name = Str8Lit("not known") },
    };
    for (u32 i = 0; i < ArrayCount(parts); i++)
        sum += parts[i].bytes;
    if (r->all > sum)
        parts[ArrayCount(parts) - 1].bytes = r->all - sum;
    b->resident = r->all;
    b->untouched = r->all && sum > r->all ? sum - r->all : 0;
    b->parts = PushArray(arena, MapRegion, ArrayCount(parts));
    for (u32 i = 0; i < ArrayCount(parts); i++)
        if (parts[i].bytes)
            b->parts[b->part_count++] = parts[i];
}

/* the same in a sentence */
internal String8 parts_text(Arena *arena, Build const *b) {
    String8 says = Str8(0, 0);
    for (u32 i = 0; i < b->part_count; i++)
        says = Str8F(arena, "%.*s%s%.*s %.*s", Str8Expand(says), says.size ? ", " : "",
                     Str8Expand(size_text(arena, b->parts[i].bytes)), Str8Expand(b->parts[i].name));
    if (b->untouched)
        says = Str8F(arena, "%.*s; %.*s of it was never touched", Str8Expand(says),
                     Str8Expand(size_text(arena, b->untouched)));
    return says;
}

/* the types, the rooms and what is C's, as a tree of boxes. item_of_row: each type's */
internal void tree_make(Tree *t, TypesKept *k, String8 language, u32 *item_of_row) {
    Arena *arena = t->arena;
    u32 root = tree_add(t, (Item){ .id = Str8Lit("."), .what = Str8Lit("program"), .row = -1 });
    /* the outer boxes in the order they stand: the program's own modules come before them */
    enum {
        THUNKS = 1u << 20,
        LIBRARIES,
        RUNTIME
    };
    u32 thunks = 0, thunks_lib = 0, libraries = 0, runtime = 0;

    for (u32 r = 0; r < k->count; r++) {
        TypeRow *row = &k->rows[r];
        HeapType const *is = &row->is;
        b32 own = is->whose == Whose_Own;
        u32 parent;
        if (is->whose != Whose_Runtime && is->kind == Type_Thunk) {
            if (!thunks) {
                thunks = box_add(t, root, Str8Lit("thunks"), Str8Lit("not computed yet"), Str8Lit("put off"),
                                 Str8Lit("What was put off until somebody needs it, by the place in the code that "
                                         "made it. Memory that grows here is work that piles up."));
                t->items[thunks].order = THUNKS;
                if (k->said.hint.size)
                    t->items[thunks].label =
                        Str8F(arena, "%.*s %.*s", Str8Expand(k->said.hint), Str8Expand(t->items[thunks].label));
            }
            if (!own && !thunks_lib)
                thunks_lib = box_add(t, thunks, Str8Lit("thunks/libraries"), Str8Lit("the libraries'"),
                                     Str8Lit("put off"), Str8(0, 0));
            parent = own ? thunks : module_box(t, thunks_lib, Str8Lit("thunks/libraries"), is->module, b_false);
        } else if (is->whose == Whose_Own) {
            parent = module_box(t, root, Str8Lit("own"), is->module, b_true);
            t->items[parent].label = k->said.told;
        } else if (is->whose == Whose_Library) {
            if (!libraries) {
                libraries = box_add(t, root, Str8Lit("libraries"), Str8Lit("the libraries' own"), Str8Lit("libraries"),
                                    Str8Lit("The types of the language and its libraries, by module."));
                t->items[libraries].order = LIBRARIES;
            }
            parent = module_box(t, libraries, Str8Lit("libraries"), is->module, b_false);
        } else {
            if (!runtime)
                runtime = box_add(t, root, Str8Lit("runtime"), Str8(0, 0), Str8Lit("runtime"), Str8(0, 0));
            parent = runtime;
        }
        u32 at = box_add(t, parent, Str8F(arena, "type/%.*s", Str8Expand(is->key)), type_name(arena, is),
                         kind_word(is->kind), type_label(arena, is));
        Item *item = &t->items[at];
        item->leaf = b_true;
        item->row = (i32)r;
        item->own = own;
        item->bytes = is->bytes;
        item->young = is->young_count != 0;
        if (row->answered || row->step < 0) /* (one that is gone keeps its size, too: it may come back) */
            row->step = size_step(row->step, is->bytes);
        item_size(item, row->step);
        item_of_row[r] = at;
    }

    /* (always there: what is C's is in it) */
    if (!runtime)
        runtime = box_add(t, root, Str8Lit("runtime"), Str8(0, 0), Str8Lit("runtime"), Str8(0, 0));
    t->items[runtime].order = RUNTIME;
    t->items[runtime].shut = b_true;
    if (libraries)
        t->items[libraries].shut = b_true;
    if (thunks_lib)
        t->items[thunks_lib].shut = b_true;
    t->items[runtime].name = Str8F(arena, "%.*s's own, and C's", Str8Expand(language));
    t->items[runtime].label = Str8F(
        arena, "What %.*s has for itself, the room it keeps, and what C code got from malloc.", Str8Expand(language));
    struct {
        String8 id, name, note;
        u64 bytes;
    } *rooms = PushArray(arena, __typeof__(*rooms), k->said.room_count + 2);
    u32 room_count = 0;
    for (u32 i = 0; i < k->said.room_count; i++) {
        HeapRoom const *room = &k->said.rooms[i];
        rooms[room_count].id = Str8F(arena, "room/%.*s", Str8Expand(room->name));
        rooms[room_count].name = room->name;
        rooms[room_count].note = room->note;
        rooms[room_count++].bytes = room->bytes;
    }
    if (k->said.unread) {
        rooms[room_count].id = Str8Lit("unread");
        rooms[room_count].name = Str8Lit("in use, not read");
        rooms[room_count].note =
            Str8Lit("Memory in use that could not be read as objects: of what types is not known.");
        rooms[room_count++].bytes = k->said.unread;
    }
    rooms[room_count].id = Str8Lit("c");
    rooms[room_count].name = Str8F(arena, "C's own  x%.*s", Str8Expand(number_text(arena, k->c_chunks)));
    rooms[room_count].note =
        Str8Lit("What was got from malloc: by C libraries, and by the runtime. By call site (g) it "
                "is shown chunk by chunk.");
    rooms[room_count++].bytes = k->c_bytes;
    for (u32 i = 0; i < room_count; i++) {
        u32 kept = 0;
        u64 hash = Str8Hash(rooms[i].id);
        while (kept < k->rooms_kept && k->rooms[kept].hash != hash)
            kept++;
        i32 step = size_step(kept < k->rooms_kept ? k->rooms[kept].step : -1, rooms[i].bytes);
        if (kept < ArrayCount(k->rooms)) {
            k->rooms[kept].hash = hash;
            k->rooms[kept].step = step;
            k->rooms_kept = Max(k->rooms_kept, kept + 1);
        }
        u32 at =
            box_add(t, runtime, rooms[i].id,
                    Str8F(arena, "%.*s  %.*s", Str8Expand(rooms[i].name), Str8Expand(size_text(arena, rooms[i].bytes))),
                    i + 1 == room_count ? Str8Lit("malloc's") : Str8Lit("room"), rooms[i].note);
        t->items[at].leaf = b_true;
        t->items[at].bytes = rooms[i].bytes;
        item_size(&t->items[at], step);
    }
}

/* The program's own are what the reader looks for, and are often small beside the libraries'. So they are drawn bigger,
 * all by one measure, as much as makes them most of the map. It is kept while it is about right */
internal void own_bigger(TypesKept *k, Tree *t) {
    f64 own = 0, others = 0;
    for (u32 i = 0; i < t->count; i++)
        if (t->items[i].leaf)
            *(t->items[i].own ? &own : &others) += t->items[i].w * t->items[i].h;
    if (!own)
        return;
    f64 is = Clamp(1.0, sqrt(4 * others / own), 16.0);
    if (!(k->own_scale >= is / 1.6 && k->own_scale <= is * 1.6))
        k->own_scale = is;
    for (u32 i = 0; i < t->count; i++)
        if (t->items[i].leaf && t->items[i].own) {
            t->items[i].w = ceil(t->items[i].w * k->own_scale);
            t->items[i].h = ceil(t->items[i].h * k->own_scale);
        }
}

internal int item_order(void const *a, void const *b, void *ctx) {
    Item const *items = (Item const *)ctx;
    u32 x = items[*(u32 const *)a].order, y = items[*(u32 const *)b].order;
    return x < y ? -1 : x > y;
}

/* ---- what is closed ---- */

internal u32 node_find(Build const *b, String8 id) {
    for (u32 i = 0; i < b->tree_count && id.size; i++)
        if (Str8Match(b->tree[i].id, id))
            return i;
    return ~0u;
}

/* which nodes are said (by node): all but those in a closed box. No view: all */
internal u8 *said_nodes(Arena *arena, Build const *b, Visible const *vis) {
    u8 *said = PushArray(arena, u8, b->tree_count + 1), *open = PushArray(arena, u8, b->tree_count + 1);
    /* what is selected, or read in the editor, is there to be seen */
    for (u32 way = 0; way < 2 && vis; way++)
        for (u32 i = node_find(b, way ? vis->read : vis->sel); i != ~0u; i = b->tree[i].parent)
            if (b->tree[i].parent != ~0u)
                open[b->tree[i].parent] = 1;
    f64 px = SHUT_PX * (vis && vis->open > 0 ? vis->open / 150.0 : 1.0);
    for (u32 i = 0; i < b->tree_count; i++) {
        TNode const *nd = &b->tree[i];
        TNode const *in = nd->parent != ~0u ? &b->tree[nd->parent] : 0;
        said[i] = !in || (said[nd->parent] &&
                          (!in->shut || !vis || open[nd->parent] || sqrt(in->w * in->h) * vis->scale >= px));
    }
    return said;
}

b32 Types_ViewChanges(Build const *b, Visible const *vis) {
    ArenaTemp t = ScratchGet(0, 0);
    u8 *said = said_nodes(t.arena, b, vis);
    b32 differs = b_false;
    for (u32 i = 0; i < b->tree_count && !differs; i++)
        differs = said[i] != b->tree[i].promoted;
    ScratchRelease(t);
    return differs;
}

/* the node that stands for a node now: itself, or the closed box it is in */
internal u32 stands_for(Build const *b, u32 node) {
    while (!b->tree[node].promoted)
        node = b->tree[node].parent;
    return node;
}

/* ---- the build ---- */

internal String8 hash_text(Arena *arena, String8 a, String8 b, String8 c) {
    HashCtx ctx;
    HashBegin(&ctx);
    HashUpdate(&ctx, a);
    HashUpdate(&ctx, b);
    HashUpdate(&ctx, c);
    return HashToHex(arena, HashEnd(&ctx));
}

/* a type by its bytes, for the window's stats */
internal int region_most(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    MapRegion const *x = a, *y = b;
    return x->bytes != y->bytes ? (x->bytes > y->bytes ? -1 : 1) : Str8Cmp(x->id, y->id);
}

internal int number_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = *(u64 const *)a, y = *(u64 const *)b;
    return x < y ? -1 : x > y;
}

b32 Types_Build(Map *map, Look *look, Memory *memory, Visible const *vis) {
    u64 t0 = Map_Clock();
    if (!map->types) {
        map->types = PushStruct(map->keep, TypesKept);
        map->types->said_in[0] = ArenaAlloc(GB(4));
        map->types->said_in[1] = ArenaAlloc(GB(4));
    }
    TypesKept *k = map->types;
    types_ask(map, k, look, memory);

    Build *prev = &map->builds[map->cur];
    map->cur ^= 1;
    Build *b = &map->builds[map->cur];
    Arena *arena = b->arena;
    ArenaClear(arena);
    Look_Release(b->look);
    MemZero(b, sizeof(*b));
    b->arena = arena;
    b->look = Look_Keep(look);
    b->by_type = b_true;
    b->live_bytes = look->stats.live_bytes;
    ArenaTemp aside = ScratchGet(&arena, 1);

    /* what there is, as a tree */
    Runtime const *rt = Look_TypesOf(look, 0);
    String8 language = rt && rt->language ? Str8C(rt->language) : Str8Lit("the runtime");
    Tree tree = { .arena = aside.arena };
    u32 *item_of_row = PushArray(aside.arena, u32, k->count + 1);
    if (k->answered) {
        tree_make(&tree, k, language, item_of_row);
        own_bigger(k, &tree);
        parts_make(b, k, language);
    } else {
        tree_add(&tree, (Item){ .id = Str8Lit("."), .what = Str8Lit("program"), .row = -1 });
    }
    {
        String8 how = look->held ? Str8Lit(", ended") : look->alive ? Str8(0, 0) : Str8Lit(", gone");
        tree.items[0].name = Str8F(
            arena, "%.*s (pid %d%.*s)  %.*s", Str8Expand(look->name), look->pid, Str8Expand(how),
            Str8Expand(!k->answered   ? Str8Lit("its heap can't be read by type yet")
                       : !b->resident ? Str8Lit("by type")
                                      : Str8F(arena, "%.*s in memory", Str8Expand(size_text(arena, b->resident)))));
        tree.items[0].label = parts_text(aside.arena, b);
    }

    /* its nodes: each one's children side by side, in their order */
    u32 count = tree.count;
    TNode *nodes = PushArray(arena, TNode, count + 1);
    u32 *item_of = PushArrayNoZero(aside.arena, u32, count + 1), *kids = PushArrayNoZero(aside.arena, u32, count + 1);
    u32 filled = 1;
    item_of[0] = 0;
    nodes[0].parent = ~0u;
    for (u32 i = 0; i < filled; i++) {
        Item *item = &tree.items[item_of[i]];
        TNode *nd = &nodes[i];
        item->node = i;
        nd->kind = !i ? N_Root : item->leaf ? N_Type : N_Group;
        nd->id = Str8Copy(arena, item->id);
        nd->name = Str8Copy(arena, item->name);
        nd->key = Str8Hash(nd->id);
        nd->w = item->w;
        nd->h = item->h;
        nd->shut = item->shut;
        nd->type = item->row;
        u32 n = 0;
        for (u32 c = item->first_kid; c; c = tree.items[c - 1].next)
            kids[n++] = c - 1;
        Sort(kids, n, sizeof(u32), item_order, tree.items);
        nd->first = filled;
        nd->count = n;
        for (u32 c = 0; c < n; c++) {
            nodes[filled].parent = i;
            item_of[filled++] = kids[c];
        }
    }
    /* bytes and names from the types up: a box says what is in it */
    u64 *bytes = PushArray(aside.arena, u64, count + 1);
    u64 *of_types = PushArray(aside.arena, u64, count + 1); /* the same without the rooms and what is C's */
    b32 *young = PushArray(aside.arena, b32, count + 1);
    for (u32 i = count; i-- > 0;) {
        Item *item = &tree.items[item_of[i]];
        TNode *nd = &nodes[i];
        bytes[i] += item->bytes;
        of_types[i] += item->row >= 0 ? item->bytes : 0;
        young[i] |= item->young;
        if (i)
            bytes[nd->parent] += bytes[i], of_types[nd->parent] += of_types[i], young[nd->parent] |= young[i];
        if (i && !item->leaf)
            nd->name = Str8F(arena, "%.*s  %.*s", Str8Expand(item->name),
                             Str8Expand(bytes[i]   ? size_text(aside.arena, bytes[i])
                                        : young[i] ? Str8Lit("just made")
                                                   : Str8Lit("none now")));
        nd->hash = hash_text(arena, nd->name, item->label, Str8(0, 0));
    }

    for (u32 i = count; i-- > 0;) {
        Flow_Size(nodes, i, prev, 0, 0);
        /* a box placed the first time gets room to grow in: a type that comes later moves nothing outside it */
        if (nodes[i].kind == N_Group && !Mark_Find(prev->marks, prev->mark_count, nodes[i].key)) {
            nodes[i].slot_w = ceil(nodes[i].slot_w * 1.2);
            nodes[i].slot_h = ceil(nodes[i].slot_h * 1.2);
        }
    }
    b->least_w = nodes[0].least_w;
    b->least_h = nodes[0].least_h;
    Flow_Place(nodes, 0);
    Flow_Keep(b, nodes, count);
    b->tree = nodes;
    b->tree_count = count;
    u8 *said = said_nodes(aside.arena, b, vis);
    for (u32 i = 0; i < count; i++)
        nodes[i].promoted = said[i];

    /* What kind of change each had. By the bytes that outlived a collection: the young ones come and go all the time.
     * One of which only those are others is no news; nor is what came into sight or went out of it */
    b32 compare = prev->by_type && prev->tree_count && k->since;
    b->marks = PushArray(arena, Mark, count + 1);
    b->sight = PushArrayNoZero(arena, u64, count + 1);
    for (u32 i = 0; i < count; i++) {
        Mark *was = compare ? Mark_Find(prev->marks, prev->mark_count, nodes[i].key) : 0;
        u8 kind = Kind_None;
        if (compare && !was)
            kind = Kind_New;
        else if (was && was->bytes && bytes[i] * 20 >= was->bytes * 21)
            kind = Kind_Grew;
        else if (was && was->bytes && bytes[i] * 20 <= was->bytes * 19)
            kind = Kind_Shrank;
        if (!said[i])
            kind = Kind_None;
        if (!kind)
            b->sight[b->sight_count++] = nodes[i].key;
        b->marks[b->mark_count++] = (Mark){ nodes[i].key, bytes[i], kind };
    }
    Sort(b->marks, b->mark_count, sizeof(Mark), Mark_Cmp, 0);
    Sort(b->sight, b->sight_count, sizeof(u64), number_cmp, 0);

    /* the index */
    Out o = OutMake();
    OutStr(&o, Str8Lit("lopan\t1\n"));
    GrowNow grow = Grow_Begin(map, look->serial);
    u32 said_memory = 0, said_growing = 0;
    b->regions = PushArray(arena, MapRegion, count + 1);
    for (u32 i = 0; i < count; i++) {
        TNode *nd = &nodes[i];
        Item *item = &tree.items[item_of[i]];
        /* (what isn't said goes on being watched) */
        if (i && (item->row >= 0 || !item->leaf))
            Grow_Hold(map, &grow, nd->key, of_types[i]);
        if (item->leaf && item->bytes) {
            MapRegion *rg = &b->regions[b->region_count++];
            rg->id = nodes[stands_for(b, i)].id;
            rg->name = nd->name;
            String8 name = item->row >= 0 ? k->rows[item->row].is.name : item->name;
            rg->short_name = Str8Copy(arena, name.size > 12 ? Str8Prefix(name, 12) : name);
            rg->bytes = item->bytes;
            rg->chunks = item->row >= 0 ? (u32)Min(k->rows[item->row].is.count, (u64)~0u) : 0;
        }
        if (!said[i])
            continue;
        OutStr(&o, Str8Lit("n\t"));
        OutField(&o, nd->id);
        OutStr(&o, Str8Lit("\t"));
        if (i)
            OutField(&o, nodes[nd->parent].id);
        OutF(&o, "\t%s\t%.*s\t0\t0\t", item->leaf ? "file" : "dir", Str8Expand(nd->hash));
        OutField(&o, nd->name);
        OutStr(&o, Str8Lit("\na\t"));
        OutField(&o, nd->id);
        OutF(&o, "\twhat\t%.*s\n", Str8Expand(item->what));
        if (item->label.size) {
            OutStr(&o, Str8Lit("l\t"));
            OutField(&o, nd->id);
            OutF(&o, "\t%.*s\t", Str8Expand(nd->hash));
            OutField(&o, item->label);
            OutStr(&o, Str8Lit("\n"));
        }
        f64 x = i ? (map->relative ? nd->rx : nd->x) : 0, y = i ? (map->relative ? nd->ry : nd->y) : 0;
        OutStr(&o, Str8Lit("b\t"));
        OutField(&o, nd->id);
        OutF(&o, "\t%.2f\t%.2f\t%.2f\t%.2f\t%.2f\t0\t0\n", x, y, nd->w, nd->h, item->leaf ? 0 : nd->head);
        if (!i)
            continue;
        if (bytes[i]) {
            Layer_Value(&o, nd->id, "memory", Map_Rounded(bytes[i], 1));
            said_memory++;
        }
        /* (a room is no type: that the runtime keeps more for later is no growth of the program's) */
        if (item->row >= 0 || !item->leaf) {
            u64 gained = grow.known ? Grow_Gained(map, nd->key) : 0;
            if (gained >= GREW_LEAST) {
                Layer_Value(&o, nd->id, "growing", Map_Rounded(gained, 1));
                said_growing++;
            }
        }
        if (item->row >= 0) {
            OutStr(&o, Str8Lit("a\t"));
            OutField(&o, nd->id);
            OutStr(&o, Str8Lit("\ttabs\t" TAB_TYPE "\\t1\\t\\ttint\n"));
        }
    }
    OutStr(&o, Str8Lit("a\t.\tlayer:memory\ttint\n"
                       "a\t.\tlayer-about:memory\tThe bytes of each type that outlived a collection.\n"
                       "a\t.\tlayer-low:memory\tfew bytes\n"
                       "a\t.\tlayer-high:memory\tthe most\n"
                       "a\t.\tlayer:growing\ttint\n"
                       "a\t.\tlayer-low:growing\tgrew a little\n"
                       "a\t.\tlayer-high:growing\tgrew the most\n"));
    if (grow.known)
        OutF(&o,
             "a\t.\tlayer-about:growing\tWhat gained bytes over the last %llu s and kept them through a collection.\n",
             (unsigned long long)(Min(grow.over_ms, (u64)60000) / GROW_STEP * GROW_STEP / 1000));
    else
        OutStr(&o, Str8Lit("a\t.\tlayer-about:growing\tWhat gained bytes and kept them. Not known yet: watched "
                           "for under five seconds.\n"));
    OutF(&o, "a\t.\tlayer-ran:memory\t%u\na\t.\tlayer-ran:growing\t%u\n", said_memory, said_growing);
    /* the links, between the nodes that stand for their types now; those between the same two are one */
    u32 links = 0, link_room = k->answered ? k->said.link_count : 0;
    struct {
        u64 pair, count;
    } *lines = PushArray(aside.arena, __typeof__(*lines), link_room + 1);
    for (u32 i = 0; i < link_room; i++) {
        HeapTypeLink const *l = &k->said.links[i];
        if (!link_holds(k, l))
            continue;
        u32 from = stands_for(b, tree.items[item_of_row[k->row_of[l->from]]].node);
        u32 to = stands_for(b, tree.items[item_of_row[k->row_of[l->to]]].node);
        if (from != to || nodes[from].kind == N_Type) {
            lines[links].pair = (u64)from << 32 | to;
            lines[links++].count = l->count;
        }
    }
    Sort(lines, links, sizeof(*lines), number_cmp, 0);
    for (u32 i = 0; i < links;) {
        u64 pair = lines[i].pair, sum = 0;
        for (; i < links && lines[i].pair == pair; i++)
            sum += lines[i].count;
        OutStr(&o, Str8Lit("e\tholds\t"));
        OutField(&o, nodes[pair >> 32].id);
        OutStr(&o, Str8Lit("\t"));
        OutField(&o, nodes[(u32)pair].id);
        OutF(&o, "\t%llu\tscan\n", (unsigned long long)sum);
    }
    b->index = Str8Copy(arena, OutString(&o));
    OutRelease(&o);
    Sort(b->regions, b->region_count, sizeof(MapRegion), region_most, 0);
    b->nodes = count;

    Hash h = HashBytes(b->index);
    b32 changed = !MemMatch(h.b, map->last.b, sizeof(h.b));
    map->last = h;
    map->last_ms = Map_Clock() - t0;
    ScratchRelease(aside);
    return changed;
}

internal int link_most(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    TypeEnd const *x = a, *y = b;
    return x->count != y->count ? (x->count > y->count ? -1 : 1) : Str8Cmp(x->type.key, y->type.key);
}

b32 Types_About(Map *map, Arena *arena, String8 id, TypeAbout *out) {
    Build const *b = &map->builds[map->cur];
    TypesKept const *k = map->types;
    u32 node = b->by_type ? node_find(b, id) : ~0u;
    if (node == ~0u || b->tree[node].type < 0 || !k)
        return b_false;
    u32 row = (u32)b->tree[node].type;
    out->type = k->rows[row].is;
    u32 *node_of = PushArray(arena, u32, k->count + 1);
    for (u32 i = 0; i < b->tree_count; i++)
        if (b->tree[i].type >= 0 && b->tree[i].kind == N_Type)
            node_of[b->tree[i].type] = i;
    for (u32 side = 0; side < 2; side++) {
        TypeEnd *ends = PushArray(arena, TypeEnd, k->said.link_count + 1);
        u32 count = 0;
        for (u32 i = 0; i < k->said.link_count; i++) {
            HeapTypeLink const *l = &k->said.links[i];
            if (!link_holds(k, l))
                continue;
            u32 from = k->row_of[l->from], to = k->row_of[l->to];
            if ((side ? from : to) != row)
                continue;
            u32 other = side ? to : from;
            ends[count++] = (TypeEnd){ k->rows[other].is, b->tree[stands_for(b, node_of[other])].id, l->count };
        }
        Sort(ends, count, sizeof(TypeEnd), link_most, 0);
        *(side ? &out->to : &out->from) = ends;
        *(side ? &out->to_count : &out->from_count) = count;
    }
    return b_true;
}

String8 Types_Size(Arena *arena, u64 bytes) {
    return size_text(arena, bytes);
}
String8 Types_Number(Arena *arena, u64 n) {
    return number_text(arena, n);
}

void Types_Release(Map *map) {
    if (!map->types)
        return;
    ArenaRelease(map->types->said_in[0]);
    ArenaRelease(map->types->said_in[1]);
    map->types = 0;
}
