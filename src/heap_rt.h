/*
 * What a runtime (runtimes/NAME.c) is built on: the Runtime it defines is in heap.h; these are helpers
 * for reading a program's memory as it runs. Each runtime is a plugin of its own, NAME.so, loaded when
 * a program's spec says `describe NAME` (heap_runtime.c finds it); nothing in src/ knows one by name.
 *
 * A runtime's file defines its Runtime and exports it:
 *
 *     static Runtime const Runtime_Foo = { .name = "foo", .language = "Foo", .describe = foo_describe };
 *     HEAP_RUNTIME_EXPORT(Runtime_Foo);
 *
 * What it answers for the map by type (Runtime.types and what is under it), and what it may leave out: docs/by-type.md
 *
 * and is built as a shared library (just runtime runtimes/foo.c, or -fPIC -shared): what it calls of
 * heappopotamus (these, Proc_*, Str8*, arenas) it takes from the program that loads it.
 */
#pragma once
#include "heap.h"

/* Of what makes a page one moment (heap_hold.c) a runtime calls Proc_HoldAside and Proc_HoldAgain (heap.h), and only one that
 * reads the whole heap and answers from that for a while, as Python's: what it reads for that is no page's. The rounds
 * themselves are heap_serve.c's */

/* what a plugin exports, by the name heappopotamus_runtime. The ABI is raised whenever what a runtime
 * sees changes (the Runtime, Chunk, Proc's functions, these): a plugin of another is not loaded */
#define HEAP_RUNTIME_ABI 7
typedef struct {
    u32 abi;
    u32 size; /* HEAP_RUNTIME_SIZES as it was built */
    Runtime const *runtime;
} RuntimePlugin;
/* of the structs that a runtime fills in or reads: one that was built with others is not loaded. (A field that finds room
 * between two others leaves the size as it was: a new one goes to the end, and look that the sum has changed) */
#define HEAP_RUNTIME_SIZES                                                                                             \
    (u32)(sizeof(Runtime) + sizeof(HeapObject) + sizeof(ObjectField) + sizeof(HeapPlace) + sizeof(HeapType) +          \
          sizeof(HeapTypes) + sizeof(Chunk) + sizeof(ChunkField) + sizeof(PageView) + sizeof(RtFrames))
#define HEAP_RUNTIME_EXPORT(rt)                                                                                        \
    __attribute__((visibility("default"))) RuntimePlugin const heappopotamus_runtime = { HEAP_RUNTIME_ABI,             \
                                                                                         HEAP_RUNTIME_SIZES, &(rt) }

/* the word at off of what was read (0 past it) */
u64 Rt_WordAt(u8 const *bytes, u32 got, u32 off);
/* n bytes at addr, into the arena; 0 if not all there */
u8 *Rt_ReadBytes(Proc *p, Arena *arena, u64 addr, u32 n);
u64 Rt_ReadWord(Proc *p, u64 addr, b32 *ok);
/* a C string at addr, at most max bytes; empty if not readable */
String8 Rt_ReadCStr(Proc *p, Arena *arena, u64 addr, u32 max);

/* a small cache: u64 -> u64, open addressing (0 is no key) */
typedef struct {
    u64 *keys, *vals;
    u32 cap, count;
} RtCache;
RtCache Rt_CacheMake(Arena *arena, u32 cap);
u64 *Rt_CacheSlot(RtCache *c, u64 key, b32 *found); /* 0 when full enough: not kept */

/* names counted, the most common first */
typedef struct {
    String8 name;
    u32 count;
} RtTally;
void Rt_TallyAdd(RtTally *tally, u32 *count, u32 max, String8 name);
void Rt_TallySort(RtTally *tally, u32 count);

/* what a runtime reads once of a program (its layouts, its tables) and keeps while the program is the
 * same: a block of size bytes by key (its runtime's name), zeroed the first time (*fresh then set), and
 * an arena for what it points to; both let go when another program is read */
void *Rt_Kept(Proc *p, char const *key, usize size, b32 *fresh);
Arena *Rt_KeptArena(Proc *p);

/* fields being said (a runtime's `fields`): each with a reference, if its value is one to say once read
 * (0 none), the runtimes reading them all at once */
typedef struct {
    ChunkField *items;
    u64 *ref;
    u32 count, cap;
} RtFields;
void Rt_FieldAdd(RtFields *f, Arena *arena, u64 off, u32 len, String8 note, u64 ref);

