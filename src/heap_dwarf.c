/*
 * Debug info (DWARF 4 and 5): what a chunk of a program built with it is.
 *
 * A chunk from malloc says nothing of its type; the code that allocated it
 * does: `Node *n = malloc(sizeof *n)` declares a pointer whose pointee is as
 * big as the chunk. So a chunk is typed by its allocation site's function (a
 * return address in it, its call site's): of the pointers declared in it, the
 * one type of the chunk's size (or dividing it: an array). And by a typed
 * pointer to it, followed from the program's globals from chunk to chunk; that
 * goes before a guess by the size. Its fields then by the type's members: integers, floats,
 * enums, text, pointers (to what), structs within.
 *
 * Each file's .debug_info is read once (heap_dwarf_read.c), keeping only what this needs: the
 * functions with their ranges, the variables, the types and their members (heap_dwarf_types.c), and
 * where each was declared. The lines themselves are heap_lines.c's to read. Which type a chunk is of is found in
 * heap_dwarf_find.c, or picked by the reader (heap_dwarf_pick.c); what its bytes are by that type is said in
 * heap_dwarf_say.c. Here is what is kept of a program's files, and the answers of heap.h.
 */

#define _GNU_SOURCE
#include "heap_dwarf.h"
#include "arch.h"
#include "heap_unwind.h"

i64 Dw_Function(DwFile *df, u64 vaddr) {
    u32 lo = 0, hi = df->fn_count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (df->dies[df->fns[mid]].low <= vaddr)
            lo = mid + 1;
        else
            hi = mid;
    }
    i64 best = -1;
    for (u32 k = lo; k-- > 0 && k + 64 >= lo;) {
        Die *d = &df->dies[df->fns[k]];
        if (vaddr >= d->low && vaddr < d->high &&
            (best < 0 || d->high - d->low < df->dies[best].high - df->dies[best].low))
            best = df->fns[k];
    }
    return best;
}

b32 Dw_Elsewhere(DwFile const *df, i64 i, u64 vaddr) {
    Die const *d = &df->dies[i];
    if (d->tag != T_inlined && (d->tag != T_lexical || !d->high))
        return b_false;
    for (u64 at = d->low; at < d->low + d->high; at++)
        if (vaddr >= df->pieces[at].low && vaddr < df->pieces[at].high)
            return b_false;
    return b_true;
}

u32 Dw_ScopesAsPut(DwFile *df, i64 fn, u64 vaddr, i64 *out, u32 most) {
    i64 in[SCOPES_DEEP];
    u32 deep = 0, count = 0;
    in[deep++] = fn;
    /* (one in another comes after it, and is deeper) */
    for (u32 k = (u32)fn + 1; k < df->count && df->dies[k].depth > df->dies[fn].depth && deep < ArrayCount(in); k++) {
        Die *d = &df->dies[k];
        if (d->tag != T_inlined)
            continue;
        if (!Dw_Elsewhere(df, k, vaddr))
            in[deep++] = k;
        else
            while (k + 1 < df->count && df->dies[k + 1].depth > d->depth)
                k++;
    }
    while (deep && count < most)
        out[count++] = in[--deep];
    return count;
}

u32 Dw_Scopes(DwFile *df, i64 fn, u64 vaddr, i64 *out, u32 most) {
    u32 count = Dw_ScopesAsPut(df, fn, vaddr, out, most);
    /* what is said of it once, for all places it was put into: all that it declares is there */
    for (u32 i = 0; i < count; i++)
        out[i] = Dw_Origin(df, out[i]);
    return count;
}

DwState *Dw_State(Proc *p) {
    b32 fresh;
    DwState *s = Rt_Kept(p, "dwarf", sizeof(DwState), &fresh);
    if (fresh)
        s->typed = Rt_CacheMake(Rt_KeptArena(p), 1 << 16);
    return s;
}

