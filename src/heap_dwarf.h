#ifndef HEAP_DWARF_H
#define HEAP_DWARF_H

/*
 * What the files that read debug info (heap_dwarf*.c) share. Not for the rest of heappopotamus: heap.h has what they
 * answer to others.
 */

#include "heap_elf.h"
#include "heap_lang.h"
#include "heap_lines.h"

typedef struct {
    u32 off; /* in .debug_info */
    u16 tag;
    u8 depth;
    u8 decl; /* a declaration only (an incomplete struct) */
    u8 lang; /* what its unit is written in (heap_lang.h) */
    u8 c;    /* in a C unit: its structs are "struct X" (C++'s, Rust's are "X") */
    String8 name;
    u32 type;   /* its type's offset; 0 none */
    u32 origin; /* abstract_origin or specification's offset; of the type of a Rust vtable: whose it is */
    u64 size;   /* byte_size; ~0 none */
    i64 value; /* a type's: Go's own description of it (go_type), -1 none; a member's offset (-1 none, a bit field too); a subrange's count; an enumerator's value */
    /* A function's range (of one in several pieces the first, which is the one that is run); a global's address. Of code that
     * a function was put into (T_inlined), and of a block (T_lexical): `low` its first piece in DwFile.pieces, `high` how many */
    u64 low, high, addr; /* (of a function: how much above its canonical address its variables count from, L_cfa;
                          * of a struct or an enum: what it is written in, hashed) */
    u32 encoding;
    u8 loc; /* where it is: a function's frame base (L_cfa, L_fp); a variable's place from it (L_frame: value) */
    /* where it is declared: the file's number in its unit's table; line 0: not said. Of what was put into a function (T_inlined):
     * where it is called there */
    u32 decl_file, decl_line;
} Die;

/* a compilation unit: where its line table begins (~0: it has none), and the directory it was compiled in */
typedef struct {
    u32 off;    /* in .debug_info */
    b32 common; /* it is in the file that several programs have in common (Elf_Common), and so is its line table */
    u64 lines;
    String8 dir;
    u32 language; /* as it says it (DW_AT_language); 0: it doesn't */
} Unit;

enum {
    L_none,
    L_cfa,     /* the frame base is the canonical frame address (GCC's) */
    L_fp,      /* ... the frame pointer (clang's) */
    L_sp,      /* ... the stack pointer, as the function has it after its beginning (Rust's) */
    L_frame,   /* a variable at the frame base and an offset (DW_OP_fbreg), the offset in value */
    L_by_fp,   /* ... at the frame pointer and an offset, whatever the frame base is (clang's on arm64) */
    L_by_sp,   /* ... at the stack pointer, the same */
    L_closure, /* one that a Go closure holds (DW_AT_go_closure_offset), its offset in value */
};

/* a type a reader can pick, and its size, worked out once */
typedef struct {
    u32 die;
    u64 size;
} PickType;

/* a stretch of code, by the file's own addresses */
typedef struct {
    u64 low, high;
} Piece;

/* a name with its tag, hashed, and an entry that has it */
typedef struct {
    u64 name;
    u32 die;
} NamedDie;

struct DwFile {
    String8 path;
    Die *dies;
    u32 count;
    Piece *pieces;
    u32 piece_count, piece_cap;
    u32 *fns; /* the functions with a range, by low */
    u32 fn_count;
    u32 *globals; /* the variables with an address */
    u32 global_count;
    Unit *units; /* by off */
    u32 unit_count;
    LineSections lines, lines_common; /* read when a line is first asked for (lines_read) */
    b32 lines_read;
    PickType *types; /* those a reader can pick from, by name, each once (dw_types); 0: not looked for yet */
    u32 type_count;
    RtCache defined;   /* a struct's name and tag -> the entry that defines it + 1 (Dw_Definitions) */
    RtCache several;   /* full names, `a::Item`, that several types have which aren't the same */
    RtCache shared;    /* and names, `Item`, that types have which are not the same, wherever they are written */
    NamedDie *records; /* if `several` has any: the structs, classes and unions, by full name or by their typedef's */
    u32 record_count;
};

