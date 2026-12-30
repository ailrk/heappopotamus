/*
 * The map by type: of a program whose runtime can say what its heap is made of (Runtime.types). Who allocated says
 * nothing there, as it is always the runtime; which types hold the memory is what one asks.
 *
 *   the program                        dir    its first line: what its memory is made of
 *     own/MODULE                       dir    the program's own modules, a box each
 *       type/KEY                       file   a type
 *     others > own/MODULE              dir    those of them that weigh next to nothing, if there are many
 *     thunks                           dir    what was put off and not computed yet, by where it was made
 *       thunks/libraries               dir    those of the libraries
 *     libraries > libraries/MODULE     dir    the libraries' types
 *     runtime                          dir    the runtime's own: its types, its rooms, what is just made
 *     rest                             dir    what is not the runtime's: C's, the program's file, what is not known
 *
 * And by call site, where a runtime made the objects and nothing of malloc's says who asked for them (Runtime.places):
 *
 *     made/own/MODULE                  dir    the modules, as above: whose types they are, as that is known of every program
 *       line/HASH                      file   a line of the source, and what it made of that module's types
 *       made/own/MODULE/?              file   what of it no line is known of: all, without the language's debug info
 *     csites > site-NAME               file   what C code got from malloc, by call site
 *
 * There is no node for an object: there are millions, and a collector that copies moves them all. A type is known by
 * its key, so its box stays where it is. One of which nothing is left goes, after a moment, to a box of those that are
 * gone (`gone`), and after a while from the map. How big a box is goes by
 * its bytes (of the program's own: with what they hold), in steps with room between them, so that it does not change with every look.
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
#include "heap_chosen.h"
#include "heap_objects.h"
#include "heap_spread.h"

#define SHUT_PX 375 /* a closed box is gone into when it is so big on the screen (lopan's OPEN is 150) */
/* less gained in a minute is no growth: a program at work has a little more of this and that */
#define GREW_LEAST KB(64)
/* so many of the program's modules stand side by side, whatever they weigh; of more, those that ever had so much, with
 * what they hold */
#define FEW            12
#define WEIGHTY        KB(16)
#define OPENS_PX       320   /* a type's box shows its objects from this size on the screen on */
#define THOUSANDS_MOST 4000  /* so many groups of a thousand are shown of a type */
#define ASK_REST       10    /* the runtime is asked again after so many times what the last answer cost */
#define STARTING_MS    10000 /* so long a program without an answer is taken to be starting */
#define OLD_MS         5000  /* an answer older than this, is said to be old */

/* A type once seen: kept as long as the map is. They stand in the order they came: the biggest first in the first answer,
 * new ones after */
typedef struct {
    u64 hash;
    HeapType is;
    i32 step;     /* how big its box is (size_step) */
    b32 answered; /* it was in the last answer */
    u64 empty_ms; /* since when there is none of it; 0: there are some. Map_Clock */
    b32 lived;    /* there ever were some */
    /* Of the program's own: the bytes of others that are held through it. Of the others: those of its bytes that nothing
     * of the program's holds. (hold_share) */
    u64 holds, loose;
    Spread tight; /* how its chunks lie; count 0: not counted (a runtime's) */
} TypeRow;

/* what the program has in memory, as the kernel counts it (what `top` calls RES) */
typedef struct {
    u64 all;
    u64 files;    /* of the program's file and its libraries */
    u64 mallocs;  /* of the mappings malloc's chunks are in */
    u64 heap;     /* of those the runtime's heap is in */
    u64 watching; /* heappopotamus's own, for the events */
} Resident;

/* The places that make the objects of a type: a runtime may go through all of the program's code for them, and is asked at
 * each look otherwise */
typedef struct {
    Arena *in;
    u64 of, asked, took; /* the type's key, hashed; when (Map_Clock), and how long it took; 0: none yet */
    HeapPlace *places;
    u32 count, all; /* those that are here; and that there are */
    String8 told;
} PlacesKept;

/* an object that the reader is with by itself, and where it is */
typedef struct {
    u64 hash;       /* of its id; 0: none */
    u64 look;       /* the one it was asked at */
    u64 addr, when; /* where it was then */
    u32 group;      /* the thousand of its type's that it is in, from 1; 0: not known, or they are too few for that */
    b32 boxed;      /* it was found among its type's boxes: then it is that one, wherever it goes */
    u64 serial;     /* that box's */
    b32 lost;       /* it wasn't among them */
} Followed;

#define FILES_NAMED 4096
typedef struct TypesKept {
    Arena *said_in[2]; /* the last answer, and the one before */
    u32 cur;
    HeapTypes said;
    Spread *tight;    /* of each of said.types; 0: not counted */
    u32 *row_of;      /* each of said.types: its row */
    b32 answered;     /* there was an answer */
    u32 working;      /* so many of a hundred parts of the next one are done; 0: none is being made */
    String8 never;    /* the runtime said that there never will be one, and why */
    b32 since;        /* and one before it: what is new since then is told as new */
    b32 c_apart;      /* no object of the runtime's is in a chunk of malloc's: those are C's alone */
    b32 of_malloc;    /* the types are of what the program got from malloc: C's own is not beside them, it is them */
    b32 values;       /* and single ones can be shown */
    b32 values_made;  /* those of one line, too */
    String8 language; /* whose types they are, `Python`; of malloc's empty */
    u64 asked_ms, cost_ms, serial;
    u64 first_ms; /* when it was asked first */
    /* When the reading that is made now was begun, and the one that is shown: that is how old it is, however long it took */
    u64 begun_ms, said_ms;
    u64 now_ms;   /* the last look at the program as it runs: in a pause, and after its end, no time goes by */
    u64 ended_ms; /* the first look that saw it ended; 0: it runs */
    MapEnd end;   /* the reading after that */
    b32 missed;   /* asked since the last answer, and there was none */
    Resident resident;
    u64 c_bytes;
    u32 c_chunks;
    HeapRoom *in_memory; /* said.rooms, without what of them is only reserved */
    u64 reserved, young; /* that; and the bytes made since the last collection */

    TypeRow *rows;
    u32 count, cap;
    u32 *table, table_cap; /* row + 1 by hash */
    struct {
        u64 hash;
        i32 step;
    } rooms[32]; /* a room's box stays put as a type's does */
    u32 rooms_kept;
    u64 *
        weighty; /* the modules (Str8Hash) that stand by themselves: once out of the box of the others, they stay out */
    u32 weighty_count, weighty_cap;
    b32 many;  /* there are more than FEW */
    b32 fresh; /* nothing of the program's own has outlived a collection: what was just made is all there is to show */
    /* the objects the reader followed last, by id, and what each says itself */
    struct {
        u64 hash;
        u8 text[96];
        u32 len, size;
    } said_of[4];
    u32 said_of_next;
    OpenTypes open;   /* those whose objects have a box each now */
    Chosen chosen;    /* the lines of the one that is chosen */
    Followed with[2]; /* the objects (`object/`) that are chosen, and read in the editor */
    u64 builds;
    u64 split[OPEN_TYPES];        /* the types (their keys' hash) that showed thousands at the last build */
    ObjectRow page[OBJECTS_ROWS]; /* the last page of objects */
    u32 page_count;
    u64 page_of;    /* its type's id and its number, hashed */
    f64 own_scale;  /* how much bigger the program's own boxes are drawn */
    String8 *files; /* that all_made ever named, at most FILES_NAMED */
    u32 file_count;
    PlacesKept made, all_made; /* of the type somebody looks at; and of all of them, for the map by call site */
    /* by call site: the lines, and C's call sites, as rows of their own (is.key: its box's id; is.module: the box it is
     * in), so that each keeps its place and its size as a type does */
    struct TypesKept *lines;
} TypesKept;

/* ---- asking ---- */

/* the kernel's count of each mapping (smaps), put to whose it is */
internal Resident resident_read(i32 pid, Look const *look, u32 allocator, u64 heap_lo, u64 heap_hi) {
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
            /* (the file's own name: a program may lie in a folder that is called so) */
            usize slash = Str8FindByteRev(name, '/');
            String8 file = slash == STR8_NOT_FOUND ? name : Str8Skip(name, slash + 1);
            if (Str8FindSubstr(file, Str8Lit("heappopotamus")) != STR8_NOT_FOUND)
                whose = &r.watching;
            else if (Str8HasPrefix(name, Str8Lit("/")))
                whose = &r.files;
            else if (Str8Match(name, Str8Lit("[heap]")) || (holds && !look->chunks[c].allocator))
                whose = &r.mallocs;
            else if (!name.size && (holds ? look->chunks[c].allocator == allocator : lo < heap_hi && hi > heap_lo))
                whose = &r.heap;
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

/* where a type is shown: in its place; with those that are gone; or nowhere */
typedef enum {
    In_Place,
    In_Gone,
    In_None
} Shown_In;
#define EMPTY_STAYS 5000   /* ms in its place: around a collection a type is at nothing for a moment */
#define GONE_STAYS  120000 /* and so long among those that are gone */
internal Shown_In shown_in(TypesKept const *k, TypeRow const *row, u64 now) {
    if (k->fresh && row->is.whose == Whose_Own && row->is.count)
        return In_Place;
    if (!row->lived)
        return In_None; /* (what was only just made is in no box of its own: it may be gone by the next look) */
    if (!row->empty_ms || now - row->empty_ms < EMPTY_STAYS)
        return In_Place;
    return now - row->empty_ms < GONE_STAYS ? In_Gone : In_None;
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
        t->count = t->bytes = t->young_count = t->young_bytes = t->holds = t->held = t->chunks = 0;
        k->rows[i].answered = b_false;
        k->rows[i].tight = (Spread){ 0 };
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
        row->is.whose_unsaid = t->whose_unsaid;
        row->is.kind = t->kind;
        row->is.count += t->count; /* (added: two of one key are one type) */
        row->is.bytes += t->bytes;
        row->is.young_count += t->young_count;
        row->is.young_bytes += t->young_bytes;
        row->is.holds += t->holds;
        row->is.held += t->held;
        row->is.chunks += t->chunks;
        if (k->tight) { /* (of two that are one type, a line both are on counts twice) */
            Spread const *s = &k->tight[by_size[i]];
            row->tight.count += s->count;
            row->tight.lines += s->lines;
            row->tight.lines_least += s->lines_least;
        }
        row->answered = row->answered || !none;
    }
    /* What was just made is another crowd at each look, and is told in one box. But a program that hasn't collected yet has
     * nothing else, and would look empty: then its own types stand by those they have */
    k->fresh = b_true;
    for (u32 i = 0; i < k->count && k->fresh; i++)
        k->fresh = !(k->rows[i].is.whose == Whose_Own && (k->rows[i].lived || k->rows[i].is.count));
    for (u32 i = 0; i < k->count && k->fresh; i++) {
        HeapType *t = &k->rows[i].is;
        if (t->whose != Whose_Own)
            continue;
        t->count = t->young_count;
        t->bytes = t->young_bytes;
        t->young_count = t->young_bytes = 0;
    }
    for (u32 i = 0; i < k->count; i++) {
        TypeRow *row = &k->rows[i];
        row->lived = row->lived || (row->is.count && !(k->fresh && row->is.whose == Whose_Own));
        row->empty_ms = row->is.count ? 0 : row->empty_ms ? row->empty_ms : Max(Map_Clock(), 1ull);
    }
}

/* both ends of a link are types that are there */
internal b32 link_holds(TypesKept const *k, HeapTypeLink const *l) {
    return l->count && l->from < k->said.count && l->to < k->said.count && k->row_of[l->from] != ~0u &&
           k->row_of[l->to] != ~0u;
}

/* Who makes the libraries' types be there. A `Session` of 144 bytes holds strings and maps of ten times that, and they are
 * the libraries': by their own bytes alone the program's types hardly weigh, and what grows is always a string. So the
 * bytes of each type that isn't the program's go to the types that point to it, by how many pointers each has to it, and
 * on from there, until they are at one of the program's or at one nothing points to. An estimate: it knows how many
 * pointers there are from one type to another, not which object holds which. Each byte is given once, so it adds up */
internal void hold_share(TypesKept *k, Arena *arena) {
    if (k->said.holds_known) {
        for (u32 i = 0; i < k->count; i++) {
            HeapType const *is = &k->rows[i].is;
            k->rows[i].holds = is->whose == Whose_Own ? is->holds : 0;
            k->rows[i].loose = is->whose == Whose_Own ? 0 : is->bytes - Min(is->bytes, is->held);
        }
        return;
    }
    enum {
        STEPS = 64
    }; /* (a list's cells point to each other: what goes round is let go little by little) */
    ArenaTemp t = ScratchGet(&arena, 1);
    u32 n = k->count, links = 0;
    struct {
        u32 from, to;
        f64 part; /* of `to`'s holders, by pointers */
    } *l = PushArray(t.arena, __typeof__(*l), k->said.link_count + 1);
    f64 *all = PushArray(t.arena, f64, n + 1), *holds = PushArray(t.arena, f64, n + 1);
    f64 *now = PushArray(t.arena, f64, n + 1), *next = PushArray(t.arena, f64, n + 1);
    for (u32 i = 0; i < k->said.link_count; i++) {
        HeapTypeLink const *link = &k->said.links[i];
        if (!link_holds(k, link))
            continue;
        u32 from = k->row_of[link->from], to = k->row_of[link->to];
        if (from == to || k->rows[to].is.whose == Whose_Own)
            continue;
        /* (of the holders those that outlived a collection: what is just made may be gone by the next) */
        HeapType const *holder = &k->rows[from].is;
        if (!holder->count)
            continue;
        f64 part = (f64)link->count * (f64)holder->count / (f64)(holder->count + holder->young_count);
        l[links].from = from;
        l[links].to = to;
        l[links++].part = part;
        all[to] += part;
    }
    for (u32 i = 0; i < links; i++)
        l[i].part /= all[l[i].to];
    for (u32 i = 0; i < n; i++)
        now[i] = k->rows[i].is.whose == Whose_Own ? 0 : (f64)k->rows[i].is.bytes;
    for (u32 step = 0; step < STEPS; step++) {
        MemZero(next, n * sizeof(f64));
        for (u32 i = 0; i < links; i++) {
            f64 part = now[l[i].to] * l[i].part;
            *(k->rows[l[i].from].is.whose == Whose_Own ? &holds[l[i].from] : &next[l[i].from]) += part;
        }
        f64 *was = now;
        now = next;
        next = was;
    }
    /* and the other way: of each, what part came to one of the program's */
    f64 *came = now, *before = next;
    MemZero(came, n * sizeof(f64));
    for (u32 step = 0; step < STEPS; step++) {
        f64 *was = came;
        came = before;
        before = was;
        MemZero(came, n * sizeof(f64));
        for (u32 i = 0; i < links; i++)
            came[l[i].to] += l[i].part * (k->rows[l[i].from].is.whose == Whose_Own ? 1 : before[l[i].from]);
    }
    for (u32 i = 0; i < n; i++) {
        TypeRow *row = &k->rows[i];
        b32 own = row->is.whose == Whose_Own;
        row->holds = own ? (u64)holds[i] : 0;
        row->loose = own ? 0 : (u64)((f64)row->is.bytes * (1 - Min(came[i], 1.0)));
    }
    ScratchRelease(t);
}

/* What the runtime keeps is reserved, and in part in no memory yet: then the kernel doesn't count it, and neither is it
 * said. It is taken from the biggest rooms first */
