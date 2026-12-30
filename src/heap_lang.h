#ifndef HEAP_LANG_H
#define HEAP_LANG_H

/*
 * What a language's own library knows of itself, asked by the files that read debug info. They know no language by name: a
 * unit says which it is written in, and that one's Language answers. Each function may be left out, and then the answer is
 * the plain one: a struct is its members, a pointer leads to what is declared, and nobody says how many there are.
 *
 * "Not mine" is another answer than "mine, and it can't be said": each says below how it tells them apart.
 */

#include "heap_rt.h"

typedef struct Language Language;
typedef struct KindPtr KindPtr;
typedef struct Kind Kind;
/* these are closed: a language asks */
typedef struct DwFile DwFile;   /* a file's debug info */
typedef struct DwState DwState; /* those of a program */
typedef struct Census Census;   /* going through its memory */

/* ---- the entries of a file ----
 *
 * An entry is a number that says nothing by itself; -1: none, and of that there is nothing: no name, no type, tag 0 */

/* the tags of entries (DW_TAG_*) */
enum {
    T_array = 0x01,
    T_class = 0x02,
    T_enum = 0x04,
    T_param = 0x05,
    T_lexical = 0x0b,
    T_member = 0x0d,
    T_pointer = 0x0f,
    T_reference = 0x10,
    T_compile_unit = 0x11,
    T_imported_unit = 0x3d,
    T_partial_unit = 0x3c, /* what several units have in common (dwz) */
    T_struct = 0x13,
    T_function = 0x15, /* the type of one (subroutine_type) */
    T_typedef = 0x16,
    T_union = 0x17,
    T_inheritance = 0x1c,
    T_inlined = 0x1d,
    T_variant = 0x19,      /* one of what a Rust enum may be: `value` its number, if it says one (`decl`) */
    T_variant_part = 0x33, /* those, and which member says which it is (`origin`) */
    T_subrange = 0x21,
    T_base = 0x24,
    T_const = 0x26,
    T_enumerator = 0x28,
    T_subprogram = 0x2e,
    T_type_param = 0x2f, /* what a template is made for (template_type_parameter) */
    T_variable = 0x34,
    T_volatile = 0x35,
    T_restrict = 0x37,
    T_namespace = 0x39,
    T_rvalue_ref = 0x42,
    T_atomic = 0x47,
};

u32 Die_Tag(DwFile const *df, i64 i);
String8 Die_Name(DwFile const *df, i64 i);
/* its type, as it is declared: Dw_Strip sees through that */
i64 Die_Type(DwFile *df, i64 i);
/* a member's place in its struct; below 0: it has none */
i64 Die_Value(DwFile const *df, i64 i);
b32 Die_IsDeclared(DwFile const *df, i64 i); /* only that: a struct whose members aren't said */
u32 Die_Depth(DwFile const *df, i64 i);
u64 Die_Size(DwFile const *df, i64 i); /* as it is said there, ~0 if it isn't; Dw_Size works it out */
/* is it of a unit in that language? And in C, which has no Language? */
b32 Die_Is(DwFile const *df, i64 i, Language const *lang);
b32 Die_IsC(DwFile const *df, i64 i);
/* the first of those written in an entry, and the next beside one; -1: there is none */
i64 Die_Child(DwFile const *df, i64 i);
i64 Die_Next(DwFile const *df, i64 i);
/* all entries of a file are 0..Die_Count(). The first from `from` on with one of two tags: what is looked for in all of them */
i64 Die_Count(DwFile const *df);
i64 Die_From(DwFile const *df, i64 from, u32 tag, u32 or);
/* where a function is declared: the file's number in its unit, and the line; 0: not said */
u32 Die_DeclaredAt(DwFile const *df, i64 i, u32 *line);
/* what an entry is written in: a struct for its functions, the module of a struct; -1: none */
i64 Dw_Parent(DwFile const *df, i64 i);
/* what is said of an entry once, for all places it is at: all that it declares is there; itself, if it is that */
i64 Dw_Origin(DwFile *df, i64 i);
/* a type with its typedefs and qualifiers seen through, and one only declared as where it is defined (as it is, if
 * several have its name) */
