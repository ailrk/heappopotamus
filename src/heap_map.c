/*
 * The map: the live chunks as lopan's index (lopan docs/format.md), laid
 * out here, so lopan draws the boxes as given (`layout-given`) and runs no
 * layout of its own.
 *
 *   the program                       dir
 *     regions, or call sites          dir    (the view says which)
 *       buckets of addresses          file   its text: its chunks, one after another
 *         chunks                      chunk  a header, the first bytes, the pointers in it
 *     mappings                        file   (by region only) the rest of its memory: each
 *                                            mapping without chunks, as a box with its name
 *
 * A bucket is a range of addresses, aligned on its size, a power of two:
 * a region's range is halved until no half holds more than BUCKET_MAX
 * chunks. So a bucket keeps its name while what is around it changes.
 *
 * Pointers: every aligned word of a chunk (its first SCAN_MAX bytes) that
 * falls inside a live chunk is a pointer to it, as far as anyone can tell
 * from outside: an edge between the two chunks, and in the text a line
 * with the address, a mention lopan links to the chunk it points to. A
 * number that happens to look like an address is a pointer too, so the
 * mentions are marked as guesses.
 *
 * Boxes, in lopan's units (a character 1 wide, a line 2 high): a chunk is
 * a text leaf, CHUNK_COLS wide; a container has a title strip (HEAD) and
 * its children in columns, in address order, top to bottom and then
 * left to right, as many columns as make it about as wide as a screen.
 */

#define _GNU_SOURCE
#include "heap.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define BUCKET_MAX  32   /* chunks in a bucket at most (unless they sit closer than 16 bytes, which they cannot) */
#define SCAN_MAX    1024 /* bytes of a chunk read for pointers */
#define HEX_BYTES   64   /* shown */
#define PTR_LINES   4    /* pointer lines shown per chunk */
#define CHUNK_COLS  72
#define PAGE_BYTES  4096 /* a page of a chunk unfolded (lopan's `page`): 256 rows of 16 */
#define GAP         2
#define CHANGE_KEEP 10000 /* ms a change is shown as one (lopan's change marks) */

/* lopan's paint classes */
enum {
    Paint_Comment = 1,
    Paint_String,
    Paint_Number,
    Paint_Keyword,
    Paint_Type
};

/* ---- Out ---- */

Out OutMake(void) {
    Out o;
    o.arena = ArenaAlloc(GB(8));
    o.from = ArenaPos(o.arena);
    o.start = (u8 *)ArenaPushAligned(o.arena, 0, 1);
    return o;
}

void OutRelease(Out *o) {
    ArenaRelease(o->arena);
    o->arena = 0;
}

void OutStr(Out *o, String8 s) {
    u8 *p = (u8 *)ArenaPushAligned(o->arena, s.size, 1);
    MemCopy(p, s.str, s.size);
}

void OutF(Out *o, char const *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if ((usize)n < sizeof(buf)) {
        OutStr(o, Str8(buf, n));
        return;
    }
    u8 *p = (u8 *)ArenaPushAligned(o->arena, (usize)n + 1, 1);
    va_start(ap, fmt);
    vsnprintf((char *)p, (usize)n + 1, fmt, ap);
    va_end(ap);
    ArenaPopTo(o->arena, ArenaPos(o->arena) - 1); /* the NUL */
}

void OutField(Out *o, String8 s) {
    for (usize i = 0; i < s.size; i++) {
        u8 c = s.str[i];
        if (c == '\\')
            OutStr(o, Str8Lit("\\\\"));
        else if (c == '\t')
            OutStr(o, Str8Lit("\\t"));
        else if (c == '\n')
            OutStr(o, Str8Lit("\\n"));
        else if (c == '\r')
            OutStr(o, Str8Lit("\\r"));
        else
            OutStr(o, Str8(&s.str[i], 1));
    }
}

String8 OutString(Out *o) {
    return Str8(o->start, ArenaPos(o->arena) - o->from);
}

/* a node's kind of change (lopan's delta `node ID KIND`), most telling first */
enum {
    Kind_None,
    Kind_Grew,
    Kind_Shrank,
    Kind_New,
    Kind_Removed,
    Kind_Written,
    Kind_Busy,
};
global char const *g_kind_words[] = { "", "grew", "shrank", "new", "removed", "written", "busy" };

typedef struct {
    u64 key;
    u64 bytes;
    u8 kind;
} Mark;

internal int mark_key_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = ((Mark const *)a)->key, y = ((Mark const *)b)->key;
    return x < y ? -1 : x > y;
}

internal Mark *mark_find(Mark *marks, u32 n, u64 key) {
    u32 lo = 0, hi = n;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (marks[mid].key < key)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < n && marks[lo].key == key ? &marks[lo] : 0;
}

/* ---- what a build leaves ---- */

/* a bucket: its chunks shown (promoted: text, paint and hunks made), or a
 * summary of them, a line each, made only when lopan asks for it */
typedef struct {
    String8 id, text, paint, hunks;
    b32 summary;
    u32 *chunk_of; /* a summary's chunks (indices into the build's snapshot) */
    u32 count;
    f64 x, y, w, h; /* where it is on the map (absolute), to tell what a view would show */
    b32 promoted;
} Bin;

/* a chunk's text as it was, to show what changed in it */
typedef struct {
    u64 addr;
    String8 text, prev; /* prev: before its last change; empty if none */
    u64 changed_ms;
    b32 late; /* its bytes read during a pause, not kept from before it: not to be compared with */
} Memo;

/* where a node was laid out, to lay it out the same way next time */
typedef struct {
    u64 key; /* its id's hash */
    f64 slot_w, slot_h, column, gap;
    u32 col; /* which of its parent's columns it is in */
} Place;

typedef struct {
    Arena *arena;
    String8 index;
    Place *places; /* by key */
    u32 place_count;
    Bin *buckets;
    u32 bucket_count;
    u32 *table; /* bucket + 1 by id hash */
    u32 table_cap;
    Memo *memos; /* by address */
    u32 memo_count;
    u32 chunks, nodes, promoted; /* promoted: chunks shown as nodes */
    Chunk *snapshot;             /* the chunks of this build, by address */
    u32 *site;                   /* each one's site */
    u32 *bucket_of;              /* each one's bucket */
    u64 latest_born;             /* the youngest chunk's birth: younger ones next time are new */
    b32 pending;                 /* buckets the view would show are still to come (a few a build) */
    b32 texts;                   /* chunks shown have their text (the view is close enough to read it) */
    u64 *sight;                  /* ids (Str8Hash) of nodes that only came into or went out of sight, sorted */
    Mark *marks;                 /* each node's bytes, and what kind of change it had since the build before */
    Mappings maps;               /* the program's mappings, and its figures, when it was built */
    ModelStats stats;
    u64 *read_addr; /* the chunks whose bytes were read, by address, and what was read */
    u8 **read_bytes;
    u32 *read_got, read_count;
    u32 mark_count;
    MapRegion *regions; /* the groups with chunks, biggest first: for the window's stats */
    u32 region_count;
    u64 live_bytes;
    u32 sight_count;
    u64 *span_lo, *span_hi; /* the mappings without chunks, for their pages */
    String8 *span_name;     /* what the map calls each ("a thread's stack") */
    u32 span_count;
} Build;

/* a call site: the first function of the program's own on a stack */
typedef struct {
    String8 name;
    u64 pc; /* a return address in it, the first seen (for its debug info) */
} Site;

struct Map {
    Arena *keep;     /* sites, and the site of each stack */
    Build builds[2]; /* the last one and the one before */
    u32 cur;
    u32 *site_of_stack; /* site + 1 by stack id: 0 not known yet */
    u32 stack_cap;
    Site *sites;
    u32 site_count, site_cap;
    Hash last;
    u64 last_ms;
    b32 relative;   /* boxes from their parent's corner (lopan's boxes-relative) */
    b32 frozen;     /* paused (Map_Freeze): built from the chunks of the build before, as they were */
    u64 *seen_addr; /* each chunk's lines the last time its text was made, by address (open addressing) */
    u32 *seen_lines;
    u32 seen_cap, seen_count;
    u64 stack_seen[2 * 256]; /* mappings once seen with a thread's stack pointer in them: lo, hi */
    u32 stacks_seen;
    Arena *fz_arena; /* what was kept at the pause */
    Chunk *fz_chunks;
    u32 fz_n;
    ModelStats fz_stats;
    Mappings fz_maps;
    u64 *fz_addr; /* the bytes read of the chunks shown then, by address (sorted) */
    u8 **fz_bytes;
    u32 *fz_got, fz_read;
    u8 *fz_late;  /* each: read during the pause, not before it */
    u64 runtimes; /* the specs' allocators the program has (bit i: allocator i), looked for once */
    b32 detected;
    Helper *helpers[64]; /* by allocator: their specs' helper programs, running */
    HelperSays says;     /* what they said, for this build */
    u32 *said_by;        /* each of says.chunks's allocator */
};

Map *Map_Make(void) {
    Arena *keep = ArenaAlloc(GB(4));
    Map *map = PushStruct(keep, Map);
    map->keep = keep;
    map->builds[0].arena = ArenaAlloc(GB(16));
    map->builds[1].arena = ArenaAlloc(GB(16));
    return map;
}

void Map_Release(Map *map) {
    ArenaRelease(map->builds[0].arena);
    ArenaRelease(map->builds[1].arena);
    if (map->site_of_stack)
        OS_MemRelease(map->site_of_stack, (usize)map->stack_cap * sizeof(u32));
    if (map->sites)
        OS_MemRelease(map->sites, (usize)map->site_cap * sizeof(Site));
    for (u32 i = 0; i < ArrayCount(map->helpers); i++)
        Helper_Stop(map->helpers[i]);
    if (map->fz_arena)
        ArenaRelease(map->fz_arena);
    ArenaRelease(map->keep);
}

/* ---- sites ---- */

internal u32 site_named(Map *map, String8 name) {
    for (u32 i = 0; i < map->site_count; i++)
        if (Str8Match(map->sites[i].name, name))
            return i;
    if (map->site_count == map->site_cap) {
        u32 cap = map->site_cap ? map->site_cap * 2 : 256;
        Site *grown = (Site *)OS_MemReserve((usize)cap * sizeof(Site));
        OS_MemCommit(grown, (usize)cap * sizeof(Site));
        if (map->sites) {
            MemCopy(grown, map->sites, (usize)map->site_count * sizeof(Site));
            OS_MemRelease(map->sites, (usize)map->site_cap * sizeof(Site));
        }
        map->sites = grown;
        map->site_cap = cap;
    }
    map->sites[map->site_count].name = Str8Copy(map->keep, name);
    map->sites[map->site_count].pc = 0;
    return map->site_count++;
}

/* malloc's family and its insides, as a C library names them */
internal b32 is_allocator_name(String8 name) {
    char const *own[] = {
        "malloc",        "calloc",         "realloc", "reallocarray", "free",     "memalign",
        "aligned_alloc", "posix_memalign", "valloc",  "pvalloc",      "__libc_",  "_int_",
        "tcache_",       "sysmalloc",      "_dl_",    "__GI_",        "__malloc", "__posix_memalign"
    };
    for (u32 k = 0; k < ArrayCount(own); k++)
        if (Str8HasPrefix(name, Str8C(own[k])))
            return b_true;
    return b_false;
}

/* the site of a stack: its first frame outside the C library, the C++ one and the tap */
internal u32 site_of(Map *map, Proc *p, Model *m, Mappings maps, u32 stack) {
    if (stack >= map->stack_cap) {
        u32 cap = map->stack_cap ? map->stack_cap : 1024;
        while (cap <= stack)
            cap *= 2;
        u32 *grown = (u32 *)OS_MemReserve((usize)cap * sizeof(u32));
        OS_MemCommit(grown, (usize)cap * sizeof(u32));
        MemZero(grown, (usize)cap * sizeof(u32));
        if (map->site_of_stack) {
            MemCopy(grown, map->site_of_stack, (usize)map->stack_cap * sizeof(u32));
            OS_MemRelease(map->site_of_stack, (usize)map->stack_cap * sizeof(u32));
        }
        map->site_of_stack = grown;
        map->stack_cap = cap;
    }
    if (map->site_of_stack[stack])
        return map->site_of_stack[stack] - 1;

    ArenaTemp t = ScratchGet(0, 0);
    Stack s = Model_Stack(m, stack);
    /* no frames: a chunk found by walking the heap, there before heappopotamus came */
    String8 name = s.nframes ? Str8Lit("?") : Str8Lit("(found)"); /* walked: there before, or kept by a runtime */
    b32 found = b_false;
    u64 pc = 0;
    for (u32 i = 0; i < s.nframes && !found; i++) {
        Symbol sym = Proc_Symbol(p, maps, s.frames[i], t.arena);
        if (sym.runtime || !sym.module.size)
            continue;
        name = sym.name.size ? sym.name
                             : Str8F(t.arena, "%.*s+%llx", Str8Expand(sym.module), (unsigned long long)s.frames[i]);
        pc = s.frames[i];
        found = b_true;
    }
    /* all of it in the runtime (the C library's own allocations; its frames, built without frame
     * pointers, are where a stack stops being followed truly): the innermost function that is not an
     * allocator's or a wrapper's, the one that called malloc, which is sure. The outermost was most
     * often a frame the walk made up */
    for (u32 pass = 0; pass < 2 && !found; pass++) /* a wrapper's name only if all of them are */
        for (u32 i = 0; i < s.nframes && !found; i++) {
            Symbol sym = Proc_Symbol(p, maps, s.frames[i], t.arena);
            if (!sym.name.size || (pass == 0 && Alloc_RuntimeFunction(sym.name)) || is_allocator_name(sym.name) ||
                Str8HasPrefix(sym.module, Str8Lit("libheappopotamus")))
                continue;
            name = sym.name;
            pc = s.frames[i];
            found = b_true;
        }
    u32 site = site_named(map, name);
    if (!map->sites[site].pc)
        map->sites[site].pc = pc;
    ScratchRelease(t);
    map->site_of_stack[stack] = site + 1;
    return site;
}

/* ---- the tree being built ---- */

typedef enum {
    N_Root,
    N_Group,
    N_Bucket,
    N_Chunk,
    N_Mapping /* a mapping without chunks: its stack, a library, what it mapped itself; a leaf */
} NodeKind;

typedef struct {
    String8 id, name, hash;
    String8 set; /* a bucket's: of its chunks (where, how big, whose), shown or not: what its parents hash */
    u32 kind;
    u32 parent;
    u32 first, count; /* children: nodes first .. first + count - 1 */
    u32 line0, line1;
    u32 lines; /* a chunk's lines; a bucket's: all of them */
    u32 chunk; /* a chunk node's chunk */
    f64 x, y, w, h, head;
    u64 key;            /* its id's hash (Str8Hash), 0 until it has an id */
    f64 rx, ry;         /* x, y from the parent's corner */
    b32 promoted;       /* a bucket: its chunks are nodes; a chunk: it is shown */
    f64 slot_w, slot_h; /* the room it is given in its parent: its size, or more (kept from before) */
    f64 column, gap;    /* a container's: how tall its columns may be, and the space between children */
    u32 col;            /* which of its parent's columns it is in */
    u64 bytes;          /* a mapping's */
} TNode;

typedef struct {
    u32 group; /* its region or site */
    u32 bucket;
    u32 node;
    u32 got; /* bytes read */
    u8 *bytes;
    b32 late;       /* paused, and read after the pause began (not kept from before it) */
    Described desc; /* what its runtime says it is (heap_runtime.c) */
} ChunkInfo;

typedef struct {
    String8 key, name;
    u64 bytes;
    u32 count;
    u64 first_addr;
    u32 *chunks; /* in address order */
    u32 n;
    b32 mapping; /* no chunks: a mapping of the program's other memory (N_Mapping) */
} Group;

