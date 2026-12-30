/*
 * What the map's files share (heap_map.c builds it, heap_page.c reads a chunk's pages from it): the map
 * and its builds as they are kept, and a few helpers. Not for the rest of heappopotamus: heap.h has what
 * the map does for others.
 */
#pragma once
#include "heap_look.h"
#include "heap_memory.h"
#include "heap_same.h"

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
#define TREE_LEVEL  36                         /* from a level of a tree to the next, at the least */
#define LINKS_MAX   16                         /* buckets shown because the selected chunk points into them, at most */
#define CHANGE_KEEP 10000                      /* ms a change is shown as one (lopan's change marks) */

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

/* What the order of a shape's chunks keeps from one build to the next, so that little moves (heap_order.c) */
typedef struct {
    u64 word;  /* a word of a table, by its address (so a table that is moved to a bigger block begins anew) */
    u64 site;  /* whose tree hangs from it (its name's hash): each site's stand for themselves */
    u32 cell;  /* where that stands, */
    u32 cells; /* of so many */
} TableCell;
typedef struct {
    /* the pieces of trees that have all under them and are more than a small piece: their first chunk's address, sorted. They stay
     * whole a while longer */
    u64 *whole;
    u32 whole_count;
    TableCell *cells; /* of tables that are almost empty, by word */
    u32 cell_count;
} OrderKept;

/* where a node was laid out, to lay it out the same way next time */
typedef struct {
    u64 key; /* its id's hash */
    f64 slot_w, slot_h, column, gap;
    u32 col; /* which of its parent's columns it is in */
} Place;

typedef struct {
    Arena *arena;
    b32 made;      /* it was built, and has an index */
    Out said;      /* the index, as it was written */
    String8 index; /* the same; none any more once the next build has begun */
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
    OrderKept order;      /* for the next build */
    b32 pending;          /* buckets the view would show are still to come (a few a build) */
    u64 sel_addr;         /* the chunk selected when it was built (0: none, or no chunk) */
    u64 sel_bucket;       /* the bucket selected then, its key (0: none) */
    u8 *linked;           /* by bucket: shown because the selected chunk points into it */
    b32 texts;            /* chunks shown have their text (the view is close enough to read it) */
    u64 *sight;           /* ids (Str8Hash) of nodes that only came into or went out of sight, sorted */
    Mark *marks;          /* each node's bytes, and what kind of change it had since the build before */
    u64 *read_addr;       /* the chunks whose bytes were read, by address, and what was read */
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
    /* by type (heap_types.c): no buckets of chunks, but the tree of types; `promoted`: said, not in a closed box */
    b32 by_type;
    String8 old; /* Map_TypesOld */
    b32 by_site; /* and it: the lines that made the objects, not their types */
    struct TNode *tree;
    u32 tree_count;
    /* by site: whose object is in which box. By place (TypesKept.all_made): its line, a row of TypesKept.lines, + 1; and by
     * type (its row): so many of which no line is known, and the box of those (its id's hash). 0: this build has none */
    struct TypesKept *kept;
    u32 kept_rows; /* types it had */
    u32 *line_of;
    /* by type: which node a row's type is in (0: none), and the bytes in each of the tree's first nodes, its boxes */
    u32 *node_of_row, row_count;
    u64 *box_bytes;
    u32 box_count;
    u64 *unplaced, *unplaced_in;
    MapRegion *parts; /* what its memory is made of: name, bytes, and the box it is in, if one */
    u32 part_count;
    u64 resident;  /* what the kernel says it has: they add up to it */
    u64 untouched; /* and what they come to beyond it: given out, and never written into */
} Build;

