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

/* the header of the section of that name; 0 if there is none */
internal Elf64_Shdr const *elf_section_header(ElfFile const *file, char const *name) {
    if (!file->bytes.size)
        return 0;
    Elf64_Ehdr const *eh = (Elf64_Ehdr const *)file->bytes.str;
    if ((eh->e_shoff & 7) || !elf_has(file, eh->e_shoff, (u64)eh->e_shnum * sizeof(Elf64_Shdr)) ||
        eh->e_shstrndx >= eh->e_shnum)
        return 0;
    Elf64_Shdr const *all = (Elf64_Shdr const *)(file->bytes.str + eh->e_shoff), *names = &all[eh->e_shstrndx];
    if (!elf_has(file, names->sh_offset, names->sh_size))
        return 0;
    String8 texts = Str8(file->bytes.str + names->sh_offset, names->sh_size), wanted = Str8C(name);
    for (u32 i = 0; i < eh->e_shnum; i++) {
        String8 its = Str8Skip(texts, Min((u64)all[i].sh_name, texts.size));
        /* (with the 0 at its end) */
        if (its.size > wanted.size && !its.str[wanted.size] && Str8HasPrefix(its, wanted))
            return &all[i];
    }
    return 0;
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
