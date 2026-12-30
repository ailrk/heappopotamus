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
#include <zstd.h>

#define INFLATED_MAX (1ull << 31)
#define SUMMED_MAX   GB(4) /* a bigger file isn't read through for its checksum: it may be sparse, and no end to it */
#ifndef DEBUG_ROOT         /* (tests/run.sh builds it with another) */
#define DEBUG_ROOT "/usr/lib/debug"
#endif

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
    b32 zstd = head.ch_type == ELFCOMPRESS_ZSTD;
    if ((!zstd && head.ch_type != ELFCOMPRESS_ZLIB) || head.ch_size > INFLATED_MAX)
        return Str8(0, 0);
    u8 *out = PushArrayNoZero(arena, u8, head.ch_size + 1);
    u8 const *packed = raw.str + sizeof(head);
    usize packed_size = raw.size - sizeof(head);
    uLongf size = (uLongf)head.ch_size;
    b32 whole;
    if (zstd) {
        size = ZSTD_decompress(out, head.ch_size, packed, packed_size);
        whole = !ZSTD_isError(size);
    } else {
        whole = uncompress(out, &size, packed, (uLong)packed_size) == Z_OK;
    }
    return whole && size == head.ch_size ? Str8(out, size) : Str8(0, 0);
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

u64 Elf_SectionSize(ElfFile const *file, char const *name) {
    if (!Elf_HasSection(file, name))
        return 0;
    Elf64_Shdr const *section = elf_section_header(file, name);
    if (!(section->sh_flags & SHF_COMPRESSED))
        return section->sh_size;
    ArenaTemp t = ScratchGet(0, 0);
    String8 head = elf_read(t.arena, file, section->sh_offset, sizeof(Elf64_Chdr));
    u64 size = head.size ? ((Elf64_Chdr const *)head.str)->ch_size : 0;
    ScratchRelease(t);
    return size;
}

/* what its linker called it by, a hash of all it has; empty if it didn't */
internal String8 elf_build_id(Arena *arena, ElfFile const *file) {
    enum {
        HEAD = 16 /* the sizes of the name and of the id, the kind (3), "GNU" */
    };
    String8 note = Elf_Section(arena, file, ".note.gnu.build-id");
    if (note.size < HEAD || GetLE(note.str, 4) != 4 || GetLE(note.str + 8, 4) != 3 ||
        !MemMatch(note.str + 12, "GNU", 4))
        return Str8(0, 0);
    u64 size = GetLE(note.str + 4, 4);
    return size && size <= note.size - HEAD ? Str8(note.str + HEAD, size) : Str8(0, 0);
}

/* the checksum that .gnu_debuglink has of the other file */
internal u32 elf_checksum(Arena *arena, ElfFile const *file) {
    ArenaTemp t = ScratchGet(&arena, 1);
    usize piece = MB(1);
    u8 *bytes = PushArrayNoZero(t.arena, u8, piece);
    uLong sum = crc32(0, 0, 0);
    ssize_t n;
    for (u64 at = 0; (n = pread(file->fd, bytes, piece, (off_t)at)) > 0; at += (u64)n)
        sum = crc32(sum, bytes, (uInt)n);
    ScratchRelease(t);
    return (u32)sum;
}

/* the file at `path`, if it is the one that belongs to an id, or has the checksum where there is no id to go by */
internal ElfFile elf_if_its(Arena *arena, String8 path, String8 id, u32 const *sum) {
    ElfFile file = Elf_OpenPath(arena, path);
    String8 its = elf_build_id(arena, &file);
    b32 right =
        id.size && its.size ? Str8Match(id, its) : sum && file.size <= SUMMED_MAX && elf_checksum(arena, &file) == *sum;
    if (file.there && !right)
        Elf_Close(&file);
    return file;
}

ElfFile Elf_Beside(Arena *arena, ElfFile const *file, String8 root, String8 path) {
    ElfFile found = { .fd = -1 };
    String8 id = elf_build_id(arena, file);
    if (id.size > 1) {
        String8 rest = Str8(PushArrayNoZero(arena, u8, id.size * 2), id.size * 2 - 2);
        for (usize i = 2; i < id.size * 2; i++)
            rest.str[i - 2] = (u8) "0123456789abcdef"[id.str[i / 2] >> (i & 1 ? 0 : 4) & 15];
        String8 its =
            Str8F(arena, "%.*s%s/.build-id/%02x/%.*s.debug", Str8Expand(root), DEBUG_ROOT, id.str[0], Str8Expand(rest));
        found = elf_if_its(arena, its, id, 0);
    }
    /* its name, a 0, up to a multiple of 4, and the checksum */
    String8 link = Elf_Section(arena, file, ".gnu_debuglink"), name = elf_name(link, 0);
    u64 sum_at = AlignUpPow2(name.size + 1, 4);
    if (found.there || !name.size || sum_at + 4 > link.size || Str8FindByte(name, '/') != STR8_NOT_FOUND)
        return found;
    u32 sum = (u32)GetLE(link.str + sum_at, 4);
    String8 dir = Str8Prefix(path, path.size - Str8PathBase(path).size); /* with its slash */
    String8 const tries[] = {
        Str8F(arena, "%.*s%.*s%.*s", Str8Expand(root), Str8Expand(dir), Str8Expand(name)),
        Str8F(arena, "%.*s%.*s.debug/%.*s", Str8Expand(root), Str8Expand(dir), Str8Expand(name)),
        Str8F(arena, "%.*s%s%.*s%.*s", Str8Expand(root), DEBUG_ROOT, Str8Expand(dir), Str8Expand(name)),
    };
    for (u32 i = 0; i < ArrayCount(tries) && !found.there; i++)
        found = elf_if_its(arena, tries[i], id, &sum);
    return found;
}

ElfFile Elf_Common(Arena *arena, ElfFile const *file, String8 root) {
    /* its path, a 0, its build id. The path may be from where the file itself is, behind all links to it */
    String8 link = Elf_Section(arena, file, ".gnu_debugaltlink"), path = elf_name(link, 0);
    if (!path.size)
        return (ElfFile){ .fd = -1 };
    if (path.str[0] != '/') {
        usize room = KB(4);
        u8 *is = PushArrayNoZero(arena, u8, room);
        ssize_t n = readlink(Str8CStr(arena, Str8F(arena, "/proc/self/fd/%d", file->fd)), (char *)is, room);
        String8 its = Str8(is, n > 0 ? (usize)n : 0);
        path =
            Str8F(arena, "%.*s%.*s", Str8Expand(Str8Prefix(its, its.size - Str8PathBase(its).size)), Str8Expand(path));
    }
    path = Str8F(arena, "%.*s%.*s", Str8Expand(root), Str8Expand(path));
    return elf_if_its(arena, path, Str8Skip(link, elf_name(link, 0).size + 1), 0);
}
