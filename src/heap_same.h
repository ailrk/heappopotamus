/*
 * Which object of a type is which, from one look to the next: a collector moves them, and gives their places to others. Nothing here
 * reads a program or draws: it goes by what the objects say (HeapObject), and says so where that isn't enough.
 */
#pragma once

#include "heap.h"

#define SAME_FIELDS 32   /* of so many fields it is learnt whether they change */
#define SAME_MOST   5000 /* so many of a type have a box each, and are told apart */

/* what the objects of a type said at one look */
typedef struct {
    u32 count, columns; /* a column for each field, and the last for all they say together */
    u64 *addr;
    u64 when; /* HeapObject.when: of one look all have the same */
    /* The block each lies in, by its birth, and the place in it: the same, and it is the same object, or an array's same element, whatever
     * it says; another, and it is another. SAME_BEFORE: made before anybody looked, which says it only of one with a birth. 0: not known */
    u64 *block;
    u64 *said; /* count * columns: 0, not known or not computed yet; 1, nothing (null, an empty text); else a hash */
} SameLook;

typedef enum {
    Same_Unsure, /* new, or one of those of before that isn't known again: nobody can say */
    Same_Known,  /* it is that one of before */
    Same_Alike,  /* one of several that say just the same: which can't be known, and doesn't show */
    Same_New,
    Same_Perhaps, /* it stands where that one stood, and only what changes in nearly all of them is another: maybe it is that one */
} SameHow;

typedef enum {
    Column_Unknown,
    Column_Stays,
    Column_Changes, /* in nearly all of them, as a position does: that it is another says nothing */
} SameColumn;

typedef struct {
    i32 *was;   /* of each one now: which of before; -1: none that is known */
    u8 *how;    /* SameHow */
    u8 *left;   /* of each one before that none now is: 1, it is gone; 2, not sure */
    u32 unsure; /* so many now */
} SameSaid;

/* What was seen of a type's fields over the looks: of objects known by something else, so many had the same value in it as before, and
 * so many another. All zero at the beginning; one for a type */
typedef struct {
    u32 columns;
    u32 kept[SAME_FIELDS], changed[SAME_FIELDS];
    u8 is
        [SAME_FIELDS]; /* SameColumn: by the last two looks between which it changed anywhere. Only where nothing moves */
} SameLearnt;

#define SAME_BEFORE 1

/* blocks: SameLook.block; 0: of none is it known */
SameLook Same_Look(Arena *arena, HeapObject const *objects, u64 const *blocks, u32 count);

/* Where nothing moves: is what one says now (a look of one) still said by the one that was `at` there? By the same rules: Same_Known,
 * Same_Perhaps, else it isn't, or nobody can say */
SameHow Same_Still(Arena *arena, SameLook const *look, SameLearnt const *learnt, u32 at, SameLook const *one);

SameSaid Same_Tell(Arena *arena, SameLook const *before, SameLook const *now, SameLearnt *learnt);