ElfFile Dw_Open(Arena *arena, Proc *p, String8 path) {
    ArenaTemp t = ScratchGet(&arena, 1);
    Mappings maps = Proc_Maps(p, t.arena);
    Mapping const *its = 0;
    for (u32 i = 0; i < maps.count && !its; i++)
        if (maps.maps[i].inode && Str8Match(maps.maps[i].path, path))
            its = &maps.maps[i];
    /* (none of its mappings are left once it has ended: then by its path, which is all there is) */
    ElfFile file = its ? Elf_Open(arena, Proc_OpenFile(p, its)) : Elf_OpenPath(arena, path);
    if (file.there && !Elf_HasSection(&file, ".debug_info")) {
        ElfFile beside = Proc_FileBeside(p, arena, &file, path);
        if (Elf_HasSection(&beside, ".debug_info")) {
            Elf_Close(&file);
            file = beside;
        } else {
            Elf_Close(&beside);
        }
    }
    ScratchRelease(t);
    return file;
}

ElfFile Dw_OpenCommon(Arena *arena, Proc *p, ElfFile const *file) {
    return Proc_FileCommon(p, arena, file);
}

u64 Dw_InfoSize(Proc *p, String8 path) {
    ArenaTemp t = ScratchGet(0, 0);
    ElfFile file = Dw_Open(t.arena, p, path), common = Dw_OpenCommon(t.arena, p, &file);
    u64 size = Elf_SectionSize(&file, ".debug_info") + Elf_SectionSize(&common, ".debug_info");
    Elf_Close(&common);
    Elf_Close(&file);
    ScratchRelease(t);
    return size;
}

DwFile *Dw_File(Proc *p, DwState *s, String8 path) {
    for (u32 i = 0; i < s->file_count; i++)
        if (Str8Match(s->files[i].path, path))
            return &s->files[i];
    for (u32 i = 0; i < s->none_count; i++)
        if (Str8Match(s->none[i], path))
            return 0;
    Arena *a = Rt_KeptArena(p);
    if (s->file_count < DW_FILES && Dw_Read(p, a, Str8Copy(a, path), &s->files[s->file_count]))
        return &s->files[s->file_count++];
    if (s->none_count < DW_FILES)
        s->none[s->none_count++] = Str8Copy(a, path);
    return 0;
}

/* ---- a chunk's object, in parts, and where things are in the source ---- */

Unit const *Dw_UnitOf(DwFile *df, u32 die_off) {
    u32 after = SortedAfter(df->units, df->unit_count, off, die_off);
    return after ? &df->units[after - 1] : 0;
}

LineSections const *Dw_LinesOf(Proc *p, DwFile *df, Unit const *unit) {
    if (!df->lines_read) {
        df->lines_read = b_true;
        Arena *kept = Rt_KeptArena(p);
        ArenaTemp t = ScratchGet(&kept, 1);
        ElfFile f = Dw_Open(t.arena, p, df->path);
        df->lines.line = Elf_Section(kept, &f, ".debug_line");
        df->lines.line_str = Elf_Section(kept, &f, ".debug_line_str");
        ElfFile common = Dw_OpenCommon(t.arena, p, &f);
        df->lines_common.line = Elf_Section(kept, &common, ".debug_line");
        df->lines_common.line_str = Elf_Section(kept, &common, ".debug_line_str");
        Elf_Close(&common);
        Elf_Close(&f);
        ScratchRelease(t);
    }
    return unit->common ? &df->lines_common : &df->lines;
}