internal String8 size_text(Arena *arena, u64 n) {
    if (n < 10 * 1024)
        return Str8F(arena, "%llu B", (unsigned long long)n);
    if (n < 10 * 1024 * 1024)
        return Str8F(arena, "%llu KB", (unsigned long long)(n / 1024));
    return Str8F(arena, "%llu MB", (unsigned long long)(n / (1024 * 1024)));
}

/* the chunk holding addr (an interior pointer too); -1 if none */
/* the first chunk at or after addr (n if none): chunks sorted by address */
internal u32 chunk_from(Chunk const *chunks, u32 n, u64 addr) {
    u32 lo = 0, hi = n;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (chunks[mid].addr < addr)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

internal i64 chunk_at(Chunk *chunks, u32 n, u64 addr) {
    u32 lo = 0, hi = n;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (chunks[mid].addr <= addr)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo == 0)
        return -1;
    Chunk *c = &chunks[lo - 1];
    if (addr < c->addr + Max(c->size, 1ull))
        return lo - 1;
    return -1;
}

/* the region a chunk is in: the main heap, a mapping of its own (a big
 * chunk, mmapped by malloc), a thread's arena, or somewhere else */
internal String8 region_key(Arena *arena, Mappings maps, Chunk *c, String8 *name) {
    if (c->allocator) {
        /* another allocator's: its heap is one region, whatever mappings it is in; or in parts, by
         * what its runtime says its chunks are (GHC's generations) */
        Allocator const *a = Alloc_Get(c->allocator);
        Runtime const *rt = Runtime_Of(c->allocator);
        if (rt && rt->region && c->cls) {
            String8 part = rt->region(c->cls, arena, name);
            return Str8F(arena, "alloc-%.*s-%.*s", Str8Expand(a->name), Str8Expand(part));
        }
        *name = a->title;
        return Str8F(arena, "alloc-%.*s", Str8Expand(a->name));
    }
    Mapping *m = Maps_Find(maps, c->addr);
    if (!m) {
        *name = Str8Lit("unmapped");
        return Str8Lit("unmapped");
    }
    if (Str8Match(m->path, Str8Lit("[heap]"))) {
        *name = Str8Lit("[heap]");
        return Str8Lit("heap");
    }
    if (m->anonymous) {
        if (c->size >= KB(128)) {
            *name = Str8Lit("mmapped chunks");
            return Str8Lit("mmapped");
        }
        *name = Str8F(arena, "arena %llx", (unsigned long long)m->lo);
        return Str8F(arena, "arena-%llx", (unsigned long long)m->lo);
    }
    *name = Str8Lit("elsewhere");
    return Str8Lit("elsewhere");
}

/* a region's name in a few letters, the same from one build to the next (the window's stats key their
 * charts by it): "[heap]", "arena 7fffd0", "mmapped", "gen 0", "jemalloc"; a site's, cut */
internal String8 region_short(Arena *arena, String8 key, String8 name, ViewKind view) {
    if (view == View_Site)
        return name.size > 12 ? Str8Prefix(name, 12) : name;
    if (Str8Match(key, Str8Lit("heap")))
        return Str8Lit("[heap]");
    if (Str8HasPrefix(key, Str8Lit("arena-")))
        return Str8F(arena, "arena %.*s", Str8Expand(Str8Prefix(Str8Skip(key, 6), 6)));
    if (Str8HasPrefix(key, Str8Lit("alloc-"))) {
        String8 rest = Str8Skip(key, 6);
        usize dash = Str8FindByte(rest, '-');
        if (dash == STR8_NOT_FOUND)
            return rest.size > 12 ? Str8Prefix(rest, 12) : rest;
        String8 part = Str8Skip(rest, dash + 1);
        if (Str8HasPrefix(part, Str8Lit("gen")))
            return Str8F(arena, "gen %.*s", Str8Expand(Str8Skip(part, 3)));
        return part.size > 12 ? Str8Prefix(part, 12) : part;
    }
    return key.size > 12 ? Str8Prefix(key, 12) : key;
}

/* ---- the rest of the memory: mappings without chunks ---- */

/* the runtime that describes a chunk: its allocator's, or for one of malloc's, a runtime of the
 * program's that describes those too (Python's big objects) */
internal Runtime const *runtime_of(Map *map, u32 allocator) {
    if (allocator)
        return Runtime_Of(allocator);
    for (u32 id = 1; id < Alloc_Count(); id++) {
        if (!(map->runtimes >> id & 1))
            continue;
        Runtime const *rt = Runtime_Of(id);
        if (rt && rt->also_malloc)
            return rt;
    }
    return 0;
}

internal int chunk_addr_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = ((Chunk const *)a)->addr, y = ((Chunk const *)b)->addr;
    return x < y ? -1 : x > y;
}

/* the chunks of runtimes that walk their own (GHC's), as they are now, in place of what events
 * said of them (a chunk the events knew keeps its stack and its birth). Sorted by address */
internal Chunk *walked_in(Map *map, Proc *p, Model *m, Mappings maps, Chunk *chunks, u32 *n, u64 *live_bytes,
                          Arena *arena) {
    u32 none = Model_NoStack(m);
    for (u32 id = 1; id < Alloc_Count(); id++) {
        if (!(map->runtimes >> id & 1))
            continue;
        Runtime const *rt = Runtime_Of(id);
        if (!rt || !rt->walk)
            continue;
        u32 got = 0;
        Chunk *walked = rt->walk(p, maps, id, arena, &got);
        Chunk *all = PushArrayNoZero(arena, Chunk, *n + got + 1);
        u32 k = 0;
        for (u32 i = 0; i < *n; i++)
            if (chunks[i].allocator != id)
                all[k++] = chunks[i];
        for (u32 i = 0; i < got; i++) {
            walked[i].stack = none;
            i64 was = chunk_at(chunks, *n, walked[i].addr);
            if (was >= 0 && chunks[was].addr == walked[i].addr && chunks[was].allocator == id) {
                walked[i].stack = chunks[was].stack;
                walked[i].born_ns = chunks[was].born_ns;
            }
            /* a walked chunk the events had as malloc's (it can't be both): the walk's */
            all[k++] = walked[i];
            *live_bytes += walked[i].size;
        }
        Sort(all, k, sizeof(Chunk), chunk_addr_cmp, 0);
        /* where the two overlap (the walk is of now, events of a moment ago), the walk's */
        u32 w = 0;
        for (u32 i = 0; i < k; i++) {
            if (w && all[i].addr < all[w - 1].addr + all[w - 1].size) {
                if (all[i].allocator == id && all[w - 1].allocator != id)
                    all[w - 1] = all[i];
                continue;
            }
            all[w++] = all[i];
        }
        chunks = all;
        *n = w;
    }
    return chunks;
}

/* rwx of a mapping, as /proc says it */
internal String8 perms_text(Arena *arena, Mapping const *m) {
    return Str8F(arena, "%c%c%c", m->readable ? 'r' : '-', m->writable ? 'w' : '-', m->executable ? 'x' : '-');
}

/* a chunk in [lo, hi)? */
internal b32 holds_chunk(Chunk *chunks, u32 n, u64 lo, u64 hi) {
    u32 a = 0, z = n;
    while (a < z) {
        u32 k = (a + z) / 2;
        if (chunks[k].addr < lo)
            a = k + 1;
        else
            z = k;
    }
    return a < n && chunks[a].addr < hi;
}

/* Each mapping of the program that holds no chunk, as a group of its own (Group.mapping): a
 * library (its mappings one, the file's), a stack, what the program mapped itself (with where
 * from, when it was seen doing it: Model_Mapped). Mappings with no access at all (guard pages,
 * room kept for an arena to grow into) are left out. Into groups[*count...]. */
internal void mapping_groups(Arena *arena, Map *map, Proc *p, Model *m, Mappings maps, Chunk *chunks, u32 n,
                             Group *groups, u32 *count) {
    u32 nmapped = 0, nsp = 0;
    Chunk *mapped = Model_Mapped(m, arena, &nmapped);
    u64 *sp = Proc_StackPointers(p, arena, &nsp);
    for (u32 i = 0; i < maps.count;) {
        Mapping *mp = &maps.maps[i];
        if (!mp->readable && !mp->writable && !mp->executable) {
            i++;
            continue;
        }
        /* a file's mappings together (skipping its guard gaps), as one */
        u64 lo = mp->lo, hi = mp->hi;
        String8 perms = perms_text(arena, mp);
        u32 j = i + 1;
        if (mp->path.size && mp->path.str[0] != '[') {
            for (; j < maps.count; j++) {
                Mapping *q = &maps.maps[j];
                b32 none = !q->readable && !q->writable && !q->executable;
                if (!Str8Match(q->path, mp->path) &&
                    !(none && !q->path.size && j + 1 < maps.count && Str8Match(maps.maps[j + 1].path, mp->path)))
                    break;
                if (none)
                    continue;
                hi = q->hi;
                String8 more = perms_text(arena, q);
                if (Str8FindSubstr(perms, more) == STR8_NOT_FOUND)
                    perms = Str8F(arena, "%.*s %.*s", Str8Expand(perms), Str8Expand(more));
            }
        }
        if (holds_chunk(chunks, n, lo, hi)) {
            i = j;
            continue;
        }
        String8 what = Str8(0, 0);
        for (u32 k = 0; k < map->says.region_count && !what.size; k++)
            if (lo >= map->says.regions[k].lo && lo < map->says.regions[k].hi)
                what = map->says.regions[k].name; /* a helper's name for it */
        for (u32 id = 1; id < Alloc_Count() && !what.size; id++) {
            Runtime const *rt = (map->runtimes >> id & 1) ? Runtime_Of(id) : 0;
            if (rt && rt->mapping)
                what = rt->mapping(p, mp, arena);
        }
        if (what.size)
            ;
        else if (Str8Match(mp->path, Str8Lit("[stack]")))
            what = Str8Lit("[stack]  the main thread's stack");
        else if (Str8HasPrefix(mp->path, Str8Lit("[anon:")) && Str8Match(Str8Suffix(mp->path, 1), Str8Lit("]")))
            what = Str8Trim(Str8Prefix(Str8Skip(mp->path, 6), mp->path.size - 7)); /* named by the program (prctl) */
        else if (Str8HasPrefix(mp->path, Str8Lit("[")))
            what = mp->path; /* [heap] without chunks, [vdso], [vvar]... */
        else if (Str8FindSubstr(mp->path, Str8Lit("heappopotamus-ring")) != STR8_NOT_FOUND)
            what = Str8Lit("heappopotamus's ring");
        else if (mp->path.size)
            what = Str8PathBase(mp->path);
        else {
            /* anonymous: who mapped it, if the program was seen doing it */
            u32 sites = 0, best = 0; /* mmaps seen in it, and the first one's site */
            for (u32 k = 0; k < nmapped; k++) {
                if (mapped[k].addr < lo || mapped[k].addr >= hi)
                    continue;
                if (!sites++)
                    best = site_of(map, p, m, maps, mapped[k].stack);
            }
            /* a thread's stack: a thread's stack pointer is in it (the main thread's is [stack]) */
            b32 stack = b_false;
            for (u32 k = 0; k < map->stacks_seen && !stack; k++)
                stack = map->stack_seen[2 * k] == lo && map->stack_seen[2 * k + 1] == hi;
            b32 known = stack;
            for (u32 k = 0; k < nsp && !stack; k++)
                stack = sp[k] >= lo && sp[k] < hi;
            /* known while its thread waits in a system call only: remembered, so it stays named so */
            if (stack && !known && map->stacks_seen < 256) {
                map->stack_seen[2 * map->stacks_seen] = lo;
                map->stack_seen[2 * map->stacks_seen + 1] = hi;
                map->stacks_seen++;
            }
            /* right after a file's writable part: its zeroed data (.bss), past what the file holds */
            Mapping *before = i > 0 ? &maps.maps[i - 1] : 0;
            b32 bss = before && before->hi == lo && before->writable && before->path.size && before->path.str[0] != '[';
            if (stack)
                what = Str8Lit("a thread's stack");
            else if (bss && !sites)
                what = Str8F(arena, "%.*s's zeroed data (.bss)", Str8Expand(Str8PathBase(before->path)));
            else if (sites)
                what = sites == 1 ? Str8F(arena, "mapped by %.*s", Str8Expand(map->sites[best].name))
                                  : Str8F(arena, "mapped by %.*s, %u mmaps", Str8Expand(map->sites[best].name), sites);
            else
                what = Str8Lit("anonymous");
        }
        Group *g = &groups[(*count)++];
        MemZero(g, sizeof(*g));
        g->key = Str8F(arena, "map-%llx", (unsigned long long)lo);
        g->name = Str8F(arena, "%.*s  %.*s  %.*s", Str8Expand(what), Str8Expand(size_text(arena, hi - lo)),
                        Str8Expand(perms));
        g->bytes = hi - lo;
        g->first_addr = lo;
        g->mapping = b_true;
        i = j;
    }
}

/* ---- buckets: a group's chunks halved by address until each is small ---- */

typedef struct {
    u32 *bucket_of; /* by position in the group */
    String8 *ids;
    u32 count;
    u32 *first, *n; /* per bucket: position of its first chunk in the group, how many */
} Split;

internal void split_range(Arena *arena, Chunk *chunks, Group *g, u32 i0, u32 i1, u64 lo, u64 span, String8 key,
                          Split *s) {
    if (i1 - i0 <= BUCKET_MAX || span <= 16) {
        u32 b = s->count++;
        s->ids[b] = Str8F(arena, "%.*s/%llx+%llx", Str8Expand(key), (unsigned long long)lo, (unsigned long long)span);
        s->first[b] = i0;
        s->n[b] = i1 - i0;
        for (u32 i = i0; i < i1; i++)
            s->bucket_of[i] = b;
        return;
    }
    u64 mid = lo + span / 2;
    u32 at = i0;
    {
        u32 a = i0, z = i1;
        while (a < z) {
            u32 k = (a + z) / 2;
            if (chunks[g->chunks[k]].addr < mid)
                a = k + 1;
            else
                z = k;
        }
        at = a;
    }
    if (at > i0)
        split_range(arena, chunks, g, i0, at, lo, span / 2, key, s);
    if (i1 > at)
        split_range(arena, chunks, g, at, i1, mid, span / 2, key, s);
}

/* ---- the text of a chunk ---- */

typedef struct {
    Out text, paint, refs, edges;
    u32 line; /* lines of the bucket so far */
} TextOut;

internal void paint(TextOut *t, u32 col, u32 len, u32 cls) {
    OutF(&t->paint, "%u\t%u\t%u\t%u\n", t->line, col, len, cls);
}

typedef struct {
    u64 off, target;
    i64 to; /* the chunk */
} Ptr;

internal int ptr_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    i64 x = ((Ptr const *)a)->to, y = ((Ptr const *)b)->to;
    return x < y ? -1 : x > y;
}

/* a chunk's first line, into t: where it was allocated, its size, when, where it is
 * (a summary of a bucket is these lines alone) */
internal void head_line(Arena *arena, TextOut *t, Chunk *c, String8 site) {
    String8 site_shown = site.size > 28 ? Str8Prefix(site, 28) : site;
    String8 born =
        c->born_ns == BORN_BEFORE ? Str8Lit("born before") : Str8F(arena, "born %.3fs", (f64)c->born_ns / 1e9);
    String8 head = Str8F(arena, "%.*s  %.*s  %.*s  0x%llx", Str8Expand(site_shown),
                         Str8Expand(size_text(arena, c->size)), Str8Expand(born), (unsigned long long)c->addr);
    t->line++;
    OutStr(&t->text, head);
    OutStr(&t->text, Str8Lit("\n"));
    paint(t, 1, (u32)site_shown.size, Paint_Keyword);
    usize addr_at = Str8FindByteRev(head, ' ') + 1;
    paint(t, (u32)addr_at + 1, (u32)(head.size - addr_at), Paint_Number);
}