void Build_LetGo(Build *b); /* all it has, and its look; it can be built in again */
void Build_LetIndexGo(Build *b);
void Build_Say(Build *b, Out o); /* its index; o is the build's then */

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
    OpenParts parts; /* of the chunk the editor's panel was about last: which parts of its long arrays were opened */
    u64 parts_of, parts_born;
    MapLit lit;      /* what was chosen in the grain before (Map_SetLit) */
    u32 found_pages; /* and that of what was looked for (Map_Found) */
    b32 halts;       /* boxes have the tab TAB_HALT (Map_SetHalts) */
    u32 texts_pages; /* the program's own tab of all texts in its memory has so many; 0: there is none (Map_Texts) */
    struct TypesKept
        *types;    /* by type: what the runtime said last, and each type's place (heap_types.c); 0: never asked */
    GrowRow *grow; /* by no order: few */
    u32 grow_count, grow_cap, grow_next;
    u64 grow_ms[GROW_TICKS]; /* when each moment was (clock_ms) */
    u32 grow_ticks;          /* how many of them there are */
    u64 grow_now;            /* when that look was first built (clock_ms) */
    u64 grow_serial; /* the look the last moment was taken of, by its serial + 1 (one look built again adds none) */
    Build
        builds[2]; /* the last one, and room for the next: that is made with the last one beside it, which then goes */
    u32 cur;
    Hash last;
    u64 last_ms;
    i32 out;        /* the index is written there as it is made, and not kept (Map_Out); 0: kept */
    b32 relative;   /* boxes from their parent's corner (lopan's boxes-relative) */
    u64 *seen_addr; /* each chunk's lines the last time its text was made, by address (open addressing) */
    u32 *seen_lines;
    u32 seen_cap, seen_count;
};

/* ---- the tree being built ---- */

typedef enum {
    N_Root,
    N_Group,
    N_Bucket,
    N_Chunk,
    N_Mapping, /* a mapping without chunks: its stack, a library, what it mapped itself; a leaf */
    N_Type,    /* by type: a type, or a room; a leaf, of the size it comes with (heap_types.c) */
    N_Object,  /* by type: the one object of a type that the reader follows, in its type's box */
    N_Box,     /* by type, near a type's box: one of its objects (heap_objects.c); a leaf */
    N_Thousand /* and of a type with very many: a thousand of them */
} NodeKind;

typedef struct TNode {
    String8 id, name, hash;
    String8 set; /* a bucket's: of its chunks (where, how big, whose), shown or not: what its parents hash */
    Range range; /* a bucket's: the addresses it is of (span 0: a shape's, of none) */
    u32 kind;
    u32 parent;
    u32 first, count; /* children: nodes first .. first + count - 1 (a bucket's: its chunks, once it is shown) */
    u32 *members;     /* a bucket's chunks (their indexes), shown or not */
    u32 nmembers;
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
    /* the look's own order (a shape's) */
    b32 rows;             /* a group: its buckets in rows, as their chunks' rows say */
    u32 row;              /* a bucket: its row in the group (a tree's piece: its first level) */
    b32 across;           /* a bucket: a piece of a tree, each chunk where the look says (its slot, its row) */
    f64 at;               /* a bucket so: its leftmost chunk's slot */
    f64 pitch;            /* a tree's group and its buckets: from a level to the next */
    b32 by_content;       /* the program's, by type: each box in it is as big as what is in it asks for */
    b32 shut;             /* by type: closed until the reader goes into it */
    i32 type;             /* by type: which (-1: none) */
    b32 opened;           /* by type: its objects are in it, or its thousands */
    u32 object_size;      /* one object's, in bytes */
    b32 grows_first;      /* a chain's group: its first chunk is younger than its last (it is pushed at its head) */
    f64 least_w, least_h; /* the program's: the least size of a site's box (from the build before, then as it is) */
} TNode;

/* Where the chunks of a look with a shape (look->reach) are drawn (heap_order.c), by chunk */
typedef struct {
    u32 *rank;      /* where it comes among the chunks */
    u32 *row;       /* in its site: chunks of one row are together, each row under the one before */
    u8 *beside;     /* it is placed as a tree's is: in its row at its slot, and a row for each level */
    f32 *slot;      /* of those: where along its row, in chunks' widths (over the middle of what is under it) */
    u32 *piece;     /* of those: the piece of the tree it is in (a chunk and what is under it, or the top of
                 * that): the chunks of a piece are next to each other in rank, and are one box of the map */
    OrderKept kept; /* for the next Order_Make */
} Order;
Order Order_Make(Arena *arena, Look const *look, OrderKept const *was);
OrderKept Order_Keep(Arena *arena, OrderKept const *kept); /* a copy */