u32 Dwarf_ChunkFields(Proc *p, Mappings maps, Chunk const *c, u64 site_pc, Chunk const *chunks, u32 nchunks,
                      PageView const *page, Arena *arena, ChunkField **out, String8 *what) {
    DwFile *df;
    u64 count;
    b32 chosen;
    i64 type = Dw_ChunkType(p, maps, c, site_pc, chunks, nchunks, arena, &df, &count, &chosen);
    *what = Str8(0, 0);
    if (type < 0)
        return 0;
    String8 name = Dw_Name(arena, df, type);
    *what = count > 1 ? Str8F(arena, "%.*s[%llu]", Str8Expand(name), (unsigned long long)count) : name;
    if (chosen)
        *what = Str8F(arena, "%.*s, as you chose", Str8Expand(*what));
    Emit e = { .p = p, .df = df, .arena = arena, .pg = page };
    u64 ts = Dw_Size(df, type);
    i64 core = Dw_Strip(df, type);
    if (count > 1 && ts == 1 && core >= 0 && df->dies[core].tag == T_base &&
        (df->dies[core].encoding == 0x06 || df->dies[core].encoding == 0x08) && page->from < count &&
        page->base <= page->from) {
        /* chars: its text, as one */
        u8 const *b = Rt_PageAt(page, page->from);
        u64 len = Min(count, page->base + page->got) - page->from, text = 0;
        while (text < len && b[text])
            text++;
        Dw_EmitAdd(&e, page->from, (u32)len,
                   Str8F(arena, "\"%.*s\" (%.*s)", Str8Expand(Rt_Text(arena, b, text, 120)), Str8Expand(*what)));
        *out = e.f.items;
        return e.f.count;
    }
    for (u64 i = 0; i < count && ts; i++) {
        u64 off = i * ts;
        if (off >= page->to)
            break;
        if (off + ts <= page->from)
            continue;
        String8 root = count > 1 ? Str8F(arena, "[%llu]", (unsigned long long)i) : name;
        Dw_EmitType(&e, type, off, root, 0);
    }
    *out = e.f.items;
    return e.f.count;
}

String8 Dw_DeclaredIn(Proc *p, DwFile *df, i64 i, Arena *arena) {
    Die const *d = i >= 0 ? &df->dies[i] : 0;
    Unit const *unit = d && d->decl_line ? Dw_UnitOf(df, d->off) : 0;
    if (!unit || unit->lines == ~0ull)
        return Str8(0, 0);
    return Lines_File(Dw_LinesOf(p, df, unit), unit->lines, unit->dir, d->decl_file, arena);
}

/* all fields of an object in a chunk, long arrays in parts. False: there are more than `most` even so */
internal b32 object_whole(Emit *e, Chunk const *c, i64 type, TypedObject *out, u64 at, u32 most,
                          OpenParts const *open) {
    e->ranges = b_true;
    e->own_addr = c->addr + out->off;
    e->own = (PageView){ 0, 0, 0, 0, out->size };
    e->pg = &e->own;
    e->at = at - out->off;
    for (u32 i = 0; open && i < open->count; i++)
        if (open->at[i] >= out->off && open->at[i] < out->off + out->size)
            e->also[e->also_count++] = open->at[i] - out->off;
    e->keep_to = most;
    Dw_EmitType(e, type, 0, Str8(0, 0), 0);
    if (e->seen > most || !e->part_count)
        return b_false;
    out->fields = e->parts;
    out->field_count = e->part_count;
    for (u32 i = 0; i < e->part_count; i++)
        e->parts[i].off += out->off;
    out->part = out->off + e->part;
    out->part_size = e->part_size;
    return b_true;
}

/* of the object a page is of (Proc_ReadOwn); 0 if they aren't there */
internal u8 *own_bytes(Proc *p, Arena *arena, u64 addr, u32 n) {
    u8 *b = PushArray(arena, u8, n + 8);
    u32 got = 0;
    Proc_ReadOwn(p, &addr, &b, &n, &got, 1);
    return got == n ? b : 0;
}