/* The chunk's lines into t (t->line moves on), its mentions and edges; its node's id is `id`. A box
 * sized for more lines than it has (`fill`: its runtime's most) is filled: more of its bytes, then more
 * of its pointers, as much as was read and fits */
internal void chunk_text(Arena *arena, TextOut *t, Chunk *chunks, u32 n, ChunkInfo *info, TNode *nodes, u32 ci,
                         String8 site, u32 fill) {
    Chunk *c = &chunks[ci];
    ChunkInfo *in = &info[ci];
    String8 id = nodes[in->node].id;
    ArenaTemp tmp = ScratchGet(&arena, 1);

    /* the header: site, size, when, where (what it is first, if its runtime says) */
    Described *d = &in->desc;
    /* read after a pause began (the program has gone on since): said on its first line, which adds no
     * line, so the box keeps its size as it opens */
    if (in->late)
        site = Str8F(tmp.arena, "%.*s (read in the pause)", Str8Expand(site));
    if (d->kind.size) {
        String8 kind = d->kind.size > 40 ? Str8Prefix(d->kind, 40) : d->kind;
        /* found by walking its runtime, no call site: what the runtime says it is, alone */
        b32 found = Str8HasPrefix(site, Str8Lit("(found)"));
        String8 rest = found ? Str8Skip(site, 7) : site;
        String8 both = Str8F(tmp.arena, "%.*s%s%.*s", Str8Expand(kind), found ? "" : "  ", Str8Expand(rest));
        head_line(tmp.arena, t, c, both);
    } else {
        head_line(tmp.arena, t, c, site);
    }
    for (String8 rest = d->lines; rest.size;) {
        String8 line = Str8Eat(&rest, '\n');
        if (line.size > CHUNK_COLS)
            line = Str8Prefix(line, CHUNK_COLS);
        t->line++;
        OutStr(&t->text, line);
        OutStr(&t->text, Str8Lit("\n"));
        if (line.size && line.str[0] == '+')
            paint(t, 1, 5, Paint_Comment);
        else
            paint(t, 1, (u32)line.size, Paint_Comment);
    }

    /* the pointers in it */
    u32 words = in->got / 8;
    Ptr *ptrs = PushArrayNoZero(tmp.arena, Ptr, words + 1);
    u32 nptr = 0;
    for (u32 w = 0; w < words; w++) {
        u64 v = GetLE(in->bytes + w * 8, 8);
        if (v < chunks[0].addr)
            continue;
        i64 to = chunk_at(chunks, n, v);
        if (to < 0 || (u32)to == ci)
            continue;
        ptrs[nptr++] = (Ptr){ (u64)w * 8, v, to };
    }

    /* how much is shown: the first bytes and pointers, and in a box with room for more, more */
    u32 shown = d->no_bytes ? 0 : Min(in->got, (u32)Min(c->size, (u64)HEX_BYTES));
    u32 ptr_lines = Min(nptr, (u32)PTR_LINES);
    if (fill) {
        u32 has = 1;
        for (String8 rest = d->lines; rest.size; has++)
            Str8Eat(&rest, '\n');
        has += (c->size && !in->got) + (shown + 15) / 16 + (c->size > shown && in->got && !d->no_bytes) + ptr_lines +
               (nptr > ptr_lines);
        u32 spare = fill > has ? fill - has : 0;
        u32 readable = d->no_bytes ? 0 : (u32)Min((u64)in->got, c->size);
        u32 more_rows = (readable - shown + 15) / 16, more_ptrs = nptr - ptr_lines;
        u32 to_ptrs = Min(more_ptrs, spare / 2);
        u32 to_rows = Min(more_rows, spare - to_ptrs);
        to_ptrs = Min(more_ptrs, spare - to_rows);
        shown = Min(readable, shown + to_rows * 16);
        ptr_lines += to_ptrs;
    }
    u8 *is_ptr = PushArray(tmp.arena, u8, shown / 8 + 1);
    for (u32 k = 0; k < nptr && ptrs[k].off < shown; k++)
        is_ptr[ptrs[k].off / 8] = 1;
    /* offsets as wide as the last shown needs (3 digits at least): the rows' columns move with it */
    u32 ow = 3;
    while (ow < 8 && shown > (1u << (4 * ow)))
        ow++;
    u32 hex0 = ow + 3, asc0 = ow + 53;

    /* the first bytes */
    if (c->size && !in->got) {
        t->line++;
        OutStr(&t->text, Str8Lit("(not readable)\n"));
        paint(t, 1, 14, Paint_Comment);
    }
    for (u32 off = 0; off < shown; off += 16) {
        char line[CHUNK_COLS + 16];
        MemSet(line, ' ', sizeof(line));
        snprintf(line, ow + 2, "+%0*x", (int)ow, off);
        line[ow + 1] = ' ';
        u32 row = Min(16u, shown - off);
        t->line++;
        for (u32 k = 0; k < row; k++) {
            u8 byte = in->bytes[off + k];
            u32 col = hex0 + k * 3 + (k >= 8);
            char hex[3];
            snprintf(hex, 3, "%02x", byte);
            line[col] = hex[0];
            line[col + 1] = hex[1];
            line[asc0 + k] = (byte >= 32 && byte < 127) ? (char)byte : '.';
        }
        u32 len = asc0 + row;
        OutStr(&t->text, Str8(line, len));
        OutStr(&t->text, Str8Lit("\n"));
        paint(t, 1, ow + 1, Paint_Comment);
        for (u32 k = 0; k < row; k++) {
            u32 col = hex0 + k * 3 + (k >= 8) + 1;
            if (is_ptr[(off + k) / 8])
                paint(t, col, 2, Paint_Type);
            else if (in->bytes[off + k] == 0)
                paint(t, col, 2, Paint_Comment);
        }
        paint(t, asc0 + 1, row, Paint_String);
    }
    if (c->size > shown && in->got && !d->no_bytes) {
        String8 more = Str8F(tmp.arena, "... %llu more bytes", (unsigned long long)(c->size - shown));
        t->line++;
        OutStr(&t->text, more);
        OutStr(&t->text, Str8Lit("\n"));
        paint(t, 1, (u32)more.size, Paint_Comment);
    }

    /* a line for each of the first pointers: the address is a mention of the chunk it points to */
    for (u32 k = 0; k < ptr_lines; k++) {
        Ptr *pt = &ptrs[k];
        Chunk *to = &chunks[pt->to];
        String8 addr = Str8F(tmp.arena, "0x%llx", (unsigned long long)pt->target);
        String8 where = pt->target == to->addr
                            ? Str8Lit("")
                            : Str8F(tmp.arena, " (+%llu)", (unsigned long long)(pt->target - to->addr));
        String8 off = Str8F(tmp.arena, "+%03llx -> ", (unsigned long long)pt->off);
        String8 line = Str8F(tmp.arena, "%.*s%.*s%.*s", Str8Expand(off), Str8Expand(addr), Str8Expand(where));
        t->line++;
        OutStr(&t->text, line);
        OutStr(&t->text, Str8Lit("\n"));
        paint(t, 1, (u32)off.size - 4, Paint_Comment);
        String8 dst = nodes[info[pt->to].node].id;
        OutStr(&t->refs, Str8Lit("r\tuse\t"));
        OutField(&t->refs, id);
        OutF(&t->refs, "\t%u\t%u\t", t->line, (u32)off.size + 1);
        OutField(&t->refs, addr);
        OutStr(&t->refs, Str8Lit("\t"));
        OutField(&t->refs, dst);
        OutStr(&t->refs, Str8Lit("\tg\n"));
    }
    if (nptr > ptr_lines) {
        String8 more = Str8F(tmp.arena, "... %u more pointers", nptr - ptr_lines);
        t->line++;
        OutStr(&t->text, more);
        OutStr(&t->text, Str8Lit("\n"));
        paint(t, 1, (u32)more.size, Paint_Comment);
    }

    /* the edges: one per chunk pointed to, with how many times */
    Sort(ptrs, nptr, sizeof(Ptr), ptr_cmp, 0);
    for (u32 k = 0; k < nptr;) {
        u32 same = k;
        while (same < nptr && ptrs[same].to == ptrs[k].to)
            same++;
        OutStr(&t->edges, Str8Lit("e\tuse\t"));
        OutField(&t->edges, id);
        OutStr(&t->edges, Str8Lit("\t"));
        OutField(&t->edges, nodes[info[ptrs[k].to].node].id);
        OutF(&t->edges, "\t%u\tscan\n", same - k);
        k = same;
    }
    ScratchRelease(tmp);
}

/* ---- boxes ---- */

/* Boxes that stay put. A node is given a slot in its parent, as big as it
 * is or as it was: a box that shrinks keeps its room (unless it shrank to
 * less than SHRINK of it), one that grows takes GROW more than it needs.
 * A container keeps how tall its columns are and its gap while they still
 * fit. So a chunk coming or going moves nothing but its bucket, and lopan
 * gets only what changed (index-delta): positions are absolute, and one box
 * moving would move everything inside it. */
#define GROW   1.15
#define SHRINK 0.6

internal Place *place_find(Build *b, u64 key) {
    if (!key)
        return 0;
    u32 lo = 0, hi = b->place_count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (b->places[mid].key < key)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < b->place_count && b->places[lo].key == key ? &b->places[lo] : 0;
}

internal f64 sticky(f64 was, f64 now) {
    if (was <= 0 || now < was * SHRINK)
        return now;
    if (now > was)
        return ceil(now * GROW);
    return was;
}

/* the children of node i in columns; its size from their slots (sizes first, for every node below).
 * The gap between children grows with the container, as lopan's own
 * layout makes it (lopan_layout.c, pack_gap), and the title strip with it:
 * a big region gets a title that can be read from far away. */
internal void flow_size(TNode *nodes, u32 i, Build *prev) {
    TNode *p = &nodes[i];
    /* a chunk not shown (in a summary) is only counted: no place of its own, kept or looked up */
    b32 counted = (p->kind == N_Chunk || p->kind == N_Bucket) && !p->promoted;
    Place *was = p->kind == N_Chunk && counted ? 0 : place_find(prev, p->key);
    if (p->kind == N_Chunk) {
        p->w = CHUNK_COLS + 4;
        p->h = 2.0 * p->lines + 2;
    } else if (p->kind == N_Mapping) {
        /* as wide as a chunk, taller the bigger it is: a line for each doubling from a page */
        f64 rows =
            Clamp(3.0, floor(log2(Max((f64)p->bytes, 4096.0) / 4096.0)) + 3, 24.0); /* tall enough for its name */
        p->w = CHUNK_COLS + 4;
        p->h = 2.0 * rows + 2;
    } else {
        f64 area = 0, tallest = 0, lowest = 1e30;
        for (u32 c = p->first; c < p->first + p->count; c++) {
            area += nodes[c].slot_w * nodes[c].slot_h;
            tallest = Max(tallest, nodes[c].slot_h);
            lowest = Min(lowest, nodes[c].slot_h);
        }
        /* by the area, no more than twice the smallest child; kept while near the area's, or while only
         * the smallest child holds it down: one small child coming or going (a bucket of one chunk)
         * moved every box in a region by the change */
        f64 by_area = Max((f64)GAP, floor(0.03 * sqrt(area) * 4 + 0.5) / 4), gap = by_area;
        if (p->count)
            gap = Max((f64)GAP, Min(gap, floor(2 * lowest * 4 + 0.5) / 4));
        if (was && was->gap < by_area * 1.5 && (gap < by_area || (gap < was->gap * 1.5 && gap > was->gap / 1.5)))
            gap = was->gap;
        /* columns about 1.5 times as wide as they are tall, all together */
        f64 column = Max(tallest, sqrt((area + p->count * gap * gap * 4) / 1.5));
        if (was && was->column >= tallest && column < was->column * 1.25 && column > was->column * 0.8)
            column = was->column;
        p->gap = gap;
        p->column = column;
        p->head = 2 * gap;
        f64 top = p->head + gap;

        /* each child in the column it was in (a new one in its neighbour's before it), the
         * columns as tall as they come; laid out afresh only when they grow too uneven */
        b32 keep = was != 0 && p->count > 0 && !counted;
        if (keep) {
            u32 col = 0;
            for (u32 c = p->first; c < p->first + p->count; c++) {
                Place *kw = place_find(prev, nodes[c].key);
                if (kw)
                    col = Max(col, kw->col);
                nodes[c].col = col;
            }
            f64 y = top, tallest_col = 0;
            for (u32 c = p->first; c < p->first + p->count; c++) {
                if (c > p->first && nodes[c].col != nodes[c - 1].col)
                    y = top;
                y += nodes[c].slot_h + gap;
                tallest_col = Max(tallest_col, y - top);
            }
            keep = tallest_col <= column * 1.5 + tallest;
        }
        /* laid out afresh with a place kept (a bucket opening, its chunks taller than guessed): in
         * the room it had, the columns made taller before another is added. Wider, it would move all
         * to its right across the map; taller, only what is under it in its own column */
        for (u32 tries = 0; !keep && tries < 24; tries++) {
            f64 y = top, x = gap, colw = 0;
            u32 col = 0;
            for (u32 c = p->first; c < p->first + p->count; c++) {
                if (y > top && y + nodes[c].slot_h > top + column) {
                    col++;
                    y = top;
                    x += colw + gap;
                    colw = 0;
                }
                nodes[c].col = col;
                y += nodes[c].slot_h + gap;
                colw = Max(colw, nodes[c].slot_w);
            }
            if (!was || x + colw + gap <= was->slot_w || col == 0)
                break;
            column *= 1.12;
            p->column = column;
        }
        f64 x = gap, y = top, colw = 0, bottom = y;
        for (u32 c = p->first; c < p->first + p->count; c++) {
            TNode *k = &nodes[c];
            if (c > p->first && k->col != nodes[c - 1].col) {
                x += colw + gap;
                y = top;
                colw = 0;
            }
            k->x = k->rx = x; /* relative to the parent, until flow_place */
            k->y = k->ry = y;
            y += k->slot_h + gap;
            colw = Max(colw, k->slot_w);
            bottom = Max(bottom, y);
        }
        p->w = p->count ? x + colw + gap : 30;
        p->h = p->count ? bottom : 12;
    }
    /* a bucket shown as a summary, placed the first time: room to open in (its chunks' lines are a
     * guess until read), so when it opens nothing around it moves */
    f64 room = !was && p->kind == N_Bucket && !p->promoted ? 1.2 : 1.0;
    p->slot_w = was ? sticky(was->slot_w, p->w) : ceil(p->w * room);
    p->slot_h = was ? sticky(was->slot_h, p->h) : ceil(p->h * room);
}

internal int place_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = ((Place const *)a)->key, y = ((Place const *)b)->key;
    return x < y ? -1 : x > y;
}

internal void flow_place(TNode *nodes, u32 i) {
    TNode *p = &nodes[i];
    for (u32 c = p->first; c < p->first + p->count; c++) {
        nodes[c].x += p->x;
        nodes[c].y += p->y;
        flow_place(nodes, c);
    }
}

/* ---- the build ---- */

internal String8 hash_hex(Arena *arena, String8 s) {
    return HashToHex(arena, HashBytes(s));
}

internal u64 clock_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64)ts.tv_sec * 1000 + (u64)ts.tv_nsec / 1000000;
}

internal int memo_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = ((Memo const *)a)->addr, y = ((Memo const *)b)->addr;
    return x < y ? -1 : x > y;
}

internal Memo *memo_find(Build *b, u64 addr) {
    u32 lo = 0, hi = b->memo_count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (b->memos[mid].addr < addr)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < b->memo_count && b->memos[lo].addr == addr ? &b->memos[lo] : 0;
}