#define DW_FILES 32

/* a type the reader picked for a chunk, or for all of a call site's */
typedef struct {
    u64 place, born; /* a chunk's address and birth; or a call site (`site`) */
    b32 site;
    u32 file; /* in DwState.files */
    i64 type; /* -1: taken back */
} Choice;

struct DwState {
    DwFile files[DW_FILES];
    u32 file_count;
    String8 none[DW_FILES]; /* files with no debug info (looked at once) */
    u32 none_count;
    RtCache typed;    /* a chunk -> what a pointer said that it is (heap_dwarf_find.c) */
    u64 walked_ms;    /* when the pointers were last followed, */
    u64 walk_took_ms; /* how long that took, */
    b32 walked_whole; /* whether to their end, */
    u64 walked_born;  /* and the birth of the youngest chunk there was then */
    Choice *choices;
    u32 choice_count, choice_cap;
};

/* ---- a file, read (heap_dwarf_read.c) ---- */

/* a file's .debug_info, what is kept of it; false if it has none (or not readable) */
b32 Dw_Read(Proc *p, Arena *a, String8 path, DwFile *df);

/* what an entry is written in (heap_lang.c) */
Language const *Lang_Of(Die const *d);

/* ---- its types (heap_dwarf_types.c) ---- */

/* An entry is named by its place in DwFile.dies; -1: none. A type is an entry: the one its offset says (Die.type) */
i64 Dw_At(DwFile *df, u32 off);
/* finds each struct's definition by its name, for Dw_Strip, and the names that several have; Dw_Read's last step */
void Dw_Definitions(DwFile *df, Arena *arena);
/* an array's element count: its subranges' counts multiplied (0 if not known) */
u64 Dw_Count(DwFile *df, i64 i);
/* The number that says that a Rust enum is this variant; which: the member that has it. Rust writes it as short as it goes: a
 * -5 is a byte, 0xfb, and only a sign in that member's type says that it isn't 251 */
u64 Dw_VariantValue(DwFile *df, i64 which, i64 variant);
/* does another type have its name, which is not the same? */
b32 Dw_HasNamesake(DwFile const *df, i64 i);
/* Is what lies `at` bytes into a value of this type in a union of more than one member (those that take no room aside)? Which of
 * them is there isn't known, then; *around: the path to the union, the outermost if it is one in another. Empty: the value itself */
b32 Dw_InUnion(DwFile *df, Arena *arena, i64 type, u64 at, String8 *around);

/* A file's types as DwTypes, taken as they are asked for: each with all it leads to, once */
typedef struct {
    DwFile *df;
    Arena *arena;
    DwGlobals *out; /* .types */
    u32 cap;
    u32 *die_of;                       /* of each type taken, its entry */
    RtCache at;                        /* an entry + 1 -> its place + 1 */
    u32 *namesakes[8], told, told_cap; /* Dw_TreeNamesakes */
} DwTree;
DwTree Dw_TreeMake(Arena *arena, DwFile *df, DwGlobals *out);
u32 Dw_TreeType(DwTree *t, i64 die); /* its place in out->types; DW_NONE: die is -1 */
/* Two types may read alike and not be: a `struct node *` of one file, and that of another which has a node of its own. What
 * tells them apart: which of several a name stands for, in the type and in what it leads to. 0: no such name is in it.
 * NAMESAKE_OPEN: there one of the names is of a struct that is only declared, and nobody says which is meant */
#define NAMESAKE_OPEN 1u
u32 Dw_TreeNamesakes(DwTree *t, u32 type);
/* a struct (or a typedef of one) with something open in it, as those units have it that know all of it: its place in the
 * tree; its own if none does, or they differ */
