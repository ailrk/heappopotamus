#ifndef HEAP_DWARF_HEAP_H
#define HEAP_DWARF_HEAP_H

/*
 * What the files share that tell a program's malloc'd memory by type from its debug info: heap_dwarf_heap.c (what is
 * answered), heap_dwarf_census.c (going through the heap, and which type each chunk is of), heap_dwarf_makers.c (who
 * made a chunk, and what that says of it).
 */

#include "heap_dwarf.h"

#define NO_KIND   (~0u)
#define READ_MOST KB(64) /* of a chunk */
/* and of a single object that is bigger: a table of 131,072 pointers, and what may stand before it */
#define ONE_MOST (MB(1) + KB(64))

#define FROM_ROOT 0x80000000u
/* malloc's own sizes, all one knows of a chunk that was there before: up to so much more than asked for */
#define ROUNDED_BY 16

/* a pointer in an object: where, and to what */
typedef struct {
    u32 off, to; /* `to` a kind; NO_KIND: a pointer to anything */
    b32 maybe;   /* in a union: it may be another of its members that is there */
    b32 left; /* and what was moved out of there leaves its bytes: how many are in a list, an old owner may say there */
    struct PtrIf const *when; /* it is one only then; 0: always */
    u32 len_at,
        head_at; /* to a list: where, in the same object, is how many are in it, and which is the first; + 1, 0: not said */
    u32 cap_at;    /* and for how many it has room, + 1: a queue may go round its end; 0: not said */
    b32 by_end;    /* and it isn't how many that is said at len_at, but where the last one ends */
    b32 by_places; /* and at head_at where the first is that is left, not which */
    b32 split; /* clang's library: its queue has the blocks' beginning, and which is the first, elsewhere (Libcxx_QueueMet) */
    u32 blocks; /* a queue's: it leads to a list of blocks, each with some of that kind, + 1; 0: it is none */
    b32 ring;   /* it stands where a list's last node leads back to, and that is no node */
    b32 table;  /* that list is a hash table, the pointer to its middle; head_at: its places less one */
    u32 same; /* in a union: the next of the pointers at this place, and after the last the first; its own: there is no other */
} KindPtr;

/* something else in the object that has to be so for a pointer in it to be one */
typedef struct PtrIf {
    struct PtrIf const *too;
    u32 off, size;
    DwWhen is; /* a variant: the number there says it is that one (its `off` is of the struct alone) */
    u32 below; /* or it is one of a row, the number there says how many are filled, and this has to be less: + 1; 0: a variant */
    u32 bits; /* or one of these bits has to be set there; 0: it is one of the others */
} PtrIf;

/* A type as people know it: the same struct in each unit that declares it is one; two that share only their name are two */
typedef struct {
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
    b32 rust;         /* in Rust a pointer to one says nothing of more behind it: a list's owner does */
    b32 is_vacant;    /* it is that: a list's room, and nobody knows how many are in it */
    u32 whole, part;  /* chunks that begin with it, by pointers: a whole number of it; and others */
    b32 header; /* chunks were met that begin with it and are no whole number of it: it is what others begin with */
    b32 looked; /* its pointers are known */
    KindPtr *ptrs;
    u32 ptr_count;
    u64 reach; /* they, and what says whether they are some, are before that */
    u64 count, bytes, chunks;
} Kind;

/* so much is read at once of so many of a kind, one after the other: of a big one as far as its pointers go */
static inline u32 Read_Most(Kind const *k, u64 many) {
    u64 all = many ? k->size * (many - 1) + k->reach : 0;
    return (u32)Min(all, Max((u64)READ_MOST, Min(k->reach, (u64)ONE_MOST)));
}

typedef struct {
    u64 addr, size, born;
    u32 kind; /* NO_KIND: not known */
    u32 many; /* so many objects (of a row: elements) */
    u32 off;  /* of a row: where in the chunk it begins, behind a header */
    u32 name; /* who made it, in Census.names */
    u32 from; /* and from where malloc was called: that address, hashed */
    /* a table's: which of its places have one; or a queue's that goes round its end, from its first on; 0: they lie one behind
     * the other */
    u32 const *slots;
    u32 marked; /* a table's: where in its chunk the marks begin that say which are filled now; 0: it is none */
} Known;