internal b32 object_of(Proc *p, Mappings maps, Chunk const *c, u64 site_pc, Chunk const *chunks, u32 nchunks, u64 at,
                       u32 most, b32 follow, b32 whole, OpenParts const *open, Arena *arena, TypedObject *out) {
    enum {
        OBJECT_MAX = 65536
    };
    MemZero(out, sizeof(*out));
    DwFile *df;
    u64 count;
    b32 chosen;
    i64 type = Dw_ChunkType(p, maps, c, site_pc, chunks, nchunks, arena, &df, &count, &chosen);
    u64 size = type >= 0 ? Dw_Size(df, type) : 0;
    if (!size)
        return b_false;
    /* chars one after another are one thing, a text */
    i64 letter = size == 1 && count > 1 ? Dw_Strip(df, type) : -1;
    if (letter >= 0 && df->dies[letter].tag == T_base &&
        (df->dies[letter].encoding == 0x06 || df->dies[letter].encoding == 0x08)) {
        u32 len = (u32)Min(count, (u64)OBJECT_MAX);
        u8 *bytes = own_bytes(p, arena, c->addr, len);
        PageView view = { bytes, len, 0, 0, len };
        Emit e = { .p = p, .df = df, .arena = arena, .pg = &view, .typed = b_true };
        if (bytes)
            Dw_EmitLetters(&e, bytes, 0, count, len, Str8(0, 0));
        *out = (TypedObject){ .type = Str8F(arena, "%.*s[%llu]", Str8Expand(Dw_Name(arena, df, type)),
                                            (unsigned long long)count),
                              .count = 1,
                              .chosen = chosen,
                              .size = count,
                              .fields = e.parts,
                              .field_count = e.part_count };
        return b_true;
    }
    u64 index = Min(at / size, count - 1);
    out->type = Dw_Name(arena, df, type);
    out->chosen = chosen;
    out->count = count;
    out->index = index;
    out->off = index * size;
    out->size = size;

    if (whole) {
        /* (with those that were open; if that is too much, with the one it is about) */
        for (u32 way = 0; way < 2; way++) {
            Emit e = { .p = p, .df = df, .arena = arena, .typed = b_true, .chunks = chunks, .chunk_count = nchunks };
            whole = object_whole(&e, c, type, out, Max(at, out->off), most, way ? 0 : open);
            if (whole)
                break;
        }
    }
    /* the one the place is in; of a very big one, what is around that place */
    u64 in = at > out->off ? Min(at - out->off, size - 1) : 0;
    u64 from = size > OBJECT_MAX && in > OBJECT_MAX / 2 ? (in - OBJECT_MAX / 2) & ~15ull : 0;
    u32 len = (u32)Min(size - from, (u64)OBJECT_MAX);
    u8 *bytes = own_bytes(p, arena, c->addr + out->off + from, len);
    if (bytes && !whole) {
        PageView view = { bytes, len, from, from, from + len };
        /* which field the place is in, then those around it */
        Emit find = { .p = p,
                      .df = df,
                      .arena = arena,
                      .pg = &view,
                      .typed = b_true,
                      .finding = b_true,
                      .at = at - out->off,
                      .under = NO_FIELD };
        Dw_EmitType(&find, type, 0, Str8(0, 0), 0);
        u32 first = find.under != NO_FIELD && find.under > most / 2 ? find.under - most / 2 : 0;
        Emit e = {
            .p = p, .df = df, .arena = arena, .pg = &view, .typed = b_true, .keep_from = first, .keep_to = first + most
        };
        if (follow) {
            e.chunks = chunks;
            e.chunk_count = nchunks;
        }
        Dw_EmitType(&e, type, 0, Str8(0, 0), 0);
        out->fields = e.parts;
        out->field_count = e.part_count;
        out->before = first;
        out->more = e.seen > e.keep_to;
        for (u32 i = 0; i < e.part_count; i++)
            e.parts[i].off += out->off;
    }

    i64 core = Dw_Strip(df, type);
    Die const *d = core >= 0 ? &df->dies[core] : 0;
    out->decl_path = Dw_DeclaredIn(p, df, core, arena);
    out->decl_line = out->decl_path.size ? d->decl_line : 0;
    return b_true;
}

b32 Dwarf_Object(Proc *p, Mappings maps, Chunk const *c, u64 site_pc, Chunk const *chunks, u32 nchunks, u64 at,
                 u32 most, b32 follow, Arena *arena, TypedObject *out) {
    return object_of(p, maps, c, site_pc, chunks, nchunks, at, most, follow, b_false, 0, arena, out);
}

b32 Dwarf_ObjectWhole(Proc *p, Mappings maps, Chunk const *c, u64 site_pc, Chunk const *chunks, u32 nchunks, u64 at,
                      u32 most, OpenParts const *open, Arena *arena, TypedObject *out) {
    return object_of(p, maps, c, site_pc, chunks, nchunks, at, most, b_true, b_true, open, arena, out);
}