u32 Dw_TreeKnown(DwTree *t, u32 type);

/* ---- what is kept of the program's files (heap_dwarf.c) ---- */

/* the function (its DIE) a file address is in: the narrowest range holding it */
i64 Dw_Function(DwFile *df, u64 vaddr);
/* what is kept of a program, as long as it is read */
DwState *Dw_State(Proc *p);
/* The functions a place in the code of the one at fn is of, as they were written: those put into others by the compiler
 * first, from the innermost out, fn's last. At most `most`; how many */
/* entry i, below a function that is at vaddr: is it, with all in it, somewhere else in the code: a block that isn't run, a
 * function put in at another place? Its variables have no value then, and their places may be another's */
b32 Dw_Elsewhere(DwFile const *df, i64 i, u64 vaddr);
u32 Dw_Scopes(DwFile *df, i64 fn, u64 vaddr, i64 *out, u32 most);
/* the same, but the entries that say where each was put in, and not what it is */
#define SCOPES_DEEP 64 /* (Rust puts dozens into one) */
u32 Dw_ScopesAsPut(DwFile *df, i64 fn, u64 vaddr, i64 *out, u32 most);
/* where an entry is declared, with its last name; false: that isn't said (heap_dwarf_places.c) */
b32 Dw_DeclaredPlace(Proc *p, DwFile *df, i64 i, CodePlace *out);
/* the unit an entry is in, by its offset; 0: in none */
Unit const *Dw_UnitOf(DwFile *df, u32 die_off);
/* a file's line tables, read once: those that this unit's is among */
LineSections const *Dw_LinesOf(Proc *p, DwFile *df, Unit const *unit);
/* A file of the program's, by the path its mappings have (Mapping.path), read as the program sees it: in a container that
 * path may be another file for us, or none. Empty: it can't be had, or is no ELF file */
ElfFile Dw_Open(Arena *arena, Proc *p, String8 path);
/* and the one with what several programs have in common (Elf_Common) */
ElfFile Dw_OpenCommon(Arena *arena, Proc *p, ElfFile const *file);
/* how much debug info Dw_File would read for the file at this path, in the file itself, beside it and in common with others */
u64 Dw_InfoSize(Proc *p, String8 path);
/* what the places of a function's variables count from, in the frame with this frame pointer, at pc; sp, cfa: its stack pointer
 * and its canonical address, if they are known, else 0 */
b32 Dw_FrameBase(Proc *p, Mappings maps, DwFile *df, i64 fn, u64 pc, u64 fp, u64 sp, u64 cfa, u64 *base);
/* where a function's variable is, in a frame of which these are known (0: not); base: Dw_FrameBase's. 0: not known */
u64 Dw_VarAt(Die const *v, u64 base, u64 fp, u64 sp);
/* a variable's type: its own, or that of what it is an instance of (inlined) */
i64 Dw_VarType(DwFile *df, Die *v);

/* ---- which type a chunk is of (heap_dwarf_find.c) ---- */

/* the chunk an address is in, if one holds it: its index */
i64 Dw_ChunkHolding(Chunk const *chunks, u32 n, u64 addr);
/* what the map by type has of a chunk, if there is one and the chunk is still the one it was (heap_dwarf_heap.c) */
typedef enum {
    HeapSays_Nothing, /* it wasn't asked, or the chunk came later */
    HeapSays_Unknown, /* nobody knows its type, or of C's, it doesn't begin with it */
    HeapSays_Room,    /* room for some, and nobody knows which are there; or a table's or a queue's places */
    HeapSays_Type,    /* *many of *type, from its beginning on */
} HeapSays;
HeapSays Dw_HeapSays(Proc *p, Chunk const *chunk, DwFile **file, i64 *type, u64 *many);
/* a chunk's type, and in which file's debug info; that many of it, one after another; -1 if not known */
i64 Dw_ChunkType(Proc *p, Mappings maps, Chunk const *c, u64 site_pc, Chunk const *chunks, u32 nchunks, Arena *arena,
                 DwFile **file, u64 *how_many, b32 *chosen);

