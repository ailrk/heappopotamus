/*
 * How tight things lie in memory: on how many of the processor's cache lines the chunks of a group are, how many would do if
 * they lay side by side, and whether a pointer leads to another page. The group may be anything: a type's objects, a call
 * site's chunks, a structure's.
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
SpreadUnits Spread_Units(void); /* where the system doesn't say it: 64 and 4096. Asked once */

typedef struct Spread {
    u64 count, bytes;
    /* on how many they lie, and how many would do for so many bytes in one stretch */
    u64 lines, lines_least;
} Spread;

/* A group's chunks, one after another by address, from zeroes: one of these for each group. What it is so far is always in
 * `is`, but for the lines that would do: Spread_Told. A walk may go back and up again, as from one block to a lower one: a
 * line that two such stretches share counts twice. One in no order at all comes to too many. A line that two groups share
 * counts for both, so the groups' lines may add up to more than there are */
typedef struct {
    Spread is;
    u64 next_line; /* those before are counted */
} SpreadCount;
void Spread_Add(SpreadCount *c, SpreadUnits units, u64 addr, u64 size);
Spread Spread_Told(SpreadCount const *c, SpreadUnits units);

/* does it lead to another page, from where a pointer is to where the block it leads to begins? (One into the middle of a block
 * bigger than a page may lead to another than that: where in the block it points isn't kept) */
b32 Spread_Far(SpreadUnits units, u64 from, u64 to);

/* how loose a group lies: so many times as many lines as would do, in hundredths (100: as tight as can be). 0: nothing in it */
u32 Spread_Loose(Spread const *s);
/* That for a layer: in tens, so that one chunk more is no other value */
u32 Spread_Layer(Spread const *s);