b32 Dwarf_Line(Proc *p, Mappings maps, u64 pc, Arena *arena, String8 *file, u32 *line) {
    String8 path;
    u64 vaddr;
    DwFile *df = Proc_FileAddress(p, maps, pc, &path, &vaddr) ? Dw_File(p, Dw_State(p), path) : 0;
    i64 fn = df ? Dw_Function(df, vaddr) : -1;
    Unit const *unit = fn >= 0 ? Dw_UnitOf(df, df->dies[fn].off) : 0;
    return unit && unit->lines != ~0ull &&
           Lines_At(Dw_LinesOf(p, df, unit), unit->lines, unit->dir, vaddr, arena, file, line);
}

/* ---- a frame's variables ---- */

b32 Dwarf_FrameBase(Proc *p, Mappings maps, u64 pc, u64 fp, u64 *base) {
    if (Arch_FrameBase(Arch_Here(), fp, base))
        return b_true;
    /* where the frame pointer points is where the caller's is saved: the unwind tables say how far under the
     * canonical address that is */
    u64 vaddr;
    i64 offset;
    UnwindTables const *t = Proc_Unwind(p, maps, pc, &vaddr);
    if (!t || !Unwind_Saved(t, vaddr, Arch_Here()->dwarf_fp, &offset) || offset >= 0)
        return b_false;
    *base = fp - (u64)offset;
    return b_true;
}

/* is this what a function that begins at `entry` returns to: behind a call of it, or behind one that doesn't say whose? */
typedef enum {
    Return_None,
    Return_Maybe,
    Return_Its,
} Return;
internal Return returns_from(Proc *p, Mappings maps, u64 ret, u64 entry) {
    u64 to, held, by;
    ArenaTemp temp = ScratchGet(0, 0);
    Mapping *m = ret > 4096 ? Maps_Find(maps, ret) : 0;
    u8 *call = m && m->executable ? Rt_ReadBytes(p, temp.arena, ret - ARCH_CALL_MOST, ARCH_CALL_MOST) : 0;
    Return is = Return_None;
    if (call && Arch_Calls(Arch_Here(), call, ret, &to, &held)) {
        u8 *said = held ? Rt_ReadBytes(p, temp.arena, held, 8) : 0;
        to = said ? GetLE(said, 8) : to;
        /* (a function of another file, by the linker's jump to it) */
        u8 *jump = to && to != entry ? Rt_ReadBytes(p, temp.arena, to, ARCH_JUMP_MOST) : 0;
        if (jump && Arch_Jumps(Arch_Here(), jump, to, &by) && (said = Rt_ReadBytes(p, temp.arena, by, 8)))
            to = GetLE(said, 8);
        is = to == entry ? Return_Its : to ? Return_None : Return_Maybe;
    }
    ScratchRelease(temp);
    return is;
}

/* The frame pointer of the innermost function that keeps one, if those further in left it alone: then it is in the thread's
 * register, and that isn't read without stopping it. But the function's instructions say how far under it they put the stack
 * pointer, from where the tables say that it was taken from that. What it pushed for the call it waits in comes to it: so many
 * words, of which one number alone has to be borne out by what it returns to. The function saved its caller's there: where an
 * address in code stands instead, that is what a call returns to, and the place is one of a call before. 0: not found so */