/* line i (0-based) of a text; empty past its end */
internal String8 line_of(String8 text, u32 i) {
    for (u32 k = 0; k < i && text.size; k++)
        Str8Eat(&text, '\n');
    usize nl = Str8FindByte(text, '\n');
    return nl == STR8_NOT_FOUND ? text : Str8Prefix(text, nl);
}

internal u32 line_count(String8 text) {
    u32 n = 0;
    for (usize i = 0; i < text.size; i++)
        n += text.str[i] == '\n';
    return n;
}

/* what changed in a chunk lately, as hunks of its bucket's lines: line by line when it has as many lines as before */
internal void chunk_hunks(Out *o, Memo *memo, u32 line0, u64 now) {
    if (!memo || now - memo->changed_ms > CHANGE_KEEP)
        return;
    u32 n_new = line_count(memo->text), n_old = line_count(memo->prev);
    if (!memo->prev.size) {
        OutF(o, "%u\t%u\t0\t\n", line0, line0 + n_new - 1); /* new */
        return;
    }
    if (n_new != n_old) {
        OutF(o, "%u\t%u\t0\t", line0, line0 + n_new - 1);
        OutField(o, memo->prev);
        OutStr(o, Str8Lit("\n"));
        return;
    }
    for (u32 i = 0; i < n_new; i++) {
        String8 a = line_of(memo->text, i), b = line_of(memo->prev, i);
        if (Str8Match(a, b))
            continue;
        OutF(o, "%u\t%u\t0\t", line0 + i, line0 + i);
        OutField(o, b);
        OutStr(o, Str8Lit("\n"));
    }
}

internal int group_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    Group const *x = (Group const *)a, *y = (Group const *)b;
    if (x->first_addr != y->first_addr)
        return x->first_addr < y->first_addr ? -1 : 1;
    return Str8Cmp(x->key, y->key);
}

internal int group_name_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    return Str8Cmp(((Group const *)a)->key, ((Group const *)b)->key);
}

/* ---- what a view shows ---- */

internal int key_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = *(u64 const *)a, y = *(u64 const *)b;
    return x < y ? -1 : x > y;
}

internal Bin *bin_find(Build *b, String8 id);
internal b32 view_reads(Visible const *vis);

/* a bucket this big on screen shows its chunks, when the window does not say how big an open
 * box is (OPEN in its view): lopan opens one at 150 px times its interface scale (1 to 2) */
#define OPEN_PX     120.0
#define PROMOTE_MAX 40000 /* chunks shown at most: the buckets nearest the middle of the view first */
#define MARGIN      0.33  /* around the view, this much of it again on each side: shown ahead of a pan */
#define PROMOTE_AT                                                                                                     \
    2.5 /* a bucket shows its chunks once this many times as big as lopan opens a box: smaller, its
                           chunks are too small for lopan to draw, and it is better seen as a box with its name */
#define READ_PX                                                                                                        \
    4.0               /* chunks get their text (lopan draws it, as bars at first) when a line is this high:
                           smaller, they are boxes with names, and lopan fetches no text to draw them */
#define MARGIN_STEP 8 /* buckets in the margin newly shown per build: the rest at the next ones */

/* the lines a chunk will have, before its memory is read: as if it held no pointer */
internal u32 est_lines(Chunk const *c) {
    u64 shown = Min(c->size, (u64)HEX_BYTES);
    /* pointers: about one in two words is (a guess on the high side: a box a little smaller than
     * guessed keeps its place, one bigger moves its neighbours) */
    u64 words = Min(c->size, (u64)SCAN_MAX) / 8, ptrs = (words + 1) / 2;
    u32 ptr_lines = (u32)Min(ptrs, (u64)PTR_LINES) + (ptrs > PTR_LINES ? 1 : 0);
    return 1 + (u32)((shown + 15) / 16) + (c->size > HEX_BYTES ? 1 : 0) + ptr_lines;
}

/* ---- how many lines a chunk's text has: as last made, else as its runtime guesses, else from its size ---- */

internal u32 *lines_slot(Map *map, u64 addr, b32 make) {
    if (!map->seen_cap) {
        if (!make)
            return 0;
        map->seen_cap = 1 << 12;
        map->seen_addr = PushArray(map->keep, u64, map->seen_cap);
        map->seen_lines = PushArray(map->keep, u32, map->seen_cap);
    }
    if (make && (map->seen_count + 1) * 2 > map->seen_cap) {
        /* grown: in the map's arena, which only grows (a few MB at most for a large heap) */
        u32 cap = map->seen_cap * 2;
        u64 *addrs = PushArray(map->keep, u64, cap);
        u32 *lines = PushArray(map->keep, u32, cap);
        for (u32 i = 0; i < map->seen_cap; i++) {
            if (!map->seen_addr[i])
                continue;
            u32 k = (u32)((map->seen_addr[i] * 0x9e3779b97f4a7c15ull) >> 32) & (cap - 1);
            while (addrs[k])
                k = (k + 1) & (cap - 1);
            addrs[k] = map->seen_addr[i];
            lines[k] = map->seen_lines[i];
        }
        map->seen_addr = addrs;
        map->seen_lines = lines;
        map->seen_cap = cap;
    }
    u32 mask = map->seen_cap - 1;
    for (u32 k = (u32)((addr * 0x9e3779b97f4a7c15ull) >> 32) & mask;; k = (k + 1) & mask) {
        if (map->seen_addr[k] == addr)
            return &map->seen_lines[k];
        if (!map->seen_addr[k]) {
            if (!make || map->seen_count >= (1u << 22))
                return 0;
            map->seen_addr[k] = addr;
            map->seen_count++;
            return &map->seen_lines[k];
        }
    }
}

internal void lines_keep(Map *map, u64 addr, u32 lines) {
    u32 *slot = lines_slot(map, addr, b_true);
    if (slot)
        *slot = lines;
}

/* the most lines its runtime says such a chunk of its own has (0: it does not say): its box is never smaller,
 * so a block that fills and empties (GHC's nursery) keeps its size and moves nothing */
internal u32 lines_most(Map *map, Chunk const *c) {
    if (!c->allocator)
        return 0; /* one of malloc's, a runtime's or not: as tall as its text */
    Runtime const *rt = runtime_of(map, c->allocator);
    return rt && rt->lines_hint ? rt->lines_hint(c) : 0;
}

internal u32 lines_known(Map *map, Chunk const *c) {
    u32 *slot = lines_slot(map, c->addr, b_false);
    u32 most = lines_most(map, c);
    if (slot && *slot)
        return Max(*slot, most);
    return most ? most : est_lines(c);
}

typedef struct {
    f64 x, y, w, h;
    u32 count;
    b32 selected;
    b32 was; /* shown in the build before */
} BucketBox;

typedef struct {
    f64 distance;
    u32 bucket;
} Near;

internal int near_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    f64 x = ((Near const *)a)->distance, y = ((Near const *)b)->distance;
    return x < y ? -1 : x > y;
}

/* Which buckets show their chunks, given what is in view:
 *   the selection's, always (lopan keeps nothing of a node dropped, so a demoted selection is lost)
 *   those in view and big enough there to be open, all at once
 *   those in a margin around the view (MARGIN of it), to have them when it pans: those already
 *   shown stay, and MARGIN_STEP more each build, nearest first, so a zoom does not bring in a
 *   screenful of buckets around it in one go (each a text lopan must fetch)
 * nearest the middle first, up to PROMOTE_MAX chunks. *pending: margin buckets still to come.
 * No view: all of them. */
internal void decide(Arena *arena, BucketBox const *bx, u32 n, Visible const *vis, u8 *shown, b32 *pending) {
    *pending = b_false;
    if (!vis) {
        for (u32 i = 0; i < n; i++)
            shown[i] = 1;
        return;
    }
    f64 mx = (vis->x1 - vis->x0) * MARGIN, my = (vis->y1 - vis->y0) * MARGIN;
    f64 cx = (vis->x0 + vis->x1) / 2, cy = (vis->y0 + vis->y1) / 2;
    f64 open = vis->open > 0 ? vis->open : OPEN_PX;
    ArenaTemp t = ScratchGet(&arena, 1);
    Near *near = PushArrayNoZero(t.arena, Near, n + 1);
    u32 count = 0, budget = PROMOTE_MAX;
    for (u32 i = 0; i < n; i++) {
        BucketBox const *b = &bx[i];
        shown[i] = 0;
        if (b->selected) {
            shown[i] = 1;
            budget = budget > b->count ? budget - b->count : 0;
            continue;
        }
        if (sqrt(b->w * b->h) * vis->scale < open * PROMOTE_AT)
            continue;
        b32 in_view = b->x < vis->x1 && b->x + b->w > vis->x0 && b->y < vis->y1 && b->y + b->h > vis->y0;
        b32 in_margin =
            b->x < vis->x1 + mx && b->x + b->w > vis->x0 - mx && b->y < vis->y1 + my && b->y + b->h > vis->y0 - my;
        if (!in_margin)
            continue;
        /* in view, or kept: first (class 0); new in the margin: after (class 1), a few a build */
        f64 dx = b->x + b->w / 2 - cx, dy = b->y + b->h / 2 - cy;
        f64 cls = in_view || b->was ? 0 : 1e300;
        near[count++] = (Near){ cls + dx * dx + dy * dy, i };
    }
    Sort(near, count, sizeof(Near), near_cmp, 0);
    u32 step = MARGIN_STEP;
    for (u32 k = 0; k < count && bx[near[k].bucket].count <= budget; k++) {
        if (near[k].distance >= 1e300) {
            if (!step) {
                *pending = b_true;
                break;
            }
            step--;
        }
        shown[near[k].bucket] = 1;
        budget -= bx[near[k].bucket].count;
    }
    ScratchRelease(t);
}

b32 Map_ViewChanges(Map *map, Visible const *vis) {
    Build *b = &map->builds[map->cur];
    if (!b->bucket_count)
        return b_false;
    ArenaTemp t = ScratchGet(0, 0);
    BucketBox *bx = PushArrayNoZero(t.arena, BucketBox, b->bucket_count);
    i64 sel = -1;
    if (vis && vis->sel.size && Str8HasPrefix(vis->sel, Str8Lit("0x"))) {
        i64 ci = chunk_at(b->snapshot, b->chunks, Str8ToU64(Str8Skip(vis->sel, 2), 16));
        if (ci >= 0)
            sel = b->bucket_of[ci];
    }
    for (u32 i = 0; i < b->bucket_count; i++) {
        Bin *bk = &b->buckets[i];
        b32 selected = sel == (i64)i || (vis && Str8Match(bk->id, vis->sel));
        bx[i] = (BucketBox){ bk->x, bk->y, bk->w, bk->h, bk->count, selected, bk->promoted };
    }
    u8 *shown = PushArray(t.arena, u8, b->bucket_count);
    b32 pending = b_false;
    decide(t.arena, bx, b->bucket_count, vis, shown, &pending);
    b32 differs = view_reads(vis) != b->texts && b->promoted > 0;
    for (u32 i = 0; i < b->bucket_count && !differs; i++)
        differs = (b32)shown[i] != b->buckets[i].promoted;
    ScratchRelease(t);
    return differs;
}

/* Close enough for chunks to be read: a line of text (2 map units) at least READ_PX high, times
 * lopan's interface scale (its OPEN is 150 px times that). Farther, a chunk is a box with its name:
 * lopan draws a text leaf's lines even far away, as grey bars, and fetches its text to know them,
 * a round trip for every bucket on screen. No view: always. */
internal b32 view_reads(Visible const *vis) {
    if (!vis)
        return b_true;
    f64 ui = vis->open > 0 ? vis->open / 150.0 : 1.0;
    return vis->scale * 2 >= READ_PX * ui;
}

internal u32 frozen_at(Map *map, u64 addr);
internal void frozen_keep(Map *map, u64 const *addr, u8 *const *bytes, u32 const *got, u32 count);

void Map_SetRelative(Map *map, b32 relative) {
    map->relative = relative;
}

/* where a build's time goes, on stderr, if HEAPPOPOTAMUS_PROF is set: the ms since the mark before */
internal void prof(char const *what) {
    static int on = -1;
    static u64 last;
    if (on < 0)
        on = getenv("HEAPPOPOTAMUS_PROF") != 0;
    if (!on)
        return;
    u64 now = clock_ms();
    if (what)
        OS_EPrintF("  %-28s %5llu ms\n", what, (unsigned long long)(now - last));
    last = now;
}

