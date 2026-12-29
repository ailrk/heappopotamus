#ifndef HEAP_DWARF_H
#define HEAP_DWARF_H

/*
 * What the files that read debug info (heap_dwarf*.c) share. Not for the rest of heappopotamus: heap.h has what they
 * answer to others.
 */

#include "heap_elf.h"
#include "heap_lines.h"
#include "heap_rt.h"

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

typedef struct {
    u32 off; /* in .debug_info */
    u16 tag;
    u8 depth;
    u8 decl; /* a declaration only (an incomplete struct) */
    u8 rust; /* in a Rust unit */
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
    u32 decl_file, decl_line; /* where it is declared: the file's number in its unit's table; line 0: not said */
} Die;

/* a compilation unit: where its line table begins (~0: it has none), and the directory it was compiled in */
typedef struct {
    u32 off;    /* in .debug_info */
    b32 common; /* it is in the file that several programs have in common (Elf_Common), and so is its line table */
    u64 lines;
    String8 dir;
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

typedef struct {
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
} DwFile;

#define DW_FILES 32

/* a type the reader picked for a chunk, or for all of a call site's */
typedef struct {
    u64 place, born; /* a chunk's address and birth; or a call site (`site`) */
    b32 site;
    u32 file; /* in DwState.files */
    i64 type; /* -1: taken back */
} Choice;

typedef struct {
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
} DwState;

/* ---- a file, read (heap_dwarf_read.c) ---- */

/* a file's .debug_info, what is kept of it; false if it has none (or not readable) */
b32 Dw_Read(Proc *p, Arena *a, String8 path, DwFile *df);

/* ---- its types (heap_dwarf_types.c) ---- */

/* An entry is named by its place in DwFile.dies; -1: none. A type is an entry: the one its offset says (Die.type) */
i64 Dw_At(DwFile *df, u32 off);
/* what an entry is written in: a struct for its functions, the module of a struct; -1: none */
i64 Dw_Parent(DwFile const *df, i64 i);
/* what is said of an entry once, for all places it is at: all that it declares is there; itself, if it is that */
i64 Dw_Origin(DwFile *df, i64 i);
/* finds each struct's definition by its name, for Dw_Strip, and the names that several have; Dw_Read's last step */
void Dw_Definitions(DwFile *df, Arena *arena);
/* a type with its typedefs and qualifiers seen through, and one only declared as where it is defined (as it is, if
 * several have its name) */
i64 Dw_Strip(DwFile *df, i64 i);
/* an array's element count: its subranges' counts multiplied (0 if not known) */
u64 Dw_Count(DwFile *df, i64 i);
/* The number that says that a Rust enum is this variant; which: the member that has it. Rust writes it as short as it goes: a
 * -5 is a byte, 0xfb, and only a sign in that member's type says that it isn't 251 */
u64 Dw_VariantValue(DwFile *df, i64 which, i64 variant);
/* a member of a struct by name: its entry; -1: none */
i64 Dw_Member(DwFile *df, i64 t, char const *name);
/* One of several types is in a struct, and a number in it says which, as C++'s library declares what may be this or that, or
 * nothing (heap_dwarf_cpp_short.c) */
typedef struct {
    i64 type[64];
    u32 count;
    u64 off;       /* where in the struct each of them would be */
    u64 at, first; /* where the number is, and which means the first; any that means none: nothing is there */
    u32 at_size;
} OneOf;
b32 Dw_OneOf(DwFile *df, i64 i, OneOf *out);
/* how many a std::variant may hold, by the union it has for them: their types, the first `most`; 0: it is another union */
u32 Dw_VariantsOf(DwFile *df, i64 i, i64 *types, u32 most);
/* the type an entry has for one of its parameters: `T` of RawVec<Shape>; -1: none */
i64 Dw_TypeFor(DwFile *df, i64 i, String8 param);
/* what lies in a struct that is only room for it, as C++'s library declares one: letters, as many as a T is big; -1: it is
 * another struct */
i64 Dw_RoomFor(DwFile *df, i64 i);
/* the same for what is only a part of a struct: clang's library has it so (heap_dwarf_libcxx.c) */
i64 Libcxx_RoomFor(DwFile *df, i64 i);
/* a member's type that is declared as letters, and room for something; -1: it is as it is declared */
i64 Libcxx_MemberType(DwFile *df, i64 of, Die const *m);
/* a type's size in bytes; 0 if not known */
u64 Dw_Size(DwFile *df, i64 i);
/* does another type have its name, which is not the same? */
b32 Dw_HasNamesake(DwFile const *df, i64 i);
/* a type's name with all that it is written in, `a::Item`, `main::T`; perhaps without the outermost, which may be the
 * program itself */
String8 Dw_FullName(Arena *arena, DwFile const *df, i64 i, b32 without_outermost);
/* Is what lies `at` bytes into a value of this type in a union of more than one member (those that take no room aside)? Which of
 * them is there isn't known, then; *around: the path to the union, the outermost if it is one in another. Empty: the value itself */
b32 Dw_InUnion(DwFile *df, Arena *arena, i64 type, u64 at, String8 *around);
/* as the source calls it: `struct node`, `char *`, `int[2][3]` */
String8 Dw_Name(Arena *arena, DwFile *df, i64 i);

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
/* A file of the program's, by the path its mappings have (Mapping.path), read as the program sees it: in a container that
 * path may be another file for us, or none. Empty: it can't be had, or is no ELF file */
ElfFile Dw_Open(Arena *arena, Proc *p, String8 path);
/* and the one with what several programs have in common (Elf_Common) */
ElfFile Dw_OpenCommon(Arena *arena, Proc *p, ElfFile const *file);
/* a file's debug info, read the first time it is asked for; 0: it has none */
DwFile *Dw_File(Proc *p, DwState *s, String8 path);
/* the file an entry is declared in, as the compiler had it; empty if not said */
String8 Dw_DeclaredIn(Proc *p, DwFile *df, i64 i, Arena *arena);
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
String8 Dw_TextShown(Arena *arena, u8 const *b, u64 n);

/* a field as a note, for a page: a runtime's plugin says its own so (Rt_FieldAdd) */
void Dw_EmitAdd(Emit *e, u64 off, u32 len, String8 note);
/* n chars at off (b: the `len` of them that were read), in parts: a text, to be written as one if all of it is shown */
void Dw_EmitLetters(Emit *e, u8 const *b, u64 off, u64 n, u64 len, String8 path);
/* the fields of a type at off, all that are in it, called `path` and what they are in it */
void Dw_EmitType(Emit *e, i64 t, u64 off, String8 path, u32 depth);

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

/* ---- C++'s library, as one reads it (heap_dwarf_cpp_short.c) ---- */

/* a type's name without what goes without saying: `std::vector<std::string>`, whatever makes its room and its letters */
String8 Cpp_ShortName(Arena *arena, String8 name);
/* a map's entry, `long -> Person`; empty: it is no pair of a key and a value */
String8 Cpp_Entry(Arena *arena, DwFile *df, i64 pair);
/* false: it is none of the library's, or can't be said */
b32 Cpp_Short(ShortIn const *in, i64 core, u8 const *b, u64 size, u32 deep, Short *out);
/* is it one of the library's that reads as one value? */
b32 Cpp_IsWhole(DwFile *df, i64 core);

/* ---- Rust's own (heap_dwarf_rust.c, heap_dwarf_rust_short.c) ---- */

/* is a type or a function of Rust's own library? */
b32 Rust_IsLibrary(DwFile const *df, i64 i);
/* What Rc and Arc lead to: is nobody left who has it, but somebody who may ask (Weak)? Then what was in it is dropped, and its
 * bytes say nothing. *off: where its counts end, before that */
b32 Rust_IsDropped(DwFile *df, i64 core, u8 const *b, u64 size, u64 *off);
/* false: it is no enum, nor of the library, or can't be said */
b32 Rust_Short(ShortIn const *in, i64 core, u8 const *b, u64 size, u32 deep, Short *out);
enum {
    Rust_NoEnum = -1,
    Rust_NotSaid = -2, /* it is one, and which variant can't be told */
};
/* the variant an enum is: its member's entry. *off, *len: where that is said, of a length 0 if it has but one */
i64 Rust_VariantOf(DwFile *df, i64 core, u8 const *b, u64 size, u64 *off, u32 *len);
/* what a type of the library only wraps, Cell<T>, Mutex<T>, and where in it that is; -1: it is another */
i64 Rust_Around(DwFile *df, i64 core, u64 *off);
/* where in a Vec or a VecDeque is for how many it has room; false: it has no such member */
b32 Rust_CapAt(DwFile *df, i64 core, u64 *off);
/* has a struct no names for its fields? *count: how many it has */
b32 Rust_IsTuple(DwFile *df, i64 t, u32 *count);

#endif