internal u64 fp_found(Proc *p, Mappings maps, UnwindTables const *t, u64 vaddr, u64 pc, u64 sp, u64 above,
                      u8 const *stack, u64 len, u64 low) {
    enum {
        PUSHED = 8
    };
    i64 back, kept;
    u64 start, since, below, ret, saved;
    if (!Unwind_Returns(t, vaddr, &back) || !Unwind_Function(t, vaddr, &start) || !Unwind_Since(t, vaddr, &since) ||
        since <= start || since > vaddr)
        return 0;
    ArenaTemp temp = ScratchGet(0, 0);
    u32 set = (u32)Min(since - start, (u64)ARCH_SET_MOST), most = (u32)Min(vaddr - since, (u64)ARCH_BEGINNING_MOST);
    u8 *code = most ? Rt_ReadBytes(p, temp.arena, pc - (vaddr - since) - set, set + most) : 0;
    b32 keeps = Unwind_Saved(t, vaddr, Arch_Here()->dwarf_fp, &kept);
    u32 found[Return_Its + 1] = { 0 };
    u64 at[Return_Its + 1] = { 0 };
    if (code && Arch_StackBelow(Arch_Here(), code, set, set + most, &below))
        for (u32 i = 0; i < PUSHED; i++) {
            u64 its = sp + below + i * 8;
            Return is = Unwind_Word(stack, len, low, its + above + (u64)back, &ret)
                            ? returns_from(p, maps, Arch_ReturnAddress(Arch_Here(), ret), pc - (vaddr - start))
                            : Return_None;
            Mapping *m = is && keeps && Unwind_Word(stack, len, low, its + above + (u64)kept, &saved) && saved > 4096
                             ? Maps_Find(maps, saved)
                             : 0;
            if (m && m->executable)
                continue;
            at[is] = its;
            found[is]++;
        }
    ScratchRelease(temp);
    Return best = found[Return_Its] ? Return_Its : Return_Maybe;
    return found[best] == 1 ? at[best] : 0; /* (one of two is of a call before) */
}

/* Where a function is called: the addresses it would return to. Looked for once in all the code that the program has from files,
 * and again when it has more */
typedef struct {
    u64 entry, of; /* `of`: where the code was, hashed */
    u64 *to;
    u32 count;
} CallSites;

internal CallSites const *call_sites(Proc *p, Mappings maps, u64 entry) {
    enum {
        KEPT = 32,
        SITES = 1024,
        JUMPS = 64,
        CODE_MOST = MB(128),
        PART = MB(1),
        OVER = ARCH_JUMP_MOST + ARCH_CALL_MOST, /* so much of the part before is read again */
    };
    Arch const *arch = Arch_Here();
    b32 fresh;
    struct Kept {
        CallSites items[KEPT];
        u32 next;
    } *kept = Rt_Kept(p, "calls", sizeof(*kept), &fresh);
    u64 of = 1, size = 0;
    for (u32 i = 0; i < maps.count; i++)
        if (maps.maps[i].executable && !maps.maps[i].anonymous) {
            of = (of ^ maps.maps[i].lo) * 0x9e3779b97f4a7c15ull;
            size += maps.maps[i].hi - maps.maps[i].lo;
        }
    CallSites *its = 0;
    for (u32 i = 0; i < KEPT && !its; i++)
        if (kept->items[i].entry == entry)
            its = &kept->items[i];
    if (its && its->of == of)
        return its;
    if (!its)
        its = &kept->items[kept->next++ % KEPT];
    if (!its->to)
        its->to = PushArrayNoZero(Rt_KeptArena(p), u64, SITES);
    its->entry = entry, its->of = of, its->count = 0;
    if (size > CODE_MOST)
        return its;
    ArenaTemp temp = ScratchGet(0, 0);
    for (u32 i = 0; i < maps.count; i++) {
        Mapping const *m = &maps.maps[i];
        if (!m->executable || m->anonymous)
            continue;
        /* first the linker's jumps in this file that lead there, then the calls of it or of one of those */
        u64 by[JUMPS + 1] = { entry };
        u32 ways = 1;
        for (u32 turn = 0; turn < 2; turn++)
            for (u64 lo = m->lo; lo < m->hi; lo += PART - OVER) {
                ArenaTemp part = ScratchGet(&temp.arena, 1);
                u32 n = (u32)Min(m->hi - lo, (u64)PART);
                u8 *code = Rt_ReadBytes(p, part.arena, lo, n);
                for (u32 at = 0; code && at + ARCH_JUMP_MOST <= n; at += arch->link_step) {
                    u64 to, held;
                    if (turn) {
                        u64 end = lo + at + ARCH_CALL_MOST;
                        if (!Arch_Calls(arch, code + at, end, &to, &held) || !to || its->count == SITES)
                            continue;
                        for (u32 k = 0; k < ways; k++)
                            if (to == by[k]) {
                                its->to[its->count++] = end;
                                break;
                            }
                    } else if (Arch_Jumps(arch, code + at, lo + at, &held) && ways <= JUMPS) {
                        b32 ok;
                        if (Rt_ReadWord(p, held, &ok) == entry)
                            by[ways++] = lo + at;
                    }
                }
                ScratchRelease(part);
            }
    }
    ScratchRelease(temp);
    return its;
}