internal void rooms_take(TypesKept *k, Arena *arena) {
    u32 count = k->said.room_count;
    k->in_memory = PushArray(arena, HeapRoom, count + 1);
    MemCopy(k->in_memory, k->said.rooms, count * sizeof(HeapRoom));
    k->young = 0;
    u64 used = k->said.unread;
    for (u32 i = 0; i < k->count; i++) {
        k->young += k->rows[i].is.young_bytes;
        used += type_bytes(&k->rows[i].is);
    }
    for (u32 i = 0; i < count; i++)
        used += k->said.rooms[i].bytes;
    k->reserved = 0;
    for (u64 over = k->resident.heap && used > k->resident.heap ? used - k->resident.heap : 0; over;) {
        u32 most = 0;
        for (u32 i = 1; i < count; i++)
            most = k->in_memory[i].bytes > k->in_memory[most].bytes ? i : most;
        if (!count || !k->in_memory[most].bytes)
            break;
        u64 cut = Min(over, k->in_memory[most].bytes);
        k->in_memory[most].bytes -= cut;
        k->reserved += cut;
        over -= cut;
    }
}

/* which of the program's modules stand by themselves */
internal void modules_weigh(Map *map, TypesKept *k) {
    ArenaTemp t = ScratchGet(0, 0);
    struct {
        u64 hash, weighs;
    } *mods = PushArray(t.arena, __typeof__(*mods), k->count + 1);
    u32 count = 0, last = 0;
    for (u32 i = 0; i < k->count; i++) {
        TypeRow const *row = &k->rows[i];
        if (row->is.whose != Whose_Own || row->is.kind == Type_Thunk || row->is.kind == Type_Unknown)
            continue;
        u64 hash = Str8Hash(row->is.module);
        for (last = 0; last < count && mods[last].hash != hash; last++)
            ;
        count = Max(count, last + 1);
        mods[last].hash = hash;
        mods[last].weighs += row->is.bytes + row->holds;
    }
    k->many = k->many || count > FEW;
    for (u32 i = 0; i < count; i++) {
        u32 at = 0;
        while (at < k->weighty_count && k->weighty[at] != mods[i].hash)
            at++;
        if (at < k->weighty_count || mods[i].weighs < WEIGHTY)
            continue;
        if (k->weighty_count == k->weighty_cap) {
            u32 cap = Max(k->weighty_cap * 2, 64u);
            u64 *more = PushArrayNoZero(map->keep, u64, cap);
            if (k->weighty_count)
                MemCopy(more, k->weighty, k->weighty_count * sizeof(u64));
            k->weighty = more;
            k->weighty_cap = cap;
        }
        k->weighty[k->weighty_count++] = mods[i].hash;
    }
    ScratchRelease(t);
}

/* What the program's types are now (TypeSource), if it is time to ask it: at a new look, and not so often that the asking is what the
 * program's processor is busy with. An answer it can't give now leaves the one before */
internal void types_ask(Map *map, TypesKept *k, Look const *look, Memory *memory) {
    if (!look->alive && k->end == MapEnd_Reading) /* (killed while its end was read) */
        k->end = MapEnd_Kept;
    if (!memory->live || k->serial == look->serial + 1 || !look->alive || k->never.size)
        return;
    k->now_ms = look->held ? k->now_ms : Map_Clock();
    b32 ends = look->held && !k->end;
    if (ends)
        k->end = k->answered && (!k->of_malloc || !look->still) ? MapEnd_Kept : MapEnd_Reading;
    if (k->end && k->end != MapEnd_Reading)
        return;
    /* (one that is at it is let go on: it rests after, by what all of it took) */
    if (!k->end && k->answered && !k->working && Map_Clock() - k->asked_ms < k->cost_ms * ASK_REST)
        return;
    Arena *arena = k->said_in[k->cur ^ 1];
    ArenaTemp t = ScratchGet(&arena, 1);
    TypeSource from;
    if (!Source_Of(look, memory->live, t.arena, &from)) {
        ScratchRelease(t);
        return;
    }
    if (ends && Source_Anew(&from)) /* (what was begun before the end would mix the two) */
        k->working = 0;
    ArenaClear(arena);
    k->of_malloc = !from.allocator;
    k->c_apart = from.allocator && !from.malloc_too;
    k->values = from.values;
    k->values_made = from.values_made;
    k->language = k->of_malloc ? Str8(0, 0) : Str8C(from.language);
    u32 c_chunks = 0;
    u64 c_bytes = 0;
    for (u32 i = 0; i < look->count; i++)
        if (!look->chunks[i].allocator)
            c_chunks++, c_bytes += look->chunks[i].size;
    HeapTypes said = { 0 };
    u64 t0 = Map_Clock();
    Spread *tight;
    b32 answered = Source_Types(&from, arena, &said, &tight);
    k->serial = look->serial + 1;
    k->begun_ms = k->working ? k->begun_ms : t0;
    k->asked_ms = Map_Clock();
    k->cost_ms = k->asked_ms - t0 + (k->working ? k->cost_ms : 0);
    k->working = answered ? 0 : Min(said.working, 99u);
    k->first_ms = k->first_ms ? k->first_ms : t0;
    k->said_ms = answered ? k->begun_ms : k->said_ms;
    k->missed = !answered && !k->working;
    if (k->end && !k->working)
        k->end = answered ? MapEnd_Read : MapEnd_Kept;
    if (!answered && said.never.size && !k->never.size)
        k->never = Str8Copy(map->keep, said.never);
    if (answered) {
        k->since = k->answered;
        k->answered = b_true;
        k->cur ^= 1;
        k->said = said;
        k->tight = tight;
        k->c_bytes = c_bytes - Min(c_bytes, said.malloc_bytes); /* (those that are objects are in their types' boxes) */
        k->c_chunks = c_chunks - (u32)Min((u64)c_chunks, said.malloc_count);
        /* (one whose big objects are malloc's has no stretch of memory of its own to be known by) */
        b32 apart = from.count && !k->of_malloc && !from.malloc_too;
        Chunk const *last = &from.chunks[Max(from.count, 1u) - 1];
        k->resident = resident_read(look->pid, look, from.allocator, apart ? from.chunks[0].addr : 0,
                                    apart ? last->addr + last->size : 0);
        k->resident.mallocs -= Min(k->resident.mallocs, said.malloc_bytes);
        rows_take(map, k, arena);
        hold_share(k, arena);
        modules_weigh(map, k);
        rooms_take(k, arena);
    }
    ScratchRelease(t);
}

/* The program's own name says how things stand where there is no answer, or an old one */
internal String8 types_waited(TypesKept const *k) {
    if (Map_Clock() - k->first_ms < STARTING_MS)
        return Str8Lit("its heap can't be read by type yet, it may still be starting");
    return Str8Lit("its heap can't be read by type yet: it may still be starting, or its memory changes too fast to be "
                   "read. It is tried again at each look");
}

/* how old what is shown is, "12 s ago"; empty: it isn't old */
internal String8 types_old(TypesKept *k, Look const *look, Arena *arena) {
    if (!look->held && look->alive) {
        u64 old = k->now_ms - Min(k->now_ms, k->said_ms);
        return old < OLD_MS ? Str8(0, 0) : Str8F(arena, "%llu s ago", (unsigned long long)(old / 1000));
    }
    if (k->end == MapEnd_Read)
        return Str8(0, 0);
    /* it ended between the last look at it and the first that saw it so */
    k->ended_ms = k->ended_ms ? k->ended_ms : Map_Clock();
    u64 least = k->now_ms - Min(k->now_ms, k->said_ms), most = k->ended_ms - Min(k->ended_ms, k->said_ms);
    b32 unsure = most - least > 2000;
    if (most < 2000 || (!unsure && least < 1000))
        return Str8Lit("just before it ended");
    return Str8F(arena, "%s%llu s before it ended", unsure ? "up to " : "",
                 (unsigned long long)((unsure ? most : least) / 1000));
}

/* and that behind the program's name */
internal String8 types_old_text(TypesKept const *k, String8 old, b32 alive, Arena *arena) {
    if (!old.size)
        return Str8(0, 0);
    String8 more = k->end == MapEnd_Reading        ? Str8F(arena, ". Its end is being read: %u %%", k->working)
                   : k->missed && alive && !k->end ? Str8Lit(": its memory changes too fast to be read just now")
                                                   : Str8(0, 0);
    return Str8F(arena, ", as it was %.*s%.*s", Str8Expand(old), Str8Expand(more));
}

/* ---- the tree ---- */