/* "12 KB", "3 MB": a size as people read it */

/* ---- the layout (heap_flow.c) ---- */

/* node i's size, and its children in columns, from theirs: children before parents. prev: the build before, which what
 * was there keeps its place from. lines, ord: of chunks */
void Flow_Size(TNode *nodes, u32 i, Build *prev, u32 const *lines, Order const *ord);
void Flow_Place(TNode *nodes, u32 i); /* then x, y, from the root down */
void Flow_Keep(Build *b, TNode const *nodes, u32 node_count);

/* ---- what gained bytes and kept them (the layer `growing`) ---- */

typedef struct {
    b32 fresh, tick; /* a look not taken in yet; and the first of a step */
    b32 known;       /* watched for long enough to say anything */
    u64 over_ms;     /* over how long */
} GrowNow;
GrowNow Grow_Begin(Map *map, u64 serial);
void Grow_Hold(Map *map, GrowNow const *now, u64 key, u64 bytes); /* what a node has at this look */
u64 Grow_Gained(Map *map, u64 key);                               /* 0: it stood still, shrank, or goes up and down */

void Layer_Value(Out *o, String8 id, char const *layer, u64 value); /* `a ID LAYER VALUE` */
u64 Map_Rounded(u64 v, u32 digits);
Mark *Mark_Find(Mark *marks, u32 n, u64 key);
int Mark_Cmp(void const *a, void const *b, void *ctx);
u64 Map_Clock(void);

u8 *Map_LitChunks(Map const *map, Arena *arena, Look const *look); /* of each chunk: is it one of those? 0: none is */
void Lit_Say(Out *o, String8 id, u64 lit, u64 bytes);              /* so many of its bytes are; none: nothing */
void Map_RootTabs(Map const *map, Out *o);                         /* the program's own box: its tabs */
/* and that its files' paths may not be this machine's (`paths`), with a word that is another when they are others */
void Map_RootPaths(Map const *map, Out *o, Look const *look);

/* ---- by type (heap_types.c) ---- */

b32 Types_Build(Map *map, Look *look, Memory *memory, Visible const *vis, b32 by_site);
/* Why a language's heap can't be read, if a runtime that shows its objects as chunks shows none in this look; else empty */
String8 Types_Unwalked(Map *map, Look const *look, Memory *memory);
/* by call site: does the runtime say who made its objects, so that Types_Build makes that map, too? */
b32 Types_SitesToo(Map *map, Look const *look, Memory *memory);
/* a line's box: what it made of its module's types, the most first */
typedef struct {
    HeapPlace *made;
    HeapType *types; /* of each */
    u32 count;
    b32 counted; /* as in HeapTypes */
    String8 told;
} TypeLine;
b32 Types_Line(Map *map, Arena *arena, String8 id, TypeLine *out); /* false: no line of the map */
/* Map_Shares, by type */
u32 Types_Shares(Map *map, Proc *p, Arena *arena, u8 const *here, u8 const *through, BoxShare **out);
/* the chunks whose types (or C's call sites) are in that box, by address; out has room for all there are */
u32 Types_ChunksIn(Map *map, Proc *p, Arena *arena, String8 id, u32 *out);
b32 Types_Further(Map const *map); /* is more known of the chosen object's lines than is drawn? */
b32 Types_ViewChanges(Build const *b, Visible const *vis); /* would it show others than it does? */
/* a type at the other end of a pointer */
typedef struct {
    HeapType type;
    String8 id; /* the box that stands for it now */
    u64 count;
} TypeEnd;
typedef struct {
    HeapType type;
    u64 holds;                         /* bytes of the libraries' types that are held through it */
    b32 counted, holds_known, by_file; /* as in HeapTypes */
    String8 values_told;
    TypeEnd *from, *to; /* what points to it, and what it points to: the most first */
    u32 from_count, to_count;
} TypeAbout;
b32 Types_About(Map *map, Arena *arena, String8 id, TypeAbout *out); /* false: no type of the map */
b32 Types_Known(Map const *map, String8 key, HeapType *out);         /* what the runtime said last of the type */
/* the objects that the kth page of a box is of (from 1): of a type's box its own; of a line's what it made, and of the box
 * without a line what is in it, a type after the other, so that a page is always of one */