/* what is said of a chunk, by whoever says something: which type that makes, is judged once all is heard */
typedef struct {
    u32 claim[2];           /* pointers to these structs lead to its beginning */
    u32 row, row_off;       /* one to letters or numbers leads there, or a little behind it */
    u32 into[2], at_off[2]; /* pointers to these lead into it, there */
    u32 made;               /* the function that made it declares a pointer to this one, which is just as big */
    u32 weak; /* and returns, or declares, one to this, of which it would be several or only the beginning */
    u32 itself,
        itself_many; /* what it says itself that it is (heap_dwarf_cpp.c), and how many; 0: only its beginning */
    u32 followed;    /* so many of its objects were gone on from */
    u8 more_claims;  /* to others as well */
    u8 made_sure;    /* that function makes few things: it is no accident of the size */
    u8 weak_several, chosen;
    u8 list;             /* chosen: room for some */
    u8 counted;          /* and its owner says how many are in it: 1 if it may be an old one, */
    u32 items, items_at; /* and from where in it, in bytes */
    u32 const *slots;    /* Known.slots */
    u32 marked;          /* Known.marked */
    u64 owner;           /* where who said it is, */
    u32 first;           /* and which was the first */
    u8 by_variable;      /* that is a variable: it keeps its bytes when what it had is moved elsewhere */
    u8 several;          /* who made it may have made it for one of several types: only a pointer can say which */
    u8 movable;          /* that is alone in a box, which it can be moved out of and leave its bytes there */
    u8 unsure;           /* others say otherwise: nobody knows how many */
} Evidence;

/* memory to go on from: a chunk's object, a variable, a place in a chunk */
typedef struct {
    u64 addr;
    u32 kind, many, root; /* root: FROM_ROOT and the variable, or 0 */
    u64 since;            /* a chunk that was made after the list of them was: when it was born; 0: it is of the list */
} Follow;

typedef struct {
    u32 from, to; /* chunks; from: FROM_ROOT and the variable */
} Edge;

typedef enum {
    Walk_Follow, /* what is said is gathered */
    Walk_Links,  /* every chunk's type stands: who points to whom */
    Walk_Done,
} WalkStage;

/* so many times each of several answers was given to a question; both are numbers, not 0 */
typedef struct {
    RtCache all, each, most; /* by question: how often, and which most often; by question and answer: how often */
} Tally;

typedef struct {
    Proc *p;
    Model *model; /* what the program's chunks are at this moment; 0: not known */
    Arena *data, *queue, *edges,
        *heard; /* queue and edges: for one growing array each; heard: let go when all is judged */
    DwTree trees[DW_FILES];
    DwGlobals types[DW_FILES];
    u32 *kind_of[DW_FILES]; /* by a tree's type: its kind + 1 */
    u32 kind_cap[DW_FILES];
    u32 letters;          /* the kind of Rust's letters, + 2; 1: it has none; 0: not looked for yet */
    u32 chars;            /* of C++'s, the same */
    i64 *nodes[DW_FILES]; /* the entries of the nodes of C++'s containers, each name once */
    u32 node_count[DW_FILES];
    b32 nodes_read[DW_FILES];
    RtCache crates; /* of a Rust program, by their names, hashed: whose (Rust_Whose); no room: not looked for yet */
    RtCache rust;   /* what was found out of its functions and types (heap_dwarf_rust.c) */
    RtCache bases[DW_FILES]; /* names of the classes that others inherit from (is_base) */
    Kind *kinds;
    u32 kind_count, kinds_cap;
    RtCache by_key;
    Known *all; /* by address */
    Evidence *said;
    u32 count;
    String8 *names; /* of functions that made chunks */
    u32 name_count;
    String8 *roots; /* "g_accounts", "crowd in main" */
    u32 root_count, root_cap;
    Follow *follow;
    u32 head, follow_count;
    Edge *edge;
    u32 edge_count;
    Tally
        heard_of; /* hearsay: what is said of those made at one place (sibling_key), and of a type: where it was heard */
    RtCache by_stack;  /* a stack + 1 -> a chunk of the list that was made from it */
    Tally *proven;     /* Census_Begin */
    RtCache borne_out; /* the same: of how many a pointer says just that */
    RtCache words; /* a maker's word (maker_word): of how many chunks, and << 32 of how many a pointer says otherwise */
    RtCache inside; /* places inside chunks gone on from */
    RtCache rings;  /* the places that lists' last nodes lead back to */
    WalkStage stage;
    b32 cut;         /* an object has more pointers than are followed (PTRS_MOST), or only its beginning was read */
    u64 big_read[2]; /* bytes read of big objects: to learn who holds what, and to learn what is there */
    b32 frames_in, weak_too;
    u32 rounds, linked, linked_at; /* so many chunks, and of the next so many objects */
} Census;

/* a key's value in a cache, if it is there: nothing is put in */
internal inline u64 *Kept_Has(RtCache const *c, u64 key, b32 *found) {
    u32 mask = c->cap - 1, i = (u32)((key * 0x9e3779b97f4a7c15ull) >> 40) & mask;
    while (c->keys[i] && c->keys[i] != key)
        i = (i + 1) & mask;
    *found = c->keys[i] == key;
    return &c->vals[i];
}

/* ---- going through the heap (heap_dwarf_census.c) ---- */

Tally Tally_Make(Arena *arena, u32 cap);
/* by what a type is taken for the program's own, in a sentence (HeapTypes.told) */
String8 Census_WhoseTold(Census *c, Arena *arena);
/* proven: what the chunks made at one place and of one size were, in all looks so far, as far as a pointer to one that
 * lived said so; the caller keeps it from one census to the next */
