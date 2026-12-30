/*
 * A look at the program: what was there, as plain values and nothing else. The chunks by address, each
 * one's call site, the mappings and what is known of each, the figures, what helpers said, and how the
 * program is (running, ended, gone). The map (heap_map.c) is made of a Look and never asks the program
 * what is in one; so a pause is a Look kept, and a test can make one up.
 *
 * What is not in it: the bytes of memory. Which of them are read depends on what the view shows, so they
 * are asked for when the map is built, and not when the program is looked at.
 *
 * A Watch is who looks, for as long as the program is watched. It keeps what outlives a look: the sites
 * found so far (a stack's site is worked out once), which allocators the program has, their helper
 * programs running, and which mappings were once seen to be a thread's stack.
 */
#pragma once
#include "heap.h"
#include "heap_copies.h"

/* what is known of a mapping beyond what /proc says, where the map asks for it: of the first mapping of
 * each run (Look_MappingRun) that holds no chunk; nothing of the others */
typedef struct {
    String8 runtime_name; /* what a runtime of the program's calls it; empty if none does */
    b32 stack;            /* a thread's stack: a thread's stack pointer is in it, or once was */
    u32 mmaps, mmap_site; /* the program's mmaps seen in it, and the site of the first */
    u64 mmap_lo, mmap_hi; /* and where that one is: what lies beside it may be another's */
} MappingSeen;

/* so many pointers in the chunks of one call site to those of another */
typedef struct {
    u32 from, to;
    u64 count;
} SiteLink;

/* and so many of them to one chunk of the other's */
typedef struct {
    u64 to; /* its address */
    u32 from, count;
} HeldLink;

/* Which sites' chunks point to which chunk, of all there is as last asked (heap_held.c): by address, each two once. Kept by
 * whoever asked and by the looks it is said of, and never changed. Not all of them: what is not here is in the
 * SiteLinks alone */
typedef struct {
    Arena *arena; /* all of it is in here; released with the last HeldBy_Release */
    u32 refs;
    u32 count;
    u64 latest_born; /* of the chunks asked about: one born later has an address that was another's then */
    HeldLink *links;
} HeldBy;

struct Look {
    Arena *arena;       /* all of it is in here; released with the last Look_Release */
    Arena *chunk_arena; /* but its chunks: they have one of their own. 0: in `arena`, too (a shape's) */
    u32 refs;
    u64 serial; /* another for each look taken: two builds of one Look have nothing to compare */

    /* the program */
    String8 name;
    i32 pid;
    Model *model;    /* who watches it: for the stacks its chunks were allocated from. 0: a look somebody made up */
    b32 alive, held; /* held: ended, and kept as it was to be read */
    b32 still;       /* and all its threads were stopped then: nothing in it changes any more */
    b32 tap_trouble; /* the tap did not load in it */
    u64 runtimes;    /* the specs' allocators it has (bit i: allocator i) */

    /* its chunks, by address: what events said, what helpers found, what runtimes walked */
    Chunk *chunks;
    u32 count;
    u32 *site;        /* each one's site */
    b32 pages;        /* of a runtime these are pages, not objects: good for the map by type alone */
    ModelStats stats; /* live_bytes with the helpers' and the walks' chunks in it */
    u32 brk_site;     /* who moved the heap's end last (if stats.brks) */

    /* the sites known when it was taken (theirs are never renumbered: a site is the same in every Look) */
    Site *sites;
    u32 site_count;

    Mappings maps;
    MappingSeen *seen; /* by mapping */

    HelperSays says; /* what the helpers said last */
    u32 *said_by;    /* each of says.chunks's allocator */

    /* a look made of another (a shape): some of its chunks, and what is said of them */
    Look *of;           /* the other, kept for as long as this is: its sites, mappings and the rest are shared */
    b32 all;            /* a shape of every chunk of the other's */
    String8 note;       /* of the whole: after the program's name on the map */
    String8 left_out;   /* what is known to be missing or stale, if anything: said there, too */
    String8 *site_note; /* of each site: after its name; 0 if nothing is said of any */
    /* a shape's: how its walk came to each chunk (heap_shape.c), by chunk; 0: no shape, and the map goes
     * by address. Where each is drawn is the map's to say (heap_order.c) */
    u32 *reach; /* the order reached: 0 the first */
    u32 *from;  /* the chunk (of this look) it was first reached from; ~0: the walk began at it */
    u32 *via;   /* where in that chunk the pointer to it is */
    u32 *depth; /* links from where the walk began */
    u8 *owned;  /* it is of the one it was reached from: of another site or size, and pointing nowhere */
    /* of each site (by site, as `sites`): its chunks that nothing was found to point to, and their bytes
     * (heap_held.c); 0: not asked. Asked of a look before this one if `unheld_age_ms` is not 0. If not all
     * memory could be read then (`unheld_partial`), nothing is known of any */
    u32 *unheld_chunks;
    u64 *unheld_bytes;
    u64 unheld_age_ms;
    b32 unheld_partial;
    u64 unheld_swap; /* so much was left in swap: of a program attached to, that is why */
    /* and which site's chunks point to which other's, of the same asking */
    SiteLink *site_links;
    u32 site_link_count;
    HeldBy *held_by; /* 0: not known */
    Copies *copies;  /* which have the very same content, of the same asking; 0: not known */
    u8 *head;        /* where a structure begins: its head, or a tree's root */
    /* the links that make its structures (a chain's to the next, a tree's to its children), chunk to chunk:
     * the map says them all, for a window that draws all of a map's links */
    u32 *link_from, *link_to;
    u32 *link_off; /* where in the first the pointer is */
    u32 link_count;
};

