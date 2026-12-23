#ifndef HEAP_H
#define HEAP_H

/*
 * heappopotamus: a program's heap as a lopan map.
 *
 *   heap_proc   the program: started with the tap, its mappings
 *               (/proc/PID/maps), its memory (process_vm_readv), the names
 *               of its functions (ELF symbol tables)
 *   heap_model  the live chunks: events (from the tap's ring, tap.h, or
 *               from eBPF) kept as a table keyed by address, and the
 *               stacks they were allocated from
 *   heap_bpf    the other source of events: probes on a running program's
 *               malloc and free (eBPF uprobes), for `heap:PID`
 *   heap_walk   the chunks a running program had before it was attached
 *               to, read from glibc's own headers in its heap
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
    b32 readable, writable;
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
/* A program already running, by pid: not started, so not ended either
 * (Proc_Stop lets it be). Reading its memory needs CAP_SYS_PTRACE unless
 * ptrace_scope is 0. 0, with *error, if there is no such process. */
Proc *Proc_Attach(i32 pid, Arena *arena, String8 *error);
void Proc_Stop(Proc *p); /* started: killed and waited for; attached: let be. Then freed */
b32 Proc_Attached(Proc *p);
/* stopped (SIGSTOP, every thread), and going again: for a look that must not change under it */
b32 Proc_Pause(Proc *p);
void Proc_Resume(Proc *p);
i32 Proc_Pid(Proc *p);
TapRing *Proc_Ring(Proc *p); /* 0 when attached */
b32 Proc_Alive(Proc *p);     /* not exited (held at its end still counts: its memory is there) */
b32 Proc_Held(Proc *p);      /* it ended and waits (HEAPPOPOTAMUS_HOLD) */
/* Started: did the tap load in it (its ring says so)? When not, why that
 * is likely, in a sentence (empty if loaded or attached). */
String8 Proc_TapTrouble(Proc *p, Arena *arena);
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

#define BORN_BEFORE (~0ull) /* born_ns of a chunk found by walking the heap: before heappopotamus looked */

typedef struct {
    u64 addr, size, born_ns; /* born: since the events started; BORN_BEFORE if not known */
    u32 stack;               /* which stack (Model_Stack); a stack of no frames when not known */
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
Model *Model_Start(Proc *p);     /* the tap's: a thread starts draining the ring */
Model *Model_Make(u64 start_ns); /* events come through Model_Feed (eBPF); start_ns: CLOCK_MONOTONIC */
void Model_Feed(Model *m, TapEvent const *events, u32 count);
/* chunks found otherwise (heap_walk): those at an address it has no chunk at, as born before */
u32 Model_Seed(Model *m, Chunk const *chunks, u32 count);
void Model_Stop(Model *m);
/* what is live now, sorted by address, in `arena` */
Chunk *Model_Snapshot(Model *m, Arena *arena, u32 *count, ModelStats *stats);
Stack Model_Stack(Model *m, u32 id);
ModelStats Model_Stats(Model *m);

/* ---- the chunks already there (heap_walk.c) ---- */

typedef struct {
    u32 heaps;            /* regions walked: the main heap, threads' heaps */
    u32 chunks;           /* live ones found */
    u32 cached;           /* free ones malloc keeps aside (tcache, fastbins), taken out */
    u32 mmapped;          /* big chunks with a mapping of their own */
    b32 found_main_arena; /* so its fastbins could be taken out too (glibc before 2.43: newer has none) */
} WalkStats;
/* The live chunks of glibc's heaps, from the headers malloc writes before
 * each chunk: in use when the next one says so, less those it keeps aside
 * for reuse. The program should be paused (Proc_Pause). Sorted by address. */
Chunk *Heap_Walk(Proc *p, Mappings maps, Arena *arena, u32 *count, WalkStats *stats);

/* ---- events from eBPF (heap_bpf.c) ---- */

typedef struct Bpf Bpf;
/* Probes on the malloc family of the C library `p` runs, feeding `m`
 * from a thread of their own. Needs CAP_BPF and CAP_PERFMON (just caps).
 * 0, with *error, if they could not be put in. */
Bpf *Bpf_Attach(Proc *p, Model *m, Arena *arena, String8 *error);
void Bpf_Drain(Bpf *b); /* every event so far, into the model */
/* Bpf_Attach, then what the program had before: paused, its heap walked
 * (Heap_Walk) into the model (Model_Seed); then it goes on */
Bpf *Bpf_Begin(Proc *p, Model *m, Arena *arena, WalkStats *walked, String8 *error);
u64 Bpf_Lost(Bpf *b);    /* events the ring had no room for */
void Bpf_Detach(Bpf *b); /* the probes taken out: the program runs as before */

/* ---- the map (heap_map.c) ---- */

typedef enum {
    View_Address, /* the program > regions of memory > buckets of addresses > chunks */
    View_Site,    /* the program > call sites > buckets of addresses > chunks */
} ViewKind;

typedef struct Map Map;
Map *Map_Make(void);
void Map_Release(Map *map);
/* What lopan shows (its `view`): the map from x0, y0 to x1, y1 (map units),
 * at `scale` pixels a unit, and the selection's id. The map shows the
 * chunks of the buckets in and around it, open at that scale; the rest
 * stay summaries. */
typedef struct {
    f64 x0, y0, x1, y1, scale;
    f64 open; /* a box is open (its children shown) when sqrt(w*h)*scale >= open; 0: not said */
    String8 sel;
} Visible;
/* look at the program again: true if the map is not what it was. `vis` 0: every chunk shown */
b32 Map_Build(Map *map, Proc *p, Model *m, ViewKind view, Visible const *vis);
/* would `vis` show other chunks than the last build did? */
b32 Map_ViewChanges(Map *map, Visible const *vis);
void Map_SetRelative(Map *map, b32 relative); /* boxes from their parent's corner (lopan's boxes-relative) */
u32 Map_Promoted(Map *map);                   /* chunks shown as nodes */
b32 Map_Pending(Map *map);                    /* buckets the view would show still to come: build again soon */
/* did the node only come into or go out of sight in the last build (no change of its own)? */
b32 Map_InSight(Map *map, String8 id);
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