i64 Dw_Strip(DwFile *df, i64 i);
/* a member of a struct by name: its entry; -1: none */
i64 Dw_Member(DwFile *df, i64 t, char const *name);
/* the type an entry has for one of its parameters: `T` of RawVec<Shape>; -1: none */
i64 Dw_TypeFor(DwFile *df, i64 i, String8 param);
/* a type's size in bytes; 0 if not known */
u64 Dw_Size(DwFile *df, i64 i);
/* the function that begins at an address of the file's, as it is declared; -1: none does, or not that alone */
i64 Dw_FunctionBegins(DwFile *df, u64 vaddr);
/* the type that a table of functions is of, where the debug info says it (containing_type); -1: it doesn't */
i64 Dw_OfTable(DwFile *df, u64 vaddr, Language const *lang);
/* Is a unit optimized? If not, each parameter has a place on the stack that it keeps, and no functions were merged */
b32 Dw_IsOptimized(DwFile const *df, i64 unit);
String8 Dw_Path(DwFile const *df);
/* as the source calls it: `struct node`, `char *`, `int[2][3]` */
String8 Dw_Name(Arena *arena, DwFile *df, i64 i);
/* a type's name with all that it is written in, `a::Item`, `main::T`; perhaps without the outermost, which may be the
 * program itself */
String8 Dw_FullName(Arena *arena, DwFile const *df, i64 i, b32 without_outermost);
/* a file's debug info, read the first time it is asked for; 0: it has none */
DwFile *Dw_File(Proc *p, DwState *s, String8 path);
/* the file an entry is declared in, as the compiler had it; empty if not said */
String8 Dw_DeclaredIn(Proc *p, DwFile *df, i64 i, Arena *arena);
u32 Dw_FileCount(DwState const *s);
DwFile *Dw_FileAt(DwState *s, u32 file);
u32 Dw_FileNumber(DwState const *s, DwFile const *df);
enum {
    Variant_NoEnum = -1,
    Variant_NotSaid = -2, /* it is one, and which variant can't be told */
};
/* the variant an enum is: its member's entry. *off, *len: where that is said, of a length 0 if it has but one */
i64 Dw_VariantOf(DwFile *df, i64 core, u8 const *b, u64 size, u64 *off, u32 *len);
/* One of several types is in a struct, and a number in it says which, as a library declares what may be this or that, or
 * nothing (Lang_OneOf) */
typedef struct {
    i64 type[64];
    u32 count;
    u64 off;       /* where in the struct each of them would be */
    u64 at, first; /* where the number is, and which means the first; any that means none: nothing is there */
    u32 at_size;
} OneOf;
String8 Dw_TextShown(Arena *arena, u8 const *b, u64 n);

/* ---- a value in one line (heap_dwarf_short.c) ---- */

enum {
    SHORT_ITEMS = 3,    /* of a list or a struct */
    SHORT_DEEP = 3,     /* values in values: a struct further in is its name */
    SHORT_TEXT = 80,    /* letters of a text, */
    SHORT_TEXT_IN = 24, /* and of one in another value */
    SHORT_NAME = 60,
    SHORT_READ = 4096, /* bytes, at once */
};
/* what is at hand to say it */
typedef struct {
    Proc *p;
    DwFile *df;
    Arena *arena;
    Chunk const *chunks; /* to follow a pointer into: 0, none is followed */
    u32 chunk_count;
    u32 steps;            /* pointers followed so far: only one is */
    Mappings const *maps; /* to know a vtable by its address; 0: none is known */
} ShortIn;
typedef struct {
    String8 says;
    u64 full; /* it is only the beginning of so many: items, or a text's bytes; 0: it is all, or not known */
    b32 one;  /* and that is one object, of which its own type may say more than the pointer's */
    i64 ptr;  /* where in the value the pointer is that leads to what it says; -1: none */
} Short;
/* the value of type t in the bytes b; false: there is none to say */
b32 Dw_Short(ShortIn const *in, i64 t, u8 const *b, u64 len, u32 deep, Short *out);
/* one in another: its value, else its type */
String8 Short_Item(ShortIn const *in, i64 t, u8 const *b, u64 len, u32 deep);
/* a text of letters of 2 or 4 bytes each (char16_t, char32_t) as UTF-8, up to its end or `most` letters; *all: how many it has */
String8 Short_Wide(Arena *arena, u8 const *bytes, u64 len, u32 each, u64 most, u64 *all);
/* a list's first items, `[1, 2, 3, ...]`; empty: they can't be read */
String8 Short_List(ShortIn const *in, i64 item, u64 at, u64 count, u32 deep);
/* what a pointer leads to; its type if that can't be read, or is a second step */
String8 Short_Leads(ShortIn const *in, i64 pointee, u64 to, u32 deep);
/* a struct's first members, without braces; how many it has */
String8 Short_Members(ShortIn const *in, i64 core, u8 const *b, u64 len, u32 deep, u32 *count);
/* `len` bytes, at most SHORT_READ, of `room` that have to be in one live chunk; 0: they aren't */
u8 *Short_Read(ShortIn const *in, u64 at, u64 room, u64 len);
/* at most so many bytes, then "..." */
String8 Short_Cut(Arena *arena, String8 said, usize most);