Watch *Watch_Make(Proc *p, Model *m);
void Watch_Release(Watch *w);
/* the program as it is now. The caller's, until released; a Look is not to outlive its Watch */
/* what a call in a file without symbols is called: the file, and where in it (`bank+1413`), the same at every start */
String8 Look_Unnamed(Proc *p, Mappings maps, Arena *arena, String8 module, u64 pc);
/* The names of the sites of chunks nobody was seen allocating: those walked, there before or kept by a runtime; and the
 * frames of the threads' stacks, which are no allocations */
#define SITE_FOUND  "(found)"
#define SITE_STACKS "(stacks)"
b32 Look_Walked(String8 site); /* is it one of these (or begins so)? */
b32 Watch_Untyped(Watch *w);   /* it is in a language that isn't read by type (Source_Untyped) */
/* by_type: it is for the map by type, and of a runtime that can say its pages (Runtime.walk_pages) it has these for chunks */
Look *Look_Take(Watch *w, b32 by_type);
Look *Look_Keep(Look *look); /* one more holder */
/* is this chunk one of a runtime's pages, and no object (Look.pages)? What is in it only its runtime can say */
b32 Look_IsPage(Look const *look, i64 chunk);
void Look_Release(Look *look);

/* what a shape is of: the chunk at an address (or holding it); else all the chunks of the call sites of
 * a name; else the chunks at `count` addresses (those under a box of the map when it was chosen); or
 * every chunk there is */
typedef struct {
    b32 all;
    u64 chunk;
    String8 site;
    u64 const *addrs; /* by address */
    u32 count;
} ShapeFrom;
/* The structures some chunks are in (heap_shape.c): a Look of the chunks found by going back from them
 * to those of their sites that lead to them, and on from all of those by every word that is an address
 * in another chunk, read from `memory`; each site's note says what its chunks make (a chain, a tree) and
 * what they point to. No such chunks: a Look of none, its note saying so. The caller's, to release */
Look *Shape_Look(Look *of, Memory *memory, ShapeFrom from);

/* By chunk: something was found to point to it (heap_held.c): another chunk, or the program's memory that
 * may be written and is no chunk's (its variables, its stacks). The whole heap is read for it. *links: how many pointers
 * there are from each call site's chunks to each other's, in no order. *held_by: and to which chunk; the caller's, to
 * release. *copies (copies 0: not asked, and nothing is done for it): which have the very same content; the caller's, too */
u8 *Look_Held(Arena *arena, Look const *look, Memory *memory, b32 *all_read, u64 *in_swap, SiteLink **links,
              u32 *link_count, HeldBy **held_by, Copies **copies);
HeldBy *HeldBy_Keep(HeldBy *by); /* (0: none, as in the next) */
void HeldBy_Release(HeldBy *by);

/* mappings i to the one returned (not included) are one to the map: a file's mappings together, the
 * gaps without access between them skipped; any other mapping alone. *hi: where the run ends */
u32 Look_MappingRun(Mappings maps, u32 i, u64 *hi);
/* the chunk holding addr (an interior pointer too; chunks by address): its index, -1 if none */
i64 Look_ChunkAt(Chunk const *chunks, u32 n, u64 addr);
/* is a chunk of a look still the one it was? The program runs on: asked after something of it was read, as another may be
 * in its place by now. (Of malloc's; of a runtime's its collector knows, HeapObject.when) */
b32 Look_Lives(Look const *look, u32 chunk);
/* the same of all of them, at once: by chunk, whether it is another by now, or none */
u8 *Look_Gone(Arena *arena, Look const *look);
/* a chunk in [lo, hi)? (chunks by address) */
b32 Look_HoldsChunk(Chunk const *chunks, u32 n, u64 lo, u64 hi);
/* the runtime that describes a chunk: its allocator's, or for one of malloc's, a runtime of the
 * program's that describes those too (Python's big objects) */
Runtime const *Look_RuntimeOf(Look const *look, u32 allocator);

/* What counts as a pointer: of count chunks (which: their indexes; 0: `first` and those after it) whose first got[i] bytes
 * are read, the words that may be one. A runtime tells it of its objects; of all others any word may be. 0: of these
 * chunks nothing is known, any word of each. live: the program, 0 if it can't be asked (Memory.live) */
ChunkRefs *Look_Refs(Look const *look, Proc *live, Arena *arena, u32 const *which, u32 first, u8 *const *bytes,
                     u32 const *got, u32 count);
