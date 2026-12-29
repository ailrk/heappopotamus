#pragma once
/*
 * What the files that build the map have of each other (heap_map.c, heap_groups.c, heap_text.c, heap_shown.c, heap_layers.c);
 * heap_map.h has what the map's other files ask of them, heap.h what the rest does.
 */
#include "heap_map.h"
#include "heap.h"
#include "heap_halts.h"
#include "heap_spread.h"
#include "heap_rt.h"

/* ---- heap_groups.c ---- */

typedef struct {
    String8 key, name;
    String8 brief; /* a few letters of its name, where its first ones wouldn't do; else empty */
    u64 bytes;
    u64 used; /* how much of them is filled, where their runtime says it (Chunk.used); 0: it doesn't */
    u32 count;
    u64 first_addr;
    u32 *chunks; /* in address order */
    u32 n;
    u32 site;    /* by site: its site (the first found, if two have its name); else ~0 */
    b32 mapping; /* no chunks: a mapping of the program's other memory (N_Mapping) */
    b32 front;   /* before the others, whatever its address (its runtime says so: the stacks) */
} Group;

/* the addresses a bucket is of, from its id (`…/LO+SPAN`, in hex): LO and the first past them */
void Groups_BucketRange(String8 id, u64 *lo, u64 *end);

/* the first chunk at or after addr (n if none): chunks sorted by address */
u32 Groups_ChunkFrom(Chunk const *chunks, u32 n, u64 addr);

/* the region a chunk is in: the main heap, a mapping of its own (a big
 * chunk, mmapped by malloc), a thread's arena, or somewhere else */
String8 Groups_RegionKey(Arena *arena, Mappings maps, Chunk const *c, String8 *name);

/* a region's name in a few letters, the same from one build to the next (the window's stats key their
 * charts by it): "[heap]", "arena 7fffd0", "mmapped", "gen 0", "jemalloc"; a site's, cut */
String8 Groups_RegionShort(Arena *arena, String8 key, String8 name, ViewKind view);

/* Each mapping of the program that holds no chunk, as a group of its own (Group.mapping): a
 * library (its mappings one, the file's), a stack, what the program mapped itself (with where
 * from, when it was seen doing it: Model_Mapped). Mappings with no access at all (guard pages,
 * room kept for an arena to grow into) are left out. Into groups[*count...]. */
void Groups_OfMappings(Arena *arena, Look const *look, Group *groups, u32 *count);

typedef struct {
    String8 *ids;
    u32 count, cap;
    u32 *first, *n; /* per bucket: position of its first chunk in the group, how many */
    Range *ranges;  /* and the addresses it is of; span 0: of none (a shape's) */
} Split;

/* a group's chunks, cut into buckets */
void Groups_Split(Arena *arena, Chunk const *chunks, Group *g, String8 key, Build *was, Visible const *vis,
                  u32 *cut_next, Split *out);

void Groups_SplitInOrder(Arena *arena, Look const *look, Order const *ord, Group *g, String8 key, Split *s);

BuiltBucket *Groups_BuiltFind(Build *b, String8 id);

/* ---- heap_text.c ---- */

/* of every chunk: where it is on the map. Small, as there is one for each chunk of the heap */
typedef struct {
    u32 group; /* its region or site */
    u32 bucket;
    u32 node;
    u32 shown; /* its Shown + 1; 0 while its bucket stands for it */
} ChunkInfo;

/* of a chunk shown (a node of its own): what was read of it, and what it is. Only those in sight are
 * shown, some thousands of a heap of any size, so this is not kept for every chunk */
typedef struct {
    u32 got; /* bytes read */
    u8 *bytes;
    ChunkRefs refs; /* which of its words may be pointers (Look_Refs); no bits: any */
    b32 late;       /* paused, and read after the pause began (not kept from before it) */
    Described desc; /* what its runtime says it is (heap_runtime.c) */
    String8 where;  /* the name its text was made with (its node's may be what it is, later) */
} Shown;

/* a chunk's first line, into t: where it was allocated, its size, when, where it is
 * (a summary of a bucket is these lines alone) */
void Text_HeadLine(Arena *arena, TextOut *t, Chunk const *c, String8 site);

Memo *Text_MemoFind(Build *b, u64 addr);

/* the lines a chunk will have, before its memory is read: as if it held no pointer */
u32 Text_LinesGuessed(Chunk const *c);