/* ---- the kinds of a program's memory ---- */

#define NO_KIND (~0u)
/* malloc's own sizes, all one knows of a chunk that was there before: up to so much more than asked for */
#define ROUNDED_BY 16

/* a pointer in an object: where, and to what */
struct KindPtr {
    u32 off, to; /* `to` a kind; NO_KIND: a pointer to anything */
    b32 maybe;   /* in a union: it may be another of its members that is there */
    b32 left; /* and what was moved out of there leaves its bytes: how many are in a list, an old owner may say there */
    struct PtrIf const *when; /* it is one only then; 0: always */
    u32 len_at,
        head_at; /* to a list: where, in the same object, is how many are in it, and which is the first; + 1, 0: not said */
    u32 cap_at;    /* and for how many it has room, + 1: a queue may go round its end; 0: not said */
    b32 by_end;    /* and it isn't how many that is said at len_at, but where the last one ends */
    b32 by_places; /* and at head_at where the first is that is left, not which */
    u32 queue;  /* a queue's: so many bytes of its owner, from here on, say where its items are (Language.queue_met) */
    u32 blocks; /* a queue's: it leads to a list of blocks, each with some of that kind, + 1; 0: it is none */
    b32 ring;   /* it stands where a list's last node leads back to, and that is no node */
    b32 table;  /* that list is a hash table, the pointer to its middle; head_at: its places less one */
    u32 same; /* in a union: the next of the pointers at this place, and after the last the first; its own: there is no other */
};

/* something else in the object that has to be so for a pointer in it to be one */
typedef struct PtrIf {
    struct PtrIf const *too;
    u32 off, size;
    DwWhen is; /* a variant: the number there says it is that one (its `off` is of the struct alone) */
    u32 below; /* or it is one of a row, the number there says how many are filled, and this has to be less: + 1; 0: a variant */
    u32 bits; /* or one of these bits has to be set there; 0: it is one of the others */
} PtrIf;

/* A type as people know it: the same struct in each unit that declares it is one; two that share only their name are two */
struct Kind {
    String8 key, name;
    /* where the language says it by a type's path, not by a file: that, and whose it is (TypeWhose); empty: by the file */
    String8 module;
    u8 whose;
    b32 whose_unsaid; /* nothing says it (HeapType) */
    String8 plain;    /* its name as a pointer to it has it: `Item`, where `name` is `a::Item` as there is another */
    u32 file, type;   /* one of those: DwState.files, and its place in that file's tree */
    u64 size;         /* of one of them (of a row's elements) */
    u8 kind;          /* TypeKind */
    b32 row;          /* an object is as many as there are in a chunk: letters, numbers, pointers */
    b32 open_end;     /* its last member is an array without a length: a chunk has one, however big */
    b32 begins;       /* no type of the program's: a chunk that begins with one, and what follows is not known */
    u32 tail;         /* that kind of this one, + 1; 0: not made yet */
    u32 vacant;       /* and that of room for some, + 1 */
    b32 node;         /* what one of a library's containers has for each that is in it: always a chunk of its own */
    Language const *lang;
    b32 is_vacant;   /* it is that: a list's room, and nobody knows how many are in it */
    u32 whole, part; /* chunks that begin with it, by pointers: a whole number of it; and others */
    b32 header; /* chunks were met that begin with it and are no whole number of it: it is what others begin with */
    b32 looked; /* its pointers are known */
    KindPtr *ptrs;
    u32 ptr_count;
    u64 reach; /* they, and what says whether they are some, are before that */
    u64 count, bytes, chunks;
};

