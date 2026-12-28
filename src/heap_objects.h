/*
 * By type, near a type's box: a box for each of its objects (heap_objects.c).
 */
#pragma once

#include "heap_look.h"
#include "heap_same.h"

#define OPEN_TYPES 3    /* so many types show their objects at once: the biggest on the screen */
#define OPEN_GROUP 1000 /* a type with more than SAME_MOST objects opens into groups of so many */

typedef struct {
    u64 serial; /* its own for as long as it is known: its id's */
    u64 addr, mark, when;
    String8 says;
    u32 slot, size;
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
    u64 serial, next; /* the look it was read at, + 1; the next box's serial */
    u64 asked_ms, cost_ms;
} OpenType;

typedef struct {
    OpenType types[OPEN_TYPES];
} OpenTypes;

/* the objects of a type, read anew if it is time (from: 0, the program is gone, they are as they were); 0: they never could be read. count: so many it has, by the count of the types */
OpenType *Objects_Of(OpenTypes *open, TypeSource const *from, String8 key, u32 group, u64 count, u64 look, u64 build);
b32 Objects_Quiet(OpenType const *of, u64 serial);
String8 Objects_Id(Arena *arena, OpenType const *of, u64 serial);
/* an object's box by its id: 0, it isn't there (any more) */
ObjectBox const *Objects_Find(OpenTypes const *open, String8 id, OpenType const **in);
void Objects_Release(OpenTypes *open);