b32 Map_Build(Map *map, Proc *p, Model *m, ViewKind view, Visible const *vis) {
    u64 t0 = clock_ms();
    prof(0);
    Build *prev = &map->builds[map->cur];
    map->cur ^= 1;
    Build *b = &map->builds[map->cur];
    Arena *arena = b->arena;
    ArenaClear(arena);
    Arena *a_keep = b->arena;
    MemZero(b, sizeof(*b));
    b->arena = a_keep;

    ModelStats stats;
    u32 n = 0;
    Chunk *chunks;
    Mappings maps;
    if (map->frozen) {
        /* paused: the chunks, mappings and figures of the build the pause began at (what helpers said
         * then, too) */
        n = map->fz_n;
        chunks = PushArrayNoZero(arena, Chunk, n + 1);
        MemCopy(chunks, map->fz_chunks, (usize)n * sizeof(Chunk));
        stats = map->fz_stats;
        maps = map->fz_maps;
    } else {
        chunks = Model_Snapshot(m, arena, &n, &stats);
        maps = Proc_Maps(p, arena);
        prof("snapshot");
        if (!map->detected) {
            /* which of the specs' allocators it has: looked for in its files, once */
            u32 nfiles = 0;
            String8 *files = Proc_MappedFiles(p, arena, &nfiles);
            map->runtimes = Alloc_Detect(files, nfiles);
            map->detected = nfiles > 0;
            for (u32 id = 1; id < Alloc_Count() && id < ArrayCount(map->helpers); id++)
                if (map->runtimes >> id & 1)
                    map->helpers[id] = Helper_Start(Alloc_Get(id), Proc_Pid(p));
            /* the first map with what they have to say: their first run waited for, a moment */
            for (u32 id = 1; id < ArrayCount(map->helpers); id++)
                Helper_WaitFirst(map->helpers[id], 2000);
        }
        /* what the helpers said last: their chunks among the rest, their regions' names */
        {
            HelperSays all = { 0 };
            all.regions = PushArrayNoZero(arena, HelperRegion, 1);
            all.chunks = PushArrayNoZero(arena, HelperChunk, 1);
            all.stats = PushArrayNoZero(arena, String8, 1);
            u32 *by = PushArrayNoZero(arena, u32, 1);
            for (u32 id = 1; id < ArrayCount(map->helpers); id++) {
                if (!map->helpers[id])
                    continue;
                HelperSays one = Helper_Says(map->helpers[id], arena);
                HelperRegion *rg = PushArrayNoZero(arena, HelperRegion, all.region_count + one.region_count + 1);
                MemCopy(rg, all.regions, all.region_count * sizeof(HelperRegion));
                MemCopy(rg + all.region_count, one.regions, one.region_count * sizeof(HelperRegion));
                all.regions = rg;
                all.region_count += one.region_count;
                HelperChunk *ch = PushArrayNoZero(arena, HelperChunk, all.chunk_count + one.chunk_count + 1);
                u32 *by2 = PushArrayNoZero(arena, u32, all.chunk_count + one.chunk_count + 1);
                MemCopy(ch, all.chunks, all.chunk_count * sizeof(HelperChunk));
                MemCopy(by2, by, all.chunk_count * sizeof(u32));
                for (u32 k = 0; k < one.chunk_count; k++) {
                    ch[all.chunk_count + k] = one.chunks[k];
                    by2[all.chunk_count + k] = id;
                }
                all.chunks = ch;
                by = by2;
                all.chunk_count += one.chunk_count;
                /* their stats, for the window's panel */
                String8 *st = PushArrayNoZero(arena, String8, all.stat_count + one.stat_count + 1);
                MemCopy(st, all.stats, all.stat_count * sizeof(String8));
                for (u32 k = 0; k < one.stat_count; k++)
                    st[all.stat_count + k] = one.stats[k];
                all.stats = st;
                all.stat_count += one.stat_count;
            }
            map->says = all;
            map->said_by = by;
            if (all.chunk_count) {
                /* a chunk not on the map yet (one the events did not see): added, as found */
                Chunk *more = PushArrayNoZero(arena, Chunk, n + all.chunk_count + 1);
                MemCopy(more, chunks, (usize)n * sizeof(Chunk));
                u32 k = n, none = Model_NoStack(m);
                for (u32 i = 0; i < all.chunk_count; i++) {
                    HelperChunk *hc = &all.chunks[i];
                    i64 at = chunk_at(chunks, n, hc->addr);
                    if (at >= 0 || !hc->size)
                        continue;
                    more[k++] = (Chunk){ hc->addr, hc->size, BORN_BEFORE, none, (u16)by[i], 0, 0 };
                    stats.live_bytes += hc->size;
                }
                if (k > n) {
                    Sort(more, k, sizeof(Chunk), chunk_addr_cmp, 0);
                    chunks = more;
                    n = k;
                }
            }
        }
        chunks = walked_in(map, p, m, maps, chunks, &n, &stats.live_bytes, arena);
    }
    prof("helpers, mappings");
    ChunkInfo *info = PushArray(arena, ChunkInfo, n + 1);

    prof("info");
    /* groups: regions or sites */
    u32 *site = PushArrayNoZero(arena, u32, n + 1);
    for (u32 i = 0; i < n; i++)
        site[i] = site_of(map, p, m, maps, chunks[i].stack);
    Group *groups = PushArray(arena, Group, Max(map->site_count, 1u) + n + maps.count + 1);
    u32 group_count = 0;
    {
        /* keys to groups: few of them, so a list looked through is enough (sites: by number) */
        for (u32 i = 0; i < n; i++) {
            String8 name, key;
            if (view == View_Site) {
                key = map->sites[site[i]].name;
                name = key;
            } else {
                key = region_key(arena, maps, &chunks[i], &name);
            }
            u32 g = 0;
            for (; g < group_count; g++)
                if (Str8Match(groups[g].key, key))
                    break;
            if (g == group_count) {
                groups[g].key = key;
                groups[g].name = name;
                groups[g].first_addr = chunks[i].addr;
                group_count++;
            }
            info[i].group = g;
            groups[g].count++;
            groups[g].bytes += chunks[i].size;
        }
        for (u32 g = 0; g < group_count; g++)
            groups[g].chunks = PushArrayNoZero(arena, u32, groups[g].count);
        for (u32 i = 0; i < n; i++) {
            Group *g = &groups[info[i].group];
            g->chunks[g->n++] = i;
        }
        if (view == View_Address)
            mapping_groups(arena, map, p, m, maps, chunks, n, groups, &group_count);
        Sort(groups, group_count, sizeof(Group), view == View_Site ? group_name_cmp : group_cmp, 0);
        for (u32 g = 0; g < group_count; g++)
            for (u32 k = 0; k < groups[g].n; k++)
                info[groups[g].chunks[k]].group = g;
    }

    prof("groups");
    /* buckets in each group */
    Split *splits = PushArray(arena, Split, group_count + 1);
    u32 bucket_total = 0;
    for (u32 g = 0; g < group_count; g++) {
        Group *gr = &groups[g];
        Split *s = &splits[g];
        s->bucket_of = PushArrayNoZero(arena, u32, gr->n + 1);
        s->ids = PushArrayNoZero(arena, String8, gr->n + 1);
        s->first = PushArrayNoZero(arena, u32, gr->n + 1);
        s->n = PushArrayNoZero(arena, u32, gr->n + 1);
        if (!gr->n)
            continue; /* a mapping: no buckets */
        u64 first = chunks[gr->chunks[0]].addr, last = chunks[gr->chunks[gr->n - 1]].addr;
        u64 span = 16;
        while (span && (first ^ last) >= span)
            span <<= 1;
        if (!span)
            span = 1ull << 63;
        String8 key = view == View_Site ? Str8F(arena, "site-%.*s", Str8Expand(gr->key)) : gr->key;
        split_range(arena, chunks, gr, 0, gr->n, first & ~(span - 1), span, key, s);
        bucket_total += s->count;
    }

    prof("buckets");
    /* the nodes: the root, the groups, the buckets of each group, the chunks of each bucket */
    u32 node_count = 1 + group_count + bucket_total + n;
    TNode *nodes = PushArray(arena, TNode, node_count + 1);
    nodes[0].kind = N_Root;
    nodes[0].id = Str8Lit(".");
    nodes[0].key = Str8Hash(nodes[0].id);
    nodes[0].parent = ~0u;
    {
        String8 how = Proc_Held(p) ? Str8Lit(", ended") : Proc_Alive(p) ? Str8Lit("") : Str8Lit(", gone");
        /* the tap not loaded is trouble, but not for a runtime with no malloc to tap (Go): said otherwise */
        Runtime const *bare = Runtime_NoMalloc(map->runtimes);
        if (bare)
            how = Str8F(arena, "%.*s, %s", Str8Expand(how), bare->language);
        else if (Proc_TapTrouble(p, arena).size)
            how = Str8Cat2(arena, how, Str8Lit(", the tap did not load"));
        /* a runtime of the program's whose plugin would not load: its heap is read as anyone's */
        for (u32 id = 1; id < Alloc_Count() && id < 64; id++)
            if (map->runtimes >> id & 1 && Alloc_Get(id)->describe.size && !Runtime_Of(id))
                how = Str8F(arena, "%.*s, its %.*s runtime did not load (heappopotamus runtimes)", Str8Expand(how),
                            Str8Expand(Alloc_Get(id)->describe));
        nodes[0].name = Str8F(arena, "%.*s (pid %d%.*s)  %u chunks  %.*s", Str8Expand(Proc_Name(p)), Proc_Pid(p),
                              Str8Expand(how), n, Str8Expand(size_text(arena, stats.live_bytes)));
    }
    nodes[0].first = 1;
    nodes[0].count = group_count;
    u32 next_bucket = 1 + group_count, next_chunk = 1 + group_count + bucket_total;
    for (u32 g = 0; g < group_count; g++) {
        TNode *gn = &nodes[1 + g];
        Group *gr = &groups[g];
        gn->kind = gr->mapping ? N_Mapping : N_Group;
        gn->id = view == View_Site ? Str8F(arena, "site-%.*s", Str8Expand(gr->key)) : gr->key;
        gn->key = Str8Hash(gn->id);
        gn->bytes = gr->bytes;
        gn->name = gr->mapping ? gr->name
                               : Str8F(arena, "%.*s  %u chunks  %.*s", Str8Expand(gr->name), gr->count,
                                       Str8Expand(size_text(arena, gr->bytes)));
        if (Str8Match(gr->key, Str8Lit("heap")) && stats.brks)
            gn->name = Str8F(arena, "%.*s  (its end moved by %.*s too, %llu times)", Str8Expand(gn->name),
                             Str8Expand(map->sites[site_of(map, p, m, maps, stats.brk_stack)].name),
                             (unsigned long long)stats.brks);
        gn->parent = 0;
        gn->first = next_bucket;
        gn->count = splits[g].count;
        for (u32 k = 0; k < splits[g].count; k++) {
            TNode *bn = &nodes[next_bucket++];
            bn->kind = N_Bucket;
            bn->id = splits[g].ids[k];
            bn->key = Str8Hash(bn->id);
            u64 lo = chunks[gr->chunks[splits[g].first[k]]].addr;
            /* its name says what is in it: the site most of its chunks come from, how many, and where */
            u32 best = 0, best_n = 0;
            for (u32 j = 0; j < splits[g].n[k]; j++) {
                u32 sj = site[gr->chunks[splits[g].first[k] + j]], same = 0;
                for (u32 q = 0; q < splits[g].n[k]; q++)
                    same += site[gr->chunks[splits[g].first[k] + q]] == sj;
                if (same > best_n) {
                    best_n = same;
                    best = sj;
                }
                if (best_n * 2 > splits[g].n[k])
                    break;
            }
            String8 most = map->sites[best].name;
            if (Str8Match(most, Str8Lit("(found)")) && splits[g].n[k]) {
                /* found by walking (no call site): named by what they are, their region's few letters */
                Chunk *c0 = &chunks[gr->chunks[splits[g].first[k]]];
                String8 rname;
                String8 rkey = region_key(arena, maps, c0, &rname);
                most = region_short(arena, rkey, rname, View_Address);
            }
            bn->name = best_n == splits[g].n[k]
                           ? Str8F(arena, "%.*s x%u  %llx", Str8Expand(most), best_n, (unsigned long long)lo)
                           : Str8F(arena, "%.*s x%u +%u  %llx", Str8Expand(most), best_n, splits[g].n[k] - best_n,
                                   (unsigned long long)lo);
            bn->parent = 1 + g;
            bn->first = next_chunk;
            bn->count = splits[g].n[k];
            for (u32 j = 0; j < splits[g].n[k]; j++) {
                u32 ci = gr->chunks[splits[g].first[k] + j];
                TNode *cn = &nodes[next_chunk];
                cn->kind = N_Chunk;
                cn->name = map->sites[site[ci]].name;
                cn->parent = (u32)(bn - nodes);
                cn->chunk = ci;
                cn->lines = lines_known(map, &chunks[ci]);
                info[ci].node = next_chunk;
                info[ci].bucket = (u32)(bn - nodes);
                next_chunk++;
            }
        }
    }

    prof("nodes");
    /* where the buckets would be, their chunks as they will look (pass 1): which the view shows */
    u32 bucket_first = 1 + group_count;
    for (i64 i = node_count - 1; i >= 0; i--)
        flow_size(nodes, (u32)i, prev);
    nodes[0].x = nodes[0].y = 0;
    flow_place(nodes, 0);
    {
        BucketBox *bx = PushArray(arena, BucketBox, bucket_total + 1);
        i64 sel_bucket = -1;
        if (vis && vis->sel.size) {
            if (Str8HasPrefix(vis->sel, Str8Lit("0x"))) {
                i64 ci = chunk_at(chunks, n, Str8ToU64(Str8Skip(vis->sel, 2), 16));
                if (ci >= 0)
                    sel_bucket = info[ci].bucket;
            }
            for (u32 k2 = 0; k2 < bucket_total && sel_bucket < 0; k2++)
                if (Str8Match(nodes[bucket_first + k2].id, vis->sel))
                    sel_bucket = bucket_first + k2;
        }
        for (u32 k2 = 0; k2 < bucket_total; k2++) {
            TNode *bn = &nodes[bucket_first + k2];
            Bin *was = prev->index.size ? bin_find(prev, bn->id) : 0;
            bx[k2] = (BucketBox){
                bn->x, bn->y, bn->w, bn->h, bn->count, (i64)(bucket_first + k2) == sel_bucket, was && was->promoted
            };
        }
        u8 *shown = PushArray(arena, u8, bucket_total + 1);
        decide(arena, bx, bucket_total, vis, shown, &b->pending);
        for (u32 k2 = 0; k2 < bucket_total; k2++) {
            TNode *bn = &nodes[bucket_first + k2];
            bn->promoted = shown[k2];
            for (u32 c = bn->first; c < bn->first + bn->count; c++) {
                nodes[c].promoted = shown[k2];
                if (shown[k2]) {
                    /* a chunk shown: an id (its address), and a place it keeps */
                    nodes[c].id = Str8F(arena, "0x%llx", (unsigned long long)chunks[nodes[c].chunk].addr);
                    nodes[c].key = Str8Hash(nodes[c].id);
                }
                /* what points into a summary points to the bucket */
                info[nodes[c].chunk].node = shown[k2] ? c : bucket_first + k2;
            }
            if (shown[k2])
                b->promoted += bn->count;
        }
    }

    b->texts = view_reads(vis);

    prof("layout 1, promote");
    /* the first bytes of the chunks shown: the only memory read */
    {
        u32 want = b->promoted;
        u64 *src = PushArrayNoZero(arena, u64, want + 1);
        u8 **dst = PushArrayNoZero(arena, u8 *, want + 1);
        u32 *len = PushArrayNoZero(arena, u32, want + 1);
        u32 *got = PushArray(arena, u32, want + 1);
        u32 *which = PushArrayNoZero(arena, u32, want + 1);
        u32 k2 = 0;
        for (u32 i = 0; i < n; i++) {
            if (!nodes[info[i].node].promoted || nodes[info[i].node].kind != N_Chunk)
                continue;
            which[k2] = i;
            src[k2] = chunks[i].addr;
            Runtime const *rt = runtime_of(map, chunks[i].allocator);
            len[k2] = (u32)Min(chunks[i].size, (u64)Max((u32)SCAN_MAX, rt ? rt->read_max : 0));
            dst[k2] = PushArrayNoZero(arena, u8, len[k2] + 8);
            k2++;
        }
        if (!map->frozen) {
            Proc_ReadMany(p, src, dst, len, got, k2);
        } else {
            /* paused: the bytes as they were at the pause where they were read then; the rest now, all
             * at once, and kept so they stay these until it ends */
            u32 *miss = PushArrayNoZero(arena, u32, k2 + 1), misses = 0;
            for (u32 i = 0; i < k2; i++) {
                u32 lo = frozen_at(map, src[i]);
                if (lo < map->fz_read && map->fz_addr[lo] == src[i]) {
                    got[i] = Min(len[i], map->fz_got[lo]);
                    MemCopy(dst[i], map->fz_bytes[lo], got[i]);
                    info[which[i]].late = map->fz_late[lo];
                } else {
                    info[which[i]].late = b_true;
                    miss[misses++] = i;
                }
            }
            if (misses) {
                u64 *msrc = PushArrayNoZero(arena, u64, misses);
                u8 **mdst = PushArrayNoZero(arena, u8 *, misses);
                u32 *mlen = PushArrayNoZero(arena, u32, misses), *mgot = PushArrayNoZero(arena, u32, misses);
                for (u32 j = 0; j < misses; j++) {
                    msrc[j] = src[miss[j]];
                    mdst[j] = dst[miss[j]];
                    mlen[j] = len[miss[j]];
                }
                Proc_ReadMany(p, msrc, mdst, mlen, mgot, misses);
                for (u32 j = 0; j < misses; j++)
                    got[miss[j]] = mgot[j];
                frozen_keep(map, msrc, mdst, mgot, misses);
            }
        }
        /* kept, for a pause */
        b->read_addr = src;
        b->read_bytes = dst;
        b->read_got = got;
        b->read_count = k2;
        for (u32 i = 0; i < k2; i++) {
            info[which[i]].bytes = dst[i];
            info[which[i]].got = got[i];
        }
        /* what their runtimes say they are: each runtime its chunks, all at once */
        b32 *done = PushArray(arena, b32, k2 + 1);
        for (u32 i = 0; i < k2; i++) {
            Runtime const *rt = runtime_of(map, chunks[which[i]].allocator);
            if (done[i] || !rt || !rt->describe)
                continue;
            u32 cnt = 0;
            u32 *mine = PushArrayNoZero(arena, u32, k2 - i + 1);
            for (u32 j = i; j < k2; j++)
                if (!done[j] && runtime_of(map, chunks[which[j]].allocator) == rt) {
                    mine[cnt++] = j;
                    done[j] = b_true;
                }
            Chunk *cs = PushArrayNoZero(arena, Chunk, cnt + 1);
            u8 **bs = PushArrayNoZero(arena, u8 *, cnt + 1);
            u32 *gs = PushArrayNoZero(arena, u32, cnt + 1);
            Described *ds = PushArray(arena, Described, cnt + 1);
            for (u32 j = 0; j < cnt; j++) {
                cs[j] = chunks[which[mine[j]]];
                bs[j] = dst[mine[j]];
                gs[j] = got[mine[j]];
            }
            rt->describe(p, cs, bs, gs, cnt, arena, ds);
            for (u32 j = 0; j < cnt; j++)
                info[which[mine[j]]].desc = ds[j];
        }
        /* what helpers call a chunk, where its runtime said nothing */
        for (u32 h = 0; h < map->says.chunk_count; h++) {
            HelperChunk *hc = &map->says.chunks[h];
            i64 at = chunk_at(chunks, n, hc->addr);
            if (at < 0 || chunks[at].addr != hc->addr || !hc->name.size || info[at].desc.kind.size)
                continue;
            info[at].desc.kind = hc->name;
        }
    }

    prof("read");
    /* the texts of the buckets, with what they mention and point to */
    u64 now = clock_ms();
    b->buckets = PushArray(arena, Bin, bucket_total + 1);
    b->memos = PushArray(arena, Memo, n + 1);
    Out refs = OutMake(), edges = OutMake();
    for (u32 bi = 1 + group_count; bi < 1 + group_count + bucket_total; bi++) {
        TNode *bn = &nodes[bi];
        {
            HashCtx ctx;
            HashBegin(&ctx);
            for (u32 c = bn->first; c < bn->first + bn->count; c++) {
                u32 ci = nodes[c].chunk;
                HashUpdate(&ctx, Str8((u8 *)&chunks[ci], sizeof(Chunk)));
                HashUpdate(&ctx, map->sites[site[ci]].name);
            }
            bn->set = HashToHex(arena, HashEnd(&ctx));
        }
        if (!bn->promoted) {
            /* a summary: a line per chunk, made when asked for; its hash, of its chunks */
            Bin *bk = &b->buckets[b->bucket_count++];
            bk->id = bn->id;
            bk->summary = b_true;
            bk->count = bn->count;
            bk->chunk_of = PushArrayNoZero(arena, u32, bn->count + 1);
            for (u32 c = bn->first; c < bn->first + bn->count; c++)
                bk->chunk_of[c - bn->first] = nodes[c].chunk;
            bn->hash = bn->set;
            /* no lines: lopan draws it as a box with its name and asks nothing for it. With lines
             * it would draw them as grey bars, and to know their lengths fetch its text: three round
             * trips for every summary on screen, which over a slow link is what makes zooming lag */
            bn->line0 = 0;
            bn->line1 = 0;
            bn->lines = 0;
            continue;
        }
        TextOut t = { 0 };
        t.text = OutMake();
        t.paint = OutMake();
        t.refs = refs;
        t.edges = edges;
        Out hunks = OutMake();
        usize refs_from = ArenaPos(refs.arena);
        for (u32 c = bn->first; c < bn->first + bn->count; c++) {
            TNode *cn = &nodes[c];
            usize text_from = OutString(&t.text).size;
            cn->line0 = t.line + 1;
            chunk_text(arena, &t, chunks, n, info, nodes, cn->chunk, cn->name, lines_most(map, &chunks[cn->chunk]));
            if (info[cn->chunk].desc.kind.size)
                cn->name = info[cn->chunk].desc.kind; /* what it is, more than where it was made */
            cn->line1 = t.line;
            cn->lines = cn->line1 - cn->line0 + 1;
            lines_keep(map, chunks[cn->chunk].addr, cn->lines);
            cn->lines = Max(cn->lines, lines_most(map, &chunks[cn->chunk]));
            if (!b->texts)
                cn->line0 = cn->line1 = 0; /* far: a box with its name; its size as if it had its lines */
            String8 text = Str8Skip(OutString(&t.text), text_from);
            cn->hash = hash_hex(arena, text);

            /* what it was: kept, and what changed shown for a while */
            Memo *memo = &b->memos[b->memo_count++];
            memo->addr = chunks[cn->chunk].addr;
            memo->text = Str8Copy(arena, text);
            memo->late = info[cn->chunk].late;
            Memo *was = memo_find(prev, memo->addr);
            if (was && was->late)
                was = 0; /* read during a pause: nothing to compare with */
            if (was && !Str8Match(was->text, memo->text)) {
                memo->prev = Str8Copy(arena, was->text);
                memo->changed_ms = now;
            } else if (was) {
                memo->prev = Str8Copy(arena, was->prev);
                memo->changed_ms = was->changed_ms;
            } else if (prev->index.size && chunks[cn->chunk].born_ns != BORN_BEFORE &&
                       chunks[cn->chunk].born_ns > prev->latest_born) {
                memo->changed_ms = now; /* new since the last look (not one shown again) */
            }
            if (memo->changed_ms)
                chunk_hunks(&hunks, memo, cn->line0, now);
        }
        refs = t.refs;
        edges = t.edges;
        bn->line0 = b->texts ? 1 : 0;
        bn->line1 = b->texts ? t.line : 0;
        bn->lines = t.line;
        if (!b->texts)
            ArenaPopTo(refs.arena, refs_from); /* mentions are of lines, and far there are none */
        Bin *bk = &b->buckets[b->bucket_count++];
        bk->id = bn->id;
        bk->text = Str8Copy(arena, OutString(&t.text));
        bk->paint = Str8Copy(arena, OutString(&t.paint));
        bk->hunks = Str8Copy(arena, OutString(&hunks));
        /* of its text and of what is shown as changed in it: lopan keeps both until the hash
         * changes, so marks that have had their time go when they do */
        {
            HashCtx ctx;
            HashBegin(&ctx);
            HashUpdate(&ctx, bk->text);
            HashUpdate(&ctx, bk->hunks);
            bn->hash = HashToHex(arena, HashEnd(&ctx));
        }
        OutRelease(&t.text);
        OutRelease(&t.paint);
        OutRelease(&hunks);
    }
    Sort(b->memos, b->memo_count, sizeof(Memo), memo_cmp, 0);

    prof("texts");
    /* hashes of the groups and the root: of their children's (a bucket's of its chunks, open or not:
     * zooming into one changes nothing above it) */
    for (i64 i = 1 + group_count - 1; i >= 0; i--) {
        TNode *pn = &nodes[i];
        HashCtx ctx;
        HashBegin(&ctx);
        for (u32 c = pn->first; c < pn->first + pn->count; c++) {
            HashUpdate(&ctx, nodes[c].kind == N_Bucket ? nodes[c].set : nodes[c].hash);
            HashUpdate(&ctx, nodes[c].name);
        }
        pn->hash = pn->kind == N_Mapping ? hash_hex(arena, pn->name) : HashToHex(arena, HashEnd(&ctx));
    }

    /* what kind of change each node had since the build before (none while frozen: the view only) */
    {
        b->marks = PushArray(arena, Mark, node_count + 1);
        b->mark_count = node_count;
        b32 compare = prev->index.size && !map->frozen;
        Chunk *was = prev->snapshot;
        u32 nwas = prev->chunks;
        u8 *kind = PushArray(arena, u8, node_count + 1);
        u64 *bytes = PushArray(arena, u64, node_count + 1);
        /* chunks: born since, filled or emptied, written */
        for (u32 i = 1 + group_count + bucket_total; i < node_count; i++) {
            TNode *cn = &nodes[i];
            Chunk *c = &chunks[cn->chunk];
            bytes[i] = c->size;
            if (!compare)
                continue;
            i64 at = chunk_at(was, nwas, c->addr);
            Chunk *w = at >= 0 && was[at].addr == c->addr ? &was[at] : 0;
            /* freed and given out again at the same address since: a chunk of its own, as new */
            if (!w || w->size != c->size || w->allocator != c->allocator || w->born_ns != c->born_ns)
                kind[i] = Kind_New;
            else if (w->used != c->used)
                kind[i] = Kind_Busy;
            else if (cn->promoted) {
                Memo *mw = memo_find(prev, c->addr), *mn = memo_find(b, c->addr);
                if (mw && mn && !mw->late && !Str8Match(mw->text, mn->text))
                    kind[i] = Kind_Written;
            }
        }
        /* buckets: chunks come or gone (against the build before, in its range of addresses), else as
         * their chunks */
        for (u32 i = 1 + group_count; i < 1 + group_count + bucket_total; i++) {
            TNode *bn = &nodes[i];
            u32 kept = 0, busy = 0, written = 0;
            for (u32 c = bn->first; c < bn->first + bn->count; c++) {
                bytes[i] += bytes[c];
                kept += kind[c] != Kind_New;
                busy += kind[c] == Kind_Busy;
                written += kind[c] == Kind_Written;
            }
            if (!compare)
                continue;
            usize slash = Str8FindByteRev(bn->id, '/');
            String8 range = slash == STR8_NOT_FOUND ? Str8(0, 0) : Str8Skip(bn->id, slash + 1);
            u64 lo = Str8ToU64(Str8Eat(&range, '+'), 16), span = Str8ToU64(range, 16);
            u32 before = 0;
            u32 site0 = bn->count ? site[nodes[bn->first].chunk] : 0;
            u16 alloc0 = bn->count ? chunks[nodes[bn->first].chunk].allocator : 0;
            for (u32 k = chunk_from(was, nwas, lo); k < nwas && was[k].addr < lo + span; k++)
                if (was[k].allocator == alloc0 && (view != View_Site || prev->site[k] == site0))
                    before++;
            u32 added = bn->count - kept, gone = before > kept ? before - kept : 0;
            if (added || gone)
                kind[i] = added >= gone ? Kind_New : Kind_Removed;
            else if (written)
                kind[i] = Kind_Written;
            else if (busy)
                kind[i] = Kind_Busy;
        }
        /* regions and the program: grew or shrank by a step (5%), else their most telling child's */
        for (i64 i = 1 + group_count - 1; i >= 0; i--) {
            TNode *pn = &nodes[i];
            if (pn->kind == N_Mapping)
                bytes[i] = pn->bytes;
            u8 best = Kind_None;
            for (u32 c = pn->first; c < pn->first + pn->count; c++) {
                if (pn->kind != N_Mapping)
                    bytes[i] += bytes[c];
                if (kind[c] && (!best || kind[c] < best) && kind[c] != Kind_Grew && kind[c] != Kind_Shrank)
                    best = kind[c];
                else if ((kind[c] == Kind_Grew || kind[c] == Kind_Shrank) && (!best || best == Kind_Busy))
                    best = Kind_Written; /* a region inside that grew: here, something changed */
            }
            if (!compare)
                continue;
            Mark *mw = mark_find(prev->marks, prev->mark_count, pn->key);
            u64 then = mw ? mw->bytes : 0, now_b = bytes[i];
            if (then && now_b * 20 >= then * 21)
                kind[i] = Kind_Grew;
            else if (then && now_b * 20 <= then * 19)
                kind[i] = Kind_Shrank;
            else
                kind[i] = best;
        }
        for (u32 i = 0; i < node_count; i++)
            b->marks[i] = (Mark){ nodes[i].key, bytes[i], kind[i] };
        Sort(b->marks, b->mark_count, sizeof(Mark), mark_key_cmp, 0);
    }

    prof("hashes, kinds");
    /* boxes again, the chunks shown as they are (pass 2): sizes from the chunks up, then places from the root down */
    for (i64 i = node_count - 1; i >= 0; i--)
        flow_size(nodes, (u32)i, prev);
    nodes[0].x = 0;
    nodes[0].y = 0;
    flow_place(nodes, 0);
    b->places = PushArrayNoZero(arena, Place, node_count);
    for (u32 i = 0; i < node_count; i++)
        if (nodes[i].key)
            b->places[b->place_count++] =
                (Place){ nodes[i].key, nodes[i].slot_w, nodes[i].slot_h, nodes[i].column, nodes[i].gap, nodes[i].col };
    Sort(b->places, b->place_count, sizeof(Place), place_cmp, 0);

    prof("layout 2, places");
    /* the index */
    Out o = OutMake();
    OutStr(&o, Str8Lit("lopan\t1\n"));
    char const *kinds[] = { "dir", "dir", "file", "chunk", "file" };
    for (u32 i = 0; i < node_count; i++) {
        TNode *nd = &nodes[i];
        if (nd->kind == N_Chunk && !nd->promoted)
            continue;
        OutStr(&o, Str8Lit("n\t"));
        OutField(&o, nd->id);
        OutStr(&o, Str8Lit("\t"));
        if (nd->parent != ~0u)
            OutField(&o, nodes[nd->parent].id);
        OutF(&o, "\t%s\t%.*s\t%u\t%u\t", kinds[nd->kind], Str8Expand(nd->hash), nd->line0, nd->line1);
        OutField(&o, nd->name);
        OutStr(&o, Str8Lit("\n"));
    }
    u32 emitted = 0;
    b->span_lo = PushArrayNoZero(arena, u64, node_count + 1);
    b->span_hi = PushArrayNoZero(arena, u64, node_count + 1);
    b->span_name = PushArrayNoZero(arena, String8, node_count + 1);
    b->span_count = 0;
    for (u32 i = 0; i < node_count; i++) {
        TNode *nd = &nodes[i];
        if (nd->kind == N_Chunk && !nd->promoted)
            continue;
        emitted++;
        if (nd->kind == N_Mapping && Str8HasPrefix(nd->id, Str8Lit("map-"))) {
            u64 lo = Str8ToU64(Str8Skip(nd->id, 4), 16);
            b->span_lo[b->span_count] = lo;
            b->span_hi[b->span_count] = lo + nd->bytes;
            usize cut = Str8FindSubstr(nd->name, Str8Lit("  ")); /* its name, less its size and permissions */
            b->span_name[b->span_count++] = cut == STR8_NOT_FOUND ? nd->name : Str8Prefix(nd->name, cut);
        }
        if (nd->kind == N_Chunk) {
            OutStr(&o, Str8Lit("a\t"));
            OutField(&o, nd->id);
            OutF(&o, "\tcols\t%u\n", CHUNK_COLS);
            OutStr(&o, Str8Lit("a\t"));
            OutField(&o, nd->id);
            OutF(&o, "\tbytes\t%llu\n", (unsigned long long)chunks[nd->chunk].size);
            /* all its bytes, a page at a time, for lopan's pager: what each is said there (its cells), so a
             * small chunk has its page too, though its box shows all of it */
            u64 size = chunks[nd->chunk].size;
            if (size) {
                OutStr(&o, Str8Lit("a\t"));
                OutField(&o, nd->id);
                OutF(&o, "\tpages\t%llu\n", (unsigned long long)((size + PAGE_BYTES - 1) / PAGE_BYTES));
            }
        }
        if (nd->kind == N_Mapping && nd->bytes) {
            OutStr(&o, Str8Lit("a\t"));
            OutField(&o, nd->id);
            OutF(&o, "\tpages\t%llu\n", (unsigned long long)((nd->bytes + PAGE_BYTES - 1) / PAGE_BYTES));
        }
        b32 leaf = nd->kind == N_Chunk || nd->kind == N_Mapping || (nd->kind == N_Bucket && !nd->promoted);
        /* a summary is a leaf without text, a box with its name; so is a chunk while too far to read */
        b32 text = nd->kind == N_Chunk && b->texts;
        f64 x = map->relative ? nd->rx : nd->x, y = map->relative ? nd->ry : nd->y;
        if (i == 0)
            x = y = 0;
        OutStr(&o, Str8Lit("b\t"));
        OutField(&o, nd->id);
        OutF(&o, "\t%.2f\t%.2f\t%.2f\t%.2f\t%.2f\t%u\t%u\n", x, y, nd->w, nd->h, leaf ? 0 : nd->head, text ? 1 : 0,
             text ? CHUNK_COLS : 0);
    }
    OutStr(&o, OutString(&edges));
    OutStr(&o, OutString(&refs));
    /* the texts of the buckets whose chunks can be read, sent along (t records): lopan keeps them as if it
     * had asked, so it asks nothing for them, a round trip each saved. In a delta a bucket's t goes only
     * when the bucket changed (it is one of its records) */
    if (b->texts) {
        for (u32 k2 = 0; k2 < b->bucket_count; k2++) {
            Bin *bk = &b->buckets[k2];
            if (bk->summary)
                continue;
            OutStr(&o, Str8Lit("t\t"));
            OutField(&o, bk->id);
            OutStr(&o, Str8Lit("\t"));
            OutField(&o, bk->text);
            OutStr(&o, Str8Lit("\t"));
            OutField(&o, bk->paint);
            OutStr(&o, Str8Lit("\t"));
            OutField(&o, bk->hunks);
            OutStr(&o, Str8Lit("\n"));
        }
    }
    b->index = Str8Copy(arena, OutString(&o));
    OutRelease(&o);
    OutRelease(&refs);
    OutRelease(&edges);
    b->chunks = n;
    b->live_bytes = stats.live_bytes;
    b->maps = maps;
    b->stats = stats;
    prof("index");
    /* the regions (or sites) with chunks, biggest first */
    b->regions = PushArrayNoZero(arena, MapRegion, group_count + 1);
    for (u32 g = 0; g < group_count; g++) {
        if (groups[g].mapping)
            continue;
        MapRegion *rg = &b->regions[b->region_count++];
        rg->id = nodes[1 + g].id;
        rg->name = groups[g].name;
        rg->short_name = region_short(arena, groups[g].key, groups[g].name, view);
        rg->bytes = groups[g].bytes;
        rg->chunks = groups[g].count;
    }
    for (u32 a = 1; a < b->region_count; a++)
        for (u32 k = a; k > 0 && b->regions[k].bytes > b->regions[k - 1].bytes; k--) {
            MapRegion sw = b->regions[k];
            b->regions[k] = b->regions[k - 1];
            b->regions[k - 1] = sw;
        }
    b->nodes = emitted;
    b->snapshot = chunks;
    b->site = site;
    b->bucket_of = PushArrayNoZero(arena, u32, n + 1);
    for (u32 i = 0; i < n; i++) {
        b->bucket_of[i] = info[i].bucket - bucket_first;
        if (chunks[i].born_ns != BORN_BEFORE)
            b->latest_born = Max(b->latest_born, chunks[i].born_ns);
    }
    /* where each bucket ended up, and whether it was shown: for the next view */
    for (u32 k2 = 0; k2 < b->bucket_count; k2++) {
        TNode *bn = &nodes[bucket_first + k2];
        Bin *bk = &b->buckets[k2];
        bk->x = bn->x;
        bk->y = bn->y;
        bk->w = bn->w;
        bk->h = bn->h;
        bk->promoted = bn->promoted;
        bk->count = bn->count;
    }

    /* buckets by id */
    b->table_cap = 16;
    while (b->table_cap < b->bucket_count * 2)
        b->table_cap *= 2;
    b->table = PushArray(arena, u32, b->table_cap);
    for (u32 i = 0; i < b->bucket_count; i++) {
        u32 mask = b->table_cap - 1;
        u32 s = (u32)Str8Hash(b->buckets[i].id) & mask;
        while (b->table[s])
            s = (s + 1) & mask;
        b->table[s] = i + 1;
    }

    /* what only came into or went out of sight since the last build: a bucket opened or closed by
     * the view, a chunk shown that was alive before (or no longer shown, though still alive). lopan
     * shows these without calling them changes (index-delta's shown and hidden) */
    if (prev->index.size) {
        ArenaTemp t = ScratchGet(&arena, 1);
        u64 *sight = PushArrayNoZero(arena, u64, b->bucket_count + 3 * b->promoted + prev->memo_count + 1);
        u32 ns = 0;
        b32 reading = b->texts != prev->texts; /* zoomed close enough to read, or out again: lines come or go */
        for (u32 k2 = 0; k2 < b->bucket_count; k2++) {
            Bin *was = bin_find(prev, b->buckets[k2].id);
            if (was && (was->promoted != b->buckets[k2].promoted || (reading && was->promoted)))
                sight[ns++] = Str8Hash(b->buckets[k2].id);
        }
        for (u32 i = 0; i < node_count; i++) {
            if (nodes[i].kind != N_Chunk || !nodes[i].promoted)
                continue;
            u64 addr = chunks[nodes[i].chunk].addr;
            i64 before = chunk_at(prev->snapshot, prev->chunks, addr);
            b32 was_shown = memo_find(prev, addr) != 0;
            if (before >= 0 && prev->snapshot[before].addr == addr && (!was_shown || reading))
                sight[ns++] = nodes[i].key;
        }
        /* read during the pause, and now again as it is: no change of its own (its note went), unless its
         * kind says (and its bucket's text changed with it) */
        for (u32 i = 0; i < node_count; i++) {
            if (nodes[i].kind != N_Chunk || !nodes[i].promoted)
                continue;
            Memo *mw = memo_find(prev, chunks[nodes[i].chunk].addr);
            Mark *mk = mark_find(b->marks, b->mark_count, nodes[i].key);
            if (mw && mw->late && (!mk || !mk->kind)) {
                sight[ns++] = nodes[i].key;
                sight[ns++] = nodes[nodes[i].parent].key;
            }
        }
        for (u32 k2 = 0; k2 < prev->memo_count; k2++) {
            u64 addr = prev->memos[k2].addr;
            i64 now_at = chunk_at(chunks, n, addr);
            if (!memo_find(b, addr) && now_at >= 0 && chunks[now_at].addr == addr)
                sight[ns++] = Str8Hash(Str8F(t.arena, "0x%llx", (unsigned long long)addr));
        }
        Sort(sight, ns, sizeof(u64), key_cmp, 0);
        b->sight = sight;
        b->sight_count = ns;
        ScratchRelease(t);
    }

    prof("regions, tables");
    Hash h = HashBytes(b->index);
    b32 changed = !MemMatch(h.b, map->last.b, sizeof(h.b));
    map->last = h;
    prof("hash, rest");
    map->last_ms = clock_ms() - t0;
    return changed;
}