/* a key's value in a cache, if it is there: nothing is put in */
internal inline u64 *Kept_Has(RtCache const *c, u64 key, b32 *found) {
    u32 mask = c->cap - 1, i = (u32)((key * 0x9e3779b97f4a7c15ull) >> 40) & mask;
    while (c->keys[i] && c->keys[i] != key)
        i = (i + 1) & mask;
    *found = c->keys[i] == key;
    return &c->vals[i];
}

/* A list's owner was read: how many are in it, from where. It is that owner's word that counts, too, if the room was made for
 * another type: Rust turns one list into another without asking for new memory. A queue may go round the end of its room (`cap`,
 * 0: not known): what doesn't fit behind the first is at the beginning. maybe: it may be an old one's word */
typedef struct {
    u64 items, first, cap;
    b32 maybe;
    /* where the owner is, if it leaves its bytes there when the list is moved to another; 0: it doesn't. And is that a variable? */
    u64 owner;
    b32 variable;
    b32 movable; /* or is it alone in a box (Evidence.movable)? */
} ListSays;
void List_Met(Census *c, u64 v, u32 to, ListSays says);
/* the program's own file: the first that runs */
String8 Census_Program(Mappings maps);
/* the kind of a file's entry; NO_KIND if it says nothing of memory (void, a function, one that is declared only) */
u32 Kind_OfDie(Census *c, DwState *s, u32 file, i64 die);
Kind const *Kind_At(Census const *c, u32 kind); /* good until another is made */
u32 Kind_Count(Census const *c);
/* a type of a file's as the census has it, and its entry; good until another is taken */
DwType const *Census_Type(Census const *c, u32 file, u32 type);
i64 Census_Entry(Census const *c, u32 file, u32 type);
Arena *Census_Arena(Census *c);
ArenaTemp Census_Scratch(Census *c); /* another one than that, for a while (ScratchRelease) */
Proc *Census_Proc(Census const *c);
/* what a language keeps while a census lasts: so many bytes, zeroed the first time; 0: it is none of those there are */
void *Census_Kept(Census *c, Language const *lang, usize size);
/* the program ran on while something of it was read: what was freed since is known from here on */
void Census_CatchUp(Census *c);
/* Is a chunk still the one it was when the census began; is it known already what it is; it says itself that it is so many of a
 * kind (0: only its beginning) */
b32 Census_Lives(Census const *c, u32 chunk);
b32 Census_IsChosen(Census const *c, u32 chunk);
void Census_SaysItself(Census *c, u32 chunk, u32 kind, u32 many);
/* the calls that a chunk was asked for from; false: only its call site is known, and that is the one there */
b32 Makers_Stack(DwHeap const *heap, u32 chunk, Stack *out);
/* The functions around a return address, the innermost first: those the compiler put into others are among them */
u32 Makers_FunctionsAt(DwState *s, DwHeap const *heap, u64 pc, DwFile **df, i64 *out, u32 most);

/* what a library asked for memory for */
typedef enum {
    Room_One,
    Room_List,
    Room_Table,   /* a hash table's: some of its places are empty, and marks stand behind them */
    Room_Several, /* it is the library's, and for which of several types nobody knows */
} Room;

/* ---- a language ---- */

/* a part of a struct as its language says it: `value` and `type` as fields have them, and in one line what stands behind its path */
typedef struct {
    u32 off, len;
    b32 pointer;
    String8 value, type; /* no type: that line alone */
    String8 note;
} Part;
enum {
    PARTS = 4 /* at most */
};

struct Language {
    char const *name;
    u16 units[8]; /* the numbers a unit in it has in the debug info (DW_AT_language), the rest 0 */
    b32 others; /* and it takes those that no language claims, but C's, and is asked last: its names are told in short, and it has none of its library */

    b32 own_heap; /* what is allocated in it is its runtime's, and no line of it asks malloc */

    /* ---- what holds for all of its types ---- */