/* ---- a page asked about (PageView, heap.h) ---- */

/* whether [off, off + len) of the chunk is asked about and was read */
static inline b32 Rt_PageHas(PageView const *pg, u64 off, u64 len) {
    return off + len > pg->from && off < pg->to && off >= pg->base && off + len <= pg->base + pg->got;
}
/* its bytes at off (which Rt_PageHas said are there) */
static inline u8 const *Rt_PageAt(PageView const *pg, u64 off) {
    return pg->bytes + (off - pg->base);
}

/* ---- what the runtimes do alike ---- */

/* bytes as text for a note: those that print as they are, the others (and a double quote) a dot; at
 * most max of them, "..." after if there are more */
String8 Rt_Text(Arena *arena, u8 const *bytes, u64 len, u64 max);
/* a float's (4 bytes) or a double's (8) value, always with its point (600.0): what a page shows of a field is
 * how what is typed for it is read, and "600" is a whole number */
String8 Rt_Real(Arena *arena, f64 v, u32 size);
String8 Rt_SizeText(Arena *arena, u64 n); /* bytes as the map writes them: 24 B, 108 KB */
/* what the machine has left, in bytes (MemAvailable); 0: not known. Whoever copies much of a program's memory takes a quarter
 * of it at most. (A file in /proc says that it is empty: OS_FileRead believes it) */
u64 Rt_MemoryFree(void);

/* the chunks a walk finds, one added at a time (best with nothing else put into the arena meanwhile: it grows in place then) */
typedef struct {
    Chunk *items;
    u32 count, cap;
} RtChunks;
void Rt_ChunkAdd(RtChunks *chunks, Arena *arena, Chunk chunk);
/* what a walk didn't read, as its heap is too big: so many bytes more. The map says it at its top. Taken: by the look, once */
void Rt_LeftOut(Proc *p, u64 bytes);
u64 Rt_LeftOutTaken(Proc *p);

/* what the last look left out of the threads' stacks, as there is too much of it (the stacks' runtime leaves it here):
 * threads that nothing is shown of, which the map says at its top; and whether any other's was cut, so that
 * what only the variables there lead to has no type */
typedef struct {
    u32 threads, of;
    b32 cut;
} RtStacksCut;
RtStacksCut *Rt_StacksCut(Proc *p);

/* a place's id (HeapPlace.id, HeapObject.place), of what `places` says of it: whoever says it of an object has to say the
 * very same, and where a function or a module isn't known, leave it empty in both. Never 0 */
static inline u64 Rt_PlaceId(String8 module, String8 in, String8 file, u32 line) {
    u64 h = Str8Hash(file) ^ (u64)line * 0x9e3779b97f4a7c15ull;
    h = (h ^ h >> 32) * 0xff51afd7ed558ccdull ^ Str8Hash(in);
    h = (h ^ h >> 32) * 0xc4ceb9fe1a85ec53ull ^ Str8Hash(module);
    return (h ^ h >> 32) | 1;
}

/* An answer of objects_at: the object `of`, made with its fields, that addr is in. Told are the object without them, and the first of them
 * with addr in it, if it has a name (len 0: it isn't in the object itself) */
static inline void Rt_ObjectOf(Object const *of, u64 addr, Object *out, Field *field_of) {
    for (u32 i = 0; i < of->field_count && addr >= of->addr; i++) {
        Field const *is = &of->fields[i];
        if (is->name.size && addr - of->addr >= is->off && addr - of->addr - is->off < is->len) {
            *field_of = (Field){ .name = is->name, .within = is->within, .off = is->off, .len = is->len };
            break;
        }
    }
    *out = *of;
    out->fields = 0;
    out->field_count = 0;
}

/* of n keys in order, the first not less than key (n if none) */
u32 Rt_LowerBound(u64 const *keys, u32 n, u64 key);

/* the frames found on the threads' stacks at the last look (the stacks' runtime leaves them, with
 * Rt_Kept by the key "frames"): for each, an address in its function and its frame pointer. Debug info
 * takes their variables as places to type chunks from, with the globals. Found by the unwind tables (Dwarf_Frames) each has its
 * stack pointer and its canonical address, too, and maybe no frame pointer: what isn't known is 0 */
typedef struct RtFrames {
    u32 count;
    u64 pc[512], fp[512], sp[512], base[512];
} RtFrames;
