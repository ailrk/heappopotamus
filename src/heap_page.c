/*
 * A chunk's pages (lopan's pager: `page ID K`): its bytes unfolded, 4 KB a page, in rows of 16, read now;
 * and what each byte is, field by field (a cell for lopan's cursor: its key, its note). What a field is
 * its runtime says (Runtime.fields: a Python object's, a Go struct's...), else its debug info
 * (heap_dwarf.c), else what anyone's bytes can be: a pointer to a chunk on the map, to code (its
 * function), into a mapping (a thread's stack, a library's variable).
 */

#define _GNU_SOURCE
#include "heap_map.h"

#include <stdio.h>

/* what a word that may be a pointer points to, said short: a chunk on the map, code (its function), or
 * a mapping; empty if none of these */
internal String8 word_says(Map *map, Proc *p, Arena *arena, u64 v) {
    Build *b = &map->builds[map->cur];
    if (v < 4096)
        return Str8(0, 0);
    i64 to = b->chunks && v >= b->snapshot[0].addr ? Map_ChunkAt(b->snapshot, b->chunks, v) : -1;
    if (to >= 0) {
        Chunk *c = &b->snapshot[to];
        String8 site = map->sites[b->site[to]].name;
        if (Str8Match(site, Str8Lit("(found)")))
            site = Str8Lit("walked"); /* no call site: found walking a runtime's heap */
        String8 at = v == c->addr ? Str8Lit("") : Str8F(arena, " +%llu", (unsigned long long)(v - c->addr));
        return Str8F(arena, "pointer to 0x%llx%.*s (%.*s, %.*s)", (unsigned long long)c->addr, Str8Expand(at),
                     Str8Expand(Map_SizeText(arena, c->size)), Str8Expand(site));
    }
    Mapping *m = Maps_Find(b->maps, v);
    if (!m)
        return Str8(0, 0);
    if (!m->executable)
        for (u32 i = 0; i < b->span_count; i++)
            if (v >= b->span_lo[i] && v < b->span_hi[i]) {
                String8 name = b->span_name[i];
                if (Str8HasPrefix(name, Str8Lit("[stack]")))
                    name = Str8Lit("the main thread's stack");
                /* a library's data: the variable it is in, if its symbols say */
                Symbol sym = Proc_DataSymbol(p, b->maps, v, arena);
                if (sym.name.size)
                    return Str8F(arena, "pointer to %.*s (in %.*s)", Str8Expand(Sym_Readable(arena, sym.name)),
                                 Str8Expand(name));
                return Str8F(arena, "pointer into %.*s (+0x%llx)", Str8Expand(name),
                             (unsigned long long)(v - b->span_lo[i]));
            }
    if (m->executable) {
        Symbol sym = Proc_Symbol(p, b->maps, v + 1, arena);
        if (sym.name.size)
            return Str8F(arena, "code: %.*s (%.*s)", Str8Expand(Sym_Readable(arena, sym.name)), Str8Expand(sym.module));
        return Str8F(arena, "code in %.*s", Str8Expand(m->path.size ? m->path : Str8Lit("an anonymous mapping")));
    }
    Symbol var = Proc_DataSymbol(p, b->maps, v, arena);
    if (var.name.size)
        return Str8F(arena, "pointer to %.*s (in %.*s)", Str8Expand(var.name), Str8Expand(var.module));
    usize slash = Str8FindByteRev(m->path, '/');
    String8 name = slash == STR8_NOT_FOUND ? m->path : Str8Skip(m->path, slash + 1);
    return Str8F(arena, "pointer into %.*s (+0x%llx)", Str8Expand(name.size ? name : Str8Lit("an anonymous mapping")),
                 (unsigned long long)(v - m->lo));
}

/* the fields of a page of chunk c, or (c 0) of the mapping [lo, hi): its runtime's, then each aligned
 * word that points somewhere the others leave */
