#ifndef HEAP_DWARF_H
#define HEAP_DWARF_H

/*
 * What the files that read debug info (heap_dwarf*.c) share. Not for the rest of heappopotamus: heap.h has what they
 * answer to others.
 */

#include "heap_lines.h"
#include "heap_rt.h"
#include "heap_unwind.h"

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
    T_struct = 0x13,
    T_function = 0x15, /* the type of one (subroutine_type) */
    T_typedef = 0x16,
    T_union = 0x17,
    T_inheritance = 0x1c,
    T_inlined = 0x1d,
    T_subrange = 0x21,
    T_base = 0x24,
    T_const = 0x26,
    T_enumerator = 0x28,
    T_subprogram = 0x2e,
    T_variable = 0x34,
    T_volatile = 0x35,
    T_restrict = 0x37,
    T_rvalue_ref = 0x42,
    T_atomic = 0x47,
};

typedef struct {
    u32 off; /* in .debug_info */
    u16 tag;
    u8 depth;
    u8 decl; /* a declaration only (an incomplete struct) */
    u8 c;    /* in a C unit: its structs are "struct X" (C++'s, Rust's are "X") */
    String8 name;
    u32 type;   /* its type's offset; 0 none */
    u32 origin; /* abstract_origin or specification's offset */
    u64 size;   /* byte_size; ~0 none */
    i64 value; /* a type's: Go's own description of it (go_type), -1 none; a member's offset (-1 none, a bit field too); a subrange's count; an enumerator's value */
    u64 low, high, addr; /* a function's range; a global's address */
    u32 encoding;
    u8 loc; /* where it is: a function's frame base (L_cfa, L_fp); a variable's place from it (L_frame: value) */
    u32 decl_file, decl_line; /* where it is declared: the file's number in its unit's table; line 0: not said */
} Die;

/* a compilation unit: where its line table begins (~0: it has none), and the directory it was compiled in */
typedef struct {
    u32 off; /* in .debug_info */
    u64 lines;
    String8 dir;
} Unit;

enum {
    L_none,
    L_cfa,     /* the frame base is the canonical frame address (GCC's) */
    L_fp,      /* ... the frame pointer (clang's) */
    L_frame,   /* a variable at the frame base and an offset (DW_OP_fbreg), the offset in value */
    L_closure, /* one that a Go closure holds (DW_AT_go_closure_offset), its offset in value */
};

/* a type a reader can pick, and its size, worked out once */
typedef struct {
    u32 die;
    u64 size;
} PickType;

typedef struct {
    String8 path;
    Die *dies;
    u32 count;
    u32 *fns; /* the functions with a range, by low */
    u32 fn_count;
    u32 *globals; /* the variables with an address */
    u32 global_count;
    Unit *units; /* by off */
    u32 unit_count;
    LineSections lines; /* read when a line is first asked for (lines_read) */
    b32 lines_read;
    PickType *types; /* those a reader can pick from, by name, each once (dw_types); 0: not looked for yet */
    u32 type_count;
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
    RtCache typed;  /* a chunk's address -> what it was typed: (file << 48) | (count << 32) | die */
    RtCache inside; /* addresses inside chunks followed from (once each) */
    u64 walked_ms;  /* when the chunks were last typed by pointers (not again for a while) */
    /* the files' unwind tables, each read when a frame of its code is first asked for (Dwarf_FrameBase) */
    String8 unwind_path[DW_FILES];
    UnwindTables unwind[DW_FILES];
    u32 unwind_count;
    Choice *choices;
    u32 choice_count, choice_cap;
} DwState;

/* ---- a file, read (heap_dwarf_read.c) ---- */

/* where a section is in the program's memory, as the file has it; 0 if it is in none, or there is none such */
u64 Elf_SectionAddress(String8 f, char const *name);
/* a section of a file, by name; one compressed with zlib (a distribution's) inflated into the arena */
String8 Elf_Section(Arena *arena, String8 f, char const *name);
/* a file's .debug_info, what is kept of it; false if it has none (or not readable) */
b32 Dw_Read(Arena *a, String8 path, DwFile *df);

/* ---- its types (heap_dwarf_types.c) ---- */

/* An entry is named by its place in DwFile.dies; -1: none. A type is an entry: the one its offset says (Die.type) */
i64 Dw_At(DwFile *df, u32 off);
/* a type with its typedefs and qualifiers seen through */
i64 Dw_Strip(DwFile *df, i64 i);
/* an array's element count: its subranges' counts multiplied (0 if not known) */
u64 Dw_Count(DwFile *df, i64 i);
/* a type's size in bytes; 0 if not known */
u64 Dw_Size(DwFile *df, i64 i);
/* as the source calls it: `struct node`, `char *`, `int[2][3]` */
String8 Dw_Name(Arena *arena, DwFile *df, i64 i);

/* ---- what is kept of the program's files (heap_dwarf.c) ---- */

/* the function (its DIE) a file address is in: the narrowest range holding it */
i64 Dw_Function(DwFile *df, u64 vaddr);
/* what is kept of a program, as long as it is read */
DwState *Dw_State(Proc *p);
/* a file's debug info, read the first time it is asked for; 0: it has none */
DwFile *Dw_File(Proc *p, DwState *s, String8 path);
/* what the places of a function's variables count from, in the frame with this frame pointer, at pc */
b32 Dw_FrameBase(Proc *p, Mappings maps, DwFile *df, i64 fn, u64 pc, u64 fp, u64 *base);
/* a variable's type: its own, or that of what it is an instance of (inlined) */
i64 Dw_VarType(DwFile *df, Die *v);

/* ---- which type a chunk is of (heap_dwarf_find.c) ---- */

/* the chunk an address is in, if one holds it: its index */
i64 Dw_ChunkHolding(Chunk const *chunks, u32 n, u64 addr);
/* a chunk's type, and in which file's debug info; that many of it, one after another; -1 if not known */
i64 Dw_ChunkType(Proc *p, Mappings maps, Chunk const *c, u64 site_pc, Chunk const *chunks, u32 nchunks, Arena *arena,
                 DwFile **file, u64 *how_many, b32 *chosen);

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
} OpenGroup;

typedef struct {
    Proc *p;
    DwFile *df;
    Arena *arena;
    PageView const *pg;
    RtFields f;
    /* the same fields in parts, if asked for (typed): for the editor's panel */
    b32 typed;
    TypedField *parts;
    u32 part_count, part_cap;
    u32 decl_line;       /* of the struct's own member the field is in */
    Chunk const *chunks; /* to follow a pointer into, one step (0: none is followed) */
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
} Emit;

#define NO_FIELD (~0u)

/* a field as a note, for a page: a runtime's plugin says its own so (Rt_FieldAdd) */
void Dw_EmitAdd(Emit *e, u64 off, u32 len, String8 note);
/* n chars at off (b: the `len` of them that were read), in parts: a text, to be written as one if all of it is shown */
void Dw_EmitLetters(Emit *e, u8 const *b, u64 off, u64 n, u64 len, String8 path);
/* the fields of a type at off, all that are in it, called `path` and what they are in it */
void Dw_EmitType(Emit *e, i64 t, u64 off, String8 path, u32 depth);

#endif
