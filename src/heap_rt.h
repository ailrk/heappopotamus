/*
 * What a runtime's file (runtimes/NAME.c) is built on: the Runtime it defines is in heap.h; these are
 * helpers for reading a program's memory as it runs. runtimes/list.c lists the runtimes; nothing in
 * src/ knows one by name.
 */
#pragma once
#include "heap.h"

extern Runtime const *const g_runtimes[]; /* runtimes/list.c */
extern u32 const g_runtime_count;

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