/* of the pointers declared in the function at fn (its variables, parameters; `inlined`: those of what was put into it, too),
 * the one pointee type as big as size, or that many times; -1 if none or more than one. *count: how many */
i64 Dw_SiteType(DwFile *df, i64 fn, u64 size, b32 inlined, u64 *count);

/* ---- what the reader picked (heap_dwarf_pick.c) ---- */

/* the reader's choice for a chunk: its own, else its call site's; 0 if there is none that holds */
Choice *Dw_ChoiceOf(DwState *s, Chunk const *c, u64 site_pc);
/* as many of a type of this size as a chunk holds, if they fill it; else one, and the rest is bytes */
u64 Dw_ChoiceCount(u64 chunk, u64 size);

/* ---- what bytes are by their type (heap_dwarf_say.c) ---- */

#define LEVELS_MAX 8

/* a struct, a union or an array whose fields are being gone through */
typedef struct {
    String8 path, type;
    u64 off, size;
    u32 part;   /* where in the parts it is; NO_FIELD: not among them yet */
    b32 partly; /* it began with fields that are not wanted */
    usize
        names_from; /* the names in it are without so much of their path: its own; of a part of an array, the array's */
} OpenGroup;

typedef struct {
    Proc *p;
    DwFile *df;
    Arena *arena;
    PageView const *pg;
    RtFields f;
    /* the same fields in parts, if asked for (typed): for the editor's panel */
    b32 typed;
    b32 alone; /* with `typed`: the fields alone, no groups; of a union only the first will be shown, and nothing that says so */
    TypedField *parts;
    u32 part_count, part_cap;
    u32 decl_line;        /* of the struct's own member the field is in */
    Chunk const *chunks;  /* to follow a pointer into, one step (0: none is followed) */
    Mappings const *maps; /* ShortIn.maps */
    u32 chunk_count;
    /* and of those only some, by their number in the object: what is not wanted isn't read or written out (a
     * struct may have thousands) */
    u32 seen;               /* how many came by */
    u32 keep_from, keep_to; /* the ones wanted */
    b32 finding;            /* none is wanted yet: only which one is at `at` */
    u64 at;
    u32 under; /* that one's number; NO_FIELD: not found */
    /* the structs, unions and arrays the next field is in, the outermost first. Each is a part of its own, before
     * its first field that is wanted */
    OpenGroup open[LEVELS_MAX];
    u32 level;
    b32 other; /* in a union's member that isn't its first */
    /* long arrays in parts; and what is read is read where it is needed, as what is wanted may lie far apart */
    b32 ranges;
    PageView own;
    u64 own_addr; /* where the object is */
    u64 also[6];  /* places the reader was at before: what they are in stays open */
    u32 also_count;
    u64 part, part_size; /* the innermost part of a long array that `at` is in */
} Emit;

#define NO_FIELD (~0u)

/* a number of a base type; an enum's value by its name; n letters as they are, with dots for what is none */
String8 Dw_BaseSaid(Arena *arena, Die const *d, u8 const *b);
String8 Dw_EnumSaid(Arena *arena, DwFile const *df, i64 core, u64 v);

/* a field as a note, for a page: a runtime's plugin says its own so (Rt_FieldAdd) */
void Dw_EmitAdd(Emit *e, u64 off, u32 len, String8 note);
/* n chars at off (b: the `len` of them that were read), in parts: a text, to be written as one if all of it is shown */
void Dw_EmitLetters(Emit *e, u8 const *b, u64 off, u64 n, u64 len, String8 path);
/* the fields of a type at off, all that are in it, called `path` and what they are in it */
void Dw_EmitType(Emit *e, i64 t, u64 off, String8 path, u32 depth);

#endif
