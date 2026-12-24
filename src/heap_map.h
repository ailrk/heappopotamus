/*
 * What the map's files share (heap_map.c builds it, heap_page.c reads a chunk's pages from it): the map
 * and its builds as they are kept, and a few helpers. Not for the rest of heappopotamus: heap.h has what
 * the map does for others.
 */
#pragma once
#include "heap.h"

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

/* a bucket's (or a page's) text being made: its lines, their colours, its links */
typedef struct {
    Out text, paint, refs, edges;
    u32 line; /* lines so far */
} TextOut;

/* len columns from col of the line being written, in a colour (a class of lopan's) */
static inline void Text_Paint(TextOut *t, u32 col, u32 len, u32 cls) {
    OutF(&t->paint, "%u\t%u\t%u\t%u\n", t->line, col, len, cls);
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

typedef struct {
    u64 key;
    u64 bytes;
    u8 kind;
} Mark;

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

/* "12 KB", "3 MB": a size as people read it */
String8 Map_SizeText(Arena *arena, u64 n);
/* the chunk holding addr (chunks by address): its index, -1 if none */
i64 Map_ChunkAt(Chunk *chunks, u32 n, u64 addr);
/* the runtime that describes a chunk: its allocator's, or for one of malloc's, a runtime of the
 * program's that describes those too (Python's big objects) */
Runtime const *Map_RuntimeOf(Map *map, u32 allocator);