u32 Text_LinesKnown(Map *map, Look const *look, Chunk const *c);

/* The texts of the buckets (nodes[first...first + count)), with what they mention (*refs) and point to
 * (*edges): a bucket shown, its chunks' texts one after another, each chunk's lines and hash set, and what
 * changed in it since the build before marked for a while; a bucket not shown, a summary made when asked
 * for. Left in the build: its buckets and each shown chunk's text (memos). */
void Text_MakeAll(Map *map, Build *b, Build *prev, TNode *nodes, u32 first, u32 count, ChunkInfo *info, Shown *shown_of,
                  Out *refs_out, Out *edges_out);

/* a shown bucket's text and paint once more, as they were made: of what was read then */
void Text_Again(Build *b, TNode *nodes, u32 bucket, ChunkInfo *info, Shown *shown_of, TextOut *t);

/* ---- heap_shown.c ---- */

typedef struct {
    f64 x, y, w, h;
    u32 count;
    b32 selected;
    b32 was;   /* shown in the build before */
    b32 piece; /* a piece of a tree */
} BucketBox;

/* Which buckets show their chunks, given what is in view:
 *   the selection's, always (lopan keeps nothing of a node dropped, so a demoted selection is lost)
 *   those in view and big enough there to be open, all at once
 *   those in a margin around the view (MARGIN of it), to have them when it pans: those already
 *   shown stay, and MARGIN_STEP more each build, nearest first, so a zoom does not bring in a
 *   screenful of buckets around it in one go (each a text lopan must fetch)
 * nearest the middle first, up to PROMOTE_MAX chunks. *pending: margin buckets still to come.
 * No view: all of them. */
void Shown_Decide(Arena *arena, BucketBox const *bx, u32 n, Visible const *vis, u8 *shown, b32 *pending);

/* Close enough for chunks to be read: a line of text (2 map units) at least READ_PX high, times
 * lopan's interface scale (its OPEN is 150 px times that). Farther, a chunk is a box with its name:
 * lopan draws a text leaf's lines even far away, as grey bars, and fetches its text to know them,
 * a round trip for every bucket on screen. No view: always. */
b32 Shown_Reads(Visible const *vis);

/* ---- heap_layers.c ---- */

/* what a box is, in people's words (lopan's attribute `what`): its kind (`dir`, `file`) only says how it is
 * drawn. A chunk's kind says it already */
String8 Layers_WhatItIs(TNode const *nd);

/* a node's bytes can be read a page at a time: in a tab of the editor's, with a panel beside it; and as
 * `pages`, for a lopan from before there were tabs. A box of chunks has their values, too */
void Layers_PagesSay(Out *o, String8 id, u64 bytes, u32 chunks, b32 halts);

/* The layers of its own the map has (lopan's docs/layers.md: attributes of the root say what there is,
 * each node's its value). A box's value is its own, not the strongest of what is in it.
 *   memory   a tint: the bytes a box holds. A box is as big as its chunks are many, so its size cannot
 *            say this: a buffer of 2 MB is one small box.
 *   age      a fade (the lowest the strongest): when its memory was allocated, in seconds from when it
 *            began to be watched; of a box of several chunks, the middle one's. The birth and not the age,
 *            so that time passing changes no value. 0: found, not seen allocated. It tells what has been
 *            there longest; it cannot tell a leak from what is kept on purpose.
 *   growing  a tint: of a call site or a region, the bytes gained over the last minute (or over what was
 *            watched, if less) and not given back. What stood still, shrank or breathes has no value. Inside one that
 *            grew, a bucket and a chunk have the bytes allocated in that time and still there: where it
 *            grows. Inside one that did not, nothing: what is new there is no growth (the change marks
 *            tell it)
 *   copies   a tint: of a hundred bytes, how many are in chunks that are copies of another (heap_copies.c), as counted when
 *            the whole heap was read last. Not there where it wasn't, as in a shape
 *   spread   a tint: how loose a box's chunks lie, on how many of the processor's cache lines for each that would do
 *            if they lay side by side, in hundredths; in a shape, how many of a hundred steps along it lead to another
 *            page. Where things lie, and not whether that hurts */
void Layers_Say(Map *map, Build *b, Out *o, TNode const *nodes, u32 node_count, Group const *groups, u32 group_count);

/* ---- heap_map.c ---- */

String8 Map_HashHex(Arena *arena, String8 s);