/* Who called the innermost function, if that has its return address in a register alone: one of those that call it, and what is on
 * the stack from `sp` on is that one's. Its frame has to lead back to a call of itself: where only one does, it is that. The
 * address it goes on at; 0: not found so */
internal u64 caller_found(Proc *p, Mappings maps, u64 entry, u64 sp, u8 const *stack, u64 len, u64 low) {
    CallSites const *sites = call_sites(p, maps, entry);
    u64 at[Return_Its + 1] = { 0 }, starts[Return_Its + 1] = { 0 };
    u32 found[Return_Its + 1] = { 0 };
    for (u32 i = 0; i < sites->count; i++) {
        u64 pc = sites->to[i] - 1, vaddr, start, ret;
        u32 reg;
        i64 above, back;
        UnwindTables const *t = Proc_Unwind(p, maps, pc, &vaddr);
        if (!t || !Unwind_Canonical(t, vaddr, &reg, &above) || !Unwind_Returns(t, vaddr, &back) ||
            !Unwind_Function(t, vaddr, &start))
            continue;
        u64 from = reg == Arch_Here()->dwarf_sp   ? sp
                   : reg == Arch_Here()->dwarf_fp ? fp_found(p, maps, t, vaddr, pc, sp, (u64)above, stack, len, low)
                                                  : 0;
        if (!from || !Unwind_Word(stack, len, low, from + (u64)above + (u64)back, &ret))
            continue;
        start = pc - (vaddr - start);
        Return is = returns_from(p, maps, Arch_ReturnAddress(Arch_Here(), ret), start);
        if (found[is] && starts[is] == start)
            continue; /* (it calls it in several places: its frame is the same) */
        found[is]++;
        starts[is] = start;
        at[is] = sites->to[i];
    }
    Return best = found[Return_Its] ? Return_Its : Return_Maybe;
    return found[best] == 1 ? at[best] : 0;
}

FramesRead Dwarf_Frames(Proc *p, Mappings maps, u64 pc, u64 sp, u8 const *stack, u64 len, u32 most, RtFrames *out) {
    u64 const low = sp;
    u64 fp = 0;
    for (u32 i = 0; i < most && out->count < ArrayCount(out->pc); i++) {
        u64 vaddr;
        u32 reg;
        i64 above, back, saved;
        u64 start;
        UnwindTables const *t = Proc_Unwind(p, maps, pc, &vaddr);
        if (!t || !Unwind_Canonical(t, vaddr, &reg, &above))
            return Frames_Some;
        b32 stacked = Unwind_Returns(t, vaddr, &back), in_register = !i && !stacked && Arch_Here()->link_step;
        if (reg == Arch_Here()->dwarf_fp && !fp)
            fp = fp_found(p, maps, t, vaddr, pc, sp, (u64)above, stack, len, low);
        u64 cfa = reg == Arch_Here()->dwarf_sp         ? sp + (u64)above
                  : reg == Arch_Here()->dwarf_fp && fp ? fp + (u64)above
                                                       : 0;
        if (cfa < sp || (cfa == sp && !in_register) || cfa & 7)
            return Frames_Some;
        if (cfa - low > len) /* (as far as that is the same stack still) */
            return Maps_Find(maps, cfa - 1) == Maps_Find(maps, low) ? Frames_Past : Frames_Some;
        u32 n = out->count++;
        out->pc[n] = pc;
        out->fp[n] = reg == Arch_Here()->dwarf_fp ? fp : 0;
        out->sp[n] = sp;
        out->base[n] = cfa;
        if (in_register) {
            u64 on = Unwind_Function(t, vaddr, &start)
                         ? caller_found(p, maps, pc - (vaddr - start), cfa, stack, len, low)
                         : 0;
            if (!on)
                return Frames_Some;
            sp = cfa;
            pc = on - 1;
            continue;
        }
        if (!stacked)
            return Frames_All; /* (the outermost says that it returns to nowhere) */
        u64 ret;
        if (!Unwind_Word(stack, len, low, cfa + (u64)back, &ret))
            return Frames_Some;
        ret = Arch_ReturnAddress(Arch_Here(), ret);
        Mapping *m = ret > 4096 ? Maps_Find(maps, ret) : 0;
        if (!ret)
            return Frames_All;
        if (!m || !m->executable)
            return Frames_Some;
        if (Unwind_Saved(t, vaddr, Arch_Here()->dwarf_fp, &saved) &&
            !Unwind_Word(stack, len, low, cfa + (u64)saved, &fp))
            fp = 0; /* (this one's is not its caller's) */
        sp = cfa;
        pc = ret - 1; /* (in the call it is back from) */
    }
    return Frames_Past;
}