typedef struct {
    String8 id, name, what, label;
    u32 parent, order;
    i32 row;    /* its type; -1: none */
    u32 line;   /* by call site: its row in TypesKept.lines, + 1 */
    u32 chunks; /* a call site of C's: so many of malloc's */
    u64 pages;  /* by call site: so many pages of objects a line has, or what is of none (Types_PageOf) */
    b32 leaf;
    b32 shut;  /* closed until the reader goes into it */
    b32 own;   /* the program's own */
    b32 big;   /* and drawn bigger than the others (own_bigger) */
    u64 bytes; /* that outlived a collection, or are no type's */
    u64 holds; /* of the libraries', through it */
    u64 weighs; /* what is told of it as growing: itself with that; of the libraries', what nothing of the program's holds */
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
internal u32 module_box(Tree *t, u32 parent, String8 under, String8 module) {
    String8 name = module.size ? module : Str8Lit("(no module)");
    String8 id = Str8F(t->arena, "%.*s/%.*s", Str8Expand(under), Str8Expand(name));
    for (u32 i = t->items[parent].first_kid; i; i = t->items[i - 1].next)
        if (!t->items[i - 1].leaf && Str8Match(t->items[i - 1].id, id))
            return i - 1;
    u32 at = tree_add(t, (Item){ .id = id, .name = name, .what = Str8Lit("module"), .parent = parent, .row = -1 });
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

/* `, with all it holds 3.1 MB`: said where that is much more than itself */
internal String8 holds_text(Arena *arena, u64 bytes, u64 holds) {
    if (holds < KB(16) || holds < bytes)
        return Str8(0, 0);
    return Str8F(arena, ", holds %.*s", Str8Expand(size_text(arena, holds)));
}

internal String8 type_name(Arena *arena, TypeRow const *row) {
    /* a thunk has no name of its own: where it was made says which it is */
    HeapType const *t = &row->is;
    String8 name = t->kind == Type_Thunk && t->made.size ? t->made : t->name.size ? t->name : t->key;
    return Str8F(arena, "%.*s  x%.*s  %.*s%.*s", Str8Expand(name), Str8Expand(number_text(arena, t->count)),
                 Str8Expand(size_text(arena, t->bytes)), Str8Expand(holds_text(arena, t->bytes, row->holds)));
}

/* what is said of a type beside its name. The young ones apart: what was made since the last collection is there
 * whether anybody uses it or not. (In one digit: exact, it would be another at every look) */
/* counted: the runtime lets go at once what nobody uses (HeapTypes.counted) */
internal String8 type_label(Arena *arena, TypeRow const *row, HeapTypes const *said, b32 fresh) {
    HeapType const *t = &row->is;
    String8 says = Str8(0, 0);
    if (t->count)
        says = Str8F(arena, "%.*s each%s. ", Str8Expand(size_text(arena, t->bytes / t->count)),
                     said->counted ? ""
                     : fresh && t->whose == Whose_Own
                         ? ", all just made: there was no collection yet that says which of them are in use"
                         : ", dead ones among them until all of the heap is collected");
    if (row->holds >= KB(1))
        says = Str8F(arena, "%.*s%s%.*s of the libraries' types are held through these. ", Str8Expand(says),
                     said->holds_known ? "" : "About ", Str8Expand(size_text(arena, row->holds)));
    if (t->young_count)
        says = Str8F(arena, "%.*s%s%.*s just made (about), %.*s: the next collection says which of them are in use. ",
                     Str8Expand(says), t->count ? "And " : "",
                     Str8Expand(number_text(arena, Map_Rounded(t->young_count, 1))),
                     Str8Expand(size_text(arena, Map_Rounded(t->young_bytes, 1))));
    String8 lies = Types_Tight(arena, &row->tight, b_false);
    if (lies.size)
        says = Str8F(arena, "%.*s%.*s ", Str8Expand(says), Str8Expand(lies));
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
    case Type_Unknown:
        return Str8Lit("by who made it");
    default:
        return Str8Lit("type");
    }
}

/* What is in the program's memory beside the runtime's heap: whose, and how much. Into out, at most REST_PARTS */
enum {
    REST_PARTS = 5
};
typedef struct {
    String8 id, name, note;
    u64 bytes;
} RestPart;
internal u32 rest_parts(Arena *arena, TypesKept const *k, RestPart *out) {
    Resident const *r = &k->resident;
    /* (what C code got may be in no memory yet, too) */
    u64 c = r->all ? Min(k->c_bytes, r->mallocs) : k->c_bytes, sum = k->said.unread + c, n = 0;
    for (u32 i = 0; i < k->count; i++)
        sum += type_bytes(&k->rows[i].is);
    for (u32 i = 0; i < k->said.room_count; i++)
        sum += k->in_memory[i].bytes;
    out[n++] =
        (RestPart){ Str8Lit("files"), Str8Lit("the program's file and its libraries"),
                    Str8Lit("Code and constants: what is in memory of the files it was started from."), r->files };
    out[n++] =
        (RestPart){ Str8Lit("c"), Str8F(arena, "C's own  x%.*s", Str8Expand(number_text(arena, k->c_chunks))),
                    Str8F(arena,
                          "What was got from malloc, by C libraries and by the runtime: %.*s, of which so much is "
                          "in memory. By address (g) it is shown chunk by chunk.",
                          Str8Expand(size_text(arena, k->c_bytes))),
                    c };
    /* (what malloc keeps is the rest of the mappings it is in; those of a runtime that maps its own may be one with them,
     * and then it is no more than what is left) */
    u64 keeps = r->mallocs - Min(r->mallocs, c), others = sum + r->files + r->watching;
    if (r->all)
        keeps = Min(keeps, r->all - Min(r->all, others));
    out[n++] = (RestPart){ Str8Lit("malloc"), Str8Lit("room malloc keeps"),
                           Str8Lit("Freed, or not given out yet, and what malloc needs for itself."), keeps };
    /* (behind a wrapper, or started again (exec), its chunks aren't seen: then nothing is known of what is in it) */
    if (!k->c_chunks && !k->said.malloc_count) {
        out[n - 1].name = Str8Lit("malloc's, not seen");
        out[n - 1].note =
            Str8Lit("What was got from malloc, and the room it keeps: its chunks were not seen being given "
                    "out, so what is in them is not known.");
    }
    out[n++] =
        (RestPart){ Str8Lit("watching"), Str8Lit("heappopotamus's own"),
                    Str8Lit("What it keeps in the program to see its allocations. Without it the program has that "
                            "much less."),
                    r->watching };
    sum += r->files + out[2].bytes + r->watching;
    out[n++] =
        (RestPart){ Str8Lit("unknown"), Str8Lit("not known"),
                    Str8Lit("In memory, and neither of the above: threads' stacks, what the program mapped itself."),
                    r->all > sum ? r->all - sum : 0 };
    return (u32)n;
}

/* What the program's memory is made of, so that it adds up to what the kernel says it has: what is missing is said, too.
 * The most first */
internal int part_most(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    MapRegion const *x = a, *y = b;
    return x->bytes != y->bytes ? (x->bytes > y->bytes ? -1 : 1) : 0;
}

internal void parts_make(Build *b, TypesKept const *k) {
    Arena *arena = b->arena;
    RestPart rest[REST_PARTS];
    u32 rest_count = rest_parts(arena, k, rest);
    u64 types = 0, rooms = 0;
    for (u32 i = 0; i < k->count; i++)
        types += k->rows[i].is.bytes;
    for (u32 i = 0; i < k->said.room_count; i++)
        rooms += k->in_memory[i].bytes;
    b->resident = k->resident.all;
    u64 sum = types + k->young + rooms + k->said.unread;
    for (u32 i = 0; i < rest_count; i++)
        sum += rest[i].bytes;
    b->untouched = b->resident && sum > b->resident ? sum - b->resident : 0;
    b->parts = PushArray(arena, MapRegion, REST_PARTS + 4);
    b->parts[b->part_count++] = (MapRegion){ .name = Str8Lit("by type"), .bytes = types, .id = Str8Lit(".") };
    b->parts[b->part_count++] =
        (MapRegion){ .name = Str8Lit("just made"), .bytes = k->young, .id = Str8Lit("runtime") };
    b->parts[b->part_count++] = (MapRegion){ .name = Str8F(arena, "room %.*s keeps", Str8Expand(k->language)),
                                             .bytes = rooms,
                                             .id = Str8Lit("runtime") };
    b->parts[b->part_count++] =
        (MapRegion){ .name = Str8Lit("in use, not read"), .bytes = k->said.unread, .id = Str8Lit("runtime") };
    for (u32 i = 0; i < rest_count; i++)
        b->parts[b->part_count++] = (MapRegion){ .name = i == 1 ? Str8Lit("C's") : rest[i].name,
                                                 .bytes = rest[i].bytes,
                                                 .id = Str8Lit("rest") };
    Sort(b->parts, b->part_count, sizeof(MapRegion), part_most, 0);
    while (b->part_count && !b->parts[b->part_count - 1].bytes)
        b->part_count--;
}

/* the same in a sentence */
internal String8 parts_text(Arena *arena, Build const *b) {
    String8 says = Str8(0, 0);
    for (u32 i = 0; i < b->part_count; i++)
        says = Str8F(arena, "%.*s%s%.*s %.*s", Str8Expand(says), says.size ? ", " : "",
                     Str8Expand(size_text(arena, b->parts[i].bytes)), Str8Expand(b->parts[i].name));
    /* (a big one that nobody has written into yet: a gigabyte of zeroes takes no memory) */
    if (b->untouched >= MB(1))
        says = Str8F(arena, "%.*s; %.*s of that is in no memory yet", Str8Expand(says),
                     Str8Expand(size_text(arena, b->untouched)));
    return says;
}

internal b32 is_weighty(TypesKept const *k, String8 module) {
    u64 hash = Str8Hash(module);
    for (u32 i = 0; i < k->weighty_count; i++)
        if (k->weighty[i] == hash)
            return b_true;
    return !k->many;
}

/* ---- by call site ---- */

#define LINES_ASKED 20000 /* a type at a line, each: the rest is told as of no line */
#define LINES_MOST  200   /* so many lines of a module have a box */

/* true: they are new */
internal b32 places_ask(PlacesKept *kept, TypeSource const *from, String8 key, u32 most) {
    enum {
        LEAST_MS = 2000,
        TIMES = 20 /* not again before so many times as long as it took */
    };
    u64 of = Str8Hash(key) | 1, now = Map_Clock();
    if (kept->of == of && now - kept->asked <= Max((u64)LEAST_MS, TIMES * kept->took))
        return b_false;
    PlacesKept is = { .in = ArenaAlloc(GB(4)), .of = of };
    is.places = PushArray(is.in, HeapPlace, most);
    is.all = Source_Places(from, is.in, key, most, is.places, &is.told);
    is.count = Min(is.all, most);
    is.asked = Map_Clock();
    is.took = is.asked - now;
    if (kept->of == of && kept->all && !is.all) { /* (collected each time it was read: what is known stays) */
        kept->asked = is.asked;
        kept->took = is.took;
        ArenaRelease(is.in);
        return b_false;
    }
    if (kept->in)
        ArenaRelease(kept->in);
    *kept = is;
    return b_true;
}

/* Who notes what was asked for (Python's tracemalloc) knows an object's own block, and not what else is counted as the
 * object's (its attributes): each place gets the bytes its objects have by type, so that a module has as much either way */
internal void places_weigh(TypesKept *k) {
    PlacesKept *made = &k->all_made;
    ArenaTemp t = ScratchGet(0, 0);
    u64 *count = PushArray(t.arena, u64, k->count + 1), *bytes = PushArray(t.arena, u64, k->count + 1);
    for (u32 way = 0; way < 2; way++)
        for (u32 i = 0; i < made->count; i++) {
            HeapPlace *at = &made->places[i];
            u64 hash = Str8Hash(at->key);
            if (!at->count || !row_known(k, hash))
                continue;
            u32 r = *row_slot(k, hash) - 1;
            HeapType const *is = &k->rows[r].is;
            if (!way)
                count[r] += at->count, bytes[r] += at->bytes;
            else if (bytes[r] && is->count)
                at->bytes = (u64)((f64)at->bytes * ((f64)is->bytes / (f64)is->count) * (f64)count[r] / (f64)bytes[r]);
        }
    ScratchRelease(t);
}

/* a line's box: one for each module whose types it makes */
internal String8 line_id(Arena *arena, String8 module, HeapPlace const *at) {
    return Str8F(arena, "line/%016llx",
                 (unsigned long long)Str8Hash(Str8F(arena, "%.*s\n%.*s\n%.*s\n%u", Str8Expand(module),
                                                    Str8Expand(at->in), Str8Expand(at->file), at->line)));
}

internal String8 line_name(Arena *arena, HeapPlace const *at) {
    usize slash = Str8FindByteRev(at->file, '/');
    String8 file = slash == STR8_NOT_FOUND ? at->file : Str8Skip(at->file, slash + 1);
    String8 in = at->in.size ? at->in : at->module;
    return Str8F(arena, "%.*s%s%.*s:%u", Str8Expand(in), in.size ? ", " : "", Str8Expand(file), at->line);
}

internal String8 types_more(Arena *arena, String8 says, HeapType const *type, u64 count) {
    enum {
        WIDEST = 200
    };
    if (says.size > WIDEST) /* (said once that there are more) */
        return says.str[says.size - 1] == '.' ? says : Str8F(arena, "%.*s, ...", Str8Expand(says));
    return Str8F(arena, "%.*s%s%.*s x%.*s", Str8Expand(says), says.size ? ", " : "",
                 Str8Expand(type->name.size ? type->name : type->key), Str8Expand(number_text(arena, count)));
}

/* one more of what this build has a box for, in the box `module` */
internal void line_add(Map *map, TypesKept *lines, String8 id, String8 module, String8 name, u64 count, u64 bytes) {
    TypeRow *row = row_of(map, lines, Str8Hash(id));
    keep_text(map->keep, &row->is.key, id);
    keep_text(map->keep, &row->is.module, module);
    keep_text(map->keep, &row->is.name, name);
    row->is.count += count;
    row->is.bytes += bytes;
}

internal u64 pages_of(u64 objects) {
    return (objects + OBJECTS_ROWS - 1) / OBJECTS_ROWS;
}

/* What each line made, and what no line is known of, in the boxes of the modules (box_of_row: each type's). A program
 * without debug info has the same boxes, and in each only the last: what the lines add is what is in them */
internal void lines_make(Map *map, Tree *t, TypesKept *k, u32 const *box_of_row) {
    Build *build = &map->builds[map->cur];
    Arena *arena = t->arena;
    PlacesKept const *made = &k->all_made;
    TypesKept *lines = k->lines;
    for (u32 i = 0; i < lines->count; i++)
        lines->rows[i].is.count = lines->rows[i].is.bytes = 0;
    u64 *told = PushArray(arena, u64, k->count + 1); /* so many of a type are in places */
    /* (by item: what of a module has no line, and of which types; the biggest types come first, as the rows do) */
    u64 *left = PushArray(arena, u64, t->count + 1), *left_bytes = PushArray(arena, u64, t->count + 1);
    u64 *of_row = PushArray(arena, u64, k->count + 1);
    String8 *left_of = PushArray(arena, String8, t->count + 1);
    u64 *left_pages = PushArray(arena, u64, t->count + 1);
    build->kept = k;
    build->kept_rows = k->count;
    build->line_of = PushArray(build->arena, u32, made->count + 1);
    build->unplaced = PushArray(build->arena, u64, k->count + 1);
    build->unplaced_in = PushArray(build->arena, u64, k->count + 1);
    for (u32 i = 0; i < made->count; i++) {
        HeapPlace const *at = &made->places[i];
        u64 hash = Str8Hash(at->key);
        if (!at->count || !row_known(k, hash))
            continue;
        u32 r = *row_slot(k, hash) - 1, box = box_of_row[r];
        if (box == ~0u)
            continue;
        told[r] += at->count;
        if (at->line) {
            String8 module = t->items[box].id;
            String8 id = line_id(arena, module, at);
            line_add(map, lines, id, module, line_name(arena, at), at->count, at->bytes);
            build->line_of[i] = *row_slot(lines, Str8Hash(id));
        } else {
            of_row[r] += at->count;
            left[box] += at->count;
            left_bytes[box] += at->bytes;
        }
    }
    for (u32 r = 0; r < k->count; r++) {
        u32 box = box_of_row[r];
        if (box == ~0u)
            continue;
        HeapType const *is = &k->rows[r].is;
        /* (one that lets nothing dead lie names what it knows the line of, and no others: Python) */
        u64 others = !told[r]                                                      ? is->count
                     : k->said.counted && is->count > told[r] + is->count / 50 + 1 ? is->count - told[r]
                                                                                   : 0;
        if (others) {
            of_row[r] += others;
            left[box] += others;
            left_bytes[box] += (u64)((f64)is->bytes * (f64)others / (f64)is->count);
        }
        if (of_row[r]) {
            left_of[box] = types_more(arena, left_of[box], is, of_row[r]);
            left_pages[box] += pages_of(of_row[r]);
            build->unplaced[r] = of_row[r];
            build->unplaced_in[r] = Str8Hash(Str8F(arena, "%.*s/?", Str8Expand(t->items[box].id)));
        }
    }
    u64 *line_pages = PushArray(arena, u64, lines->count + 1);
    for (u32 i = 0; i < made->count; i++)
        if (build->line_of[i])
            line_pages[build->line_of[i] - 1] += pages_of(made->places[i].count);

    /* the lines as they came (the biggest first): one that is there stays in its place */
    u32 boxes = t->count;
    u32 *shown = PushArray(arena, u32, boxes + 1), *more = PushArray(arena, u32, boxes + 1);
    u64 *more_count = PushArray(arena, u64, boxes + 1), *more_bytes = PushArray(arena, u64, boxes + 1);
    for (u32 i = 0; i < lines->count; i++) {
        TypeRow *row = &lines->rows[i];
        if (!row->is.bytes)
            continue;
        u32 box = 0;
        for (u32 b = 1; b < boxes && !box; b++)
            box = !t->items[b].leaf && Str8Match(t->items[b].id, row->is.module) ? b : 0;
        if (!box)
            continue;
        if (shown[box]++ >= LINES_MOST) {
            more[box]++;
            more_count[box] += row->is.count;
            more_bytes[box] += row->is.bytes;
            continue;
        }
        String8 name =
            Str8F(arena, "%.*s  x%.*s  %.*s", Str8Expand(row->is.name), Str8Expand(number_text(arena, row->is.count)),
                  Str8Expand(size_text(arena, row->is.bytes)));
        u32 at = box_add(t, box, row->is.key, name, Str8Lit("line"), Str8(0, 0));
        row->step = size_step(row->step, row->is.bytes);
        Item *item = &t->items[at];
        item->leaf = b_true;
        item->line = i + 1;
        item->pages = k->values_made ? line_pages[i] : 0;
        item->own = t->items[box].own;
        item->big = t->items[box].big;
        item->bytes = item->weighs = row->is.bytes;
        item_size(item, row->step);
    }
    for (u32 b = 1; b < boxes; b++)
        for (u32 way = 0; way < 2; way++) {
            u64 count = way ? left[b] : more_count[b], bytes = way ? left_bytes[b] : more_bytes[b];
            if (!count)
                continue;
            String8 id = Str8F(arena, "%.*s/%s", Str8Expand(t->items[b].id), way ? "?" : "more");
            String8 what = way ? Str8Lit("which line is not known")
                               : Str8F(arena, "%.*s lines more", Str8Expand(number_text(arena, more[b])));
            String8 label = way ? Str8F(arena, "%.*s. %.*s", Str8Expand(left_of[b]),
                                        Str8Expand(t->items[b].big ? made->told : Str8(0, 0)))
                                : Str8(0, 0);
            u32 at = box_add(t, b, id,
                             Str8F(arena, "%.*s  x%.*s  %.*s", Str8Expand(what), Str8Expand(number_text(arena, count)),
                                   Str8Expand(size_text(arena, bytes))),
                             way ? Str8Lit("not known") : Str8Lit("lines"), label);
            TypeRow *row = row_of(map, lines, Str8Hash(id));
            row->step = size_step(row->step, bytes);
            Item *item = &t->items[at];
            item->leaf = b_true;
            item->pages = way && k->values_made ? left_pages[b] : 0;
            item->own = t->items[b].own;
            item->big = t->items[b].big;
            item->bytes = item->weighs = bytes;
            item_size(item, row->step);
        }
}

/* what C code got from malloc, a box for each call site; its pages are those of the box a program in C has for it */
internal void c_sites_make(Map *map, Tree *t, TypesKept *k, Look const *look, u32 parent) {
    ArenaTemp s = ScratchGet(&t->arena, 1);
    struct {
        u32 count;
        u64 bytes;
    } *of = PushArray(s.arena, __typeof__(*of), look->site_count + 1);
    for (u32 i = 0; i < look->count; i++)
        if (!look->chunks[i].allocator) {
            of[look->site[i]].count++;
            of[look->site[i]].bytes += look->chunks[i].size;
        }
    for (u32 i = 0; i < look->site_count; i++) {
        if (!of[i].count)
            continue;
        String8 name = look->sites[i].name;
        for (u32 j = i + 1; j < look->site_count; j++) /* (two sites may have one name) */
            if (of[j].count && Str8Match(look->sites[j].name, name)) {
                of[i].count += of[j].count;
                of[i].bytes += of[j].bytes;
                of[j].count = 0;
            }
        String8 id = Str8F(t->arena, "site-%.*s", Str8Expand(name));
        if (Str8Match(name, Str8Lit("(found)")))
            name = Str8Lit("not seen being allocated");
        u32 at =
            box_add(t, parent, id,
                    Str8F(t->arena, "%.*s  x%.*s  %.*s", Str8Expand(name),
                          Str8Expand(number_text(t->arena, of[i].count)), Str8Expand(size_text(t->arena, of[i].bytes))),
                    Str8Lit("call site"), Str8(0, 0));
        TypeRow *row = row_of(map, k->lines, Str8Hash(id));
        row->step = size_step(row->step, of[i].bytes);
        Item *item = &t->items[at];
        item->leaf = b_true;
        item->chunks = of[i].count;
        item->bytes = item->weighs = of[i].bytes;
        item_size(item, row->step);
    }
    ScratchRelease(s);
}

/* The types, the rooms and what is C's, as a tree of boxes. item_of_row: each type's. sites: by call site, in this look;
 * then it is the box of its module, and the lines are in there */
internal void tree_make(Map *map, Tree *t, TypesKept *k, u32 *item_of_row, Look const *sites) {
    Arena *arena = t->arena;
    u32 root = tree_add(t, (Item){ .id = Str8Lit("."), .what = Str8Lit("program"), .row = -1 });
    /* the outer boxes in the order they stand: the program's own modules come before them */
    enum {
        OTHERS = 1u << 20,
        UNKNOWN,
        THUNKS,
        LIBRARIES,
        RUNTIME,
        C_SITES,
        REST,
        GONE
    };
    char const *under = sites ? "made/" : "";
    u32 unknown = 0, thunks = 0, thunks_lib = 0, libraries = 0, runtime = 0, others = 0, gone = 0;
    u64 now = Map_Clock();

    for (u32 r = 0; r < k->count; r++) {
        TypeRow *row = &k->rows[r];
        HeapType const *is = &row->is;
        b32 own = is->whose == Whose_Own && is->kind != Type_Unknown;
        Shown_In in = shown_in(k, row, now);
        item_of_row[r] = ~0u;
        if (in == In_None || (sites && in == In_Gone))
            continue;
        u32 parent;
        if (in == In_Gone) {
            if (!gone) {
                gone =
                    box_add(t, root, Str8Lit("gone"), Str8Lit("nothing now"), Str8Lit("gone"),
                            Str8Lit("Types of which there were some, and of which none is left. They stay here for two "
                                    "minutes."));
                t->items[gone].order = GONE;
                t->items[gone].shut = b_true;
            }
            parent = gone;
        } else if (is->kind == Type_Unknown) {
            if (!unknown) {
                unknown =
                    box_add(t, root, Str8Lit("typeless"), Str8Lit("type not known"), Str8Lit("not known"),
                            Str8Lit("Nothing in the program says for sure what these are, so they are here by the "
                                    "function that made them."));
                t->items[unknown].order = UNKNOWN;
                if (k->said.by_file && k->said.hint.size)
                    t->items[unknown].label =
                        Str8F(arena, "%.*s %.*s", Str8Expand(t->items[unknown].label), Str8Expand(k->said.hint));
            }
            parent = unknown;
        } else if (is->whose != Whose_Runtime && is->kind == Type_Thunk && !sites) {
            if (!thunks) {
                thunks = box_add(t, root, Str8Lit("thunks"), Str8Lit("not computed yet"), Str8Lit("put off"),
                                 Str8Lit("What was put off until somebody needs it, by the place in the code that "
                                         "made it. Memory that grows here is work that piles up."));
                t->items[thunks].order = THUNKS;
                if (k->said.hint.size)
                    t->items[thunks].label = Str8F(arena, "%.*s%s %.*s", Str8Expand(k->said.hint),
                                                   k->said.hint.str[k->said.hint.size - 1] == '.' ? "" : ".",
                                                   Str8Expand(t->items[thunks].label));
            }
            if (!own && !thunks_lib)
                thunks_lib = box_add(t, thunks, Str8Lit("thunks/libraries"), Str8Lit("the libraries'"),
                                     Str8Lit("put off"), Str8(0, 0));
            parent = own ? thunks : module_box(t, thunks_lib, Str8Lit("thunks/libraries"), is->module);
        } else if (is->whose == Whose_Own) {
            b32 out = is_weighty(k, is->module);
            if (!out && !others) {
                others = box_add(t, root, Str8Lit("others"), Str8Lit("the program's other modules"), Str8Lit("modules"),
                                 Str8F(arena, "Those that have next to nothing. %.*s", Str8Expand(k->said.told)));
                t->items[others].order = OTHERS;
                t->items[others].shut = b_true;
            }
            parent = module_box(t, out ? root : others, Str8F(arena, "%sown", under), is->module);
            t->items[parent].own = b_true;
            t->items[parent].big = out;
        } else if (is->whose == Whose_Library) {
            if (!libraries) {
                libraries =
                    k->of_malloc
                        ? box_add(t, root, Str8Lit("libraries"), Str8Lit("texts, numbers, and the libraries' own"),
                                  Str8Lit("libraries"),
                                  Str8Lit("What C itself knows, and the structs that came with the system."))
                        : box_add(t, root, Str8Lit("libraries"), Str8Lit("the libraries' own"), Str8Lit("libraries"),
                                  Str8Lit("The types of the language and its libraries, by module."));
                t->items[libraries].order = LIBRARIES;
            }
            parent = module_box(t, libraries, Str8F(arena, "%slibraries", under), is->module);
        } else {
            if (!runtime)
                runtime = box_add(t, root, Str8Lit("runtime"), Str8(0, 0), Str8Lit("runtime"), Str8(0, 0));
            parent = runtime;
        }
        if (sites && parent != runtime) {
            item_of_row[r] = parent;
            continue;
        }
        u32 at = box_add(t, parent, Str8F(arena, "type/%.*s", Str8Expand(is->key)), type_name(arena, row),
                         kind_word(is->kind), type_label(arena, row, &k->said, k->fresh));
        Item *item = &t->items[at];
        item->leaf = b_true;
        item->row = (i32)r;
        item->own = own;
        item->big = own && in == In_Place && (!others || t->items[parent].parent != others);
        item->bytes = is->bytes;
        item->holds = row->holds;
        item->weighs = own ? is->bytes + row->holds : row->loose;
        if (row->answered || row->step < 0) /* (one that is gone keeps its size, too: it may come back) */
            row->step = size_step(row->step, is->bytes + row->holds);
        item_size(item, in == In_Gone ? 0 : row->step);
        item_of_row[r] = at;
    }

    if (sites) {
        u32 *box_of_row = PushArrayNoZero(arena, u32, k->count + 1);
        for (u32 r = 0; r < k->count; r++) /* (the runtime's own have their boxes) */
            box_of_row[r] = item_of_row[r] != ~0u && !t->items[item_of_row[r]].leaf ? item_of_row[r] : ~0u;
        lines_make(map, t, k, box_of_row);
    }

    /* (always there: what is C's is in it. Of malloc's own types there is no runtime) */
    String8 language = k->language;
    if (!runtime && !k->of_malloc)
        runtime = box_add(t, root, Str8Lit("runtime"), Str8(0, 0), Str8Lit("runtime"), Str8(0, 0));
    if (libraries)
        t->items[libraries].shut = b_true;
    if (thunks_lib)
        t->items[thunks_lib].shut = b_true;
    if (runtime) {
        Item *its = &t->items[runtime];
        its->order = RUNTIME;
        its->shut = b_true;
        its->name = Str8F(arena, "%.*s's own", Str8Expand(language));
        its->label = Str8F(arena, "What %.*s has for itself, and the room it keeps%s.%s%.*s%s", Str8Expand(language),
                           k->said.counted ? "" : ", and what was made since the last collection",
                           k->reserved >= KB(1) ? " " : "",
                           Str8Expand(k->reserved >= KB(1) ? size_text(arena, k->reserved) : Str8(0, 0)),
                           k->reserved >= KB(1) ? " more is reserved and in no memory yet." : "");
    }
    u32 rest = box_add(
        t, root, Str8Lit("rest"),
        k->of_malloc ? Str8Lit("not from malloc") : Str8F(arena, "not %.*s's", Str8Expand(language)),
        Str8Lit("the rest"),
        k->of_malloc
            ? Str8Lit("What is in the program's memory beside that: its file and libraries, its stacks, and the "
                      "room malloc keeps.")
            : Str8Lit("What is in the program's memory beside that: its file and libraries, and what C code got."));
    t->items[rest].order = REST;
    t->items[rest].shut = b_true;
    b32 c_apart = sites && k->c_apart && k->c_chunks;
    if (c_apart) {
        u32 c = box_add(t, root, Str8Lit("csites"), Str8Lit("what C code got from malloc"), Str8Lit("call sites"),
                        Str8Lit("By C libraries and by the runtime itself, by the function that asked for it."));
        t->items[c].order = C_SITES;
        t->items[c].shut = b_true;
        c_sites_make(map, t, k, sites, c);
    }
    struct {
        String8 id, name, note, what;
        u64 bytes;
        u32 in;
    } *rooms = PushArray(arena, __typeof__(*rooms), k->said.room_count + 2 + REST_PARTS);
    u32 room_count = 0;
#define ROOM(of, ID, NAME, NOTE, WHAT, BYTES)                                                                          \
    (rooms[room_count].id = (ID), rooms[room_count].name = (NAME), rooms[room_count].note = (NOTE),                    \
     rooms[room_count].what = (WHAT), rooms[room_count].bytes = (BYTES), rooms[room_count++].in = (of))
    if (!k->said.counted)
        ROOM(runtime, Str8Lit("young"), Str8Lit("just made"),
             Str8Lit(
                 "Objects made since the last collection. Some of them nobody uses any more; the next collection says "
                 "which. They are in no type's box, but beside its name."),
             Str8Lit("objects"), k->young);
    for (u32 i = 0; i < k->said.room_count; i++)
        ROOM(runtime, Str8F(arena, "room/%.*s", Str8Expand(k->in_memory[i].name)), k->in_memory[i].name,
             k->in_memory[i].note, Str8Lit("room"), k->in_memory[i].bytes);
    if (k->said.unread)
        ROOM(runtime, Str8Lit("unread"), Str8Lit("in use, not read"),
             Str8Lit("Memory in use that could not be read as objects: of what types is not known."), Str8Lit("room"),
             k->said.unread);
    RestPart parts[REST_PARTS];
    u32 part_count = rest_parts(arena, k, parts);
    for (u32 i = 0; i < part_count; i++)
        if (!(k->of_malloc || c_apart) || !Str8Match(parts[i].id, Str8Lit("c"))) /* (that is the types, or apart) */
            ROOM(rest, parts[i].id, parts[i].name, parts[i].note, Str8Lit("memory"), parts[i].bytes);
#undef ROOM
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
            box_add(t, rooms[i].in, rooms[i].id,
                    Str8F(arena, "%.*s  %.*s", Str8Expand(rooms[i].name), Str8Expand(size_text(arena, rooms[i].bytes))),
                    rooms[i].what, rooms[i].note);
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
            *(t->items[i].big ? &own : &others) += t->items[i].w * t->items[i].h;
    if (!own)
        return;
    f64 is = Clamp(1.0, sqrt(4 * others / own), 16.0);
    if (!(k->own_scale >= is / 1.6 && k->own_scale <= is * 1.6))
        k->own_scale = is;
    for (u32 i = 0; i < t->count; i++)
        if (t->items[i].leaf && t->items[i].big) {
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

/* by call site: the box an object is in, by its id's hash; 0: none it is known to be in. *more: the box of its line, if
 * that is one of too many to have one */
internal u64 box_of_object(Build const *b, ObjectId const *object, u64 *more) {
    TypesKept *k = b->kept;
    u64 hash = Str8Hash(object->key);
    *more = 0;
    if (!object->place) {
        u32 row = row_known(k, hash) ? *row_slot(k, hash) : 0;
        return row && row <= b->kept_rows ? b->unplaced_in[row - 1] : 0;
    }
    for (u32 i = 0; i < k->all_made.count; i++) {
        HeapPlace const *at = &k->all_made.places[i];
        if (at->id == object->place && b->line_of[i] && Str8Match(at->key, object->key)) {
            HeapType const *line = &k->lines->rows[b->line_of[i] - 1].is;
            ArenaTemp t = ScratchGet(0, 0);
            *more = Str8Hash(Str8F(t.arena, "%.*s/more", Str8Expand(line->module)));
            ScratchRelease(t);
            return Str8Hash(line->key);
        }
    }
    return 0;
}

internal u32 node_find(Build const *b, String8 id) {
    /* (an object that isn't there yet: its type's box; by call site its line's) */
    ObjectId object;
    if (Types_ObjectOf(id, &object)) {
        for (u32 i = 0; i < b->tree_count; i++)
            if (b->tree[i].kind == N_Type && Str8HasPrefix(b->tree[i].id, Str8Lit("type/")) &&
                Str8Match(Str8Skip(b->tree[i].id, 5), object.key))
                return i;
        u64 more = 0, in = b->line_of ? box_of_object(b, &object, &more) : 0;
        u32 among = ~0u;
        for (u32 i = 0; i < b->tree_count && in; i++) {
            if (b->tree[i].kind == N_Type && b->tree[i].key == in)
                return i;
            if (b->tree[i].kind == N_Type && b->tree[i].key == more)
                among = i;
        }
        return among;
    }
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

/* a type's objects, or a line's */
internal void object_tabs(Out *o, u64 pages) {
    OutF(o, TAB_BYTES "\\t%llu\\t\\tpanel tint parts aside\\n" TAB_VALUES "\\t%llu\\t\\tpanel tint parts\\n",
         (unsigned long long)pages, (unsigned long long)pages);
}

/* C's own pages, as of a call site's box */
internal void chunk_tabs(Out *o, u64 bytes, u64 chunks) {
    OutF(o, TAB_BYTES "\\t%llu\\t\\tpanel tint parts aside\\n" TAB_VALUES "\\t%llu\\t\\tpanel tint parts\\n",
         (unsigned long long)Max((bytes + PAGE_BYTES - 1) / PAGE_BYTES, 1ull),
         (unsigned long long)((chunks + VALUES_ROWS - 1) / VALUES_ROWS));
}

/* ---- the objects of the types that the reader is near (heap_objects.c) ---- */

internal String8 hash_text(Arena *arena, String8 a, String8 b, String8 c) {
    HashCtx ctx;
    HashBegin(&ctx);
    HashUpdate(&ctx, a);
    HashUpdate(&ctx, b);
    HashUpdate(&ctx, c);
    return HashToHex(arena, HashEnd(&ctx));
}

/* are they too many for a box each? */
internal b32 splits(TypesKept const *k, HeapType const *is) {
    b32 did = b_false;
    for (u32 i = 0; i < OPEN_TYPES; i++)
        did = did || k->split[i] == Str8Hash(is->key);
    return is->count > (did ? SPLITS_BACK : SAME_MOST);
}

/* Which of the boxes of a kind show their objects: those that fill much of the window, the biggest first; and the one a chosen object
 * is in. said: which nodes are there to be seen, 0: all */
internal u32 near_boxes(Build const *b, u8 const *said, Visible const *vis, u32 kind, u32 most, u32 *out) {
    f64 how_big[OPEN_TYPES] = { 0 };
    u32 n = 0;
    TypesKept const *k = b->kept;
    if (!vis || !k || !k->values || b->by_site)
        return 0;
    f64 px = OPENS_PX * (vis->open > 0 ? vis->open / 150.0 : 1.0);
    /* the type, and the thousand of it, whose objects are shown because one of them is chosen, or read in the editor */
    u64 serial;
    u32 group[2] = { 0 };
    String8 with[2];
    for (u32 q = 0; q < 2; q++) {
        String8 id = q ? vis->read : vis->sel;
        ObjectId object;
        with[q] = Objects_KeyOf(id, &serial, &group[q]);
        if (with[q].size && k->open.with[q].is && k->open.with[q].serial == serial)
            group[q] = k->open.with[q].group; /* (it may be counted in another by now than its id says) */
        if (!with[q].size && Types_ObjectOf(id, &object)) {
            with[q] = object.key;
            group[q] = k->with[q].hash == Str8Hash(id) ? k->with[q].group : 0;
        }
    }
    for (u32 i = 0; i < b->tree_count; i++) {
        TNode const *nd = &b->tree[i];
        if (nd->kind != kind || nd->type < 0 || (said && !said[i]))
            continue;
        HeapType const *is = &k->rows[nd->type].is;
        if (!is->count || is->kind == Type_Unknown || is->kind == Type_Thunk)
            continue;
        f64 size = sqrt(nd->w * nd->h) * vis->scale;
        b32 seen = nd->x < vis->x1 && nd->x + nd->w > vis->x0 && nd->y < vis->y1 && nd->y + nd->h > vis->y0;
        b32 chosen = b_false;
        for (u32 q = 0; q < 2; q++)
            chosen =
                chosen || (with[q].size && Str8Match(with[q], is->key) && (kind == N_Type || nd->line0 == group[q]));
        if (!chosen && (!seen || size < px))
            continue;
        size += chosen ? 1e12 : 0;
        u32 at = n;
        while (at && how_big[at - 1] < size)
            at--;
        if (at >= most)
            continue;
        n = Min(n + 1, most);
        for (u32 q = n - 1; q > at; q--)
            how_big[q] = how_big[q - 1], out[q] = out[q - 1];
        how_big[at] = size, out[at] = i;
    }
    return n;
}

/* the places in a box, in rows: each about as wide as a few words */
typedef struct {
    f64 x, y, w, h; /* the first one's corner in the box, and how far to the next */
    u32 columns;
} Places;

internal Places places_in(TNode const *box, u32 slots) {
    f64 w = box->w * 0.96, h = box->h * 0.80;
    u32 columns = (u32)Clamp(1.0, ceil(sqrt(slots * w / Max(h * 2.6, 0.001))), (f64)Max(slots, 1u));
    u32 rows = (Max(slots, 1u) + columns - 1) / columns;
    return (Places){ .x = box->w * 0.02, .y = box->h * 0.18, .w = w / columns, .h = h / rows, .columns = columns };
}

internal void place_node(TNode *nd, TNode const *box, Places const *at, u32 slot) {
    nd->w = at->w * 0.92;
    nd->h = at->h * 0.88;
    nd->rx = at->x + (slot % at->columns) * at->w;
    nd->ry = at->y + (slot / at->columns) * at->h; /* NOLINT: whole rows */
    nd->x = box->x + nd->rx;
    nd->y = box->y + nd->ry;
}

/* The thousand of a type that the object at an address is in, from 1: they are counted as they lie in memory. 0: it isn't found there, or a
 * collection came since `when`, and it may be another's address by now. mark: it is known just now that no other of the type has this one:
 * then it is that one, too, after a collection; 0: that isn't known */
internal u32 thousand_of(TypeSource const *from, String8 key, u64 count, u64 addr, u64 when, u64 mark) {
    ArenaTemp t = ScratchGet(0, 0);
    HeapObject *its = PushArray(t.arena, HeapObject, OPEN_GROUP);
    u32 lo = 0, hi = (u32)Min((count + OPEN_GROUP - 1) / OPEN_GROUP, (u64)THOUSANDS_MOST);
    while (lo + 1 < hi) {
        u32 mid = lo + (hi - lo) / 2;
        if (Source_Values(from, t.arena, key, (u64)mid * OPEN_GROUP, 1, its) && its->addr <= addr)
            lo = mid;
        else
            hi = mid;
    }
    /* (and whoever says them in another order is not believed) */
    u32 got = Source_Values(from, t.arena, key, (u64)lo * OPEN_GROUP, OPEN_GROUP, its), found = 0;
    for (u32 i = 0; i < got && !found; i++)
        found = its[i].when == when ? its[i].addr == addr : mark && its[i].mark == mark;
    found = found ? lo + 1 : 0;
    ScratchRelease(t);
    return found;
}

/* Where the objects are that the reader is with: asked when one is new, and at a later look if it wasn't among its type's boxes */
internal void followed_find(TypesKept *k, TypeSource const *from, Visible const *vis, u64 look) {
    for (u32 q = 0; q < 2; q++) {
        String8 id = !vis ? Str8(0, 0) : q ? vis->read : vis->sel;
        Followed *it = &k->with[q];
        ObjectId object;
        if (!Types_ObjectOf(id, &object)) {
            *it = (Followed){ 0 };
            continue;
        }
        u64 hash = Str8Hash(id), of = Str8Hash(object.key);
        if (it->hash == hash && (!it->lost || it->look == look))
            continue;
        u32 group = it->hash == hash ? it->group : 0;
        *it = (Followed){ .hash = hash, .look = look, .addr = object.addr, .when = object.when, .group = group };
        if (!from || !row_known(k, of))
            continue;
        ArenaTemp t = ScratchGet(0, 0);
        HeapObject now;
        HeapType const *is = &k->rows[*row_slot(k, of) - 1].is;
        if (from->value_at && Source_ValueAt(from, t.arena, object.key, object.addr, object.mark, object.when, &now)) {
            it->addr = now.addr;
            it->when = now.when;
            if (splits(k, is))
                it->group = thousand_of(from, object.key, is->count, now.addr, now.when, now.mark);
        }
        ScratchRelease(t);
    }
}

/* The boxes the reader is with, those of the objects in followed_find among them */
internal void boxes_with(TypesKept *k, Visible const *vis) {
    for (u32 q = 0; q < 2; q++) {
        String8 id = !vis ? Str8(0, 0) : q ? vis->read : vis->sel;
        u64 serial = 0;
        u32 group = 0;
        String8 key = Objects_KeyOf(id, &serial, &group);
        ObjectId object;
        if (!key.size && k->with[q].boxed && Types_ObjectOf(id, &object))
            key = object.key, serial = k->with[q].serial, group = k->with[q].group;
        Objects_With(&k->open, q, key, serial, group);
    }
}

/* Those that aren't where they were: in which thousand they are now. before: also those whose type shows thousands since, or no more, or
 * fewer. True: one was found */
internal b32 boxes_place(TypesKept *k, TypeSource const *from, b32 before, u64 look) {
    b32 any = b_false;
    for (u32 q = 0; q < 2; q++) {
        WithBox *with = &k->open.with[q];
        if (!with->is || !row_known(k, with->key_hash))
            continue;
        HeapType const *is = &k->rows[*row_slot(k, with->key_hash) - 1].is;
        b32 many = splits(k, is);
        b32 shown = many ? with->group && (u64)(with->group - 1) * OPEN_GROUP < is->count : !with->group;
        if (before && (with->left ? with->look != look : !shown))
            Objects_Leave(&k->open, q, from, is->key, look);
        if (with->left && !with->placed) {
            u32 group = many ? thousand_of(from, is->key, is->count, with->addr, with->when, with->mark) : 0;
            if (group || !many) /* (else it moved in between: at the next look again) */
                with->placed = b_true, with->group = group, any = b_true;
        }
        if (k->with[q].boxed && k->with[q].serial == with->serial)
            k->with[q].group = with->group;
    }
    return any;
}

/* ---- the lines of the chosen object (heap_chosen.c) ---- */

/* the node that stands for a node now: itself, or the closed box it is in */
internal u32 stands_for(Build const *b, u32 node) {
    while (!b->tree[node].promoted)
        node = b->tree[node].parent;
    return node;
}

/* the one that is chosen, if it is one and has a box now, and what it leads to */
internal void chosen_read(TypesKept *k, Build const *b, Look const *look, Memory *memory, Visible const *vis) {
    k->chosen.drawn_of = vis && Map_OfOne(vis->sel) ? Str8Hash(vis->sel) : 0;
    ObjectId of;
    OpenType const *in = 0;
    ObjectBox const *box = vis ? Objects_Find(&k->open, vis->sel, &in) : 0;
    if (box)
        of = (ObjectId){ box->addr, box->mark, box->when, 0, in->key };
    if (!vis || (!box && !Types_ObjectOf(vis->sel, &of)) || node_find(b, vis->sel) == ~0u) {
        Chosen_None(&k->chosen);
        return;
    }
    u64 hash = Str8Hash(vis->sel);
    if (k->chosen.hash == hash && k->chosen.look == look->serial + 1)
        return;
    ArenaTemp t = ScratchGet(0, 0);
    TypeSource from;
    b32 read = memory->live && look->alive && Source_Of(look, memory->live, t.arena, &from) &&
               Chosen_Read(&k->chosen, &from, hash, &(LineEnd){ of.addr, of.mark, of.when, of.place, of.key, 0, 1, 0 },
                           look->serial);
    if (!read && k->chosen.hash != hash)
        Chosen_None(&k->chosen);
    ScratchRelease(t);
}

internal u32 node_by_id(Build const *b, u32 kind, String8 id) {
    for (u32 i = 0; i < b->tree_count; i++)
        if (b->tree[i].kind == kind && Str8Match(b->tree[i].id, id))
            return i;
    return ~0u;
}

/* the node a line's end stands at: its object's own box, else the thousand that it is in, else its type's, or the closed box around that */
internal u32 end_node(TypesKept const *k, Build const *b, LineEnd const *end) {
    ArenaTemp t = ScratchGet(0, 0);
    u32 in = node_find(b, Types_ObjectId(t.arena, end->addr, end->mark, end->when, end->place, end->key)), at = in,
        box = ~0u;
    for (u32 i = 0; i < OPEN_TYPES && in != ~0u && b->tree[in].opened && box == ~0u; i++) {
        OpenType const *of = &k->open.types[i];
        ObjectBox const *one = of->keep && of->answered && Str8Match(of->key, end->key)
                                   ? Objects_At(of, end->addr, end->mark, end->when)
                                   : 0;
        box = one ? node_by_id(b, N_Box, Objects_Id(t.arena, of, one)) : ~0u;
    }
    ScratchRelease(t);
    if (in == ~0u || box != ~0u)
        return in == ~0u ? in : box;
    for (u32 i = in + 1; i < b->tree_count && b->tree[in].opened; i++) {
        TNode const *nd = &b->tree[i];
        if (nd->kind == N_Thousand && nd->parent == in && end->group && nd->line0 == end->group)
            at = i;
    }
    return stands_for(b, at);
}

internal void chosen_lines(TypesKept *k, Build const *b, Out *o, Visible const *vis) {
    Chosen *c = &k->chosen;
    c->fresh = b_false;
    if (!c->hash || !vis)
        return;
    u32 it = 0;
    while (it < b->tree_count && !Str8Match(b->tree[it].id, vis->sel))
        it++;
    if (it == b->tree_count)
        return;
    ArenaTemp t = ScratchGet(0, 0);
    u32 *times[2] = { PushArray(t.arena, u32, b->tree_count), PushArray(t.arena, u32, b->tree_count) };
    /* (it lies in these: from it to them there is no line) */
    u8 *around = PushArray(t.arena, u8, b->tree_count);
    for (u32 i = it; i != ~0u; i = b->tree[i].parent)
        around[i] = 1;
    for (u32 way = 0; way < 2; way++) {
        LineEnds const *ends = way ? &c->held : &c->out;
        for (u32 i = 0; i < ends->count; i++) {
            u32 at = end_node(k, b, &ends->ends[i]);
            if (at != ~0u && !around[at])
                times[way][at] += ends->ends[i].times;
        }
        for (u32 i = 0; i < b->tree_count; i++) {
            if (!times[way][i])
                continue;
            OutStr(o, Str8Lit("e\tholds\t"));
            OutField(o, b->tree[way ? i : it].id);
            OutStr(o, Str8Lit("\t"));
            OutField(o, b->tree[way ? it : i].id);
            OutF(o, "\t%u\tscan\n", times[way][i]);
        }
    }
    ScratchRelease(t);
}

b32 Types_Further(Map const *map) {
    return map->types && map->builds[map->cur].by_type && map->types->chosen.fresh;
}

b32 Map_Waits(Map const *map) {
    Build const *b = &map->builds[map->cur];
    return map->types && b->by_type && b->look && b->look->alive && Chosen_Waits(&map->types->chosen, b->look->serial);
}

void Map_Further(Map *map, Proc *p) {
    enum {
        PLACED = 16 /* so many ends are looked for in their type's thousands */
    };
    Build const *b = &map->builds[map->cur];
    TypesKept *k = map->types;
    if (!Map_Waits(map))
        return;
    ArenaTemp t = ScratchGet(0, 0);
    TypeSource from;
    if (Source_Of(b->look, p, t.arena, &from)) {
        Chosen *c = &k->chosen;
        u64 look = b->look->serial;
        Chosen_AskHeld(c, &from, look);
        Ms begun = Map_Clock();
        LineEnd *end;
        for (u32 left = PLACED; left && (end = Chosen_ToPlace(c, look));) {
            u64 hash = Str8Hash(end->key);
            HeapType const *is = row_known(k, hash) ? &k->rows[*row_slot(k, hash) - 1].is : 0;
            u32 was = end->group;
            b32 asks = is && splits(k, is);
            end->group = asks ? thousand_of(&from, end->key, is->count, end->addr, end->when, 0) : 0;
            end->placed = look + 1;
            c->fresh = c->fresh || end->group != was;
            left -= asks;
        }
        c->asked_ms = Map_Clock(); /* (all of it is what is done seldom if it takes long) */
        c->cost_ms += c->asked_ms - begun;
    }
    ScratchRelease(t);
}

/* the boxes that show their objects, and those objects */
typedef struct {
    u32 node[OPEN_TYPES];
    OpenType *of[OPEN_TYPES];
    u32 count;
} NearNow;

internal TNode *box_node(Build *b, u32 parent, u32 kind) {
    TNode *nd = &b->tree[b->tree_count++];
    nd->kind = kind;
    nd->parent = parent;
    nd->type = b->tree[parent].type;
    nd->promoted = b_true;
    return nd;
}

/* The objects near, as nodes behind the others; b->tree is made anew if there are any. spare: so many nodes more to leave room for */
internal NearNow near_make(TypesKept *k, Build *b, Look const *look, Memory *memory, Arena *arena, u8 const *said,
                           Visible const *vis, u32 spare) {
    NearNow now = { 0 };
    ArenaTemp t = ScratchGet(&arena, 1);
    TypeSource from = { 0 };
    b32 asks = memory->live && look->alive && Source_Of(look, memory->live, t.arena, &from) && from.values;
    if (!b->by_site) {
        followed_find(k, asks ? &from : 0, vis, look->serial);
        boxes_with(k, vis);
        if (asks)
            boxes_place(k, &from, b_true, look->serial);
    }
    u32 at[OPEN_TYPES], n = near_boxes(b, said, vis, N_Type, OPEN_TYPES, at);
    k->builds++;
    u64 thousands = 0;
    for (u32 i = 0; i < n; i++) {
        HeapType const *is = &k->rows[b->tree[at[i]].type].is;
        if (splits(k, is))
            thousands += Min((is->count + OPEN_GROUP - 1) / OPEN_GROUP, (u64)THOUSANDS_MOST);
    }
    if (n) {
        TNode *more = PushArray(arena, TNode, b->tree_count + thousands + OPEN_TYPES * SAME_MOST + spare);
        MemCopy(more, b->tree, b->tree_count * sizeof(TNode));
        b->tree = more;
    }
    u32 room = OPEN_TYPES;
    u64 split[OPEN_TYPES] = { 0 };
    for (u32 i = 0; i < n; i++) {
        TNode *box = &b->tree[at[i]];
        HeapType const *is = &k->rows[box->type].is;
        if (splits(k, is)) {
            split[i] = Str8Hash(is->key);
            u32 groups = (u32)Min((is->count + OPEN_GROUP - 1) / OPEN_GROUP, (u64)THOUSANDS_MOST);
            Places places = places_in(box, groups);
            box->opened = b_true;
            for (u32 g = 0; g < groups; g++) {
                TNode *nd = box_node(b, at[i], N_Thousand);
                nd->id = Str8F(arena, "thousand/%u/%.*s", g + 1, Str8Expand(is->key));
                nd->name = Str8F(arena, "%.*s to %.*s", Str8Expand(number_text(t.arena, (u64)g * OPEN_GROUP + 1)),
                                 Str8Expand(number_text(t.arena, Min((u64)(g + 1) * OPEN_GROUP, is->count))));
                nd->line0 = g + 1;
                place_node(nd, box, &places, g);
            }
            continue;
        }
        OpenType *of = asks || k->open.types[0].keep
                           ? Objects_Of(&k->open, asks ? &from : 0, is->key, 0, is->count, look->serial, k->builds)
                           : 0;
        if (of && room)
            room--, now.node[now.count] = at[i], now.of[now.count++] = of;
    }
    MemCopy(k->split, split, sizeof(split));
    u32 types = now.count;
    for (u32 way = 0; way < 2; way++) {
        u32 in[OPEN_TYPES], groups = room ? near_boxes(b, 0, vis, N_Thousand, room, in) : 0;
        now.count = types;
        for (u32 i = 0; i < groups; i++) {
            TNode const *box = &b->tree[in[i]];
            HeapType const *is = &k->rows[box->type].is;
            OpenType *of =
                Objects_Of(&k->open, asks ? &from : 0, is->key, box->line0, is->count, look->serial, k->builds);
            if (of)
                now.node[now.count] = in[i], now.of[now.count++] = of;
        }
        /* (one that the reader is with is in another thousand by now: that one is shown, at this very look) */
        if (way || b->by_site || !asks || !boxes_place(k, &from, b_false, look->serial))
            break;
        k->builds++;
        for (u32 i = 0; i < types; i++)
            now.of[i]->used = k->builds;
    }
    for (u32 i = 0; i < now.count; i++) {
        OpenType const *of = now.of[i];
        TNode *box = &b->tree[now.node[i]];
        Places places = places_in(box, of->slots);
        box->opened = b_true;
        for (u32 q = 0; q < of->count; q++) {
            ObjectBox const *one = &of->boxes[q];
            if (Objects_Moved(one))
                continue;
            TNode *nd = box_node(b, now.node[i], N_Box);
            nd->id = Objects_Id(arena, of, one);
            /* (all in here are of the type: its name before each would only take the room of what tells them apart) */
            String8 says = one->says, type = k->rows[box->type].is.name;
            if (says.size > type.size + 1 && Str8HasPrefix(says, type) && says.str[type.size] == ' ')
                says = Str8Skip(says, type.size + 1);
            nd->name = Str8Copy(arena, says.size ? says : type);
            nd->bytes = one->serial;
            nd->object_size = one->size;
            place_node(nd, box, &places, one->slot);
        }
    }
    for (u32 i = 0; i < b->tree_count; i++)
        if (b->tree[i].kind == N_Box || b->tree[i].kind == N_Thousand) {
            b->tree[i].key = Str8Hash(b->tree[i].id);
            b->tree[i].hash = hash_text(arena, b->tree[i].name, b->tree[i].id, Str8(0, 0));
        }
    ScratchRelease(t);
    return now;
}

/* Which of them are new, and which gone: a box that isn't in b->sight is lit by lopan. What came because the reader came near is none;
 * nor is one of which nobody can say (Objects_Quiet) */
internal void near_marks(Build *b, Build const *prev, NearNow const *now, b32 compare) {
    for (u32 i = 0; i < b->tree_count; i++) {
        TNode const *nd = &b->tree[i];
        if (nd->kind == N_Thousand)
            b->sight[b->sight_count++] = nd->key;
    }
    for (u32 i = 0; i < now->count; i++) {
        TNode const *box = &b->tree[now->node[i]];
        b32 was_open = b_false;
        for (u32 q = 0; q < prev->tree_count && compare; q++)
            if (prev->tree[q].key == box->key)
                was_open = prev->tree[q].opened;
        for (u32 q = 0; q < prev->tree_count && was_open; q++) /* (it showed thousands: then no object was seen) */
            was_open = prev->tree[q].kind != N_Thousand || prev->tree[prev->tree[q].parent].key != box->key;
        for (u32 q = 0; q < b->tree_count; q++) {
            TNode const *nd = &b->tree[q];
            if (nd->kind != N_Box || nd->parent != now->node[i])
                continue;
            b32 quiet = !was_open || Objects_Quiet(now->of[i], nd->bytes);
            if (quiet)
                b->sight[b->sight_count++] = nd->key;
            else if (!Mark_Find(prev->marks, prev->mark_count, nd->key))
                b->marks[b->mark_count++] = (Mark){ nd->key, 0, Kind_New };
            if (quiet || Mark_Find(prev->marks, prev->mark_count, nd->key))
                b->marks[b->mark_count++] = (Mark){ nd->key, 0, Kind_None };
        }
        /* (the type's own box changes its look as it opens: no news either) */
        if (!was_open)
            b->sight[b->sight_count++] = box->key;
    }
    for (u32 i = 0; i < prev->tree_count && prev->by_type; i++) {
        TNode const *nd = &prev->tree[i];
        b32 quiet = nd->kind == N_Thousand;
        if (nd->kind == N_Box) {
            quiet = b_true;
            for (u32 q = 0; q < now->count; q++)
                if (b->tree[now->node[q]].key == prev->tree[nd->parent].key)
                    quiet = Objects_Quiet(now->of[q], nd->bytes);
        }
        if (nd->opened && !quiet) {
            b32 open = b_false;
            for (u32 q = 0; q < b->tree_count; q++)
                open = open || (b->tree[q].opened && b->tree[q].key == nd->key);
            quiet = !open;
        }
        if (quiet)
            b->sight[b->sight_count++] = nd->key;
    }
}

b32 Types_ViewChanges(Build const *b, Visible const *vis) {
    ArenaTemp t = ScratchGet(0, 0);
    u8 *said = said_nodes(t.arena, b, vis);
    b32 differs = b_false;
    u32 wanted = 0, there = 0;
    for (u32 way = 0; way < 2; way++) {
        String8 id = way ? vis->read : vis->sel;
        ObjectId object;
        if (!Types_ObjectOf(id, &object) || node_find(b, id) == ~0u || (way && Str8Match(id, vis->sel)))
            continue;
        wanted++;
        for (u32 i = 0; i < b->tree_count; i++)
            there += b->tree[i].kind == N_Object && Str8Match(b->tree[i].id, id);
    }
    u32 objects = 0;
    for (u32 i = 0; i < b->tree_count && !differs; i++) {
        objects += b->tree[i].kind == N_Object;
        differs = said[i] != b->tree[i].promoted;
    }
    differs = differs || wanted != there || objects != there;
    /* another object chosen: its lines are others */
    differs = differs || (b->kept && b->kept->chosen.drawn_of != (Map_OfOne(vis->sel) ? Str8Hash(vis->sel) : 0));
    /* others near than those that show their objects? */
    u32 room = OPEN_TYPES; /* (for thousands, what the types leave of it) */
    for (u32 kind = N_Type; !differs; kind = N_Thousand) {
        u32 at[OPEN_TYPES], open = 0;
        u32 n = room ? near_boxes(b, kind == N_Type ? said : 0, vis, kind, kind == N_Type ? OPEN_TYPES : room, at) : 0;
        for (u32 i = 0; i < n; i++)
            differs = differs || !b->tree[at[i]].opened;
        for (u32 i = 0; i < b->tree_count; i++)
            open += b->tree[i].kind == kind && b->tree[i].opened;
        differs = differs || open != n;
        for (u32 i = 0; i < n && kind == N_Type; i++)
            room -= !splits(b->kept, &b->kept->rows[b->tree[at[i]].type].is);
        if (kind == N_Thousand)
            break;
    }
    ScratchRelease(t);
    return differs;
}

/* ---- the build ---- */

/* for a layer, whose legend has numbers and no units: its line says that they are KB */
internal u64 kilobytes(u64 bytes) {
    return Map_Rounded(Max(bytes / 1024, 1ull), 1);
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

internal TypesKept *types_kept(Map *map) {
    if (!map->types) {
        map->types = PushStruct(map->keep, TypesKept);
        map->types->lines = PushStruct(map->keep, TypesKept);
        map->types->said_in[0] = ArenaAlloc(GB(4));
        map->types->said_in[1] = ArenaAlloc(GB(4));
    }
    return map->types;
}

String8 Types_Unwalked(Map *map, Look const *look, Memory *memory) {
    u32 allocator;
    Runtime const *rt = Look_TypesOf(look, &allocator);
    if (!rt || !rt->walk || rt->also_malloc)
        return Str8(0, 0);
    for (u32 i = 0; i < look->count; i++)
        if (look->chunks[i].allocator == allocator)
            return Str8(0, 0);
    TypesKept *k = types_kept(map);
    types_ask(map, k, look, memory);
    return k->never;
}

b32 Types_SitesToo(Map *map, Look const *look, Memory *memory) {
    /* (a shape is of chunks, and debug info's types are: those have call sites) */
    u32 allocator;
    Runtime const *rt = Look_TypesOf(look, &allocator);
    if (look->reach || !rt || !rt->places)
        return b_false;
    TypesKept *k = types_kept(map);
    types_ask(map, k, look, memory);
    return !k->never.size && (k->answered || (memory->live && look->alive));
}

/* the node each chunk is in, of its type or of C's call site, 0: none; of what a runtime made nothing is known by its chunks.
 * is: of which chunks, by chunk; 0: of all */
internal u32 *nodes_of_chunks(TypesKept *k, Build const *b, Look const *look, Proc *p, u8 const *is, Arena *arena) {
    u32 *node_of = PushArray(arena, u32, look->count + 1);
    if (!k->answered || !p)
        return node_of;
    ArenaTemp t = ScratchGet(&arena, 1);
    TypeSource from;
    b32 debug = k->of_malloc && Source_Of(look, p, t.arena, &from);
    u32 *of_site = PushArray(t.arena, u32, look->site_count + 1);
    for (u32 i = 1; i < b->tree_count; i++)
        for (u32 s = 0; s < look->site_count && Str8HasPrefix(b->tree[i].id, Str8Lit("site-")); s++)
            if (Str8Match(look->sites[s].name, Str8Skip(b->tree[i].id, 5)))
                of_site[s] = i;
    Arena *said = ArenaAlloc(MB(64));
    for (u32 i = 0; i < look->count; i++) {
        if (is && !is[i])
            continue;
        node_of[i] = of_site[look->site[i]];
        if (debug) {
            String8 key = Source_KeyOf(&from, look->chunks[i].addr);
            if (!key.size) {
                ArenaClear(said);
                key = Str8F(said, "?/%.*s", Str8Expand(look->sites[look->site[i]].name));
            }
            u64 hash = Str8Hash(key);
            u32 row = row_known(k, hash) ? *row_slot(k, hash) - 1 : ~0u;
            node_of[i] = row < b->row_count ? b->node_of_row[row] : 0;
        }
    }
    ArenaRelease(said);
    ScratchRelease(t);
    return node_of;
}

/* The bytes of some chunks, into their nodes. Where all that came by some calls are among them, it goes by the calls: the types are of a
 * moment of their own, and a program that goes on may have replaced each of these chunks since */
internal void chunks_sum(TypesKept *k, Build const *b, Look const *look, Proc *p, u8 const *is, u64 *of_node) {
    if (!is)
        return;
    ArenaTemp t = ScratchGet(0, 0);
    u8 *one_by_one = PushArray(t.arena, u8, look->count + 1);
    MemCopy(one_by_one, is, look->count);
    TypeSource from;
    TypeStack *stacks = 0;
    u32 count = k->answered && k->of_malloc && p && Source_Of(look, p, t.arena, &from)
                    ? Source_Stacks(&from, t.arena, &stacks)
                    : 0;
    if (count) {
        enum {
            Some = 1,
            Others = 2
        };
        u32 most = 0;
        for (u32 i = 0; i < look->count; i++)
            most = Max(most, look->chunks[i].allocator ? 0 : look->chunks[i].stack + 1);
        u8 *of = PushArray(t.arena, u8, most + 1);
        for (u32 i = 0; i < look->count; i++)
            if (!look->chunks[i].allocator)
                of[look->chunks[i].stack] |= is[i] ? Some : Others;
        for (u32 i = 0; i < look->count; i++)
            one_by_one[i] = is[i] && (look->chunks[i].allocator || of[look->chunks[i].stack] != Some);
        for (u32 i = 0; i < count; i++) {
            u64 hash = Str8Hash(stacks[i].key);
            u32 row = stacks[i].stack < most && of[stacks[i].stack] == Some && row_known(k, hash)
                          ? *row_slot(k, hash) - 1
                          : ~0u;
            if (row < b->row_count)
                of_node[b->node_of_row[row]] += stacks[i].bytes;
        }
    }
    u32 const *node_of = nodes_of_chunks(k, b, look, p, one_by_one, t.arena);
    for (u32 i = 0; i < look->count; i++)
        if (node_of[i])
            of_node[node_of[i]] += look->chunks[i].size;
    ScratchRelease(t);
}

u32 Types_ChunksIn(Map *map, Proc *p, Arena *arena, String8 id, u32 *out) {
    Build const *b = &map->builds[map->cur];
    u32 count = 0;
    if (!map->types || !b->by_type || !b->look)
        return 0;
    ArenaTemp t = ScratchGet(&arena, 1);
    u8 *under = PushArray(t.arena, u8, b->tree_count + 1);
    b32 any = b_false;
    for (u32 i = 1; i < b->tree_count; i++) { /* (a box stands before those in it) */
        under[i] = Str8Match(b->tree[i].id, id) || (b->tree[i].parent < i && under[b->tree[i].parent]);
        any = any || under[i];
    }
    if (any) {
        u32 const *node_of = nodes_of_chunks(map->types, b, b->look, p, 0, t.arena);
        for (u32 i = 0; i < b->look->count; i++)
            if (under[node_of[i]])
                out[count++] = i;
    }
    ScratchRelease(t);
    return count;
}

u32 Types_Shares(Map *map, Proc *p, Arena *arena, u8 const *here, u8 const *through, BoxShare **out) {
    Build const *b = &map->builds[map->cur];
    u32 count = b->box_count, n = 0;
    *out = PushArray(arena, BoxShare, count + 1);
    if (!map->types || !count)
        return 0;
    ArenaTemp t = ScratchGet(&arena, 1);
    u64 *of[2] = { PushArray(t.arena, u64, count + 1), PushArray(t.arena, u64, count + 1) };
    chunks_sum(map->types, b, b->look, p, here, of[0]);
    chunks_sum(map->types, b, b->look, p, through, of[1]);
    for (u32 i = count; i-- > 1;)
        for (u32 way = 0; way < 2; way++)
            of[way][b->tree[i].parent] += of[way][i];
    for (u32 i = 1; i < count; i++)
        if (of[0][i] || of[1][i])
            (*out)[n++] = (BoxShare){ b->tree[i].id, of[0][i], of[1][i], b->box_bytes[i] };
    ScratchRelease(t);
    return n;
}

u32 Types_LineBoxes(Map *map, Arena *arena, LineBox **out) {
    Build const *b = &map->builds[map->cur];
    TypesKept const *k = map->types;
    u32 n = 0;
    *out = 0;
    if (!b->by_type || !b->by_site || !b->line_of || !k)
        return 0;
    *out = PushArray(arena, LineBox, k->all_made.count + 1);
    for (u32 i = 0; i < k->all_made.count; i++)
        if (b->line_of[i] && k->all_made.places[i].count)
            (*out)[n++] = (LineBox){ k->lines->rows[b->line_of[i] - 1].is.key, &k->all_made.places[i] };
    return n;
}

u32 Types_DeclaredBoxes(Map *map, Proc *p, Arena *arena, TypeBox **out) {
    Build const *b = &map->builds[map->cur];
    TypesKept *k = map->types;
    TypeSource from;
    TypeDeclared *all;
    *out = 0;
    ArenaTemp t = ScratchGet(&arena, 1);
    b32 can = k && b->by_type && b->look && k->answered && k->of_malloc && p && Source_Of(b->look, p, t.arena, &from);
    u32 count = can ? Source_Declared(&from, t.arena, &all) : 0, n = 0;
    *out = PushArray(arena, TypeBox, count + 1);
    for (u32 i = 0; i < count; i++) {
        u64 hash = Str8Hash(all[i].key);
        u32 row = row_known(k, hash) ? *row_slot(k, hash) - 1 : ~0u,
            node = row < b->row_count ? b->node_of_row[row] : 0;
        /* (a small one may be in a box with others) */
        if (node && Str8HasPrefix(b->tree[node].id, Str8Lit("type/")))
            (*out)[n++] = (TypeBox){ b->tree[node].id, all[i].at };
    }
    ScratchRelease(t);
    return n;
}

u32 Types_FilesNamed(Map const *map, String8 const **out) {
    *out = map->types ? map->types->files : 0;
    return map->types ? map->types->file_count : 0;
}

b32 Types_OfRuntime(Map *map) {
    return map->types && map->builds[map->cur].by_type && !map->types->of_malloc;
}

b32 Types_IsFile(String8 named) {
    return named.size && named.str[0] != '<';
}

/* those that are named now, beside the ones before */
internal void files_named(Map *map, TypesKept *k) {
    for (u32 i = 0; i < k->all_made.count; i++) {
        HeapPlace const *at = &k->all_made.places[i];
        b32 known = !at->line || !Types_IsFile(at->file) || k->file_count == FILES_NAMED;
        for (u32 f = k->file_count; f-- > 0 && !known;)
            known = Str8Match(k->files[f], at->file);
        if (known)
            continue;
        if (!k->files)
            k->files = PushArray(map->keep, String8, FILES_NAMED);
        k->files[k->file_count++] = Str8Copy(map->keep, at->file);
    }
}

b32 Types_Build(Map *map, Look *look, Memory *memory, Visible const *vis, b32 by_site) {
    u64 t0 = Map_Clock();
    TypesKept *k = types_kept(map);
    types_ask(map, k, look, memory);

    Build *prev = &map->builds[map->cur];
    map->cur ^= 1;
    Build *b = &map->builds[map->cur];
    Arena *arena = b->arena;
    b->look = Look_Keep(look);
    Build_LetIndexGo(prev);
    b->by_type = b_true;
    b->by_site = by_site;
    b->live_bytes = look->stats.live_bytes;
    ArenaTemp aside = ScratchGet(&arena, 1);

    /* what there is, as a tree */
    Tree tree = { .arena = aside.arena };
    u32 *item_of_row = PushArray(aside.arena, u32, k->count + 1);
    if (k->answered) {
        TypeSource from;
        if (by_site && memory->live && look->alive && Source_Of(look, memory->live, aside.arena, &from))
            if (places_ask(&k->all_made, &from, Str8(0, 0), LINES_ASKED)) {
                files_named(map, k);
                if (k->said.counted)
                    places_weigh(k);
            }
        tree_make(map, &tree, k, item_of_row, by_site ? look : 0);
        own_bigger(k, &tree);
        parts_make(b, k);
    } else {
        tree_add(&tree, (Item){ .id = Str8Lit("."), .what = Str8Lit("program"), .row = -1 });
    }
    {
        String8 elsewhere = k->of_malloc ? Source_Elsewhere(look, aside.arena) : Str8(0, 0);
        b->old = k->answered ? types_old(k, look, arena) : Str8(0, 0);
        String8 old = types_old_text(k, b->old, look->alive, arena);
        String8 how = look->held ? Str8Lit(", ended") : look->alive ? Str8(0, 0) : Str8Lit(", gone");
        tree.items[0].name =
            Str8F(arena, "%.*s (pid %d%.*s)  %.*s", Str8Expand(look->name), look->pid, Str8Expand(how),
                  Str8Expand(k->never.size    ? k->never
                             : elsewhere.size ? elsewhere
                             : !k->answered   ? (k->working ? Str8F(arena, "its heap is being read: %u %%", k->working)
                                                            : types_waited(k))
                             : !b->resident   ? Str8F(arena, "by type%.*s", Str8Expand(old))
                                              : Str8F(arena, "%.*s in memory%.*s",
                                                      Str8Expand(size_text(arena, b->resident)), Str8Expand(old))));
        if (look->left_out.size)
            tree.items[0].name = Str8F(arena, "%.*s; %.*s", Str8Expand(tree.items[0].name), Str8Expand(look->left_out));
        /* (how the boxes are to be read, once for all of them) */
        String8 parts = parts_text(aside.arena, b);
        String8 told = by_site ? k->all_made.told : k->said.told;
        if (k->said.link_count == HEAP_LINKS_MOST)
            told =
                Str8F(aside.arena,
                      "%.*s%s Which type leads to which is told only of the first 65,536 pairs of types that were met.",
                      Str8Expand(told), told.size && told.str[told.size - 1] == '.' ? "" : ".");
        if (parts.size)
            tree.items[0].label = Str8F(aside.arena, "%.*s. The number after an x is how many of it there are. %.*s",
                                        Str8Expand(parts), Str8Expand(told));
        Runtime const *untyped = k->of_malloc ? Source_Untyped(look) : 0;
        if (untyped)
            tree.items[0].label = Str8F(aside.arena,
                                        "Only what C code got from malloc: %s's own heap can't be told by type (by "
                                        "address, g, it is there). %.*s",
                                        untyped->language, Str8Expand(tree.items[0].label));
    }

    /* its nodes: each one's children side by side, in their order */
    u32 count = tree.count;
    TNode *nodes = PushArray(arena, TNode, count + 3); /* (and the objects the reader is with) */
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
        nd->by_content = !i;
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
    b->row_count = k->count;
    b->node_of_row = PushArray(arena, u32, k->count + 1);
    for (u32 r = 0; r < k->count && k->answered; r++)
        b->node_of_row[r] = item_of_row[r] != ~0u ? tree.items[item_of_row[r]].node : 0;
    /* bytes and names from the types up: a box says what is in it */
    u64 *bytes = PushArray(arena, u64, count + 1);
    b->box_bytes = bytes;
    b->box_count = count;
    u64 *weighs = PushArray(aside.arena, u64, count + 1), *holds = PushArray(aside.arena, u64, count + 1);
    for (u32 i = count; i-- > 0;) {
        Item *item = &tree.items[item_of[i]];
        TNode *nd = &nodes[i];
        bytes[i] += item->bytes;
        weighs[i] += item->weighs;
        holds[i] += item->holds;
        if (i)
            bytes[nd->parent] += bytes[i], weighs[nd->parent] += weighs[i], holds[nd->parent] += holds[i];
        if (i && !item->leaf)
            nd->name =
                Str8F(arena, "%.*s  %.*s%.*s", Str8Expand(item->name), Str8Expand(size_text(aside.arena, bytes[i])),
                      Str8Expand(holds_text(aside.arena, bytes[i], holds[i])));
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
    b32 compare = prev->by_type && prev->by_site == by_site && prev->tree_count && k->since;
    b->kept = k;
    NearNow near = near_make(k, b, look, memory, arena, said, vis, 3);
    nodes = b->tree;
    for (u32 i = 0; i < near.count; i++) { /* in the type's own box: of how many it can't be told */
        u32 unsure = near.of[i]->unsure, node = near.node[i];
        if (!unsure || nodes[node].kind != N_Type)
            continue;
        Item *item = &tree.items[item_of[node]];
        item->label =
            Str8F(aside.arena, "%.*s%sOf %.*s it can't be told if they are new or changed.", Str8Expand(item->label),
                  item->label.size ? " " : "", Str8Expand(number_text(aside.arena, unsure)));
        nodes[node].hash = hash_text(arena, nodes[node].name, item->label, Str8(0, 0));
    }
    for (u32 i = 0; i < count; i++) {
        u64 most = (u64)THOUSANDS_MOST * OPEN_GROUP;
        if (nodes[i].kind != N_Type || !nodes[i].opened || k->rows[nodes[i].type].is.count <= most)
            continue;
        Item *item = &tree.items[item_of[i]];
        item->label = Str8F(aside.arena, "%.*s%sThe first %.*s of them are shown.", Str8Expand(item->label),
                            item->label.size ? " " : "", Str8Expand(number_text(aside.arena, most)));
        nodes[i].hash = hash_text(arena, nodes[i].name, item->label, Str8(0, 0));
    }
    b->marks = PushArray(arena, Mark, b->tree_count + 1);
    b->sight = PushArrayNoZero(arena, u64, (usize)b->tree_count + prev->tree_count + 16);
    near_marks(b, prev, &near, compare);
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
    /* the objects the reader is with: each in its type's box, which is open then */
    u32 *with = PushArray(aside.arena, u32, b->tree_count + 3); /* by node: it has one */
    for (u32 way = 0; way < 2 && vis; way++) {
        String8 id = way ? vis->read : vis->sel;
        ObjectId object;
        u32 in = Types_ObjectOf(id, &object) && !(way && Str8Match(id, vis->sel)) ? node_find(b, id) : ~0u;
        if (in == ~0u || in >= count || !said[in])
            continue;
        TNode *nd = &nodes[b->tree_count++], *box = &nodes[in];
        nd->kind = N_Object;
        nd->parent = in;
        nd->id = Str8Copy(arena, id);
        nd->key = Str8Hash(nd->id);
        nd->type = box->type;
        nd->promoted = b_true;
        nd->name = Str8Lit("this one");
        /* what it says itself: asked once, when it first comes */
        b32 asked = b_false;
        for (u32 i = 0; i < ArrayCount(k->said_of); i++)
            asked = asked || k->said_of[i].hash == nd->key;
        TypeSource from;
        if (!asked && Source_Of(look, memory->live, aside.arena, &from) && from.value_at) {
            HeapObject one = { 0 };
            b32 there = Source_ValueAt(&from, aside.arena, object.key, object.addr, object.mark, object.when, &one);
            Types_ObjectSays(map, nd->id, there ? one.says : Str8(0, 0), one.size);
        }
        for (u32 i = 0; i < ArrayCount(k->said_of); i++)
            if (k->said_of[i].hash == nd->key) {
                nd->object_size = k->said_of[i].size;
                if (k->said_of[i].len)
                    nd->name = Str8Copy(arena, Str8(k->said_of[i].text, k->said_of[i].len));
            }
        nd->hash = hash_text(arena, nd->name, nd->id, Str8(0, 0));
        /* where: in its type's box, beside the other one that is followed; and if that shows its objects, on its own there. (It is known by
         * that from then on, wherever it is moved) */
        Followed *is = &k->with[way];
        u32 own = ~0u, thousand = ~0u;
        for (u32 q = count; box->opened && q < b->tree_count - 1 && own == ~0u; q++) {
            if (nodes[q].kind == N_Thousand && nodes[q].parent == in && is->group && nodes[q].line0 == is->group)
                thousand = q;
            if (nodes[q].kind != N_Box || (nodes[q].parent != in && nodes[q].parent != thousand))
                continue;
            OpenType const *of = 0;
            ObjectBox const *one = is->boxed ? 0 : Objects_Find(&k->open, nodes[q].id, &of);
            if (is->boxed ? nodes[q].bytes == is->serial : one && one->addr == is->addr && one->when == is->when)
                own = q;
        }
        is->lost = box->opened && own == ~0u;
        if (own != ~0u) {
            is->boxed = b_true;
            is->serial = nodes[own].bytes;
        }
        nd->parent = own != ~0u ? own : thousand != ~0u ? thousand : in;
        TNode *around = &nodes[nd->parent];
        b32 second = with[nd->parent]++ != 0;
        f64 x = second ? 0.52 : 0.04, y = 0.4, w = 0.44, h = 0.5;
        if (own != ~0u)
            x = 0.05, y = 0.1, w = 0.9, h = 0.8;
        else if (around->opened) /* (nobody knows which of them it is: beside the name, where none of them lies) */
            x = second ? 0.5 : 0.75, y = 0.02, w = 0.23, h = 0.12;
        nd->w = around->w * w, nd->h = around->h * h;
        nd->rx = around->w * x, nd->ry = around->h * y;
        nd->x = around->x + nd->rx, nd->y = around->y + nd->ry;
        b->sight[b->sight_count++] = nd->key;
        b->sight[b->sight_count++] = box->key;
    }
    /* (and those it was with before go without a word) */
    for (u32 i = 0; i < prev->tree_count && prev->by_type; i++)
        if (prev->tree[i].kind == N_Object)
            b->sight[b->sight_count++] = prev->tree[i].key;
    Sort(b->sight, b->sight_count, sizeof(u64), number_cmp, 0);

    /* what was chosen in another grain: of how many bytes of each box it is */
    u64 *lit = PushArray(aside.arena, u64, count + 1);
    chunks_sum(k, b, look, memory->live, Map_LitChunks(map, aside.arena, look), lit);
    for (u32 i = count; i-- > 1;)
        lit[nodes[i].parent] += lit[i];

    /* the index */
    Out o = OutMake();
    OutStr(&o, Str8Lit("lopan\t1\n"));
    GrowNow grow = Grow_Begin(map, look->serial);
    u32 said_memory = 0, said_growing = 0, said_spread = 0;
    /* (a type's own bytes are watched by themselves, too: what it holds is an estimate, and goes up and down) */
    u64 const alone = 0x9e3779b97f4a7c15ull;
    b->regions = PushArray(arena, MapRegion, count + 1);
    for (u32 i = 0; i < count; i++) {
        TNode *nd = &nodes[i];
        Item *item = &tree.items[item_of[i]];
        /* (what isn't said goes on being watched) */
        if (i && !k->fresh && (item->row >= 0 || item->line || !item->leaf)) /* (what was just made is no growth) */
            Grow_Hold(map, &grow, nd->key, weighs[i]);
        if (i && !k->fresh && item->own && item->row >= 0)
            Grow_Hold(map, &grow, nd->key ^ alone, item->bytes);
        if (item->leaf && item->bytes) {
            MapRegion *rg = &b->regions[b->region_count++];
            rg->id = nodes[stands_for(b, i)].id;
            rg->name = nd->name;
            String8 name = item->row >= 0 ? k->rows[item->row].is.name
                           : item->line   ? k->lines->rows[item->line - 1].is.name
                                          : item->name;
            rg->short_name = Str8Copy(arena, Str8PrefixUtf8(name, 12));
            rg->bytes = item->bytes;
            rg->chunks = item->row >= 0 ? (u32)Min(k->rows[item->row].is.count, (u64)~0u)
                         : item->line   ? (u32)Min(k->lines->rows[item->line - 1].is.count, (u64)~0u)
                                        : item->chunks;
        }
        if (!said[i])
            continue;
        OutStr(&o, Str8Lit("n\t"));
        OutField(&o, nd->id);
        OutStr(&o, Str8Lit("\t"));
        if (i)
            OutField(&o, nodes[nd->parent].id);
        OutF(&o, "\t%s\t%.*s\t0\t0\t", item->leaf && !with[i] && !nd->opened ? "file" : "dir", Str8Expand(nd->hash));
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
        OutF(&o, "\t%.2f\t%.2f\t%.2f\t%.2f\t%.2f\t0\t0\n", x, y, nd->w, nd->h,
             nd->opened   ? nd->h * 0.15
             : with[i]    ? nd->h * 0.3
             : item->leaf ? 0
                          : nd->head);
        if (!i)
            continue;
        Lit_Say(&o, nd->id, lit[i], bytes[i]);
        if (bytes[i] + holds[i]) {
            Layer_Value(&o, nd->id, "memory", kilobytes(bytes[i] + holds[i]));
            said_memory++;
        }
        if (item->row >= 0 && k->rows[item->row].tight.count > 1) {
            Layer_Value(&o, nd->id, "spread", Spread_Layer(&k->rows[item->row].tight));
            said_spread++;
        }
        /* (a room is no type: that the runtime keeps more for later is no growth of the program's) */
        if (item->row >= 0 || item->line || !item->leaf) {
            u64 gained = grow.known ? Grow_Gained(map, nd->key) : 0;
            if (grow.known && item->own && item->row >= 0)
                gained = Max(gained, Grow_Gained(map, nd->key ^ alone));
            if (gained >= GREW_LEAST) {
                Layer_Value(&o, nd->id, "growing", kilobytes(gained));
                said_growing++;
            }
        }
        if (item->line) {
            OutStr(&o, Str8Lit("a\t"));
            OutField(&o, nd->id);
            OutStr(&o, Str8Lit("\ttabs\t"));
            if (item->pages)
                object_tabs(&o, item->pages);
            OutStr(&o, Str8Lit(TAB_LINE "\\t1\\t\\ttint\n"));
        } else if (item->pages) {
            OutStr(&o, Str8Lit("a\t"));
            OutField(&o, nd->id);
            OutStr(&o, Str8Lit("\ttabs\t"));
            object_tabs(&o, item->pages);
            OutStr(&o, Str8Lit("\n"));
        } else if (item->chunks) {
            OutStr(&o, Str8Lit("a\t"));
            OutField(&o, nd->id);
            OutStr(&o, Str8Lit("\ttabs\t"));
            chunk_tabs(&o, item->bytes, item->chunks);
            OutStr(&o, Str8Lit("\n"));
        }
        if (item->row >= 0) {
            OutStr(&o, Str8Lit("a\t"));
            OutField(&o, nd->id);
            HeapType const *is = &k->rows[item->row].is;
            OutStr(&o, Str8Lit("\ttabs\t"));
            if (is->chunks)
                chunk_tabs(&o, is->bytes, is->chunks);
            else if (k->values && is->count && is->kind != Type_Unknown)
                object_tabs(&o, pages_of(is->count));
            OutStr(&o, Str8Lit(TAB_TYPE "\\t1\\t\\ttint"));
            OutStr(&o, map->halts && is->chunks ? Str8Lit("\\n" TAB_HALT "\\t1\\t\\ttint\n") : Str8Lit("\n"));
        }
    }
    for (u32 i = count; i < b->tree_count; i++) {
        TNode const *nd = &nodes[i];
        OutStr(&o, Str8Lit("n\t"));
        OutField(&o, nd->id);
        OutStr(&o, Str8Lit("\t"));
        OutField(&o, nodes[nd->parent].id);
        OutF(&o, "\t%s\t%.*s\t0\t0\t",
             nd->opened || with[i]    ? "dir"
             : nd->kind == N_Thousand ? "file"
                                      : "object",
             Str8Expand(nd->hash));
        OutField(&o, nd->name);
        OutStr(&o, Str8Lit("\na\t"));
        OutField(&o, nd->id);
        if (nd->kind == N_Thousand) {
            u64 before = (u64)(nd->line0 - 1) * OPEN_GROUP, all = Max(k->rows[nd->type].is.count, before + 1);
            OutStr(&o, Str8Lit("\twhat\ta thousand of them\na\t"));
            OutField(&o, nd->id);
            OutStr(&o, Str8Lit("\ttabs\t"));
            object_tabs(&o, pages_of(Min(all - before, (u64)OPEN_GROUP)));
            OutStr(&o, Str8Lit("\nb\t"));
        } else {
            OutStr(&o, Str8Lit("\twhat\tone object\na\t"));
            OutField(&o, nd->id);
            /* (the pages that its type's have for each of them: malloc's all of it, a runtime's its first) */
            u64 pages = nd->type >= 0 && k->rows[nd->type].is.chunks
                            ? Max(((u64)nd->object_size + PAGE_BYTES - 1) / PAGE_BYTES, 1ull)
                            : 1;
            OutF(&o, "\ttabs\t" TAB_BYTES "\\t%llu\\t\\tpanel tint parts\nb\t", (unsigned long long)pages);
        }
        OutField(&o, nd->id);
        OutF(&o, "\t%.3f\t%.3f\t%.3f\t%.3f\t%.3f\t0\t0\n", map->relative ? nd->rx : nd->x,
             map->relative ? nd->ry : nd->y, nd->w, nd->h,
             nd->opened                          ? nd->h * 0.15
             : with[i] && nd->kind == N_Thousand ? nd->h * 0.3
             : with[i]                           ? nd->h * 0.05
                                                 : 0);
    }
    OutStr(&o,
           Str8Lit("a\t.\tlayer:memory\ttint\n"
                   "a\t.\tlayer-about:memory\tHow much each type has, in KB; of the program's own, with what is held "
                   "through them.\n"
                   "a\t.\tlayer-low:memory\tfew bytes\n"
                   "a\t.\tlayer-high:memory\tthe most\n"
                   "a\t.\tlayer:growing\ttint\n"
                   "a\t.\tlayer-low:growing\tgrew a little\n"
                   "a\t.\tlayer-high:growing\tgrew the most\n"));
    if (grow.known)
        OutF(&o,
             "a\t.\tlayer-about:growing\tWhat gained memory over the last %llu s and kept it, in KB. The program's own "
             "types with "
             "what they hold; of the libraries' what nothing of the program's holds.\n",
             (unsigned long long)(Min(grow.over_ms, (u64)60000) / GROW_STEP * GROW_STEP / 1000));
    else
        OutStr(&o, Str8Lit("a\t.\tlayer-about:growing\tWhat gained bytes and kept them. Not known yet: watched "
                           "for under five seconds.\n"));
    Map_RootTabs(map, &o);
    Map_RootPaths(map, &o, look);
    OutF(&o, "a\t.\tlayer-ran:memory\t%u\na\t.\tlayer-ran:growing\t%u\n", said_memory, said_growing);
    if (said_spread) {
        OutStr(&o, Str8Lit(LAYER_SPREAD));
        OutF(&o, "a\t.\tlayer-ran:spread\t%u\n", said_spread);
    }
    /* the links, between the nodes that stand for their types now; those between the same two are one */
    u32 links = 0, link_room = k->answered ? k->said.link_count : 0;
    struct {
        u64 pair, count;
    } *lines = PushArray(aside.arena, __typeof__(*lines), link_room + 1);
    for (u32 i = 0; i < link_room; i++) {
        HeapTypeLink const *l = &k->said.links[i];
        if (!link_holds(k, l))
            continue;
        u32 from_item = item_of_row[k->row_of[l->from]], to_item = item_of_row[k->row_of[l->to]];
        if (from_item == ~0u || to_item == ~0u)
            continue; /* (of what was only just made) */
        u32 from = stands_for(b, tree.items[from_item].node), to = stands_for(b, tree.items[to_item].node);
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
    chosen_read(k, b, look, memory, vis);
    chosen_lines(k, b, &o, vis);
    Build_Say(b, o);
    Sort(b->regions, b->region_count, sizeof(MapRegion), region_most, 0);
    b->nodes = count;

    Hash h = HashBytes(b->index);
    b32 changed = !MemMatch(h.b, map->last.b, sizeof(h.b));
    map->last = h;
    map->last_ms = Map_Clock() - t0;
    ScratchRelease(aside);
    Build_LetGo(prev);
    return changed;
}

internal int link_most(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    TypeEnd const *x = a, *y = b;
    return x->count != y->count ? (x->count > y->count ? -1 : 1) : Str8Cmp(x->type.key, y->type.key);
}

/* all but its links */
internal void about_row(TypesKept const *k, u32 row, TypeAbout *out) {
    MemZero(out, sizeof(*out));
    out->type = k->rows[row].is;
    out->holds = k->rows[row].holds;
    out->counted = k->said.counted;
    out->values_told = k->said.values_told;
    out->holds_known = k->said.holds_known;
    out->by_file = k->said.by_file;
}

b32 Types_Known(Map const *map, String8 key, HeapType *out) {
    TypesKept *k = map->types;
    u64 hash = Str8Hash(key);
    if (!k || !row_known(k, hash))
        return b_false;
    *out = k->rows[*row_slot(k, hash) - 1].is;
    return b_true;
}

/* so many of the type are in the box, of those that places are counted of: what was just made is not */
internal void of_place(TypePage *page, u64 count) {
    page->of_place = b_true;
    page->about.type.count = count;
    page->about.type.young_count = page->about.type.young_bytes = 0;
}

b32 Types_PageOf(Map *map, Arena *arena, String8 id, u64 k, TypePage *out) {
    Build const *b = &map->builds[map->cur];
    MemZero(out, sizeof(*out));
    if (!k || !b->by_type)
        return b_false;
    if (Types_About(map, arena, id, &out->about)) {
        out->first = (k - 1) * OBJECTS_ROWS;
        TNode const *nd = &b->tree[node_find(b, id)];
        if (nd->kind == N_Thousand) {
            if (out->first >= OPEN_GROUP)
                return b_false;
            out->first += (u64)(nd->line0 - 1) * OPEN_GROUP;
        }
        return out->first < Max(out->about.type.count, 1ull);
    }
    TypesKept *kept = map->types;
    if (!kept || !b->line_of || node_find(b, id) == ~0u)
        return b_false;
    u64 hash = Str8Hash(id), page = k - 1;
    u32 line = row_known(kept->lines, hash) ? *row_slot(kept->lines, hash) : 0;
    /* a line's: what it made of each type, as `made` lists them */
    for (u32 i = 0; i < kept->all_made.count && line; i++) {
        HeapPlace const *at = &kept->all_made.places[i];
        if (b->line_of[i] != line)
            continue;
        if (page < pages_of(at->count)) {
            about_row(kept, *row_slot(kept, Str8Hash(at->key)) - 1, &out->about);
            of_place(out, at->count);
            out->place = at->id;
            out->first = page * OBJECTS_ROWS;
            return b_true;
        }
        page -= pages_of(at->count);
    }
    /* or those of no line, as its label lists them */
    for (u32 r = 0; r < b->kept_rows; r++) {
        if (b->unplaced_in[r] != hash)
            continue;
        if (page < pages_of(b->unplaced[r])) {
            about_row(kept, r, &out->about);
            of_place(out, b->unplaced[r]);
            out->first = page * OBJECTS_ROWS;
            return b_true;
        }
        page -= pages_of(b->unplaced[r]);
    }
    return b_false;
}

b32 Types_About(Map *map, Arena *arena, String8 id, TypeAbout *out) {
    Build const *b = &map->builds[map->cur];
    TypesKept const *k = map->types;
    u32 node = b->by_type ? node_find(b, id) : ~0u;
    if (node == ~0u || b->tree[node].type < 0 || !k)
        return b_false;
    u32 row = (u32)b->tree[node].type;
    about_row(k, row, out);
    u32 *node_of = PushArray(arena, u32, k->count + 1); /* (0, the program: a type without a box) */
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
            ends[count++] =
                (TypeEnd){ k->rows[other].is, node_of[other] ? b->tree[stands_for(b, node_of[other])].id : Str8(0, 0),
                           l->count };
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

MapEnd Map_TypesEnd(Map const *map) {
    return map->types && map->builds[map->cur].by_type ? map->types->end : MapEnd_None;
}

b32 Map_TypesRead(Map const *map) {
    return map->types && map->types->answered && map->builds[map->cur].by_type;
}

String8 Map_TypesOld(Map const *map) {
    return map->builds[map->cur].old;
}

String8 Types_Tight(Arena *arena, Spread const *s, b32 moves) {
    u32 loose = Spread_Layer(s);
    if (s->count < 2 || loose <= 100)
        return Str8(0, 0);
    return Str8F(arena, "On %.*s cache lines, %.*s would do side by side: %u.%u times as many%s.",
                 Str8Expand(Types_Number(arena, s->lines)), Str8Expand(Types_Number(arena, s->lines_least)),
                 loose / 100, loose / 10 % 10, moves ? ", until the next collection" : "");
}

String8 Map_TypesNever(Map *map) {
    return map->types ? map->types->never : Str8(0, 0);
}

String8 Types_ObjectId(Arena *arena, u64 addr, u64 mark, u64 when, u64 place, String8 key) {
    String8 by = place ? Str8F(arena, ".%llx", (unsigned long long)place) : Str8(0, 0);
    return Str8F(arena, "object/%llx.%llx.%llx%.*s/%.*s", (unsigned long long)addr, (unsigned long long)mark,
                 (unsigned long long)when, Str8Expand(by), Str8Expand(key));
}

b32 Types_ObjectOf(String8 id, ObjectId *out) {
    if (!Str8HasPrefix(id, Str8Lit("object/")))
        return b_false;
    String8 rest = Str8Skip(id, 7);
    usize slash = Str8FindByte(rest, '/');
    if (slash == STR8_NOT_FOUND)
        return b_false;
    String8 numbers = Str8Prefix(rest, slash);
    u32 dots = 0;
    for (usize i = 0; i < numbers.size; i++)
        dots += numbers.str[i] == '.';
    if (dots != 2 && dots != 3)
        return b_false;
    out->addr = Str8ToU64(Str8Eat(&numbers, '.'), 16);
    out->mark = Str8ToU64(Str8Eat(&numbers, '.'), 16);
    out->when = Str8ToU64(Str8Eat(&numbers, '.'), 16);
    out->place = Str8ToU64(numbers, 16);
    out->key = Str8Skip(rest, slash + 1);
    return b_true;
}

b32 Types_BoxOf(Map *map, String8 id, ObjectId *out, b32 *gone, b32 *closed) {
    *gone = *closed = b_false;
    if (!map->types || !Str8HasPrefix(id, Str8Lit("box/")))
        return b_false;
    OpenType const *in = 0;
    ObjectBox const *box = Objects_Find(&map->types->open, id, &in);
    *closed = !Objects_Open(&map->types->open, id);
    *gone = !box && !*closed;
    if (box)
        *out = (ObjectId){ .addr = box->addr, .mark = box->mark, .when = box->when, .key = in->key };
    return box != 0;
}

SameHow Types_BoxStill(Map *map, String8 id, TypeSource const *from, HeapObject const *now) {
    OpenType const *in = 0;
    ObjectBox const *box = Objects_Find(&map->types->open, id, &in);
    return box ? Objects_Still(in, box, now, Source_Block(from, now)) : Same_Unsure;
}

u32 Types_Places(Map *map, TypeSource const *from, String8 key, HeapPlace const **out, String8 *told) {
    TypesKept *kept = map->types;
    *told = Str8(0, 0);
    *out = 0;
    if (!kept || !from->places)
        return 0;
    places_ask(&kept->made, from, key, PLACES_MOST);
    *out = kept->made.places;
    *told = kept->made.told;
    return kept->made.all;
}

b32 Types_Line(Map *map, Arena *arena, String8 id, TypeLine *out) {
    Build const *b = &map->builds[map->cur];
    TypesKept const *k = map->types;
    u32 node = b->by_type && b->by_site && Str8HasPrefix(id, Str8Lit("line/")) ? node_find(b, id) : ~0u;
    if (node == ~0u || !k)
        return b_false;
    *out = (TypeLine){ .told = k->all_made.told, .counted = k->said.counted };
    out->made = PushArray(arena, HeapPlace, k->all_made.count + 1);
    out->types = PushArray(arena, HeapType, k->all_made.count + 1);
    String8 module = b->tree[b->tree[node].parent].id;
    for (u32 i = 0; i < k->all_made.count; i++) {
        HeapPlace const *at = &k->all_made.places[i];
        u64 hash = Str8Hash(at->key);
        if (!at->count || !at->line || !row_known((TypesKept *)k, hash) || !Str8Match(line_id(arena, module, at), id))
            continue;
        TypeRow const *row = &k->rows[*row_slot((TypesKept *)k, hash) - 1];
        /* (the same line makes types of other modules, too: those are in their modules' boxes) */
        String8 in = Str8F(arena, "made/%s/%.*s", row->is.whose == Whose_Own ? "own" : "libraries",
                           Str8Expand(row->is.module.size ? row->is.module : Str8Lit("(no module)")));
        if (!Str8Match(in, module))
            continue;
        out->types[out->count] = row->is;
        out->made[out->count++] = *at;
    }
    return out->count > 0;
}

void Types_PageKeep(Map *map, String8 id, u64 k, ObjectRow const *rows, u32 count) {
    TypesKept *kept = map->types;
    if (!kept)
        return;
    kept->page_count = Min(count, (u32)OBJECTS_ROWS);
    MemCopy(kept->page, rows, kept->page_count * sizeof(ObjectRow));
    kept->page_of = Str8Hash(id) + k;
}

ObjectRow const *Types_PageRow(Map *map, String8 id, u64 k, u64 mark, u32 twin) {
    TypesKept const *kept = map->types;
    if (!kept || kept->page_of != Str8Hash(id) + k)
        return 0;
    for (u32 i = 0; i < kept->page_count; i++)
        if (kept->page[i].mark == mark && kept->page[i].twin == twin)
            return &kept->page[i];
    return 0;
}

void Types_ObjectSays(Map *map, String8 id, String8 says, u32 size) {
    TypesKept *k = map->types;
    if (!k)
        return;
    u64 hash = Str8Hash(id);
    u32 at = 0;
    while (at < ArrayCount(k->said_of) && k->said_of[at].hash != hash)
        at++;
    if (at == ArrayCount(k->said_of))
        at = k->said_of_next++ % ArrayCount(k->said_of);
    k->said_of[at].hash = hash;
    k->said_of[at].size = size;
    k->said_of[at].len = (u32)Min(says.size, sizeof(k->said_of[at].text));
    while (k->said_of[at].len && k->said_of[at].len < says.size && (says.str[k->said_of[at].len] & 0xc0) == 0x80)
        k->said_of[at].len--; /* (not through the middle of a letter) */
    MemCopy(k->said_of[at].text, says.str, k->said_of[at].len);
}

void Types_Release(Map *map) {
    if (!map->types)
        return;
    ArenaRelease(map->types->said_in[0]);
    ArenaRelease(map->types->said_in[1]);
    Objects_Release(&map->types->open);
    Chosen_Release(&map->types->chosen);
    if (map->types->made.in)
        ArenaRelease(map->types->made.in);
    if (map->types->all_made.in)
        ArenaRelease(map->types->all_made.in);
    map->types = 0;
}
