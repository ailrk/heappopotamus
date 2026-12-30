#ifndef HEAP_ELF_H
#define HEAP_ELF_H

#include "base_arena.h"
#include "base_string.h"
#include "base_types.h"

#include <elf.h>

/* A program's file (a library's, a runtime's), open, and looked into (heap_elf.c): its headers are read at once, a section
 * when it is asked for, for such a file can have hundreds of megabytes. It may be any file: cut short, made anew while it is
 * read (so it is read and never mapped: a page that is gone from a mapped file ends who touches it), or meant to do harm.
 * What is said of it is within what was read of it, or empty */
typedef struct {
    Arena *arena; /* its headers are in it, and the symbols asked for */
    int fd;       /* only if there is one: Elf_Close */
    b32 there;    /* false: it is no ELF file of 64 bits, or could not be read. All that is asked of it is empty */
    u64 size;
    Elf64_Ehdr head;
    Elf64_Shdr const *sections; /* none if they are not all in the file */
    u32 section_count;
    String8 names; /* the sections' */
} ElfFile;

/* by its path: a file nobody runs yet */
ElfFile Elf_OpenPath(Arena *arena, String8 path);
/* and a program's own, opened for it (Proc_OpenFile), the descriptor being the ElfFile's from now on; -1: none */
ElfFile Elf_Open(Arena *arena, int fd);
void Elf_Close(ElfFile *file);
/* What was taken out of the file at `path` and stands beside it (its debug info, all of its symbols), as debug packages and `objcopy
 * --only-keep-debug` make it: where gdb looks, by the file's build id and by the name it says itself. Nothing is fetched. Only if it
 * is this very file's, by its build id or its checksum; there: false, if none is. root: what stands before all paths, as
 * /proc/PID/root for the files as that program sees them */
ElfFile Elf_Beside(Arena *arena, ElfFile const *file, String8 root, String8 path);
/* the file with the debug info that a package's programs have in common (.gnu_debugaltlink, as dwz makes it); there: false, if it
 * says none, or that isn't there. root: as above */
ElfFile Elf_Common(Arena *arena, ElfFile const *file, String8 root);

/* a section by its name (".debug_info"): its bytes, read into the arena, one that is compressed (zlib or zstd) inflated;
 * empty if there is none such, or it is not in the file */
String8 Elf_Section(Arena *arena, ElfFile const *file, char const *name);
/* how many bytes that would be, without reading them; 0 if there is none such */
u64 Elf_SectionSize(ElfFile const *file, char const *name);
/* is there one with anything in it? */
b32 Elf_HasSection(ElfFile const *file, char const *name);
/* its sections' names, one after another: *at 0 to begin with; false: that was the last */
b32 Elf_NextSection(ElfFile const *file, u32 *at, String8 *name);
/* where it is in the program's memory, as the file has it; 0 if in none */
u64 Elf_SectionAddress(ElfFile const *file, char const *name);
/* its segments' headers, *count of them */
Elf64_Phdr const *Elf_Segments(Arena *arena, ElfFile const *file, u32 *count);

/* its symbols, .symtab's and then .dynsym's, one after another: begun by Elf_Symbols, which reads the first table (a
 * copy of what it gives goes over the same bytes again); false: that was the last */
typedef struct {
    ElfFile const *file;
    b32 either;         /* .dynsym's only if there is no .symtab: it says the same again */
    u32 tables;         /* looked at so far */
    String8 all, names; /* the table's at hand */
    u64 next;
    String8 name; /* what was found: never empty */
    u64 value, size;
    u32 type; /* STT_FUNC, STT_OBJECT, ... */
} ElfSymbols;
ElfSymbols Elf_Symbols(ElfFile const *file, b32 either);
b32 Elf_NextSymbol(ElfSymbols *it);
/* it lies where its addresses say, and not anywhere (ET_EXEC) */
b32 Elf_Fixed(ElfFile const *file);

#endif