b32 Dw_FrameBase(Proc *p, Mappings maps, DwFile *df, i64 fn, u64 pc, u64 fp, u64 sp, u64 cfa, u64 *base) {
    u8 loc = df->dies[fn].loc;
    u64 more = df->dies[fn].addr;
    if (!loc && df->dies[fn].origin) {
        i64 o = Dw_At(df, df->dies[fn].origin);
        loc = o >= 0 ? df->dies[o].loc : 0;
        more = o >= 0 ? df->dies[o].addr : 0;
    }
    if (loc == L_fp) {
        *base = fp;
        return fp != 0;
    }
    if (loc == L_sp) {
        *base = sp;
        return sp != 0;
    }
    if (loc != L_cfa || (!cfa && !(fp && Dwarf_FrameBase(p, maps, pc, fp, &cfa))))
        return b_false;
    *base = cfa + more;
    return b_true;
}

u64 Dw_VarAt(Die const *v, u64 base, u64 fp, u64 sp) {
    u64 from = v->loc == L_frame ? base : v->loc == L_by_fp ? fp : v->loc == L_by_sp ? sp : 0;
    return from ? from + (u64)v->value : 0;
}

i64 Dw_VarType(DwFile *df, Die *v) {
    u32 type = v->type;
    if (!type && v->origin) {
        i64 o = Dw_At(df, v->origin);
        type = o >= 0 ? df->dies[o].type : 0;
    }
    return type ? Dw_At(df, type) : -1;
}

internal String8 dw_var_name(DwFile *df, Die *v) {
    if (v->name.size || !v->origin)
        return v->name;
    i64 o = Dw_At(df, v->origin);
    return o >= 0 ? df->dies[o].name : Str8(0, 0);
}

u32 Dwarf_FrameFields(Proc *p, Mappings maps, u64 pc, u64 fp, u64 frame, PageView const *page, Arena *arena,
                      ChunkField **out) {
    DwState *s = Dw_State(p);
    String8 path;
    u64 vaddr, base;
    DwFile *df = Proc_FileAddress(p, maps, pc, &path, &vaddr) ? Dw_File(p, s, path) : 0;
    i64 fn = df ? Dw_Function(df, vaddr) : -1;
    if (fn < 0 || !Dw_FrameBase(p, maps, df, fn, pc, fp, 0, 0, &base))
        return 0;
    Emit e = { .p = p, .df = df, .arena = arena, .pg = page };
    for (u32 k = (u32)fn + 1; k < df->count && df->dies[k].depth > df->dies[fn].depth; k++) {
        Die *v = &df->dies[k];
        u64 at = Dw_VarAt(v, base, fp, 0);
        i64 t = at ? Dw_VarType(df, v) : -1;
        String8 name = dw_var_name(df, v);
        if (t < 0 || at < frame || !name.size)
            continue;
        Dw_EmitType(&e, t, at - frame, name, 0);
    }
    *out = e.f.items;
    return e.f.count;
}