    b32 letters; /* a number of 4 bytes that is a letter is written as one, 'x' */
    b32 tuples;  /* a struct may be called `(i32, u8)`, and its members `__0`, `__1`: they are 0 and 1 */
    b32 crates;  /* the outermost of the modules a type is in goes without saying */
    b32 bases;   /* what a pointer leads to may be of a class that inherits from the one it is declared with */
    /* a pointer to one says nothing of more behind it: a list's owner does, and leaves its bytes when it is moved elsewhere */
    b32 owners;
    b32 tables; /* a struct may say whose table of functions it is (containing_type) */

    /* ---- a type, and a value of it ---- */

    /* a struct that the language says in parts of its own, into out[PARTS]: how many; 0: it is another. b: its bytes; 0: it is only
     * asked whether it is one */
    u32 (*parts)(Proc *p, DwFile *df, i64 core, u8 const *b, Arena *arena, Part *out);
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
    i64 (*member_type)(DwFile *df, i64 of, i64 m);
    /* one of several types is in a struct, and a number in it says which; false: it is another struct */
    b32 (*one_of)(DwFile *df, i64 i, OneOf *out);
    /* how many types a union may hold of which something outside of it says which: the first `most` of them; 0: it is another */
    u32 (*variants_of)(DwFile *df, i64 i, i64 *types, u32 most);
    char const *variants; /* and what such a one is called */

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
};

enum {
    LANGUAGES = 16 /* with C */
};
/* The languages there are, 1..Lang_Count(): plugins, one each (languages/NAME/, built as lang/NAME.so in the folders of the
 * runtimes'), loaded when the first unit is met that isn't C. 0: C, which has nothing to say, or one that no plugin claims */
u32 Lang_Count(void);
Language const *Lang_At(u32 lang);
u32 Lang_OfUnit(u64 said);
/* C, or an assembler: that has no library either, nor types of its own */
b32 Lang_IsC(u64 said);
CodeMemory Lang_Memory(u64 said); /* where what is allocated in that language comes from */
/* the numbers that units had and no plugin claimed, in a sentence; empty: none */
String8 Lang_Missing(Arena *arena);
/* (heap_runtime.c) loads them, into out[0...] in the order they are asked: how many. And where each is, a line each, in that
 * order */
u32 Runtime_Languages(Language const **out, u32 most);
String8 Runtime_LanguagesTold(Arena *arena);

/* What a language's plugin exports, by the name heappopotamus_language. The ABI is raised whenever what it sees changes, all in
 * this file and in heap_rt.h */
#define HEAP_LANGUAGE_ABI 1
typedef struct {
    u32 abi;
    u32 size; /* HEAP_LANGUAGE_SIZES as it was built */
    Language const *language;
} LanguagePlugin;
#define HEAP_LANGUAGE_SIZES                                                                                            \
    (u32)(sizeof(Language) + sizeof(Part) + sizeof(Short) + sizeof(ShortIn) + sizeof(OneOf) + sizeof(Kind) +           \
          sizeof(KindPtr) + sizeof(PtrIf) + sizeof(ListSays) + sizeof(DwType) + sizeof(DwField) + sizeof(DwWhen) +     \
          sizeof(DwHeap) + sizeof(Chunk) + sizeof(Stack) + sizeof(Mapping))
#define HEAP_LANGUAGE_EXPORT(language)                                                                                 \
    __attribute__((visibility("default"))) LanguagePlugin const heappopotamus_language = { HEAP_LANGUAGE_ABI,          \
                                                                                           HEAP_LANGUAGE_SIZES,        \
                                                                                           &(language) }

/* the questions, with the plain answer where a language has none */
String8 Lang_ShortName(Language const *lang, Arena *arena, String8 name);
b32 Lang_Short(ShortIn const *in, i64 core, u8 const *b, u64 size, u32 deep, Short *out);
b32 Lang_IsWhole(DwFile *df, i64 core);
String8 Lang_Path(Language const *lang, String8 path);
i64 Lang_RoomFor(DwFile *df, i64 i);
i64 Lang_MemberType(DwFile *df, i64 of, i64 m);
b32 Lang_OneOf(DwFile *df, i64 i, OneOf *out);
u32 Lang_VariantsOf(DwFile *df, i64 i, i64 *types, u32 most);

#endif
