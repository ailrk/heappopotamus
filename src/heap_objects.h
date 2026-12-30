/*
 * By type, near a type's box: a box for each of its objects (heap_objects.c).
 */
#pragma once

#include "heap_look.h"
#include "heap_same.h"

#define OPEN_TYPES  3    /* so many types show their objects at once: the biggest on the screen */
#define SPLITS_BACK 4500 /* one that did shows them one by one again only below this: not now so, now so at 5,000 */
#define OPEN_GROUP  1000 /* a type with more than SAME_MOST objects opens into groups of so many */

typedef struct {
    u64 serial; /* its own for as long as it is known: its id's */
    u64 addr, mark, when;
    String8 says;
    u32 slot, size;
    b32 perhaps; /* once nobody could say whether it is still the one it was (Same_Perhaps) */
} ObjectBox;

/* a type, or a thousand of its objects, that shows them */
typedef struct {
    u64 key_hash;
    String8 key;
    u32 group; /* 0: all; else the how manyeth thousand, from 1 */
    u64 used;  /* the build that showed it last */
    Arena *in[2], *keep;
    u32 cur;
    b32 answered;
    ObjectBox *boxes;
    u32 count, slots, unsure;
    SameLook look;
    SameLearnt learnt;
    u64 *
        quiet; /* boxes (their serials) of this look and the one before that are neither new nor gone: nobody can say. Sorted */
    u32 quiet_count;
    u64 serial; /* the look it was read at, + 1 */
    u64 asked_ms, cost_ms;
} OpenType;

typedef struct {
    OpenType types[OPEN_TYPES];
    u64 next; /* the next box's serial: one count for all types, so that no id is ever given to another object */
} OpenTypes;

/* the objects of a type, read anew if it is time (from: 0, the program is gone, they are as they were); 0: they never could be read. count: so many it has, by the count of the types */
OpenType *Objects_Of(OpenTypes *open, TypeSource const *from, String8 key, u32 group, u64 count, u64 look, u64 build);
b32 Objects_Quiet(OpenType const *of, u64 serial);
/* of a box's id: its type's key, its serial, and which thousand (0: the type shows all); empty: it is no box's */
String8 Objects_KeyOf(String8 id, u64 *serial, u32 *group);
String8 Objects_Id(Arena *arena, OpenType const *of, u64 serial);
/* an object's box by its id: 0, it isn't there (any more) */
/* are the objects shown of which a box's id says it is one? */
b32 Objects_Open(OpenTypes const *open, String8 id);
/* The box of the object that was at an address, read at some other moment: a collection may have come between. Then it is the one that has
 * its mark, if exactly one of the type's has it. 0: it has none, or can't be told from others */
ObjectBox const *Objects_At(OpenType const *of, u64 addr, u64 mark, u64 when);
ObjectBox const *Objects_Find(OpenTypes const *open, String8 id, OpenType const **in);
/* is what was read just now at a box's place still its object? Another may have come there since the last look. Same_Known,
 * Same_Perhaps, else not that one for sure */
SameHow Objects_Still(OpenType const *of, ObjectBox const *box, HeapObject const *now, u64 block);
void Objects_Release(OpenTypes *open);
