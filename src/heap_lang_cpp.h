#ifndef HEAP_LANG_CPP_H
#define HEAP_LANG_CPP_H

/* What the three files share that know C++'s library: heap_dwarf_cpp.c (its memory), heap_dwarf_cpp_short.c (its values),
 * heap_dwarf_libcxx.c (clang's) */

#include "heap_dwarf_heap.h"

extern Language const Language_Cpp;
/* is an entry of a unit in C++? */
static inline b32 Cpp_Is(Die const *d) {
    return Lang_Of(d) == &Language_Cpp;
}
/* a map's entry, `long -> Person`; empty: it is no pair of a key and a value */
String8 Cpp_Entry(Arena *arena, DwFile *df, i64 pair);
/* GCC's: a queue's owner, from its pointer to the list of its blocks on */
#define QUEUE_BYTES 80

/* (Language: each says there what it answers) */
String8 Cpp_ShortName(Arena *arena, String8 name);
b32 Cpp_Short(ShortIn const *in, i64 core, u8 const *b, u64 size, u32 deep, Short *out);
b32 Cpp_IsWhole(DwFile *df, i64 core);
String8 Cpp_Path(String8 path);
i64 Cpp_RoomFor(DwFile *df, i64 i);
b32 Cpp_OneOf(DwFile *df, i64 i, OneOf *out);
u32 Cpp_VariantsOf(DwFile *df, i64 i, i64 *types, u32 most);
b32 Cpp_IsNode(String8 name);
b32 Cpp_IsNodeBase(Kind const *is);

/* how a struct of the library's reads: where in it are the pointer to what it has, and how many that is */
typedef enum {
    Line_Text,
    Line_Row, /* one behind the other */
    Line_Queue,
    Line_List,
    Line_Tree,
    Line_Hash,
    Line_Pointer, /* one that owns what it leads to */
} LineKind;
typedef struct {
    LineKind kind;
    b32 keys;         /* a set or a map: in braces */
    u64 at, count_at; /* of a row: where the pointer behind its last is */
    i64 of;           /* of what (a map: of pairs); a pointer's: to what, -1 if that isn't said */
    u64 each;
    /* clang's library: a node of it, -1 if it has none; what that has before the thing in it, and where the next one is */
    b32 clang;
    i64 node;
    u64 before, next;
} Line;

/* ---- clang's library of C++ (heap_dwarf_libcxx.c) ---- */

/* the same for what is only a part of a struct: clang's library has it so */
i64 Libcxx_RoomFor(DwFile *df, i64 i);
/* a member's type that is declared as letters, and room for something; -1: it is as it is declared */
i64 Libcxx_MemberType(DwFile *df, i64 of, Die const *m);
/* the same questions as above, for the types of this library */
b32 Libcxx_IsNode(String8 name);
b32 Libcxx_IsNodeBase(String8 name);
u32 Libcxx_Pointers(Census *c, DwState *s, u32 file, i64 die, u64 off, KindPtr *out, u32 before, u32 count);
/* a queue's owner, LIBCXX_QUEUE_BYTES from its beginning */
#define LIBCXX_QUEUE_BYTES 48
void Libcxx_QueueMet(Census *c, Proc *p, u8 const *queue, u32 list, u32 kind, b32 maybe);
/* what is in a node, and where; -1: it is none */
i64 Libcxx_InNode(DwFile *df, i64 node, u64 *off);
/* what is in an optional (its struct with the flag), and where; -1: it is none */
i64 Libcxx_OptionalOf(DwFile *df, i64 i, u64 *off);
/* one of its containers, texts and pointers; false: it is none */
b32 Libcxx_Line(DwFile *df, i64 i, Line *out);
/* a text's letters: where, and how many. True: *at is an address; false: they are in the text itself, from there on */
b32 Libcxx_Text(Line const *line, u8 const *b, u64 *at, u64 *count);
/* a queue's first ones; empty: they can't be had */
String8 Libcxx_QueueSaid(ShortIn const *in, Line const *line, u8 const *b, u32 deep);

#endif
