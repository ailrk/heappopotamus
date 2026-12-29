/*
 * Chunks with the very same content: as big, and the same byte for byte. Of each content the first by address is no copy, the
 * others are; so what is told of several groups adds up. One of zeros alone is told apart: it isn't filled yet, or never was.
 *
 * Nothing is read here. Whoever goes through the heap's bytes (heap_held.c) hands them over as they pass, and gets an answer
 * by address, to be kept beside later looks.
 */
#pragma once
#include "heap.h"

enum {
    COPY_NO,   /* nothing else has this content, or this is the first that has it */
    COPY_YES,  /* the same as `like` */
    COPY_ZERO, /* zeros and nothing else */
    COPY_NOT,  /* not counted: its bytes could not be read, or it was gone by the end */
};

/* of all chunks as last counted, those that aren't COPY_NO, by address. Never changed once it is made */
typedef struct {
    Arena *arena; /* all of it is in here; released with the last Copies_Release */
    u32 refs;
    u32 count;
    u64 latest_born; /* of the chunks counted: one born later has an address that was another's then */
    u64 *addr;
    u64 *like; /* the address of the first with this content (of what is no copy: 0) */
    u8 *is;    /* COPY_* */
} Copies;

/* the counting: of `count` chunks by address, each handed over by its number */
typedef struct {
    Arena *arena;
    Chunk const *chunks;
    u32 count;
    u64 *sum; /* of each one's bytes so far */
    u32 *had; /* so many of them, in pieces of 8 */
    u8 *seen; /* SUM_* (heap_copies.c) */
} CopyCount;

/* arena: for as long as it is counted */
CopyCount Copies_Begin(Arena *arena, Chunk const *chunks, u32 count);
/* the next `size` bytes of a chunk, from its beginning on. All but its last piece are a multiple of 8 long */
void Copies_Add(CopyCount *c, u32 chunk, u8 const *bytes, u64 size);
/* it can't be counted, and is told so (COPY_NOT) */
void Copies_Not(CopyCount *c, u32 chunk);
/* One whose bytes were not handed over, or not all, is COPY_NO: whoever leaves one out knows that nothing is like it. The
 * caller's, to release */
Copies *Copies_End(CopyCount *c);

Copies *Copies_Keep(Copies *copies); /* (0: none, as in the next) */
void Copies_Release(Copies *copies);

/* Of `count` chunks by address, seen later: what each is, in COPY_*, and what it is like, if asked for, by chunk as well */
u8 *Copies_Of(Arena *arena, Copies const *copies, Chunk const *chunks, u32 count, u64 **like);
