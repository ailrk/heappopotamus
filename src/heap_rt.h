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
 * and is built as a shared library (just runtime runtimes/foo.c, or -fPIC -shared): what it calls of
 * heappopotamus (these, Proc_*, Str8*, arenas) it takes from the program that loads it.
 */
#pragma once
#include "heap.h"

/* what a plugin exports, by the name heappopotamus_runtime. The ABI is raised whenever what a runtime
 * sees changes (the Runtime, Chunk, Proc's functions, these): a plugin of another is not loaded */
#define HEAP_RUNTIME_ABI 1
typedef struct {
    u32 abi;
    u32 size; /* sizeof(Runtime) as it was built */
    Runtime const *runtime;
} RuntimePlugin;
#define HEAP_RUNTIME_EXPORT(rt)                                                                                        \
    __attribute__((visibility("default"))) RuntimePlugin const heappopotamus_runtime = { HEAP_RUNTIME_ABI,             \
                                                                                         sizeof(Runtime), &(rt) }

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
