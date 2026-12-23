#ifndef HEAP_H
#define HEAP_H

/*
 * heappopotamus: a program's heap as a lopan map.
 *
 *   heap_proc   the program: started with the tap, its mappings
 *               (/proc/PID/maps), its memory (process_vm_readv), the names
 *               of its functions (ELF symbol tables)
 *   heap_model  the live chunks: a thread drains the tap's ring (tap.h)
 *               into a table keyed by address, and the stacks they were
 *               allocated from
 *   heap_map    the map: what is live now, as lopan's index format (nodes,
 *               boxes, edges, mentions), each bucket's text, colours and
 *               what changed in it
 *   heap_serve  lopan's remote protocol (lopan docs/remote.md) on stdin
 *               and stdout: `lopan heap:./prog` talks to `heappopotamus serve`
 */

#include "base_types.h"
#include "base_arena.h"
#include "base_string.h"
#include "base_hash.h"
#include "base_sort.h"
#include "os.h"
#include "tap.h"

#ifndef HEAP_VERSION
#define HEAP_VERSION "unknown"
#endif

/* ---- an output buffer: an arena used as one growing string ---- */

typedef struct {
    Arena *arena;
    u8 *start;
    usize from; /* where it starts in the arena */
} Out;
Out OutMake(void);
void OutRelease(Out *o);
void OutStr(Out *o, String8 s);
void OutF(Out *o, char const *fmt, ...) __attribute__((format(printf, 2, 3)));
void OutField(Out *o, String8 s); /* escaped as lopan's format escapes a field */
String8 OutString(Out *o);

/* ---- the program (heap_proc.c) ---- */

typedef struct {
    u64 lo, hi, offset;
    String8 path; /* the file, [heap], [stack]; empty: anonymous */
} Mapping;

typedef struct {
    Mapping *maps;
    u32 count;
} Mappings;

typedef struct Proc Proc;
/* Start argv with the tap, the ring in it ($HEAPPOPOTAMUS_FD) and
 * HEAPPOPOTAMUS_HOLD=1. Its stdin is /dev/null and what it prints goes to
 * `log` (empty: nowhere). 0, with *error, if it could not be started. */
Proc *Proc_Start(String8 *argv, u32 argc, String8 tap, String8 log, u64 ring_events, Arena *arena, String8 *error);
void Proc_Stop(Proc *p); /* killed, waited for, freed */
i32 Proc_Pid(Proc *p);
TapRing *Proc_Ring(Proc *p);
b32 Proc_Alive(Proc *p); /* not exited (held at its end still counts: its memory is there) */
b32 Proc_Held(Proc *p);  /* it ended and waits (HEAPPOPOTAMUS_HOLD) */
String8 Proc_Name(Proc *p);
Mappings Proc_Maps(Proc *p, Arena *arena); /* sorted by address */
Mapping *Maps_Find(Mappings m, u64 addr);  /* 0 if none holds it */
/* read n regions of its memory: dst[i] gets len[i] bytes from src[i];
 * got[i] says how many arrived (0: not there any more) */
void Proc_ReadMany(Proc *p, u64 const *src, u8 **dst, u32 const *len, u32 *got, u32 n);
/* the function a return address is in, as "name" (0 if not known), and
 * whether it is in a library the map leaves out of call sites: the C
 * library, the C++ one, the tap */
typedef struct {
    String8 name;   /* the function; empty if no symbol covers it */
    String8 module; /* the file's base name */
    b32 runtime;
} Symbol;
Symbol Proc_Symbol(Proc *p, Mappings maps, u64 addr, Arena *arena);
/* the tap's file: $HEAPPOPOTAMUS_TAP, else libheappopotamus.so next to this program, else in ../lib */
String8 Tap_Path(Arena *arena);

/* ---- the live chunks (heap_model.c) ---- */

typedef struct {
    u64 addr, size, born_ns; /* born: since the tap started */
    u32 stack;               /* which stack (Model_Stack) */
} Chunk;

typedef struct {
    u64 frames[TAP_FRAMES];
    u32 nframes;
} Stack;

typedef struct {
    u64 events, allocs, frees;
    u64 unknown_frees; /* frees of what was not seen allocated (before the tap, or by another allocator) */
    u64 live, live_bytes;
    u64 version; /* goes up with every batch of events taken */
    u64 waits;   /* the program found the ring full */
} ModelStats;

typedef struct Model Model;
Model *Model_Start(Proc *p); /* a thread starts draining the ring */
void Model_Stop(Model *m);
/* what is live now, sorted by address, in `arena` */
Chunk *Model_Snapshot(Model *m, Arena *arena, u32 *count, ModelStats *stats);
Stack Model_Stack(Model *m, u32 id);
ModelStats Model_Stats(Model *m);

/* ---- the map (heap_map.c) ---- */

typedef enum {
    View_Address, /* the program > regions of memory > buckets of addresses > chunks */
    View_Site,    /* the program > call sites > buckets of addresses > chunks */
} ViewKind;

typedef struct Map Map;
Map *Map_Make(void);
void Map_Release(Map *map);
/* look at the program again: true if the map is not what it was */
b32 Map_Build(Map *map, Proc *p, Model *m, ViewKind view);
String8 Map_Index(Map *map);             /* lopan's format: nodes, boxes, attributes, edges, mentions */
String8 Map_Text(Map *map, String8 id);  /* a bucket's text; empty if no such */
String8 Map_Paint(Map *map, String8 id); /* LINE COL LEN CLASS, a line each */
String8 Map_Hunks(Map *map, String8 id); /* LINE0 LINE1 ONLY_REMOVED OLD, a line each */
u64 Map_LastMs(Map *map);
u32 Map_Chunks(Map *map); /* chunks on the map */
u32 Map_Nodes(Map *map);

/* ---- lopan's protocol (heap_serve.c) ---- */

void Heap_Serve(void);

#endif /* HEAP_H */