void Census_Begin(Census *c, Proc *p, DwState *s, DwHeap const *heap, Tally *proven);
/* goes on for so long; true when it is done. *part: how much of a hundred is, about */
b32 Census_Continue(Census *c, DwState *s, DwHeap const *heap, u64 ms, u32 *part);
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
/* is a chunk still the one it was when the list was made? The program runs on: asked after something of it was read
 * (Model_CatchUp), and what was read of another is thrown away */
b32 Known_Lives(Model *model, Known const *k);
void Census_Free(Census *c);
/* the program's own file: the first that runs */
String8 Census_Program(Mappings maps);

/* the kind of a file's entry; NO_KIND if it says nothing of memory (void, a function, one that is declared only) */
u32 Kind_OfDie(Census *c, DwState *s, u32 file, i64 die);
/* kind, with its pointers known. Good until another kind is made */
Kind *Kind_WithPtrs(Census *c, DwState *s, u32 kind);
/* Where in a chunk its object `from` begins (*at), and how many lie behind it without a gap, it among them: as many as are read at
 * once */
u32 Known_Run(Known const *k, u64 size, u32 from, u64 *at);
/* is a pointer of an object's one at all: is what it is in there? `at` the object's place in the bytes */
b32 Ptr_Holds(KindPtr const *ptr, u8 const *bytes, u64 at, u64 len);
/* does one of `whole` begin with what a `part` is: the struct itself, or the same members at the same places? */
b32 Kind_BeginsWith(Census *c, DwState *s, u32 whole, u32 part);

/* ---- who made a chunk (heap_dwarf_makers.c) ---- */

/* what the functions that made the chunks say of them (made, made_sure, weak, weak_several), and their names */
void Makers_Ask(Census *c, DwState *s, DwHeap const *heap);
/* The functions around a return address, the innermost first: those the compiler put into others are among them */
u32 Makers_FunctionsAt(DwState *s, DwHeap const *heap, u64 pc, DwFile **df, i64 *out, u32 most);

/* ---- what Rust's library made (heap_dwarf_rust.c) ---- */

typedef enum {
    Rust_One,
    Rust_List,
    Rust_Table,   /* a hash table's: some of its places are empty, and marks stand behind them */
    Rust_Several, /* it is Rust's, and for which of several types nobody knows */
} RustRoom;
/* the kind a chunk is one of, or has room for (*room); NO_KIND: it isn't Rust's, or nobody knows */
u32 Rust_MadeAt(Census *c, DwState *s, DwHeap const *heap, u32 chunk, RustRoom *room);
/* the program's own or a library's, and the module it is written in, `shop::stock`, into the kind */
void Rust_Whose(Census *c, DwState *s, u32 file, i64 die, Kind *kind);
/* by what that is said, in a sentence, and of which crates there are types of it isn't known */
String8 Rust_Told(Census *c, Arena *arena);
/* The pointers out[before..count) are those of a struct (a type of a file's): what they lead to, and where it says how many, if it
 * is one of the library's own. It has a list's items as a pointer to letters, whatever they are, and its owner says how many */
void Rust_Pointers(Census *c, DwState *s, u32 file, u32 type, u64 off, KindPtr *out, u32 before, u32 count);

/* ---- what C++ and its library put into a chunk (heap_dwarf_cpp.c) ---- */

/* the class of each object that has virtual functions (itself, itself_many) */
void Cpp_SayThemselves(Census *c, DwState *s, DwHeap const *heap);
/* the kind that C++'s library asked for memory for, one or (*list) as many as there is room for; NO_KIND: it didn't, or nobody
 * knows. Letters are a text, however many */
u32 Cpp_MadeAt(Census *c, DwState *s, DwHeap const *heap, u32 chunk, b32 *list);
/* A queue's owner was read, from its pointer to the list of its blocks on (`queue`, QUEUE_BYTES): how many are in each */
#define QUEUE_BYTES 80
void Cpp_QueueMet(Census *c, Proc *p, u8 const *queue, u32 list, u32 kind, b32 maybe);
/* how a node reads by what is in it, `long in a list`; empty: it is none */
String8 Cpp_NodeName(Arena *arena, DwFile *df, i64 i);
/* is a struct of that name a container's node (Kind.node)? */
b32 Cpp_IsNode(String8 name);
/* is a member called as the library calls its own? */
b32 Cpp_IsOwn(String8 name);
/* is it what the library's nodes begin with, and no more? A pointer to one says nothing: any small struct is as big */
b32 Cpp_IsNodeBase(Kind const *is);
/* The pointers out[before..count) are those of a struct (an entry of a file's): what they lead to if it is one of the library's
 * containers, whose own types say less. How many there are then */
u32 Cpp_Pointers(Census *c, DwState *s, u32 file, i64 die, u64 off, KindPtr *out, u32 before, u32 count);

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
