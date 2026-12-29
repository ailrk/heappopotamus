/*
 * An ELF file read: what others ask of it by a section's name. See heap_elf.h for what may be wrong with one.
 */

#define _GNU_SOURCE
#include "heap_elf.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#define INFLATED_MAX (1ull << 31)

/* is [at, at + size) in the file? */
internal b32 elf_has(ElfFile const *file, u64 at, u64 size) {
    return at <= file->size && size <= file->size - at;
}

/* a part of it, aligned as any header wants, and a 0 after it; empty if it isn't in the file, or no longer */
internal String8 elf_read(Arena *arena, ElfFile const *file, u64 at, u64 size) {
    if (!size || !elf_has(file, at, size))
        return Str8(0, 0);
    ArenaTemp before = ArenaTempBegin(arena);
    u8 *to = (u8 *)ArenaPushAligned(arena, size + 1, 16);
    for (u64 got = 0; got < size;) {
        ssize_t n = pread(file->fd, to + got, size - got, (off_t)(at + got));
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0) {
            ArenaTempEnd(before);
            return Str8(0, 0);
        }
        got += (u64)n;
    }
    to[size] = 0;
    return Str8(to, size);
}

/* a section's bytes as they are in the file */
internal String8 elf_raw(Arena *arena, ElfFile const *file, Elf64_Shdr const *section) {
    return section->sh_type == SHT_NOBITS ? Str8(0, 0) : elf_read(arena, file, section->sh_offset, section->sh_size);
}

ElfFile Elf_Open(Arena *arena, int fd) {
    ElfFile file = { .arena = arena, .fd = fd };
    struct stat is;
    if (fd >= 0 && fstat(fd, &is) == 0 && S_ISREG(is.st_mode))
        file.size = (u64)is.st_size;
    String8 head = elf_read(arena, &file, 0, sizeof(Elf64_Ehdr));
    if (!head.size || !MemMatch(head.str, ELFMAG, SELFMAG) || head.str[EI_CLASS] != ELFCLASS64) {
        Elf_Close(&file);
        return file;
    }
    file.there = b_true;
    MemCopy(&file.head, head.str, sizeof(file.head));
    String8 all = elf_read(arena, &file, file.head.e_shoff, (u64)file.head.e_shnum * sizeof(Elf64_Shdr));
    if (all.size) {
        file.sections = (Elf64_Shdr const *)all.str;
        file.section_count = file.head.e_shnum;
        if (file.head.e_shstrndx < file.section_count)
            file.names = elf_raw(arena, &file, &file.sections[file.head.e_shstrndx]);
    }
    return file;
}

ElfFile Elf_OpenPath(Arena *arena, String8 path) {
    ArenaTemp t = ScratchGet(&arena, 1);
    /* (not waiting: a path may be a pipe) */
    int fd = open(Str8CStr(t.arena, path), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    ScratchRelease(t);
    return Elf_Open(arena, fd);
}

void Elf_Close(ElfFile *file) {
    if (file->fd >= 0)
        close(file->fd);
    *file = (ElfFile){ .fd = -1 };
}

/* a name among names; empty if it isn't whole in them */
internal String8 elf_name(String8 names, u64 at) {
    if (at >= names.size)
        return Str8(0, 0);
    usize room = names.size - at, size = strnlen((char const *)names.str + at, room);
    return size < room ? Str8(names.str + at, size) : Str8(0, 0);
}

b32 Elf_NextSection(ElfFile const *file, u32 *at, String8 *name) {
    if (!file->names.size || *at >= file->section_count)
        return b_false;
    *name = elf_name(file->names, file->sections[*at].sh_name);
    ++*at;
    return b_true;
}

/* the header of the section of that name; 0 if there is none */
internal Elf64_Shdr const *elf_section_header(ElfFile const *file, char const *name) {
    u32 at = 0;
    String8 its, wanted = Str8C(name);
    while (Elf_NextSection(file, &at, &its))
        if (Str8Match(its, wanted))
            return &file->sections[at - 1];
    return 0;
}

/* the next table of symbols, .symtab and then .dynsym (a file has one of each); false: there is none left */
internal b32 elf_next_table(ElfSymbols *it) {
    ElfFile const *file = it->file;
    while (it->tables < 2) {
        u32 type = it->tables++ ? SHT_DYNSYM : SHT_SYMTAB;
        for (u32 i = 0; i < file->section_count; i++) {
            Elf64_Shdr const *of = &file->sections[i];
            if (of->sh_type != type || of->sh_link >= file->section_count)
                continue;
            it->all = elf_raw(file->arena, file, of);
            it->names = elf_raw(file->arena, file, &file->sections[of->sh_link]);
            it->next = 0;
            if (it->either)
                it->tables = 2;
            return b_true;
        }
    }
    return b_false;
}

ElfSymbols Elf_Symbols(ElfFile const *file, b32 either) {
    ElfSymbols it = { .file = file, .either = either };
    elf_next_table(&it);
    return it;
}

b32 Elf_NextSymbol(ElfSymbols *it) {
    do {
        while (it->next < it->all.size / sizeof(Elf64_Sym)) {
            Elf64_Sym const *sym = (Elf64_Sym const *)it->all.str + it->next++;
            it->name = elf_name(it->names, sym->st_name);
            if (!sym->st_value || !it->name.size)
                continue;
            it->value = sym->st_value;
            it->size = sym->st_size;
            it->type = ELF64_ST_TYPE(sym->st_info);
            return b_true;
        }
    } while (elf_next_table(it));
    return b_false;
}

b32 Elf_Fixed(ElfFile const *file) {
    return file->there && file->head.e_type == ET_EXEC;
}

Elf64_Phdr const *Elf_Segments(Arena *arena, ElfFile const *file, u32 *count) {
    String8 all = elf_read(arena, file, file->head.e_phoff, (u64)file->head.e_phnum * sizeof(Elf64_Phdr));
    *count = (u32)(all.size / sizeof(Elf64_Phdr));
    return (Elf64_Phdr const *)all.str;
}

u64 Elf_SectionAddress(ElfFile const *file, char const *name) {
    Elf64_Shdr const *section = elf_section_header(file, name);
    return section ? section->sh_addr : 0;
}

b32 Elf_HasSection(ElfFile const *file, char const *name) {
    Elf64_Shdr const *section = elf_section_header(file, name);
    return section && section->sh_type != SHT_NOBITS && section->sh_size &&
           elf_has(file, section->sh_offset, section->sh_size);
}

/* a compressed section's bytes, as they were */
internal String8 elf_inflated(Arena *arena, String8 raw) {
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

String8 Elf_Section(Arena *arena, ElfFile const *file, char const *name) {
    Elf64_Shdr const *section = elf_section_header(file, name);
    if (!section || !(section->sh_flags & SHF_COMPRESSED))
        return section ? elf_raw(arena, file, section) : Str8(0, 0);
    ArenaTemp t = ScratchGet(&arena, 1);
    String8 out = elf_inflated(arena, elf_raw(t.arena, file, section));
    ScratchRelease(t);
    return out;
}
