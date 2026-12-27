#ifndef HEAP_LINES_H
#define HEAP_LINES_H

#include "base_arena.h"
#include "base_string.h"
#include "base_types.h"

/* Line numbers from debug info (heap_lines.c). `unit` is where a unit's table begins in .debug_line (its
 * DW_AT_stmt_list), unit_dir the directory it was compiled in. A path is as the compiler had it: the file
 * may be elsewhere now, or gone */
typedef struct {
    String8 line, line_str; /* .debug_line, .debug_line_str (empty before DWARF 5) */
} LineSections;

/* the file of a number a declaration gives (DW_AT_decl_file); empty if there is none such */
String8 Lines_File(LineSections const *sections, u64 unit, String8 unit_dir, u64 file, Arena *arena);
/* the file and line an address (the file's own, not where it is loaded) was compiled from */
b32 Lines_At(LineSections const *sections, u64 unit, String8 unit_dir, u64 address, Arena *arena, String8 *path,
             u32 *line);

#endif
