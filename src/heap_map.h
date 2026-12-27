/*
 * What the map's files share (heap_map.c builds it, heap_page.c reads a chunk's pages from it): the map
 * and its builds as they are kept, and a few helpers. Not for the rest of heappopotamus: heap.h has what
 * the map does for others.
 */
#pragma once
#include "heap_look.h"
#include "heap_memory.h"

#define BUCKET_MAX  32   /* chunks in a new bucket at most (unless they sit closer than 16 bytes, which they cannot) */
#define SPLIT_AT    64   /* one that is there is cut only when it has more than this */
#define JOIN_AT     16   /* and those cut from one are one again when they have no more than this together */
#define HELD_CHUNKS 1024 /* one selected or read is not cut, up to this many: they are all shown while it is */
#define HELD_MAX    2    /* what the reader holds: what is selected, and what the editor reads */
#define SCAN_MAX    1024 /* bytes of a chunk read for pointers */
#define HEX_BYTES   64   /* shown */
#define PTR_LINES   4    /* pointer lines shown per chunk */
#define CHUNK_COLS  72
#define PAGE_BYTES  4096 /* a page of a chunk unfolded (lopan's pager): 256 rows of 16 */
#define GAP         2
#define TREE_PITCH  (CHUNK_COLS + 4 + 3 * GAP) /* from a chunk to the next beside it, where a tree's are placed */
#define SITE_LEAST  4     /* a site's box is at the least this part of the biggest one's width and height */
#define TREE_LEVEL  36    /* from a level of a tree to the next, at the least */
#define LINKS_MAX   16    /* buckets shown because the selected chunk points into them, at most */
#define CHANGE_KEEP 10000 /* ms a change is shown as one (lopan's change marks) */

/* lopan's paint classes */
enum {
    Paint_Comment = 1,
    Paint_String,
    Paint_Number,
    Paint_Keyword,
    Paint_Type,
    Paint_Heading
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

typedef struct {
    u64 lo, span; /* addresses from lo on, so many */
} Range;

/* how a group was cut into buckets, by address: the next build goes by it */
typedef struct {
    String8 key;
    Range const *ranges;
    u32 count;
} BuiltCut;

/* a bucket: its chunks shown (promoted: text, paint and hunks made), or a
 * summary of them, a line each, made only when lopan asks for it */
typedef struct {
    String8 id, text, paint, hunks;
    Range range; /* the addresses it is of; span 0: of none (a shape's) */
    b32 summary;
    u32 *chunk_of; /* a summary's chunks (indices into the build's snapshot) */
    u32 count;
    f64 x, y, w, h; /* where it is on the map (absolute), to tell what a view would show */
    b32 promoted;
    b32 piece; /* a piece of a tree: shown by another rule (PIECE_PX) */
} BuiltBucket;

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
    BuiltBucket *buckets;
    u32 bucket_count;
    BuiltCut *cuts; /* by group (none of a shape's) */
    u32 cut_count;
    u32 *table; /* bucket + 1 by id hash */
    u32 table_cap;
    Memo *memos; /* by address */
    u32 memo_count;
    Look *look;           /* what it was built of: the chunks by address, their sites, the mappings */
    u32 nodes, promoted;  /* promoted: chunks shown as nodes */
    u32 *bucket_of;       /* each chunk's bucket */
    u64 latest_born;      /* the youngest chunk's birth: younger ones next time are new */
    f64 least_w, least_h; /* the least size of a site's box, kept for the next build (it goes in steps) */
    u64 *tree_whole;      /* Order's `whole`, kept for the next build */
    u32 tree_whole_count;
    b32 pending;    /* buckets the view would show are still to come (a few a build) */
    u64 sel_addr;   /* the chunk selected when it was built (0: none, or no chunk) */
    u8 *linked;     /* by bucket: shown because the selected chunk points into it */
    b32 texts;      /* chunks shown have their text (the view is close enough to read it) */
    u64 *sight;     /* ids (Str8Hash) of nodes that only came into or went out of sight, sorted */
    Mark *marks;    /* each node's bytes, and what kind of change it had since the build before */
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

/* a site's (or a region's) bytes over the last GROW_TICKS steps of GROW_STEP ms, the least and the most of each:
 * what the layer `growing` is told from. A few kilobytes, whatever the heap */
#define GROW_TICKS 13
#define GROW_STEP  5000
typedef struct {
    u64 key;                               /* its node's id's hash */
    u64 low[GROW_TICKS], high[GROW_TICKS]; /* the least and the most it held at the looks of each moment's step */
} GrowRow;

struct Map {
    Arena *keep;
    GrowRow *grow; /* by no order: few */
    u32 grow_count, grow_cap;
    u64 grow_ms[GROW_TICKS]; /* when each moment was (clock_ms) */
    u32 grow_ticks;          /* how many of them there are */
    u64 grow_now;            /* when that look was first built (clock_ms) */
    u64 grow_serial; /* the look the last moment was taken of, by its serial + 1 (one look built again adds none) */
    Build builds[2]; /* the last one and the one before */
    u32 cur;
    Hash last;
    u64 last_ms;
    b32 relative;   /* boxes from their parent's corner (lopan's boxes-relative) */
    u64 *seen_addr; /* each chunk's lines the last time its text was made, by address (open addressing) */
    u32 *seen_lines;
    u32 seen_cap, seen_count;
};

/* Where the chunks of a look with a shape (look->reach) are drawn (heap_order.c), by chunk */
typedef struct {
    u32 *rank;  /* where it comes among the chunks */
    u32 *row;   /* in its site: chunks of one row are together, each row under the one before */
    u8 *beside; /* it is placed as a tree's is: in its row at its slot, and a row for each level */
    f32 *slot;  /* of those: where along its row, in chunks' widths (over the middle of what is under it) */
    u32 *piece; /* of those: the piece of the tree it is in (a chunk and what is under it, or the top of
                 * that): the chunks of a piece are next to each other in rank, and are one box of the map */
    u64 *whole; /* the pieces that have all under them and are more than a small piece: their first chunk's
                 * address, sorted. Given to the next Order_Make, which keeps them so a while longer */
    u32 whole_count;
} Order;
Order Order_Make(Arena *arena, Look const *look, u64 const *was_whole, u32 was_whole_count);

/* "12 KB", "3 MB": a size as people read it */
