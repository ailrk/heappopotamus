/*
 * By type, the lines of the object that is chosen: what its fields lead to, and who holds it (heap_chosen.c).
 */
#pragma once

#include "heap_look.h"

/* which look: its serial number + 1; 0: none yet */
typedef u64 LookNo;

/* an object at a line's other end, and which of a type's thousands it is in (from 1; 0: not known, or they are too few for that) */
typedef struct {
    Addr addr;
    u64 mark, when, place;
    String8 key; /* its type's */
    u32 group, times;
    LookNo placed; /* that its thousand was asked for at last */
} LineEnd;

typedef struct {
    LineEnd *ends;
    u32 count;
} LineEnds;

typedef struct {
    Arena *in[2]; /* what it leads to; and who holds it */
    u64 hash;     /* of its box's id; 0: none is chosen */
    LineEnd it;
    LineEnds out, held;
    LookNo look, held_look;   /* that they were read at */
    Ms read_ms, read_cost_ms; /* when what it leads to was asked last, and what that took */
    Ms asked_ms, cost_ms;     /* and who holds it */
    b32 fresh;                /* more is known than is drawn */
    u64 drawn_of;             /* the hash of the box's id that the map was drawn for last; 0: no object's */
} Chosen;

/* what it leads to, as it is now. of: where it was at last; its `when` as in HeapObject. False: it can't be read now, and what was
 * known of it stays */
b32 Chosen_Read(Chosen *c, TypeSource const *from, u64 hash, LineEnd const *of, u64 look);
void Chosen_None(Chosen *c);
/* Is it time to ask who holds it? All of the heap is gone through for that: never while a look is waited for, and seldom if it takes long */
b32 Chosen_Waits(Chosen const *c, u64 look);
void Chosen_AskHeld(Chosen *c, TypeSource const *from, u64 look);
/* The end whose thousand was asked for the longest ago, those never asked for first. 0: all were, at this look. An object stays where it is
 * and comes into another thousand all the same, as others before it go */
LineEnd *Chosen_ToPlace(Chosen *c, u64 look);
void Chosen_Release(Chosen *c);
