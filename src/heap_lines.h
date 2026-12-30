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

/* the same of a whole table, for who asks often: each stretch of addresses with its line (0: the compiler's own, of none) and its
 * file's number, by address; and all files by their number, those that aren't there empty */
#define LINE_FILES (1u << 16) /* at most */
typedef struct {
    u64 low, high;
    u32 file, line;
} LineStretch;
LineStretch *Lines_All(LineSections const *sections, u64 unit, Arena *arena, u32 *count);
String8 *Lines_Files(LineSections const *sections, u64 unit, String8 unit_dir, Arena *arena, u32 *count);

#endif