internal Bin *bin_find(Build *b, String8 id) {
    if (!b->table_cap)
        return 0;
    u32 mask = b->table_cap - 1;
    for (u32 s = (u32)Str8Hash(id) & mask; b->table[s]; s = (s + 1) & mask)
        if (Str8Match(b->buckets[b->table[s] - 1].id, id))
            return &b->buckets[b->table[s] - 1];
    return 0;
}

internal Bin *bucket_find(Map *map, String8 id) {
    return bin_find(&map->builds[map->cur], id);
}

/* paused: where addr is (or would be) among the bytes kept */
internal u32 frozen_at(Map *map, u64 addr) {
    u32 lo = 0, hi = map->fz_read;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (map->fz_addr[mid] < addr)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

/* paused: bytes read now (chunks not read before the pause, by address) kept, so they are these until it
 * ends: merged in with the rest in one pass */
internal void frozen_keep(Map *map, u64 const *addr, u8 *const *bytes, u32 const *got, u32 count) {
    Arena *a = map->fz_arena;
    u32 n = map->fz_read, total = n + count;
    u64 *addrs = PushArrayNoZero(a, u64, total + 1);
    u8 **bs = PushArrayNoZero(a, u8 *, total + 1);
    u32 *gots = PushArrayNoZero(a, u32, total + 1);
    u8 *lates = PushArrayNoZero(a, u8, total + 1);
    for (u32 i = 0, j = 0, k = 0; k < total; k++) {
        if (j < count && (i >= n || addr[j] < map->fz_addr[i])) {
            addrs[k] = addr[j];
            bs[k] = PushArrayNoZero(a, u8, got[j] + 8);
            MemCopy(bs[k], bytes[j], got[j]);
            gots[k] = got[j];
            lates[k] = 1; /* read after the pause began: said so, each look */
            j++;
        } else {
            addrs[k] = map->fz_addr[i];
            bs[k] = map->fz_bytes[i];
            gots[k] = map->fz_got[i];
            lates[k] = map->fz_late[i];
            i++;
        }
    }
    map->fz_addr = addrs;
    map->fz_bytes = bs;
    map->fz_got = gots;
    map->fz_late = lates;
    map->fz_read = total;
}

internal int read_order_cmp(void const *a, void const *b, void *ctx) {
    u64 const *addr = ctx;
    u64 x = addr[*(u32 const *)a], y = addr[*(u32 const *)b];
    return x < y ? -1 : x > y;
}

void Map_Freeze(Map *map, b32 on) {
    if (map->fz_arena) {
        ArenaRelease(map->fz_arena);
        map->fz_arena = 0;
    }
    map->frozen = b_false;
    Build *b = &map->builds[map->cur];
    if (!on || !b->index.size)
        return;
    Arena *a = map->fz_arena = ArenaAlloc(GB(16));
    map->fz_n = b->chunks;
    map->fz_chunks = PushArrayNoZero(a, Chunk, b->chunks + 1);
    MemCopy(map->fz_chunks, b->snapshot, (usize)b->chunks * sizeof(Chunk));
    map->fz_stats = b->stats;
    map->fz_maps.count = b->maps.count;
    map->fz_maps.maps = PushArrayNoZero(a, Mapping, b->maps.count + 1);
    for (u32 i = 0; i < b->maps.count; i++) {
        map->fz_maps.maps[i] = b->maps.maps[i];
        map->fz_maps.maps[i].path = Str8Copy(a, b->maps.maps[i].path);
    }
    /* the bytes read for the chunks shown, sorted by address */
    u32 k = b->read_count;
    u32 *order = PushArrayNoZero(a, u32, k + 1);
    for (u32 i = 0; i < k; i++)
        order[i] = i;
    Sort(order, k, sizeof(u32), read_order_cmp, b->read_addr);
    map->fz_addr = PushArrayNoZero(a, u64, k + 1);
    map->fz_bytes = PushArrayNoZero(a, u8 *, k + 1);
    map->fz_got = PushArrayNoZero(a, u32, k + 1);
    map->fz_late = PushArray(a, u8, k + 1);
    for (u32 i = 0; i < k; i++) {
        u32 o = order[i];
        map->fz_addr[i] = b->read_addr[o];
        map->fz_got[i] = b->read_got[o];
        map->fz_bytes[i] = PushArrayNoZero(a, u8, b->read_got[o] + 8);
        MemCopy(map->fz_bytes[i], b->read_bytes[o], b->read_got[o]);
    }
    map->fz_read = k;
    /* what the helpers said, kept too */
    HelperSays was = map->says;
    map->says.regions = PushArrayNoZero(a, HelperRegion, was.region_count + 1);
    map->says.chunks = PushArrayNoZero(a, HelperChunk, was.chunk_count + 1);
    for (u32 i = 0; i < was.region_count; i++)
        map->says.regions[i] = (HelperRegion){ was.regions[i].lo, was.regions[i].hi, Str8Copy(a, was.regions[i].name) };
    for (u32 i = 0; i < was.chunk_count; i++)
        map->says.chunks[i] = (HelperChunk){ was.chunks[i].addr, was.chunks[i].size, Str8Copy(a, was.chunks[i].name) };
    map->frozen = b_true;
}

b32 Map_Frozen(Map *map) {
    return map->frozen;
}

String8 Map_Kind(Map *map, String8 id) {
    Build *b = &map->builds[map->cur];
    Mark *m = mark_find(b->marks, b->mark_count, Str8Hash(id));
    return m ? Str8C(g_kind_words[m->kind]) : Str8(0, 0);
}

b32 Map_InSight(Map *map, String8 id) {
    Build *b = &map->builds[map->cur];
    u64 key = Str8Hash(id);
    u32 lo = 0, hi = b->sight_count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (b->sight[mid] < key)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < b->sight_count && b->sight[lo] == key;
}

String8 Map_Index(Map *map) {
    return map->builds[map->cur].index;
}
/* a summary's lines, made now that they are asked for: each chunk's first line */
internal void summary_make(Map *map, Bin *bk) {
    if (!bk->summary || bk->text.size)
        return;
    Build *b = &map->builds[map->cur];
    TextOut t = { 0 };
    t.text = OutMake();
    t.paint = OutMake();
    ArenaTemp tmp = ScratchGet(&b->arena, 1);
    for (u32 k = 0; k < bk->count; k++) {
        u32 ci = bk->chunk_of[k];
        head_line(tmp.arena, &t, &b->snapshot[ci], map->sites[b->site[ci]].name);
    }
    ScratchRelease(tmp);
    bk->text = Str8Copy(b->arena, OutString(&t.text));
    bk->paint = Str8Copy(b->arena, OutString(&t.paint));
    OutRelease(&t.text);
    OutRelease(&t.paint);
}

String8 Map_Text(Map *map, String8 id) {
    Bin *bk = bucket_find(map, id);
    if (bk)
        summary_make(map, bk);
    return bk ? bk->text : Str8(0, 0);
}
String8 Map_Paint(Map *map, String8 id) {
    Bin *bk = bucket_find(map, id);
    if (bk)
        summary_make(map, bk);
    return bk ? bk->paint : Str8(0, 0);
}
/* what a word that may be a pointer points to, said short: a chunk on the map, code (its function), or
 * a mapping; empty if none of these */
internal String8 word_says(Map *map, Proc *p, Arena *arena, u64 v) {
    Build *b = &map->builds[map->cur];
    if (v < 4096)
        return Str8(0, 0);
    i64 to = b->chunks && v >= b->snapshot[0].addr ? chunk_at(b->snapshot, b->chunks, v) : -1;
    if (to >= 0) {
        Chunk *c = &b->snapshot[to];
        String8 site = map->sites[b->site[to]].name;
        if (Str8Match(site, Str8Lit("(found)")))
            site = Str8Lit("walked"); /* no call site: found walking a runtime's heap */
        String8 at = v == c->addr ? Str8Lit("") : Str8F(arena, " +%llu", (unsigned long long)(v - c->addr));
        return Str8F(arena, "pointer to 0x%llx%.*s (%.*s, %.*s)", (unsigned long long)c->addr, Str8Expand(at),
                     Str8Expand(size_text(arena, c->size)), Str8Expand(site));
    }
    Mapping *m = Maps_Find(b->maps, v);
    if (!m)
        return Str8(0, 0);
    if (!m->executable)
        for (u32 i = 0; i < b->span_count; i++)
            if (v >= b->span_lo[i] && v < b->span_hi[i]) {
                String8 name = b->span_name[i];
                if (Str8HasPrefix(name, Str8Lit("[stack]")))
                    name = Str8Lit("the main thread's stack");
                /* a library's data: the variable it is in, if its symbols say */
                Symbol sym = Proc_DataSymbol(p, b->maps, v, arena);
                if (sym.name.size)
                    return Str8F(arena, "pointer to %.*s (in %.*s)", Str8Expand(Sym_Readable(arena, sym.name)),
                                 Str8Expand(name));
                return Str8F(arena, "pointer into %.*s (+0x%llx)", Str8Expand(name),
                             (unsigned long long)(v - b->span_lo[i]));
            }
    if (m->executable) {
        Symbol sym = Proc_Symbol(p, b->maps, v + 1, arena);
        if (sym.name.size)
            return Str8F(arena, "code: %.*s (%.*s)", Str8Expand(Sym_Readable(arena, sym.name)), Str8Expand(sym.module));
        return Str8F(arena, "code in %.*s", Str8Expand(m->path.size ? m->path : Str8Lit("an anonymous mapping")));
    }
    Symbol var = Proc_DataSymbol(p, b->maps, v, arena);
    if (var.name.size)
        return Str8F(arena, "pointer to %.*s (in %.*s)", Str8Expand(var.name), Str8Expand(var.module));
    usize slash = Str8FindByteRev(m->path, '/');
    String8 name = slash == STR8_NOT_FOUND ? m->path : Str8Skip(m->path, slash + 1);
    return Str8F(arena, "pointer into %.*s (+0x%llx)", Str8Expand(name.size ? name : Str8Lit("an anonymous mapping")),
                 (unsigned long long)(v - m->lo));
}

/* the fields of a page of chunk c, or (c 0) of the mapping [lo, hi): its runtime's, then each aligned
 * word that points somewhere the others leave */
internal ChunkField *page_fields(Map *map, Proc *p, Arena *arena, Chunk const *c, u64 site_pc, u64 lo, u64 hi, u64 off0,
                                 u8 const *bytes, u32 got, u32 *count, String8 *what) {
    ChunkField *rt_fields = 0;
    u32 n = 0;
    if (!c && lo) {
        /* a mapping's page: a runtime's own heap, if one of the program's says it is */
        for (u32 id = 1; id < Alloc_Count() && id < 64 && !n; id++) {
            Runtime const *mr = map->runtimes >> id & 1 ? Runtime_Of(id) : 0;
            if (mr && mr->mapping_fields)
                n = mr->mapping_fields(p, lo, hi, bytes, got, off0, off0 + got, arena, &rt_fields);
        }
    }
    Runtime const *rt = c && c->allocator ? runtime_of(map, c->allocator) : c ? runtime_of(map, 0) : 0;
    if (rt && rt->fields) {
        /* from the chunk's start, if the page is in what its runtime reads: a walk can start there */
        u8 const *from = bytes;
        u32 have = got;
        u64 base = off0;
        if (off0 && off0 + got <= rt->read_max) {
            u8 *whole = PushArrayNoZero(arena, u8, off0 + got + 8);
            u64 src = c->addr;
            u32 want = (u32)(off0 + got), had = 0;
            Proc_ReadMany(p, &src, &whole, &want, &had, 1);
            if (had == want) {
                from = whole;
                have = had;
                base = 0;
            }
        }
        n = rt->fields(p, c, from, have, base, off0, off0 + got, arena, &rt_fields);
    }
    /* none: what its debug info says of it (C, C++, Rust...); a pointer's, what it points to after */
    if (c && !n) {
        Build *b = &map->builds[map->cur];
        n = Dwarf_ChunkFields(p, b->maps, c, site_pc, b->snapshot, b->chunks, bytes, got, off0, off0, off0 + got, arena,
                              &rt_fields, what);
        for (u32 f = 0; f < n; f++) {
            String8 note = rt_fields[f].note;
            u64 at = rt_fields[f].off;
            if (note.size > 2 && Str8Match(Str8Suffix(note, 2), Str8Lit("->")) && at >= off0 && at + 8 <= off0 + got) {
                u64 v = GetLE(bytes + (at - off0), 8);
                String8 says = v ? word_says(map, p, arena, v) : Str8Lit("NULL");
                rt_fields[f].note = Str8F(arena, "%.*s %.*s", Str8Expand(note),
                                          Str8Expand(says.size ? says : Str8F(arena, "0x%llx", (unsigned long long)v)));
            }
        }
    }
    ChunkField *out = PushArrayNoZero(arena, ChunkField, n + got / 8 + 1);
    MemCopy(out, rt_fields, n * sizeof(ChunkField));
    u32 k = n;
    for (u32 w = 0; w + 8 <= got; w += 8) {
        u64 at = off0 + w;
        b32 taken = b_false;
        for (u32 f = 0; f < n && !taken; f++)
            taken = at < out[f].off + out[f].len && out[f].off < at + 8;
        if (taken)
            continue;
        String8 says = word_says(map, p, arena, GetLE(bytes + w, 8));
        if (says.size)
            out[k++] = (ChunkField){ at, 8, says };
    }
    *count = k;
    return out;
}

b32 Map_Page(Map *map, Proc *p, Arena *arena, String8 id, u64 k, String8 *text, String8 *paints, String8 *links) {
    Build *b = &map->builds[map->cur];
    u64 addr = 0, size = 0;
    String8 where = Str8(0, 0);
    i64 ci = -1;
    if (id.size > 2 && Str8Match(Str8Prefix(id, 2), Str8Lit("0x")) && b->chunks) {
        addr = Str8ToU64(Str8Skip(id, 2), 16);
        ci = chunk_at(b->snapshot, b->chunks, addr);
        if (ci < 0 || b->snapshot[ci].addr != addr)
            return b_false;
        size = b->snapshot[ci].size;
        where = map->sites[b->site[ci]].name;
        if (Str8Match(where, Str8Lit("(found)")))
            where = Str8Lit("walked"); /* no call site: found walking a runtime's heap */
    } else if (Str8HasPrefix(id, Str8Lit("map-"))) {
        /* a mapping without chunks (a library, a stack, Go's heap): its bytes as they are */
        addr = Str8ToU64(Str8Skip(id, 4), 16);
        for (u32 i = 0; i < b->span_count && !size; i++)
            if (b->span_lo[i] == addr)
                size = b->span_hi[i] - addr;
        if (!size)
            return b_false;
        where = Str8Lit("mapping");
    } else {
        return b_false;
    }
    u64 pages = (size + PAGE_BYTES - 1) / PAGE_BYTES;
    if (!k || k > pages)
        return b_false;
    u64 off0 = (k - 1) * PAGE_BYTES;
    u32 len = (u32)Min((u64)PAGE_BYTES, size - off0);
    u8 *bytes = PushArray(arena, u8, len + 8);
    u64 src = addr + off0;
    u32 got = 0;
    Proc_ReadMany(p, &src, &bytes, &len, &got, 1);
    /* what its bytes are, field by field: its runtime's say, then pointers and code anyone's are */
    u32 nfield = 0;
    String8 typed = Str8(0, 0);
    ChunkField *fields =
        page_fields(map, p, arena, ci >= 0 ? &b->snapshot[ci] : 0, ci >= 0 ? map->sites[b->site[ci]].pc : 0, addr,
                    addr + size, off0, bytes, got, &nfield, &typed);
    u32 *field_of = PushArray(arena, u32, got + 1); /* each byte's field + 1; 0: none */
    u8 *noted = PushArray(arena, u8, nfield + 1);   /* a field's note sent (on its first cell) */
    for (u32 f = 0; f < nfield; f++)
        for (u64 j = Max(fields[f].off, off0); j < fields[f].off + fields[f].len && j < off0 + got; j++)
            if (!field_of[j - off0])
                field_of[j - off0] = f + 1;

    TextOut t = { 0 };
    t.text = OutMake();
    t.paint = OutMake();
    Out refs = OutMake();
    /* glibc's header, the word before the chunk: its size with the header, and its flags */
    String8 malloc_head = Str8(0, 0);
    if (ci >= 0 && !b->snapshot[ci].allocator && addr >= 8) {
        u8 word[8], *dst = word;
        u64 at = addr - 8;
        u32 want = 8, had = 0;
        Proc_ReadMany(p, &at, &dst, &want, &had, 1);
        u64 h = had == 8 ? GetLE(word, 8) : 0;
        if (h & ~7ull)
            malloc_head = Str8F(arena, "  (malloc: %llu B with its header%s%s%s)", (unsigned long long)(h & ~7ull),
                                h & 2 ? ", mapped alone" : "", h & 4 ? ", not the main arena" : "",
                                h & 1 ? "" : ", the chunk before it free");
    }
    if (typed.size)
        malloc_head = Str8F(arena, "  %.*s (its debug info)%.*s", Str8Expand(typed), Str8Expand(malloc_head));
    /* its first line: which page, where, of what; read now (a pause holds the map, not this) */
    String8 head = Str8F(arena, "page %llu of %llu  +%llx..+%llx  of 0x%llx  %.*s  %.*s%.*s%s", (unsigned long long)k,
                         (unsigned long long)pages, (unsigned long long)off0, (unsigned long long)(off0 + len),
                         (unsigned long long)addr, Str8Expand(where), Str8Expand(size_text(arena, size)),
                         Str8Expand(malloc_head), map->frozen ? "  (read now, not at the pause)" : "");
    t.line++;
    OutStr(&t.text, head);
    OutStr(&t.text, Str8Lit("\n"));
    paint(&t, 1, (u32)Str8F(arena, "page %llu of %llu", (unsigned long long)k, (unsigned long long)pages).size,
          Paint_Keyword);
    if (!got) {
        t.line++;
        OutStr(&t.text, Str8Lit("(not readable)\n"));
        paint(&t, 1, 14, Paint_Comment);
    }
    int digits = 4; /* the offsets as wide as the chunk's last, so the rows line up on every page */
    while (digits < 16 && (size - 1) >> (4 * digits))
        digits++;
    /* rows of 16, the pointers to chunks on the map in their colour and named after the row */
    u32 same = 0; /* rows like the one before, folded into one line (as hexdump does) */
    for (u32 off = 0; off < got; off += 16) {
        char line[176];
        MemSet(line, ' ', sizeof(line));
        u32 row = Min(16u, got - off);
        b32 like = off >= 16 && row == 16 && MemMatch(bytes + off, bytes + off - 16, 16);
        if (like && off + 16 < got) {
            same++;
            continue;
        }
        if (same) {
            String8 fold = Str8F(arena, "*  %u rows as the one above", same + (like ? 1 : 0));
            t.line++;
            OutStr(&t.text, fold);
            OutStr(&t.text, Str8Lit("\n"));
            paint(&t, 1, (u32)fold.size, Paint_Comment);
            same = 0;
            if (like)
                continue;
        }
        int w0 = snprintf(line, 24, "+%0*llx", digits, (unsigned long long)(off0 + off));
        line[w0] = ' ';
        u32 hex0 = (u32)w0 + 2, asc0 = hex0 + 50;
        for (u32 j = 0; j < row; j++) {
            char hex[3];
            snprintf(hex, 3, "%02x", bytes[off + j]);
            u32 col = hex0 + j * 3 + (j >= 8);
            line[col] = hex[0];
            line[col + 1] = hex[1];
            line[asc0 + j] = (bytes[off + j] >= 32 && bytes[off + j] < 127) ? (char)bytes[off + j] : '.';
        }
        u32 n = asc0 + row;
        t.line++;
        paint(&t, 1, (u32)w0, Paint_Comment);
        String8 tail = Str8(0, 0);
        String8 in_ptr[2] = { 0 }; /* what each word points to, if a chunk: said with each of its bytes */
        for (u32 w = 0; w + 8 <= row; w += 8) {
            u64 v = GetLE(bytes + off + w, 8);
            i64 to = v >= b->snapshot[0].addr ? chunk_at(b->snapshot, b->chunks, v) : -1;
            if (to < 0)
                continue;
            in_ptr[w / 8] =
                v == b->snapshot[to].addr
                    ? Str8F(arena, "  in a pointer to 0x%llx", (unsigned long long)v)
                    : Str8F(arena, "  in a pointer to 0x%llx (0x%llx +%llu)", (unsigned long long)v,
                            (unsigned long long)b->snapshot[to].addr, (unsigned long long)(v - b->snapshot[to].addr));
            for (u32 j = w; j < w + 8; j++)
                paint(&t, hex0 + j * 3 + (j >= 8) + 1, 2, Paint_Type);
            u64 base = b->snapshot[to].addr;
            String8 named = Str8F(arena, "0x%llx", (unsigned long long)base);
            /* a link on it to the chunk, or to its bucket while that shows a summary */
            Bin *bk = &b->buckets[b->bucket_of[to]];
            OutStr(&refs, Str8Lit("r\tuse\t"));
            OutField(&refs, id);
            OutF(&refs, "\t%u\t%u\t", t.line, n + (u32)tail.size + 6);
            OutField(&refs, named);
            OutStr(&refs, Str8Lit("\t"));
            OutField(&refs, bk->promoted ? named : bk->id);
            OutStr(&refs, Str8Lit("\tg\n"));
            tail = Str8F(arena, "%.*s  -> %.*s%s", Str8Expand(tail), Str8Expand(named), v == base ? "" : " (inside)");
        }
        for (u32 j = 0; j < row; j++)
            if (bytes[off + j] == 0)
                paint(&t, hex0 + j * 3 + (j >= 8) + 1, 2, Paint_Comment);
        /* a cell for each byte (`c LINE COL LEN KEY NOTE`): its hex digits and its character, one key
         * (its offset), so lopan's cursor lights both. A byte in a field has the field's key, so all of
         * its bytes light together. The note goes once, on a key's first cell: lopan takes it for the
         * others (an empty NOTE) */
        for (u32 j = 0; j < row; j++) {
            u64 at = off0 + off + j;
            u8 v = bytes[off + j];
            u32 fi = field_of[off + j];
            String8 key, note = Str8(0, 0);
            if (fi) {
                ChunkField *fd = &fields[fi - 1];
                key = Str8F(arena, "f%llx", (unsigned long long)fd->off);
                if (!noted[fi - 1]) {
                    note = Str8F(arena, "+0x%llx  %.*s", (unsigned long long)fd->off, Str8Expand(fd->note));
                    noted[fi - 1] = 1;
                }
            } else {
                key = Str8F(arena, "+%llx", (unsigned long long)at);
                String8 ch = v >= 32 && v < 127 ? Str8F(arena, " '%c'", (char)v) : Str8Lit("");
                note = Str8F(arena, "+0x%llx = 0x%02x %u%.*s%.*s", (unsigned long long)at, v, v, Str8Expand(ch),
                             Str8Expand(in_ptr[j / 8]));
            }
            u32 cols[2] = { hex0 + j * 3 + (j >= 8) + 1, asc0 + j + 1 }, lens[2] = { 2, 1 };
            for (u32 q = 0; q < 2; q++) {
                OutF(&refs, "c\t%u\t%u\t%u\t", t.line, cols[q], lens[q]);
                OutField(&refs, key);
                OutStr(&refs, Str8Lit("\t"));
                if (q == 0)
                    OutField(&refs, note);
                OutStr(&refs, Str8Lit("\n"));
            }
        }
        paint(&t, asc0 + 1, row, Paint_String);
        OutStr(&t.text, Str8(line, n));
        if (tail.size) {
            paint(&t, n + 1, (u32)tail.size, Paint_Comment);
            OutStr(&t.text, tail);
        }
        OutStr(&t.text, Str8Lit("\n"));
    }
    if (got && got < len) {
        String8 more = Str8F(arena, "(the rest, %u bytes, not readable)", len - got);
        t.line++;
        OutStr(&t.text, more);
        OutStr(&t.text, Str8Lit("\n"));
        paint(&t, 1, (u32)more.size, Paint_Comment);
    }
    *text = Str8Copy(arena, OutString(&t.text));
    *paints = Str8Copy(arena, OutString(&t.paint));
    *links = Str8Copy(arena, OutString(&refs));
    OutRelease(&t.text);
    OutRelease(&t.paint);
    OutRelease(&refs);
    return b_true;
}
String8 Map_Hunks(Map *map, String8 id) {
    Bin *bk = bucket_find(map, id);
    return bk ? bk->hunks : Str8(0, 0);
}
u64 Map_LastMs(Map *map) {
    return map->last_ms;
}
u32 Map_Chunks(Map *map) {
    return map->builds[map->cur].chunks;
}
String8 const *Map_HelperStats(Map *map, u32 *count) {
    *count = map->says.stat_count;
    return map->says.stats;
}

MapRegion const *Map_Regions(Map *map, u32 *count, u64 *live_bytes) {
    Build *b = &map->builds[map->cur];
    *count = b->region_count;
    *live_bytes = b->live_bytes;
    return b->regions;
}

u32 Map_Nodes(Map *map) {
    return map->builds[map->cur].nodes;
}
u32 Map_Promoted(Map *map) {
    return map->builds[map->cur].promoted;
}
b32 Map_Pending(Map *map) {
    return map->builds[map->cur].pending;
}
