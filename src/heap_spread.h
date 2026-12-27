/*
 * How tight things lie in memory: on how many of the processor's cache lines and of the system's pages the chunks of a
 * group are, how many would do if they lay side by side, and how far pointers lead. The group may be anything: a type's
 * objects, a call site's chunks, a structure's.
 *
 * It says where things lie, and not whether that hurts: that depends on what the program reads one after another. What
 * is between two chunks counts as room, malloc's own header too. In a heap whose collector moves things it holds until
 * the next collection.
 *
 * Plain values in, plain values out: no program is asked, no language known. All are counted, none is a sample: once
 * through the chunks, some 20 ms for a million.
 */
#pragma once
#include "heap.h"

/* the machine's: how many bytes the processor loads at once, and what the system maps at once */
typedef struct {
    u32 line, page;
} SpreadUnits;
SpreadUnits Spread_Units(void); /* where the system doesn't say it: 64 and 4096 */

typedef struct {
    u64 count, bytes;
    /* on how many they lie, and how many would do for so many bytes in one stretch */
    u64 lines, lines_least;
    u64 pages, pages_least;
    /* those that lie on more lines than their size needs: one of 32 bytes that begins in the middle of a line's end */
    u64 split;
} Spread;

/* Of each group of chunks (group[i]: which one chunk i is in; SPREAD_NONE: in none), into out[group]. The chunks by address.
 * A line that two groups share counts for both, so the groups' lines may add up to more than there are */
#define SPREAD_NONE 0xffffffffu
void Spread_Groups(SpreadUnits units, Chunk const *chunks, u32 count, u32 const *group, u32 groups, Spread *out);
/* The same, one after another, for who goes through a heap by itself (a runtime counting its types: one of these for each): by
 * address, from zeroes. What it is so far is always in `is`, but for the two that would do: Spread_Told */
typedef struct {
    Spread is;
    u64 next_line, next_page; /* those before are counted */
} SpreadCount;
void Spread_Add(SpreadCount *c, SpreadUnits units, u64 addr, u64 size);
Spread Spread_Told(SpreadCount const *c, SpreadUnits units);

/* how far a pointer leads, from where it is to where it points */
typedef enum {
    Step_Line, /* the same cache line: it is there already */
    Step_Page, /* another line of the same page */
    Step_Far,  /* another page */
    Step_COUNT
} SpreadStep;
SpreadStep Spread_StepOf(SpreadUnits units, u64 from, u64 to);

/* Of a walk through a structure, which steps leave the line and the page: chunk i was reached from chunk from[i] (~0: the walk
 * began at it), by the pointer at via[i] in that one; via 0: by one at its start. As a shape has it (Look.from, Look.via).
 * step, if not 0: each chunk's, Step_COUNT for one the walk began at */
typedef struct {
    u64 steps, by[Step_COUNT];
} SpreadWalk;
SpreadWalk Spread_WalkOf(SpreadUnits units, Chunk const *chunks, u32 count, u32 const *from, u32 const *via, u8 *step);

/* how loose a group lies: so many times as many lines as would do, in hundredths (100: as tight as can be). 0: nothing in it */
u32 Spread_Loose(Spread const *s);
