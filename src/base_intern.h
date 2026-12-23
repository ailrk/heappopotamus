#ifndef BASE_INTERN_H
#define BASE_INTERN_H

#include "base_types.h"
#include "base_arena.h"
#include "base_string.h"

/* Strings kept once. Code says the same few names over and over (a
 * function is mentioned thousands of times, a path is the id of every node
 * in its file), so whoever keeps many strings keeps a number for each, or
 * the one copy of it. A number stays the same, and a string stays where it
 * is, for as long as the table lives. 0 is the empty string.
 *
 *     Intern t = {0};
 *     u32 a = Intern_Id(&t, Str8Lit("main"));     // the same number for "main" next time
 *     String8 s = Intern_Str(&t, a);
 *     String8 k = Intern_Keep(&t, name);          // the one copy of name
 *     Intern_Release(&t);
 */

typedef struct {
    Arena *text;       /* the strings, one after another */
    Arena *list;       /* a String8 per number, the number its index */
    Arena *slot_arena; /* the hash table below, made again when it grows */
    u32 *slots;        /* open addressing: numbers by hash; 0 = free */
    u32 count, slot_count;
} Intern;

u32 Intern_Id(Intern *t, String8 s);
String8 Intern_Str(Intern *t, u32 id);
String8 Intern_Keep(Intern *t, String8 s);
usize Intern_Bytes(Intern *t); /* what it holds, for reports */
void Intern_Release(Intern *t);

#endif /* BASE_INTERN_H */
