#ifndef HEAP_ELF_H
#define HEAP_ELF_H

#include "base_arena.h"
#include "base_string.h"
#include "base_types.h"

/* A program's file (a library's, a runtime's), read whole and looked into (heap_elf.c). It may be any file: cut short,
 * made anew while it is read, or meant to do harm. What is said of it is within what was read of it, or empty */
typedef struct {
    String8 bytes; /* aligned as its headers want; empty: it is no ELF file of 64 bits, or could not be read */
} ElfFile;

/* by its path: a file nobody runs yet */
ElfFile Elf_ReadPath(Arena *arena, String8 path);
/* and a program's own, opened for it (Proc_OpenFile); -1: an empty one. The descriptor is closed */
ElfFile Elf_ReadAndClose(Arena *arena, int fd);

/* a section by its name (".debug_info"): its bytes, one that is compressed with zlib inflated into the arena; empty if
 * there is none such, or it is not in the file */
String8 Elf_Section(Arena *arena, ElfFile const *file, char const *name);
/* its sections' names, one after another: *at 0 to begin with; false: that was the last */
b32 Elf_NextSection(ElfFile const *file, u32 *at, String8 *name);

/* its symbols, .symtab's and .dynsym's both, one after another: begun as { .file = ... }; false: that was the last */
typedef struct {
    ElfFile const *file;
    u32 section;
    u64 next;
    String8 name; /* what was found: never empty */
    u64 value, size;
    b32 is_function;
} ElfSymbols;
b32 Elf_NextSymbol(ElfSymbols *it);
/* it lies where its addresses say, and not anywhere (ET_EXEC) */
b32 Elf_Fixed(ElfFile const *file);

/* where it is in the program's memory, as the file has it; 0 if in none */
u64 Elf_SectionAddress(ElfFile const *file, char const *name);

#endif
