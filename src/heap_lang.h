#ifndef HEAP_LANG_H
#define HEAP_LANG_H

/*
 * What a language's own library knows of itself, asked by the files that read debug info. They know no language by name: a
 * unit says which it is written in, and that one's Language answers. Each function may be left out, and then the answer is
 * the plain one: a struct is its members, a pointer leads to what is declared, and nobody says how many there are.
 *
 * "Not mine" is another answer than "mine, and it can't be said": each says below how it tells them apart.
 */

#include "heap_dwarf.h"

/* (heap_dwarf_heap.h) */
typedef struct Census Census;
typedef struct Kind Kind;
typedef struct KindPtr KindPtr;

/* what a library asked for memory for */
typedef enum {
    Room_One,
    Room_List,
    Room_Table,   /* a hash table's: some of its places are empty, and marks stand behind them */
    Room_Several, /* it is the library's, and for which of several types nobody knows */
} Room;

typedef struct Language {
    char const *name;
    u16 units[8]; /* the numbers a unit in it has in the debug info (DW_AT_language), the rest 0 */

    /* ---- what holds for all of its types ---- */

    b32 letters; /* a number of 4 bytes that is a letter is written as one, 'x' */
    b32 tuples;  /* a struct may be called `(i32, u8)`, and its members `__0`, `__1`: they are 0 and 1 */
    b32 crates;  /* the outermost of the modules a type is in goes without saying */
    b32 bases;   /* what a pointer leads to may be of a class that inherits from the one it is declared with */
    /* a pointer to one says nothing of more behind it: a list's owner does, and leaves its bytes when it is moved elsewhere */
    b32 owners;
    b32 tables; /* a struct may say whose table of functions it is (containing_type) */

    /* ---- a type, and a value of it ---- */

    /* a type's name without what goes without saying */
    String8 (*short_name)(Arena *arena, String8 name);
    /* a value in one line; false: it is none of the library's, or can't be said */
    b32 (*in_short)(ShortIn const *in, i64 core, u8 const *b, u64 size, u32 deep, Short *out);
    /* is it one of the library's that reads as one value? Left out: in_short says so itself */
    b32 (*is_whole)(DwFile *df, i64 core);
    /* what a type only wraps, and where in it that is; -1: it is another */
    i64 (*around)(DwFile *df, i64 core, u64 *off);
    /* a path without the names that the library has for its own members; `value` if nothing else is left */
    String8 (*path)(String8 path);
    /* is what was in it gone, so that its bytes say nothing? *off: from there on */
    b32 (*is_dropped)(DwFile *df, i64 core, u8 const *b, u64 size, u64 *off);
    /* has a struct no names for its fields? *count: how many it has */
    b32 (*is_tuple)(DwFile *df, i64 t, u32 *count);
    /* what lies in a struct that is only room for it, letters as many as it is big; -1: it is another struct */
    i64 (*room_for)(DwFile *df, i64 i);
    /* the type of a member (an entry of `of`) that is declared as letters, and room for something; -1: it is as declared */
    i64 (*member_type)(DwFile *df, i64 of, Die const *m);
    /* one of several types is in a struct, and a number in it says which; false: it is another struct */
    b32 (*one_of)(DwFile *df, i64 i, OneOf *out);
    /* how many types a union may hold of which something outside of it says which: the first `most` of them; 0: it is another */
    u32 (*variants_of)(DwFile *df, i64 i, i64 *types, u32 most);

    /* ---- the program's memory (heap_dwarf_census.c, heap_dwarf_makers.c) ---- */

    /* is a struct of that name a container's node, always a chunk of its own? */
    b32 (*is_node)(String8 name);
    /* how a node reads by what is in it, `long in a list`; empty: it is none */
    String8 (*node_name)(Arena *arena, DwFile *df, i64 i);
    /* is it what the library's nodes begin with, and no more? A pointer to one says nothing: any small struct is as big */
    b32 (*is_node_base)(Kind const *is);
    /* is a node's member one of the container's, and not of what is in it? */
    b32 (*is_own)(String8 name);
    /* the program's own type or a library's, and the module it is written in, into the kind */
    void (*whose)(Census *c, DwState *s, u32 file, i64 die, Kind *kind);
    /* by what that is said, in a sentence; empty: no type of the program's was asked about */
    String8 (*told)(Census *c, Arena *arena);
    /* The pointers out[before..count) are those of a struct (a type of a file's): what they lead to and where it says how many, if
     * it is one of the library's, whose own types say less. How many there are then */
    u32 (*pointers)(Census *c, DwState *s, u32 file, u32 type, u64 off, KindPtr *out, u32 before, u32 count);
    /* a queue's owner was read, KindPtr.queue bytes from its pointer on: how many are in each of its blocks (List_Met) */
    void (*queue_met)(Census *c, Proc *p, u8 const *bytes, KindPtr const *ptr);
    /* the kind that the library asked for a chunk for; NO_KIND: it didn't, or nobody knows (*room then tells which) */
    u32 (*made_at)(Census *c, DwState *s, DwHeap const *heap, u32 chunk, Room *room);
    /* the chunks that say themselves what they are (Evidence.itself, itself_many) */
    void (*say_themselves)(Census *c, DwState *s, DwHeap const *heap);
} Language;

/* the languages there are, 1..Lang_Count(); a unit's by the number it has in the debug info. 0: C.
 * One that none of them claims is read as C++, whose names are told in short and whose library it hasn't */
u32 Lang_Count(void);
Language const *Lang_At(u32 lang);
u32 Lang_OfUnit(u64 said);
/* what an entry is written in; never 0: that of C has nothing to say */
Language const *Lang_Of(Die const *d);

/* the questions, with the plain answer where a language has none */
String8 Lang_ShortName(Language const *lang, Arena *arena, String8 name);
b32 Lang_Short(ShortIn const *in, i64 core, u8 const *b, u64 size, u32 deep, Short *out);
b32 Lang_IsWhole(DwFile *df, i64 core);
String8 Lang_Path(Language const *lang, String8 path);
i64 Lang_RoomFor(DwFile *df, i64 i);
i64 Lang_MemberType(DwFile *df, i64 of, Die const *m);
b32 Lang_OneOf(DwFile *df, i64 i, OneOf *out);
u32 Lang_VariantsOf(DwFile *df, i64 i, i64 *types, u32 most);

#endif