internal ChunkField *page_fields(Map *map, Proc *p, Arena *arena, Chunk const *c, u64 site_pc, u64 lo, u64 hi, u64 off0,
                                 u8 const *bytes, u32 got, u32 *count, String8 *what) {
    ChunkField *rt_fields = 0;
    u32 n = 0;
    PageView asked = { bytes, got, off0, off0, off0 + got }; /* the page as it was read */
    if (!c && lo) {
        /* a mapping's page: a runtime's own heap, if one of the program's says it is */
        for (u32 id = 1; id < Alloc_Count() && id < 64 && !n; id++) {
            Runtime const *mr = map->runtimes >> id & 1 ? Runtime_Of(id) : 0;
            if (mr && mr->mapping_fields)
                n = mr->mapping_fields(p, lo, hi, &asked, arena, &rt_fields);
        }
    }
    Runtime const *rt = c && c->allocator ? Map_RuntimeOf(map, c->allocator) : c ? Map_RuntimeOf(map, 0) : 0;
    if (rt && rt->fields) {
        /* from the chunk's start, if the page is in what its runtime reads: a walk can start there */
        u8 const *from = bytes;
        u32 have = got;
        u64 base = off0;
        if (off0 && off0 + got <= rt->read_max) {
            u8 *whole = PushArrayNoZero(arena, u8, off0 + got + 8);
            u64 src = c->addr;
            u32 want = (u32)(off0 + got), had = 0;
            Proc_ReadMany(p, &src, &whole, &want, &had, 1);
            if (had == want) {
                from = whole;
                have = had;
                base = 0;
            }
        }
        PageView whole = { from, have, base, off0, off0 + got };
        n = rt->fields(p, c, &whole, arena, &rt_fields);
    }
    /* none: what its debug info says of it (C, C++, Rust...); a pointer's, what it points to after */
    if (c && !n) {
        Build *b = &map->builds[map->cur];
        n = Dwarf_ChunkFields(p, b->maps, c, site_pc, b->snapshot, b->chunks, &asked, arena, &rt_fields, what);
    }
    /* a field that is a pointer, its note ending in "->": what it points to after (a runtime's, debug info's) */
    {
        for (u32 f = 0; f < n; f++) {
            String8 note = rt_fields[f].note;
            u64 at = rt_fields[f].off;
            if (note.size > 2 && Str8Match(Str8Suffix(note, 2), Str8Lit("->")) && at >= off0 && at + 8 <= off0 + got) {
                u64 v = GetLE(bytes + (at - off0), 8);
                String8 says = v ? word_says(map, p, arena, v) : Str8Lit("NULL");
                rt_fields[f].note = Str8F(arena, "%.*s %.*s", Str8Expand(note),
                                          Str8Expand(says.size ? says : Str8F(arena, "0x%llx", (unsigned long long)v)));
            }
        }
    }
    ChunkField *out = PushArrayNoZero(arena, ChunkField, n + got / 8 + 1);
    MemCopy(out, rt_fields, n * sizeof(ChunkField));
    u32 k = n;
    for (u32 w = 0; w + 8 <= got; w += 8) {
        u64 at = off0 + w;
        b32 taken = b_false;
        for (u32 f = 0; f < n && !taken; f++)
            taken = at < out[f].off + out[f].len && out[f].off < at + 8;
        if (taken)
            continue;
        String8 says = word_says(map, p, arena, GetLE(bytes + w, 8));
        if (says.size)
            out[k++] = (ChunkField){ at, 8, says };
    }
    *count = k;
    return out;
}

