#ifndef HEAP_DWARF_HEAP_H
#define HEAP_DWARF_HEAP_H

/*
 * What the files share that tell a program's malloc'd memory by type from its debug info: heap_dwarf_heap.c (what is
 * answered), heap_dwarf_census.c (going through the heap, and which type each chunk is of), heap_dwarf_makers.c (who
 * made a chunk, and what that says of it).
 */

#include "heap_dwarf.h"

#define READ_MOST KB(64) /* of a chunk */
/* and of a single object that is bigger: a table of 131,072 pointers, and what may stand before it */
#define ONE_MOST (MB(1) + KB(64))

#define FROM_ROOT 0x80000000u
/* so much is read at once of so many of a kind, one after the other: of a big one as far as its pointers go */
static inline u32 Read_Most(Kind const *k, u64 many) {
    u64 all = many ? k->size * (many - 1) + k->reach : 0;
    return (u32)Min(all, Max((u64)READ_MOST, Min(k->reach, (u64)ONE_MOST)));
}

typedef struct {
    u64 addr, size, born;
    u32 kind;  /* NO_KIND: not known */
    u32 many;  /* so many objects (of a row: elements) */
    u32 off;   /* of a row: where in the chunk it begins, behind a header */
    u32 name;  /* who made it, in Census.names */
    u32 from;  /* and from where malloc was called: that address, hashed */
    u32 stack; /* by which calls (Chunk.stack) */
    /* a table's: which of its places have one; or a queue's that goes round its end, from its first on; 0: they lie one behind
     * the other */
    u32 const *slots;
    u32 marked; /* a table's: where in its chunk the marks begin that say which are filled now; 0: it is none */
    u32 pointed; /* a pointer says its kind; or one did, at so many looks before this one at the most (POINTED - pointed) */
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

struct Census {
    Proc *p;
    Model *model; /* what the program's chunks are at this moment; 0: not known */
    Arena *data, *queue, *edges,
        *heard; /* queue and edges: for one growing array each; heard: let go when all is judged */
    DwTree trees[DW_FILES];
    DwGlobals types[DW_FILES];
    u32 *kind_of[DW_FILES]; /* by a tree's type: its kind + 1 */
    u32 kind_cap[DW_FILES];
    void *of_lang[LANGUAGES]; /* what each keeps (Census_Kept) */
    RtCache bases[DW_FILES];  /* names of the classes that others inherit from (is_base) */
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
    RtCache by_stack;            /* a stack + 1 -> a chunk of the list that was made from it */
    Tally *proven;               /* Census_Begin */
    struct Census const *before; /* the look before; 0: there is none */
    RtCache borne_out;           /* the same: of how many a pointer says just that */
    RtCache words; /* a maker's word (maker_word): of how many chunks, and << 32 of how many a pointer says otherwise */
    RtCache inside; /* places inside chunks gone on from */
    RtCache rings;  /* the places that lists' last nodes lead back to */
    WalkStage stage;
    b32 cut;         /* an object has more pointers than are followed (PTRS_MOST), or only its beginning was read */
    u64 big_read[2]; /* bytes read of big objects: to learn who holds what, and to learn what is there */
    b32 frames_in, weak_too;
    u32 rounds, linked, linked_at; /* so many chunks, and of the next so many objects */
};

/* ---- going through the heap (heap_dwarf_census.c) ---- */

Tally Tally_Make(Arena *arena, u32 cap);
/* by what a type is taken for the program's own, in a sentence (HeapTypes.told) */
String8 Census_WhoseTold(Census *c, Arena *arena);
/* proven: what the chunks made at one place and of one size were, in all looks so far, as far as a pointer to one that
 * lived said so; the caller keeps it from one census to the next */
void Census_Begin(Census *c, Proc *p, DwState *s, DwHeap const *heap, Tally *proven);
/* goes on for so long; true when it is done. *part: how much of a hundred is, about */
b32 Census_Continue(Census *c, DwState *s, DwHeap const *heap, u64 ms, u32 *part);
/* is a chunk still the one it was when the list was made? The program runs on: asked after something of it was read
 * (Model_CatchUp), and what was read of another is thrown away */
b32 Known_Lives(Model *model, Known const *k);
void Census_Free(Census *c);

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

#endif
