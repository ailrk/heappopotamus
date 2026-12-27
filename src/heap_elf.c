/*
 * An ELF file read: what others ask of it by a section's name. See heap_elf.h for what may be wrong with one.
 */

#define _GNU_SOURCE
#include "heap_elf.h"
#include "os.h"

#include <elf.h>
#include <string.h>
#include <unistd.h>
#include <zlib.h>

#define INFLATED_MAX (1ull << 31)

/* is [at, at + size) in the file? */
internal b32 elf_has(ElfFile const *file, u64 at, u64 size) {
    return at <= file->bytes.size && size <= file->bytes.size - at;
}

/* what was read, if it is such a file, where its headers can be read in place */
internal ElfFile elf_made(Arena *arena, String8 bytes) {
    if (bytes.size < sizeof(Elf64_Ehdr) || !MemMatch(bytes.str, ELFMAG, SELFMAG) || bytes.str[EI_CLASS] != ELFCLASS64)
        return (ElfFile){ 0 };
    if ((usize)bytes.str & 15) {
        u8 *aligned = (u8 *)ArenaPushAligned(arena, bytes.size, 16);
        MemCopy(aligned, bytes.str, bytes.size);
        bytes.str = aligned;
    }
    return (ElfFile){ bytes };
}

ElfFile Elf_ReadPath(Arena *arena, String8 path) {
    return elf_made(arena, OS_FileRead(arena, path));
}

ElfFile Elf_ReadAndClose(Arena *arena, int fd) {
    if (fd < 0)
        return (ElfFile){ 0 };
    String8 bytes = OS_ReadAll(arena, fd);
    close(fd);
    return elf_made(arena, bytes);
}

/* its sections' headers, *count of them; 0 if there are none, or they are not all in the file */
internal Elf64_Shdr const *elf_sections(ElfFile const *file, u32 *count) {
    *count = 0;
    if (!file->bytes.size)
        return 0;
    Elf64_Ehdr const *eh = (Elf64_Ehdr const *)file->bytes.str;
    if ((eh->e_shoff & 7) || !elf_has(file, eh->e_shoff, (u64)eh->e_shnum * sizeof(Elf64_Shdr)))
        return 0;
    *count = eh->e_shnum;
    return (Elf64_Shdr const *)(file->bytes.str + eh->e_shoff);
}

/* a name in a section of names; empty if it isn't whole in it */
internal String8 elf_name(ElfFile const *file, Elf64_Shdr const *names, u64 at) {
    if (!elf_has(file, names->sh_offset, names->sh_size) || at >= names->sh_size)
        return Str8(0, 0);
    char const *text = (char const *)file->bytes.str + names->sh_offset + at;
    usize room = names->sh_size - at, size = strnlen(text, room);
    return size < room ? Str8((u8 *)text, size) : Str8(0, 0);
}

b32 Elf_NextSection(ElfFile const *file, u32 *at, String8 *name) {
    u32 count;
    Elf64_Shdr const *all = elf_sections(file, &count);
    u32 names = all ? ((Elf64_Ehdr const *)file->bytes.str)->e_shstrndx : 0;
    if (names >= count || *at >= count)
        return b_false;
    *name = elf_name(file, &all[names], all[*at].sh_name);
    ++*at;
    return b_true;
}

/* the header of the section of that name; 0 if there is none */
internal Elf64_Shdr const *elf_section_header(ElfFile const *file, char const *name) {
    u32 count, at = 0;
    Elf64_Shdr const *all = elf_sections(file, &count);
    String8 its, wanted = Str8C(name);
    while (Elf_NextSection(file, &at, &its))
        if (Str8Match(its, wanted))
            return &all[at - 1];
    return 0;
}

b32 Elf_NextSymbol(ElfSymbols *it) {
    u32 count;
    Elf64_Shdr const *all = elf_sections(it->file, &count);
    for (; it->section < count; it->section++, it->next = 0) {
        Elf64_Shdr const *of = &all[it->section];
        if ((of->sh_type != SHT_SYMTAB && of->sh_type != SHT_DYNSYM) || of->sh_link >= count ||
            !elf_has(it->file, of->sh_offset, of->sh_size))
            continue;
        while (it->next < of->sh_size / sizeof(Elf64_Sym)) {
            Elf64_Sym sym;
            MemCopy(&sym, it->file->bytes.str + of->sh_offset + it->next++ * sizeof(sym), sizeof(sym));
            it->name = elf_name(it->file, &all[of->sh_link], sym.st_name);
            if (!sym.st_value || !it->name.size)
                continue;
            it->value = sym.st_value;
            it->size = sym.st_size;
            it->is_function = ELF64_ST_TYPE(sym.st_info) == STT_FUNC;
            return b_true;
        }
    }
    return b_false;
}

b32 Elf_Fixed(ElfFile const *file) {
    return file->bytes.size && ((Elf64_Ehdr const *)file->bytes.str)->e_type == ET_EXEC;
}

u64 Elf_SectionAddress(ElfFile const *file, char const *name) {
    Elf64_Shdr const *section = elf_section_header(file, name);
    return section ? section->sh_addr : 0;
}

String8 Elf_Section(Arena *arena, ElfFile const *file, char const *name) {
    Elf64_Shdr const *section = elf_section_header(file, name);
    if (!section || section->sh_type == SHT_NOBITS || !elf_has(file, section->sh_offset, section->sh_size))
        return Str8(0, 0);
    String8 raw = Str8(file->bytes.str + section->sh_offset, section->sh_size);
    if (!(section->sh_flags & SHF_COMPRESSED))
        return raw;
    Elf64_Chdr head;
    if (raw.size < sizeof(head))
        return Str8(0, 0);
    MemCopy(&head, raw.str, sizeof(head));
    if (head.ch_type != ELFCOMPRESS_ZLIB || head.ch_size > INFLATED_MAX)
        return Str8(0, 0); /* (zstd: not read) */
    u8 *out = PushArrayNoZero(arena, u8, head.ch_size + 1);
    uLongf size = (uLongf)head.ch_size;
    uLong packed = (uLong)(raw.size - sizeof(head));
    b32 whole = uncompress(out, &size, raw.str + sizeof(head), packed) == Z_OK && size == head.ch_size;
    return whole ? Str8(out, size) : Str8(0, 0);
}