b32 Map_Page(Map *map, Proc *p, Arena *arena, String8 id, u64 k, String8 *text, String8 *paints, String8 *links) {
    Build *b = &map->builds[map->cur];
    u64 addr = 0, size = 0;
    String8 where = Str8(0, 0);
    i64 ci = -1;
    if (id.size > 2 && Str8Match(Str8Prefix(id, 2), Str8Lit("0x")) && b->chunks) {
        addr = Str8ToU64(Str8Skip(id, 2), 16);
        ci = Map_ChunkAt(b->snapshot, b->chunks, addr);
        if (ci < 0 || b->snapshot[ci].addr != addr)
            return b_false;
        size = b->snapshot[ci].size;
        where = map->sites[b->site[ci]].name;
        if (Str8Match(where, Str8Lit("(found)")))
            where = Str8Lit("walked"); /* no call site: found walking a runtime's heap */
    } else if (Str8HasPrefix(id, Str8Lit("map-"))) {
        /* a mapping without chunks (a library, a stack, Go's heap): its bytes as they are */
        addr = Str8ToU64(Str8Skip(id, 4), 16);
        for (u32 i = 0; i < b->span_count && !size; i++)
            if (b->span_lo[i] == addr)
                size = b->span_hi[i] - addr;
        if (!size)
            return b_false;
        where = Str8Lit("mapping");
    } else {
        return b_false;
    }
    u64 pages = (size + PAGE_BYTES - 1) / PAGE_BYTES;
    if (!k || k > pages)
        return b_false;
    u64 off0 = (k - 1) * PAGE_BYTES;
    u32 len = (u32)Min((u64)PAGE_BYTES, size - off0);
    u8 *bytes = PushArray(arena, u8, len + 8);
    u64 src = addr + off0;
    u32 got = 0;
    Proc_ReadMany(p, &src, &bytes, &len, &got, 1);
    /* what its bytes are, field by field: its runtime's say, then pointers and code anyone's are */
    u32 nfield = 0;
    String8 typed = Str8(0, 0);
    ChunkField *fields =
        page_fields(map, p, arena, ci >= 0 ? &b->snapshot[ci] : 0, ci >= 0 ? map->sites[b->site[ci]].pc : 0, addr,
                    addr + size, off0, bytes, got, &nfield, &typed);
    u32 *field_of = PushArray(arena, u32, got + 1); /* each byte's field + 1; 0: none */
    u8 *noted = PushArray(arena, u8, nfield + 1);   /* a field's note sent (on its first cell) */
    for (u32 f = 0; f < nfield; f++)
        for (u64 j = Max(fields[f].off, off0); j < fields[f].off + fields[f].len && j < off0 + got; j++)
            if (!field_of[j - off0])
                field_of[j - off0] = f + 1;

    TextOut t = { 0 };
    t.text = OutMake();
    t.paint = OutMake();
    Out refs = OutMake();
    /* glibc's header, the word before the chunk: its size with the header, and its flags */
    String8 malloc_head = Str8(0, 0);
    if (ci >= 0 && !b->snapshot[ci].allocator && addr >= 8) {
        u8 word[8], *dst = word;
        u64 at = addr - 8;
        u32 want = 8, had = 0;
        Proc_ReadMany(p, &at, &dst, &want, &had, 1);
        u64 h = had == 8 ? GetLE(word, 8) : 0;
        if (h & ~7ull)
            malloc_head = Str8F(arena, "  (malloc: %llu B with its header%s%s%s)", (unsigned long long)(h & ~7ull),
                                h & 2 ? ", mapped alone" : "", h & 4 ? ", not the main arena" : "",
                                h & 1 ? "" : ", the chunk before it free");
    }
    if (typed.size)
        malloc_head = Str8F(arena, "  %.*s (its debug info)%.*s", Str8Expand(typed), Str8Expand(malloc_head));
    /* its first line: which page, where, of what; read now (a pause holds the map, not this) */
    String8 head = Str8F(arena, "page %llu of %llu  +%llx..+%llx  of 0x%llx  %.*s  %.*s%.*s%s", (unsigned long long)k,
                         (unsigned long long)pages, (unsigned long long)off0, (unsigned long long)(off0 + len),
                         (unsigned long long)addr, Str8Expand(where), Str8Expand(Map_SizeText(arena, size)),
                         Str8Expand(malloc_head), map->frozen ? "  (read now, not at the pause)" : "");
    t.line++;
    OutStr(&t.text, head);
    OutStr(&t.text, Str8Lit("\n"));
    Text_Paint(&t, 1, (u32)Str8F(arena, "page %llu of %llu", (unsigned long long)k, (unsigned long long)pages).size,
               Paint_Keyword);
    if (!got) {
        t.line++;
        OutStr(&t.text, Str8Lit("(not readable)\n"));
        Text_Paint(&t, 1, 14, Paint_Comment);
    }
    int digits = 4; /* the offsets as wide as the chunk's last, so the rows line up on every page */
    while (digits < 16 && (size - 1) >> (4 * digits))
        digits++;
    /* rows of 16, the pointers to chunks on the map in their colour and named after the row */
    u32 same = 0; /* rows like the one before, folded into one line (as hexdump does) */
    for (u32 off = 0; off < got; off += 16) {
        char line[176];
        MemSet(line, ' ', sizeof(line));
        u32 row = Min(16u, got - off);
        b32 like = off >= 16 && row == 16 && MemMatch(bytes + off, bytes + off - 16, 16);
        if (like && off + 16 < got) {
            same++;
            continue;
        }
        if (same) {
            String8 fold = Str8F(arena, "*  %u rows as the one above", same + (like ? 1 : 0));
            t.line++;
            OutStr(&t.text, fold);
            OutStr(&t.text, Str8Lit("\n"));
            Text_Paint(&t, 1, (u32)fold.size, Paint_Comment);
            same = 0;
            if (like)
                continue;
        }
        int w0 = snprintf(line, 24, "+%0*llx", digits, (unsigned long long)(off0 + off));
        line[w0] = ' ';
        u32 hex0 = (u32)w0 + 2, asc0 = hex0 + 50;
        for (u32 j = 0; j < row; j++) {
            char hex[3];
            snprintf(hex, 3, "%02x", bytes[off + j]);
            u32 col = hex0 + j * 3 + (j >= 8);
            line[col] = hex[0];
            line[col + 1] = hex[1];
            line[asc0 + j] = (bytes[off + j] >= 32 && bytes[off + j] < 127) ? (char)bytes[off + j] : '.';
        }
        u32 n = asc0 + row;
        t.line++;
        Text_Paint(&t, 1, (u32)w0, Paint_Comment);
        String8 tail = Str8(0, 0);
        String8 in_ptr[2] = { 0 }; /* what each word points to, if a chunk: said with each of its bytes */
        for (u32 w = 0; w + 8 <= row; w += 8) {
            u64 v = GetLE(bytes + off + w, 8);
            i64 to = v >= b->snapshot[0].addr ? Map_ChunkAt(b->snapshot, b->chunks, v) : -1;
            if (to < 0)
                continue;
            in_ptr[w / 8] =
                v == b->snapshot[to].addr
                    ? Str8F(arena, "  in a pointer to 0x%llx", (unsigned long long)v)
                    : Str8F(arena, "  in a pointer to 0x%llx (0x%llx +%llu)", (unsigned long long)v,
                            (unsigned long long)b->snapshot[to].addr, (unsigned long long)(v - b->snapshot[to].addr));
            for (u32 j = w; j < w + 8; j++)
                Text_Paint(&t, hex0 + j * 3 + (j >= 8) + 1, 2, Paint_Type);
            u64 base = b->snapshot[to].addr;
            String8 named = Str8F(arena, "0x%llx", (unsigned long long)base);
            /* a link on it to the chunk, or to its bucket while that shows a summary */
            Bin *bk = &b->buckets[b->bucket_of[to]];
            OutStr(&refs, Str8Lit("r\tuse\t"));
            OutField(&refs, id);
            OutF(&refs, "\t%u\t%u\t", t.line, n + (u32)tail.size + 6);
            OutField(&refs, named);
            OutStr(&refs, Str8Lit("\t"));
            OutField(&refs, bk->promoted ? named : bk->id);
            OutStr(&refs, Str8Lit("\tg\n"));
            tail = Str8F(arena, "%.*s  -> %.*s%s", Str8Expand(tail), Str8Expand(named), v == base ? "" : " (inside)");
        }
        for (u32 j = 0; j < row; j++)
            if (bytes[off + j] == 0)
                Text_Paint(&t, hex0 + j * 3 + (j >= 8) + 1, 2, Paint_Comment);
        /* a cell for each byte (`c LINE COL LEN KEY NOTE`): its hex digits and its character, one key
         * (its offset), so lopan's cursor lights both. A byte in a field has the field's key, so all of
         * its bytes light together. The note goes once, on a key's first cell: lopan takes it for the
         * others (an empty NOTE) */
        for (u32 j = 0; j < row; j++) {
            u64 at = off0 + off + j;
            u8 v = bytes[off + j];
            u32 fi = field_of[off + j];
            String8 key, note = Str8(0, 0);
            if (fi) {
                ChunkField *fd = &fields[fi - 1];
                key = Str8F(arena, "f%llx", (unsigned long long)fd->off);
                if (!noted[fi - 1]) {
                    note = Str8F(arena, "+0x%llx  %.*s", (unsigned long long)fd->off, Str8Expand(fd->note));
                    noted[fi - 1] = 1;
                }
            } else {
                key = Str8F(arena, "+%llx", (unsigned long long)at);
                String8 ch = v >= 32 && v < 127 ? Str8F(arena, " '%c'", (char)v) : Str8Lit("");
                note = Str8F(arena, "+0x%llx = 0x%02x %u%.*s%.*s", (unsigned long long)at, v, v, Str8Expand(ch),
                             Str8Expand(in_ptr[j / 8]));
            }
            u32 cols[2] = { hex0 + j * 3 + (j >= 8) + 1, asc0 + j + 1 }, lens[2] = { 2, 1 };
            for (u32 q = 0; q < 2; q++) {
                OutF(&refs, "c\t%u\t%u\t%u\t", t.line, cols[q], lens[q]);
                OutField(&refs, key);
                OutStr(&refs, Str8Lit("\t"));
                if (q == 0)
                    OutField(&refs, note);
                OutStr(&refs, Str8Lit("\n"));
            }
        }
        Text_Paint(&t, asc0 + 1, row, Paint_String);
        OutStr(&t.text, Str8(line, n));
        if (tail.size) {
            Text_Paint(&t, n + 1, (u32)tail.size, Paint_Comment);
            OutStr(&t.text, tail);
        }
        OutStr(&t.text, Str8Lit("\n"));
    }
    if (got && got < len) {
        String8 more = Str8F(arena, "(the rest, %u bytes, not readable)", len - got);
        t.line++;
        OutStr(&t.text, more);
        OutStr(&t.text, Str8Lit("\n"));
        Text_Paint(&t, 1, (u32)more.size, Paint_Comment);
    }
    *text = Str8Copy(arena, OutString(&t.text));
    *paints = Str8Copy(arena, OutString(&t.paint));
    *links = Str8Copy(arena, OutString(&refs));
    OutRelease(&t.text);
    OutRelease(&t.paint);
    OutRelease(&refs);
    return b_true;
}