/* may the word at an offset of the i-th of them be a pointer? */
static inline b32 Refs_May(ChunkRefs const *refs, u32 i, u32 off) {
    return !refs || !refs[i].bits || (refs[i].bits[off / 512] >> (off / 8 & 63) & 1);
}
/* the runtime that can say its heap by type (Runtime.types), and which allocator it is of; 0: none can */
Runtime const *Look_TypesOf(Look const *look, u32 *allocator);
/* has the program one? By its files alone, before any look is taken: no chunk is counted, no helper waited for */
b32 Watch_SaysTypes(Watch *w);

/* ---- by type (heap_source.c) ---- */

/* Who says a program's heap by type, and of which chunks. What it answers are plain values (HeapTypes, HeapObject), the same
 * from a runtime as from debug info; what it can't answer is said here, and is nothing (0, false, empty) if asked */
typedef struct {
    char const *language; /* "Haskell"; "debug info" */
    b32 moves;            /* its collector moves objects: nothing of them is to be changed */
    b32 values, value_at, held_by, places, value_whole, values_made; /* it answers these */
    Chunk const *chunks;                                             /* those it answers for, by address */
    u32 count;
    u32 allocator;  /* whose they are; 0: malloc's */
    b32 malloc_too; /* and malloc's beside them */
    /* its own */
    Runtime const *rt; /* 0: debug info */
    Proc *p;
    DwHeap debug;
} TypeSource;
/* false: nobody says it, of this program. It is good for as long as the arena and the look are */
b32 Source_Of(Look const *look, Proc *p, Arena *arena, TypeSource *out);
/* is there anybody? Without a list of the chunks: asked at each look */
b32 Source_Has(Look const *look, Proc *p);
/* Debug info's types are of malloc's chunks: why there is as good as nothing by type in this look, though there is debug info,
 * as the program's memory is another allocator's (seen by probes alone). Empty: that isn't so, now */
String8 Source_Elsewhere(Look const *look, Arena *arena);
/* A language the program is in whose runtime can't say its types (OCaml, PHP); 0: none. Its debug info is that of the
 * runtime's C code then, and says next to nothing of the program */
Runtime const *Source_Untyped(Look const *look);
Runtime const *Runtime_Untyped(u64 runtimes); /* the same, of a set of them (Look.runtimes) */
/* has the program debug info that could say it? Before there is a look */
b32 Source_Debug(Proc *p, Mappings maps);
/* as Runtime.types and what stands under it (heap.h) */
/* (tight: how its chunks lie, for each type; 0 where that isn't counted, as in a runtime's) */
b32 Source_Types(TypeSource const *s, Arena *arena, HeapTypes *out, struct Spread **tight);
/* the block an object lies in, as SameLook.block has it (heap_same.h) */
u64 Source_Block(TypeSource const *s, HeapObject const *of);
/* a reading of debug info's that is under way is let go: the next begins anew. A runtime's goes on; false then, and if there is
 * none */
b32 Source_Anew(TypeSource const *s);
u32 Source_Values(TypeSource const *s, Arena *arena, String8 key, u64 skip, u32 max, HeapObject *out);
/* only those one place made (HeapPlace.id; 0: of which none is known) */
u32 Source_ValuesMade(TypeSource const *s, Arena *arena, String8 key, u64 place, u64 skip, u32 max, HeapObject *out);
b32 Source_ValueAt(TypeSource const *s, Arena *arena, String8 key, u64 addr, u64 mark, u64 when, HeapObject *out);
u32 Source_HeldBy(TypeSource const *s, Arena *arena, u64 addr, u32 max, HeapObject *out, ObjectField *field_of);
u32 Source_Places(TypeSource const *s, Arena *arena, String8 key, u32 max, HeapPlace *out, String8 *told);
/* what debug info answers for are chunks, and a type of it is some of those: their indexes in the look, by address. 0: it is a
 * runtime's */
u32 Source_Chunks(TypeSource const *s, Look const *look, Arena *arena, String8 key, u32 **out);
String8 Source_KeyOf(TypeSource const *s,
                     u64 chunk); /* debug info's: the type of a chunk, by its key; empty: not known */
u32 Source_Declared(TypeSource const *s, Arena *arena, TypeDeclared **out); /* debug info's: where its types are */
u32 Source_Stacks(TypeSource const *s, Arena *arena, TypeStack **out);      /* and by which calls they came */
b32 Source_ObjectAt(TypeSource const *s, Arena *arena, u64 addr, HeapObject *out); /* the same: whose the address is */
/* As Runtime.objects_at, of a runtime or of debug info (which names no field and knows of no life): for what is only to be named.
 * At most RUNTIME_ADDRS. What isn't known is empty. false: of none can anything be said now */
b32 Source_ObjectsAt(TypeSource const *s, Arena *arena, u64 const *addrs, u32 count, Object *out, Field *field_of,
                     ObjectLife *life);
/* is it in a union there? Then which member is meant isn't known. *around: the path to the union */
b32 Source_InUnion(TypeSource const *s, Arena *arena, u64 addr, String8 *around);
String8 Source_ValueWhole(TypeSource const *s, Arena *arena, HeapObject const *of, u32 field, u64 most, u64 *all);
