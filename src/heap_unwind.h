#ifndef HEAP_UNWIND_H
#define HEAP_UNWIND_H

#include "base_arena.h"
#include "base_string.h"
#include "base_types.h"

/* Where a function has saved a register, from its file's unwind tables (heap_unwind.c). Addresses are the file's
 * own, not where it is loaded */
typedef struct {
    u64 from, to; /* the code it is of */
    u64 at;       /* its entry in the section */
} UnwindRange;

typedef struct UnwindTables {
    String8 section;     /* .eh_frame */
    u64 address;         /* where it is, as the file has it */
    UnwindRange *ranges; /* by `from` */
    u32 count;
} UnwindTables;

UnwindTables Unwind_Read(Arena *arena, String8 section, u64 address);
/* where the function around pc has saved the register (its DWARF number) by the time it is at pc: *offset from the
 * canonical frame address (below it: negative). false: not saved there, or not said */
b32 Unwind_Saved(UnwindTables const *tables, u64 pc, u32 reg, i64 *offset);
/* the same of the address it returns to */
b32 Unwind_Returns(UnwindTables const *tables, u64 pc, i64 *offset);
/* the canonical frame address at pc, where the caller's frame begins: so much above what a register has there (its DWARF
 * number: the stack pointer's, or the frame pointer's). false: not said, or in another way */
b32 Unwind_Canonical(UnwindTables const *tables, u64 pc, u32 *reg, i64 *offset);
/* where the function around pc begins, by the file's own word also if it has no symbols. false: none is known to be there */
b32 Unwind_Function(UnwindTables const *tables, u64 pc, u64 *from);

#endif
