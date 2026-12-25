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

/* a call site: the first function of the program's own on a stack */
typedef struct {
    String8 name;
    u64 pc; /* a return address in it, the first seen (for its debug info) */
} Site;

/* what is known of a mapping beyond what /proc says, where the map asks for it: of the first mapping of
 * each run (Look_MappingRun) that holds no chunk; nothing of the others */
typedef struct {
    String8 runtime_name; /* what a runtime of the program's calls it; empty if none does */
    b32 stack;            /* a thread's stack: a thread's stack pointer is in it, or once was */
    u32 mmaps, mmap_site; /* the program's mmaps seen in it, and the site of the first */
} MappingSeen;

struct Look {
    Arena *arena; /* all of it is in here; released with the last Look_Release */
    u32 refs;
    u64 serial; /* another for each look taken: two builds of one Look have nothing to compare */

    /* the program */
    String8 name;
    i32 pid;
    b32 alive, held; /* held: ended, and kept as it was to be read */
    b32 tap_trouble; /* the tap did not load in it */
    u64 runtimes;    /* the specs' allocators it has (bit i: allocator i) */

    /* its chunks, by address: what events said, what helpers found, what runtimes walked */
    Chunk *chunks;
    u32 count;
    u32 *site;        /* each one's site */
    ModelStats stats; /* live_bytes with the helpers' and the walks' chunks in it */
    u32 brk_site;     /* who moved the heap's end last (if stats.brks) */

    /* the sites known when it was taken (theirs are never renumbered: a site is the same in every Look) */
    Site *sites;
    u32 site_count;

    Mappings maps;
    MappingSeen *seen; /* by mapping */

    HelperSays says; /* what the helpers said last */
    u32 *said_by;    /* each of says.chunks's allocator */
};

Watch *Watch_Make(Proc *p, Model *m);
void Watch_Release(Watch *w);
/* the program as it is now. The caller's, until released; a Look is not to outlive its Watch */
Look *Look_Take(Watch *w);
Look *Look_Keep(Look *look); /* one more holder */
void Look_Release(Look *look);

/* mappings i to the one returned (not included) are one to the map: a file's mappings together, the
 * gaps without access between them skipped; any other mapping alone. *hi: where the run ends */
u32 Look_MappingRun(Mappings maps, u32 i, u64 *hi);
/* the chunk holding addr (an interior pointer too; chunks by address): its index, -1 if none */
i64 Look_ChunkAt(Chunk const *chunks, u32 n, u64 addr);
/* a chunk in [lo, hi)? (chunks by address) */
b32 Look_HoldsChunk(Chunk const *chunks, u32 n, u64 lo, u64 hi);
/* the runtime that describes a chunk: its allocator's, or for one of malloc's, a runtime of the
 * program's that describes those too (Python's big objects) */
Runtime const *Look_RuntimeOf(Look const *look, u32 allocator);