typedef struct {
    TypeAbout about; /* about.type.count: so many of the type are in this box */
    b32 of_place;
    u64 place; /* HeapPlace.id, if so */
    u64 first; /* the how manyeth of them the page begins with, from 0 */
} TypePage;
b32 Types_PageOf(Map *map, Arena *arena, String8 id, u64 k, TypePage *out); /* false: it has no such page */
String8 Types_Size(Arena *arena, u64 bytes);                                /* `1.2 MB` */
String8 Types_Number(Arena *arena, u64 n);                                  /* `40,000` */
/* `On 38 cache lines, 16 would do side by side: 2.4 times as many.` Empty where it says nothing: of one alone, or of those that
 * lie as tight as can be. Until the next collection, if a collector moves them */
String8 Types_Tight(Arena *arena, struct Spread const *s, b32 moves);
/* the layer of how loose a box's chunks lie (heap_spread.h), as every grain but a shape says it */
#define LAYER_SPREAD                                                                                                   \
    "a\t.\tlayer:spread\ttint\n"                                                                                       \
    "a\t.\tlayer-about:spread\tHow loose a box's chunks lie: 100 is side by side, 200 on twice the cache lines they "  \
    "need.\n"                                                                                                          \
    "a\t.\tlayer-low:spread\ttighter\n"                                                                                \
    "a\t.\tlayer-high:spread\tlooser\n"
void Types_Release(Map *map);
/* an object as a node, `object/ADDR.MARK.WHEN/KEY` (hex), `object/ADDR.MARK.WHEN.PLACE/KEY` where it is known what made it:
 * there while the reader is with it, in its type's box, by call site in that of its line */
typedef struct {
    u64 addr, mark, when; /* as in HeapObject */
    u64 place;
    String8 key; /* its type's */
} ObjectId;
String8 Types_ObjectId(Arena *arena, u64 addr, u64 mark, u64 when, u64 place, String8 key);
b32 Types_ObjectOf(String8 id, ObjectId *out); /* false: no object's */
/* the object of a box in its type's box: where it is now. false: no such box; gone: there was one, by its id */
/* is what was read at a box's place still its object? (Objects_Still) */
SameHow Types_BoxStill(Map *map, String8 id, TypeSource const *from, HeapObject const *now);
/* closed: its type doesn't show its objects now, so nobody can say */
b32 Types_BoxOf(Map *map, String8 id, ObjectId *out, b32 *gone, b32 *closed);
/* The rows of the page of a type's table that was written last. A cell is asked for by what stays the same when the objects
 * move, its row's mark (and which of those with that mark on the page it is): where the object was, and when, is here */
typedef struct {
    u64 addr, mark, when;
    u32 twin; /* the how manyeth of its mark on the page */
} ObjectRow;
/* The places that make the objects of a type (Source_Places), the first PLACES_MOST; asked anew only now and then. Good until
 * the next call. Returns how many there are */
#define PLACES_MOST 30
u32 Types_Places(Map *map, TypeSource const *from, String8 key, HeapPlace const **out, String8 *told);
void Types_PageKeep(Map *map, String8 id, u64 k, ObjectRow const *rows, u32 count);
ObjectRow const *Types_PageRow(Map *map, String8 id, u64 k, u64 mark, u32 twin); /* 0: not on that page */
void Types_ObjectSays(Map *map, String8 id, String8 says, u32 size); /* what it is called from the next build on */
