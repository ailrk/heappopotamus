/*
 * A chunk's pages (lopan's pager, through `files`: `ID K`): its bytes unfolded, 4 KB a page, in rows of 16, read now;
 * and what each byte is, field by field (a cell for lopan's cursor: its key, its note). What a field is
 * its runtime says (Runtime.fields: a Python object's, a Go struct's...), else its debug info
 * (heap_dwarf.c), else what anyone's bytes can be: a pointer to a chunk on the map, to code (its
 * function), into a mapping (a thread's stack, a library's variable).
 *
 * A block or a region has pages, too: those of its chunks, one after another; and a tab of values, its chunks
 * as tables, a row each.
 *
 * The same pages are a tab of lopan's editor (`ID K bytes`), and beside them stands its panel: of the cell
 * under the cursor, the object it is in with all its fields, where that is declared and was allocated, and
 * what points to it.
 */

#define _GNU_SOURCE
#include "heap_page.h"

#include <stdio.h>
#include <stdlib.h>

String8 Page_WordSays(Map *map, Proc *p, Arena *arena, u64 v) {
    Build *b = &map->builds[map->cur];
    if (v < 4096)
        return Str8(0, 0);
    i64 to = b->look->count && v >= b->look->chunks[0].addr ? Look_ChunkAt(b->look->chunks, b->look->count, v) : -1;
    if (to >= 0) {
        Chunk *c = &b->look->chunks[to];
        String8 site = b->look->sites[b->look->site[to]].name;
        if (Look_Walked(site)) {
            /* no call site (found walking a runtime's heap): where it is, as its runtime names its regions */
            Runtime const *rt = c->allocator ? Look_RuntimeOf(b->look, c->allocator) : 0;
            site = Str8Lit("walked");
            if (rt && rt->region && c->cls)
                rt->region(c->cls, arena, &site);
        }
        if (Look_IsPage(b->look, to)) /* (which object, by type is not known without asking for all) */
            return Str8F(arena, "pointer to 0x%llx (%.*s)", (unsigned long long)v, Str8Expand(site));
        String8 at = v == c->addr ? Str8Lit("") : Str8F(arena, " +%llu", (unsigned long long)(v - c->addr));
        return Str8F(arena, "pointer to 0x%llx%.*s (%.*s, %.*s)", (unsigned long long)c->addr, Str8Expand(at),
                     Str8Expand(Map_SizeText(arena, c->size)), Str8Expand(site));
    }
    Mapping *m = Maps_Find(b->look->maps, v);
    if (!m)
        return Str8(0, 0);
    if (!m->executable)
        for (u32 i = 0; i < b->span_count; i++)
            if (v >= b->span_lo[i] && v < b->span_hi[i]) {
                String8 name = b->span_name[i];
                if (Str8HasPrefix(name, Str8Lit("[stack]")))
                    name = Str8Lit("the main thread's stack");
                /* a library's data: the variable it is in, if its symbols say */
                Symbol sym = Proc_DataSymbol(p, b->look->maps, v, arena);
                if (sym.name.size)
                    return Str8F(arena, "pointer to %.*s (in %.*s)", Str8Expand(Sym_Readable(arena, sym.name)),
                                 Str8Expand(name));
                return Str8F(arena, "pointer into %.*s (+0x%llx)", Str8Expand(name),
                             (unsigned long long)(v - b->span_lo[i]));
            }
    if (m->executable) {
        Symbol sym = Proc_Symbol(p, b->look->maps, v + 1, arena);
        if (sym.name.size)
            return Str8F(arena, "code: %.*s (%.*s)", Str8Expand(Sym_Readable(arena, sym.name)), Str8Expand(sym.module));
        return Str8F(arena, "code in %.*s", Str8Expand(m->path.size ? m->path : Str8Lit("an anonymous mapping")));
    }
    Symbol var = Proc_DataSymbol(p, b->look->maps, v, arena);
    if (var.name.size)
        return Str8F(arena, "pointer to %.*s (in %.*s)", Str8Expand(var.name), Str8Expand(var.module));
    usize slash = Str8FindByteRev(m->path, '/');
    String8 name = slash == STR8_NOT_FOUND ? m->path : Str8Skip(m->path, slash + 1);
    return Str8F(arena, "pointer into %.*s (+0x%llx)", Str8Expand(name.size ? name : Str8Lit("an anonymous mapping")),
                 (unsigned long long)(v - m->lo));
}

PageFields Page_FieldsOf(Map *map, Proc *p, Arena *arena, Chunk const *c, u64 site_pc, u64 lo, u64 hi, u64 off0,
                         u8 const *bytes, u32 got) {
    PageFields all = { 0 };
    Build *b = &map->builds[map->cur];
    ChunkField *rt_fields = 0;
    u32 n = 0;
    PageView asked = { bytes, got, off0, off0, off0 + got }; /* the page as it was read */
    if (!c && lo) {
        /* a mapping's page: a runtime's own heap, if one of the program's says it is */
        for (u32 id = 1; id < Alloc_Count() && id < 64 && !n; id++) {
            Runtime const *mr = b->look->runtimes >> id & 1 ? Runtime_Of(id) : 0;
            if (mr && mr->mapping_fields)
                n = mr->mapping_fields(p, lo, hi, &asked, arena, &rt_fields);
        }
    }
    Runtime const *rt = c && c->allocator ? Look_RuntimeOf(b->look, c->allocator) : c ? Look_RuntimeOf(b->look, 0) : 0;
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
    all.by_runtime = n;
    if (c && !n) {
        n = Dwarf_ChunkFields(p, b->look->maps, c, site_pc, b->look->chunks, b->look->count, &asked, arena, &rt_fields,
                              &all.type);
    }
    /* a field that is a pointer, its note ending in "->": what it points to after (a runtime's, debug info's) */
    {
        for (u32 f = 0; f < n; f++) {
            String8 note = rt_fields[f].note;
            u64 at = rt_fields[f].off;
            if (note.size > 2 && Str8Match(Str8Suffix(note, 2), Str8Lit("->")) && at >= off0 && at + 8 <= off0 + got) {
                u64 v = GetLE(bytes + (at - off0), 8);
                String8 says = v ? Page_WordSays(map, p, arena, v) : Str8Lit("NULL");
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
        String8 says = Page_WordSays(map, p, arena, GetLE(bytes + w, 8));
        if (says.size)
            out[k++] = (ChunkField){ at, 8, says };
    }
    all.items = out;
    all.count = k;
    return all;
}

/* a link to the chunk at index `to` of the look: to it (the page of it that v is in, if it is a big one), or
 * to its bucket while that shows a summary */
internal void span_link(Build *b, Arena *arena, Span *span, i64 to, u64 v) {
    if (!b->bucket_of)
        return; /* by type: chunks have no boxes (chunk_link knows the way) */
    Chunk const *c = &b->look->chunks[to];
    BuiltBucket *bucket = &b->buckets[b->bucket_of[to]];
    if (!bucket->promoted) {
        span->dst = bucket->id;
        return;
    }
    span->dst = Str8F(arena, "0x%llx", (unsigned long long)c->addr);
    span->tab_page = (v - c->addr) / PAGE_BYTES + 1;
    span->page = c->size > PAGE_BYTES ? span->tab_page : 0;
}

b32 Page_Find(Build *b, String8 id, Paged *out) {
    if (!b->look)
        return b_false; /* nothing built (or what was is forgotten: Map_Forget) */
    u64 addr = 0, size = 0;
    String8 where = Str8(0, 0);
    i64 ci = -1;
    if (id.size > 2 && Str8Match(Str8Prefix(id, 2), Str8Lit("0x")) && b->look->count) {
        addr = Str8ToU64(Str8Skip(id, 2), 16);
        ci = Look_ChunkAt(b->look->chunks, b->look->count, addr);
        if (ci < 0 || b->look->chunks[ci].addr != addr)
            return b_false;
        size = b->look->chunks[ci].size;
        where = b->look->sites[b->look->site[ci]].name;
        if (Look_Walked(where))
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
    *out = (Paged){ ci, addr, size, where };
    return b_true;
}

/* glibc's header, the word before the chunk: its size with the header, and its flags; empty if not its */
internal String8 malloc_header(Build *b, Proc *p, Arena *arena, Paged const *of) {
    if (of->chunk < 0 || b->look->chunks[of->chunk].allocator || of->addr < 8)
        return Str8(0, 0);
    b32 ok;
    u64 h = Rt_ReadWord(p, of->addr - 8, &ok);
    if (!ok || !(h & ~7ull))
        return Str8(0, 0);
    return Str8F(arena, "malloc: %llu B with its header%s%s%s", (unsigned long long)(h & ~7ull),
                 h & 2 ? ", mapped alone" : "", h & 4 ? ", not the main arena" : "",
                 h & 1 ? "" : ", the chunk before it free");
}

int Offset_Digits(u64 size) {
    int digits = 4;
    while (digits < 16 && size && (size - 1) >> (4 * digits))
        digits++;
    return digits;
}

void Page_Ruler(Pen *pen, int digits) {
    Out o = OutMake();
    for (u32 j = 0; j < 16; j++)
        OutF(&o, "%02x%s", j, j == 7 ? "  " : j == 15 ? "" : " ");
    Pen_Put(pen, Str8F(pen->arena, "%*s", 1 + digits + 2, ""), Paint_Heading);
    Pen_Put(pen, Str8F(pen->arena, "%.*s  0123456789abcdef", Str8Expand(OutString(&o))), Paint_Comment);
    Pen_Newline(pen);
    OutRelease(&o);
}

/* `many[300] ...`: does a part of a long array begin with this field, to which the panel leads? Its row is not folded away */
internal b32 begins_range(String8 note) {
    usize at = Str8FindByte(note, '[');
    if (at == STR8_NOT_FOUND || at + 1 >= note.size || note.str[at + 1] < '0' || note.str[at + 1] > '9')
        return b_false;
    u64 index = Str8ToU64(Str8Skip(note, at + 1), 10);
    return index % 100 == 0;
}

void Page_Rows(Pen *pen, Map *map, Proc *p, PageRows const *rows) {
    Build *b = &map->builds[map->cur];
    Arena *arena = pen->arena;
    PageFields const *said = rows->said;
    u8 const *bytes = rows->bytes;
    u64 addr = rows->of->addr, off0 = rows->off0;
    u32 got = rows->got, len = rows->len;
    b32 tab = rows->tab;
    b32 told = rows->keys != 0;
    b32 writable = !told && got == len && Edit_May(p, b, rows->of->chunk, addr + off0);
    String8 whose = told ? Str8(0, 0) : Edit_Whose(b, p, arena, rows->of->chunk);
    ChunkField *fields = said->items;
    u32 nfield = said->count;
    u32 *field_of = PushArray(arena, u32, got + 1); /* each byte's field + 1; 0: none */
    u8 *noted = PushArray(arena, u8, nfield + 1);   /* a field's note sent (on its first cell) */
    for (u32 f = 0; f < nfield; f++)
        for (u64 j = Max(fields[f].off, off0); j < fields[f].off + fields[f].len && j < off0 + got; j++)
            if (!field_of[j - off0])
                field_of[j - off0] = f + 1;

    if (!got) {
        Pen_Put(pen, Str8Lit("(not readable)"), Paint_Comment);
        Pen_Newline(pen);
    }
    int digits = rows->digits;
    u32 cache_line = Spread_Units().line;
    /* rows of 16, the pointers to chunks on the map in their colour and named after the row */
    u32 same = 0; /* rows like the one before, folded into one line (as hexdump does) */
    for (u32 off = 0; off < got; off += 16) {
        char line[176];
        MemSet(line, ' ', sizeof(line));
        u32 row = Min(16u, got - off);
        b32 like = off >= 16 && row == 16 && MemMatch(bytes + off, bytes + off - 16, 16);
        for (u32 j = 0; j < row && like && !told; j++) {
            u32 fi = field_of[off + j];
            like = !(fi && fields[fi - 1].off == off0 + off + j && begins_range(fields[fi - 1].note));
        }
        if (like && off + 16 < got) {
            same++;
            continue;
        }
        if (same) {
            String8 fold = Str8F(arena, "*  %u rows as the one above", same + (like ? 1 : 0));
            Pen_Put(pen, fold, Paint_Comment);
            Pen_Newline(pen);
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
        u32 line_no = pen->line;
        /* (the row's sign stands out where in the row a cache line of the processor begins, by the address and not by the offset) */
        b32 begins = (0 - (addr + off0 + off)) % cache_line < 16;
        Span_Add(&pen->spans, arena, line_no, 1, 1, begins ? Paint_Keyword : Paint_Comment);
        Span_Add(&pen->spans, arena, line_no, 2, (u32)w0 - 1, Paint_Comment);
        String8 tail = Str8(0, 0);
        b32 leads[2] = { 0 };      /* and whether it leads anywhere known */
        String8 in_ptr[2] = { 0 }; /* what each word points to, if a chunk: said with each of its bytes */
        for (u32 w = 0; w + 8 <= row && !told; w += 8) {
            u64 v = GetLE(bytes + off + w, 8);
            i64 to = v >= b->look->chunks[0].addr ? Look_ChunkAt(b->look->chunks, b->look->count, v) : -1;
            leads[w / 8] = to >= 0 || (v >= 4096 && Maps_Find(b->look->maps, v));
            if (to < 0)
                continue;
            b32 in_page = Look_IsPage(b->look, to);
            in_ptr[w / 8] = in_page || v == b->look->chunks[to].addr
                                ? Str8F(arena, "  in a pointer to 0x%llx", (unsigned long long)v)
                                : Str8F(arena, "  in a pointer to 0x%llx (0x%llx +%llu)", (unsigned long long)v,
                                        (unsigned long long)b->look->chunks[to].addr,
                                        (unsigned long long)(v - b->look->chunks[to].addr));
            u64 base = b->look->chunks[to].addr;
            String8 named = Str8F(arena, "0x%llx", (unsigned long long)base);
            /* In the editor its bytes are bytes like others, in a colour of their own: the panel says where it leads,
             * and is the way there. Else a link over the whole of it, and over its chunk's name after the row */
            if (tab || in_page)
                continue;
            span_link(b, arena, Span_Add(&pen->spans, arena, line_no, hex0 + w * 3 + (w >= 8) + 1, 23, Paint_Type), to,
                      v);
            span_link(b, arena, Span_Add(&pen->spans, arena, line_no, n + (u32)tail.size + 6, (u32)named.size, 0), to,
                      v);
            tail = Str8F(arena, "%.*s  -> %.*s%s", Str8Expand(tail), Str8Expand(named), v == base ? "" : " (inside)");
        }
        /* a cell for each byte: its hex digits and its character, one key (its offset), so lopan's cursor
         * lights both. A byte in a field has the field's key, so all of its bytes light together. The
         * note goes once, on a key's first cell: lopan takes it for the others. A zero byte is greyed;
         * the rest take the colour of what is over them (a pointer's, the characters') */
        for (u32 j = 0; j < row; j++) {
            u64 at = off0 + off + j;
            u8 v = bytes[off + j];
            u32 fi = field_of[off + j];
            String8 key, note = Str8(0, 0);
            b32 lead = told ? fi && rows->leads[fi - 1] : leads[j / 8];
            if (fi) {
                ChunkField *fd = &fields[fi - 1];
                key = told ? rows->keys[fi - 1]
                           : Str8F(arena, "f%llx%.*s", (unsigned long long)fd->off, Str8Expand(rows->key_tail));
                if (!noted[fi - 1]) {
                    note = Str8F(arena, "+0x%llx  %.*s", (unsigned long long)fd->off, Str8Expand(fd->note));
                    noted[fi - 1] = 1;
                }
            } else {
                key = told ? rows->rest_key
                           : Str8F(arena, "+%llx%.*s", (unsigned long long)at, Str8Expand(rows->key_tail));
                String8 ch = v >= 32 && v < 127 ? Str8F(arena, " '%c'", (char)v) : Str8Lit("");
                note = Str8F(arena, "+0x%llx = 0x%02x %u%.*s%.*s", (unsigned long long)at, v, v, Str8Expand(ch),
                             Str8Expand(in_ptr[j / 8]));
            }
            Span *hex = Span_Add(&pen->spans, arena, line_no, hex0 + j * 3 + (j >= 8) + 1, 2,
                                 tab && lead          ? Paint_Type
                                 : v && (fi || !told) ? 0
                                                      : Paint_Comment);
            hex->key = key;
            hex->note = note;
            /* what may be written (its mapping lets it): a field of 1, 2, 4 or 8 bytes whole, as a number;
             * any other byte alone. The id says where, and what is there now: a write is refused if it is
             * not any more */
            if (writable) {
                ChunkField *fd = fi ? &fields[fi - 1] : 0;
                b32 whole = fd && fd->off >= off0 && fd->off + fd->len <= off0 + got;
                if (whole && (fd->len == 1 || fd->len == 2 || fd->len == 4 || fd->len == 8)) {
                    u8 const *of_field = bytes + (fd->off - off0);
                    hex->edit = Edit_Id(arena, Edit_Kind(fd->note, of_field, fd->len), addr + fd->off, of_field,
                                        fd->len, whose);
                } else {
                    hex->edit = Edit_Id(arena, Write_Byte, addr + at, &bytes[off + j], 1, whose);
                }
            }
            Span_Add(&pen->spans, arena, line_no, asc0 + j + 1, 1, tab && lead ? Paint_Type : 0)->key = key;
        }
        Span_Add(&pen->spans, arena, line_no, asc0 + 1, row, Paint_String);
        OutStr(&pen->out, Str8(line, n));
        if (tail.size) {
            Span_Add(&pen->spans, arena, line_no, n + 1, (u32)tail.size, Paint_Comment);
            OutStr(&pen->out, tail);
        }
        Pen_Newline(pen);
    }
    if (got && got < len) {
        String8 more = Str8F(arena, "(the rest, %u bytes, not readable)", len - got);
        Pen_Put(pen, more, Paint_Comment);
        Pen_Newline(pen);
    }
}

internal void block_add(Block *out, Look const *look, u32 chunk) {
    out->apart = out->apart || (out->count && out->chunks[out->count - 1] + 1 != chunk);
    out->chunks[out->count] = chunk;
    out->starts[out->count++] = out->total;
    out->total += Max(look->chunks[chunk].size, 1ull);
}

b32 Block_Find(Build *b, Proc *p, Arena *arena, String8 id, Block *out) {
    MemZero(out, sizeof(*out));
    Look *look = b->look;
    if (look && Str8HasPrefix(id, Str8Lit("type/"))) { /* a type of debug info's */
        TypeSource from;
        u32 *its,
            count = Source_Of(look, p, arena, &from) ? Source_Chunks(&from, look, arena, Str8Skip(id, 5), &its) : 0;
        out->chunks = PushArrayNoZero(arena, u32, count + 1);
        out->starts = PushArrayNoZero(arena, u64, count + 1);
        for (u32 i = 0; i < count; i++)
            block_add(out, look, its[i]);
        return count > 0;
    }
    if (look && b->by_type && Str8HasPrefix(id, Str8Lit("site-"))) { /* C's, beside a runtime's lines */
        out->chunks = PushArrayNoZero(arena, u32, look->count + 1);
        out->starts = PushArrayNoZero(arena, u64, look->count + 1);
        for (u32 i = 0; i < look->count; i++)
            if (!look->chunks[i].allocator && Str8Match(look->sites[look->site[i]].name, Str8Skip(id, 5)))
                block_add(out, look, i);
        return out->count > 0;
    }
    if (!look || !b->bucket_of || !look->count)
        return b_false;
    /* a bucket's id is its group's, `/`, and where it is */
    u8 *under = PushArray(arena, u8, b->bucket_count + 1);
    b32 any = b_false;
    for (u32 i = 0; i < b->bucket_count; i++) {
        String8 in = b->buckets[i].id;
        under[i] = Str8Match(in, id) || (in.size > id.size && Str8HasPrefix(in, id) && in.str[id.size] == '/');
        any = any || under[i];
    }
    if (!any)
        return b_false;
    out->chunks = PushArrayNoZero(arena, u32, look->count);
    out->starts = PushArrayNoZero(arena, u64, look->count);
    for (u32 i = 0; i < look->count; i++) {
        if (!under[b->bucket_of[i]])
            continue;
        block_add(out, look, i);
    }
    return out->count > 0;
}

internal int lit_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u32 x = *(u32 const *)a, y = *(u32 const *)b;
    return x < y ? -1 : x > y;
}

MapLit Map_Chosen(Map *map, Proc *p, Arena *arena, String8 id) {
    Build *b = &map->builds[map->cur];
    MapLit lit = { 0 };
    if (!b->look || !id.size || Str8Match(id, Str8Lit(".")))
        return lit;
    u32 *its = PushArrayNoZero(arena, u32, b->look->count + 1), count = 0;
    Block block;
    Paged one;
    if (Page_Find(b, id, &one)) {
        if (one.chunk >= 0)
            its[count++] = (u32)one.chunk;
    } else if (Block_Find(b, p, arena, id, &block)) {
        MemCopy(its, block.chunks, block.count * sizeof(u32));
        count = block.count;
    } else if (b->by_type) { /* a box of types, or of call sites: what is in those */
        u8 *under = PushArray(arena, u8, b->tree_count + 1);
        for (u32 i = 1; i < b->tree_count; i++) { /* (a box stands before those in it) */
            under[i] = Str8Match(b->tree[i].id, id) || under[b->tree[i].parent];
            if (!under[i] || b->tree[i].kind != N_Type || !Block_Find(b, p, arena, b->tree[i].id, &block))
                continue;
            block.count = Min(block.count, b->look->count - count); /* (a chunk is of one type) */
            MemCopy(its + count, block.chunks, block.count * sizeof(u32));
            count += block.count;
        }
        Sort(its, count, sizeof(u32), lit_cmp, 0);
    }
    lit.addrs = PushArrayNoZero(arena, u64, count + 1);
    lit.borns = PushArrayNoZero(arena, u64, count + 1);
    lit.count = count;
    for (u32 i = 0; i < count; i++) {
        lit.addrs[i] = b->look->chunks[its[i]].addr;
        lit.borns[i] = b->look->chunks[its[i]].born_ns;
    }
    return lit;
}

u32 Block_At(Block const *block, u64 at) {
    u32 after = SortedAfterKeys(block->starts, block->count, at);
    return after ? after - 1 : 0;
}

/* `on 41 cache lines, 16 would do`: how tight the chunks of a box lie; empty for one alone */
internal String8 block_tight(Arena *arena, Block const *block, Look const *look) {
    if (block->count < 2)
        return Str8(0, 0);
    SpreadUnits units = Spread_Units();
    SpreadCount c = { 0 };
    for (u32 i = 0; i < block->count; i++)
        Spread_Add(&c, units, look->chunks[block->chunks[i]].addr, look->chunks[block->chunks[i]].size);
    Spread s = Spread_Told(&c, units);
    if (s.lines <= s.lines_least + s.lines_least / 20)
        return Str8F(arena, "; on %.*s cache lines, as tight as can be", Str8Expand(Types_Number(arena, s.lines)));
    return Str8F(arena, "; on %.*s cache lines, %.*s would do side by side", Str8Expand(Types_Number(arena, s.lines)),
                 Str8Expand(Types_Number(arena, s.lines_least)));
}

b32 None_Left(Map *map, Arena *arena, String8 id, u64 k, u64 page, b32 bytes, String8 *text, String8 *spans) {
    TypeAbout about;
    if (!k || !Str8HasPrefix(id, Str8Lit("type/")) || !Types_About(map, arena, id, &about) || !about.type.chunks ||
        (k - 1) >= ((bytes ? about.type.bytes : about.type.count) + page - 1) / page)
        return b_false;
    *text = Str8F(arena,
                  "None of these is found now, of %.*s counted: the program may have freed them since. "
                  "The next look may find others.\n",
                  Str8Expand(Types_Number(arena, about.type.count)));
    *spans = Str8(0, 0);
    return b_true;
}

/* bytes of one chunk or mapping, read now */
internal u8 *page_bytes(Proc *p, Arena *arena, u64 addr, u32 len, u32 *got) {
    u8 *bytes = PushArray(arena, u8, len + 8);
    *got = 0;
    Proc_ReadOwn(p, &addr, &bytes, &len, got, 1);
    return bytes;
}

b32 Page_Part(Pen *pen, Map *map, Proc *p, b32 paused, i64 chunk, u64 off, u64 size, u64 k) {
    Build *b = &map->builds[map->cur];
    Look *look = b->look;
    Arena *arena = pen->arena;
    Chunk const *c = &look->chunks[chunk];
    size = off < c->size ? Min(size, c->size - off) : 0;
    u64 from = off + (k - 1) * PAGE_BYTES;
    if (!k || from >= off + size)
        return b_false;
    u32 len = (u32)Min((u64)PAGE_BYTES, off + size - from), got;
    u8 *bytes = page_bytes(p, arena, c->addr + from, len, &got);
    /* (what was read may be another's by now) */
    if (!Look_Lives(look, (u32)chunk)) {
        Pen_Line(pen, Str8Lit("this one is gone: the program freed it since the last look"), Paint_Comment);
        return b_true;
    }
    Site const *site = &look->sites[look->site[chunk]];
    Paged of = { chunk, c->addr, c->size, site->name };
    PageFields said = Page_FieldsOf(map, p, arena, c, site->pc, c->addr, c->addr + c->size, from, bytes, got);
    Pen_Put(pen,
            Str8F(arena, "%.*s, %.*s at 0x%llx%s%.*s", Str8Expand(said.type.size ? said.type : site->name),
                  Str8Expand(Map_SizeText(arena, size)), (unsigned long long)(c->addr + off),
                  paused ? "; read now, not at the pause" : "",
                  Str8Expand(Edit_Said(arena, p, b, chunk, c->addr + off))),
            Paint_Comment);
    Pen_Newline(pen);
    int digits = Offset_Digits(c->size);
    if (got)
        Page_Ruler(pen, digits);
    Page_Rows(pen, map, p,
              &(PageRows){ .of = &of,
                           .said = &said,
                           .off0 = from,
                           .bytes = bytes,
                           .got = got,
                           .len = len,
                           .tab = b_true,
                           .digits = digits });
    return b_true;
}

internal b32 block_page(Map *map, Proc *p, b32 paused, Arena *arena, String8 id, u64 k, b32 tab, String8 *text,
                        String8 *spans) {
    enum {
        GAP_SAID = 64 /* more between two chunks than malloc's own header and what it rounds up to */
    };
    Build *b = &map->builds[map->cur];
    Look *look = b->look;
    Block block = { 0 };
    if (!k || !Block_Find(b, p, arena, id, &block) || (k - 1) >= (block.total + PAGE_BYTES - 1) / PAGE_BYTES)
        return !block.count && None_Left(map, arena, id, k, PAGE_BYTES, b_true, text, spans);
    u64 from = (k - 1) * PAGE_BYTES, to = Min(from + PAGE_BYTES, block.total);
    u32 first = Block_At(&block, from), last = Block_At(&block, to - 1);

    Pen pen = { .arena = arena, .out = OutMake(), .line = 1, .col = 1 };
    Pen_Put(&pen,
            Str8F(arena, "%u chunk%s, by address%.*s%s%s%.*s", block.count, block.count == 1 ? "" : "s",
                  Str8Expand(block_tight(arena, &block, look)),
                  block.apart ? "; others lie between them in memory" : "",
                  paused ? "; read now, not at the pause" : "",
                  Str8Expand(Edit_Said(arena, p, b, block.chunks[first], look->chunks[block.chunks[first]].addr))),
            Paint_Comment);
    Pen_Newline(&pen);

    /* the bytes of all of them, read at once */
    u32 shown = last - first + 1;
    u64 *src = PushArrayNoZero(arena, u64, shown), *offs = PushArrayNoZero(arena, u64, shown);
    u8 **bytes = PushArrayNoZero(arena, u8 *, shown);
    u32 *lens = PushArrayNoZero(arena, u32, shown), *got = PushArray(arena, u32, shown);
    for (u32 i = 0; i < shown; i++) {
        Chunk const *c = &look->chunks[block.chunks[first + i]];
        u64 start = block.starts[first + i];
        offs[i] = from > start ? from - start : 0;
        lens[i] = (u32)(Min(c->size, to - start) - Min(offs[i], c->size));
        src[i] = c->addr + offs[i];
        bytes[i] = PushArray(arena, u8, lens[i] + 8);
    }
    Proc_ReadOwn(p, src, bytes, lens, got, shown);

    int digits = 4;
    for (u32 i = 0; i < shown; i++)
        digits = Max(digits, Offset_Digits(look->chunks[block.chunks[first + i]].size));
    if (tab)
        Page_Ruler(&pen, digits);
    for (u32 i = 0; i < shown; i++) {
        u32 at = block.chunks[first + i];
        Chunk const *c = &look->chunks[at];
        Site const *site = &look->sites[look->site[at]];
        String8 where = Look_Walked(site->name) ? Str8Lit("walked") : site->name;
        if (first + i && block.chunks[first + i - 1] + 1 == at && !offs[i]) {
            Chunk const *before = &look->chunks[at - 1];
            u64 gap = c->addr - Min(before->addr + before->size, c->addr);
            Mapping *in = Maps_Find(look->maps, c->addr);
            if (gap > GAP_SAID && in && in->lo <= before->addr) {
                Pen_Put(&pen, Str8F(arena, "%.*s with no chunk in it", Str8Expand(Map_SizeText(arena, gap))),
                        Paint_Comment);
                Pen_Newline(&pen);
            }
        }
        /* (what was read may be another's by now: then none of it is shown) */
        b32 gone = !Look_Lives(look, at);
        PageFields said = { 0 };
        if (got[i] && !gone)
            said = Page_FieldsOf(map, p, arena, c, site->pc, c->addr, c->addr + c->size, offs[i], bytes[i], got[i]);

        /* Whose the rows under it are: a title, which lopan puts beside the first of them where there is room (the
         * tab's flag `aside`), and which doesn't take the place of the numbers it keeps in sight (Page_Ruler) */
        Pen_Put(&pen, said.type.size ? said.type : where, Paint_Heading);
        OutStr(&pen.out, Str8Lit("  "));
        pen.col += 2;
        Span *title = Pen_Put(&pen, Str8F(arena, "0x%llx", (unsigned long long)c->addr), Paint_Type);
        if (tab) /* (a click chooses: the panel has the way to its box) */
            title->key = Str8F(arena, "+%llx@%llx", (unsigned long long)offs[i], (unsigned long long)c->addr);
        else
            span_link(b, arena, title, at, c->addr);
        String8 more = Str8F(arena, "  %.*s%s%.*s", Str8Expand(Map_SizeText(arena, c->size)),
                             said.type.size ? ", " : "", Str8Expand(said.type.size ? where : Str8(0, 0)));
        if (offs[i])
            more = Str8F(arena, "%.*s, from +0x%llx on", Str8Expand(more), (unsigned long long)offs[i]);
        if (gone)
            more = Str8F(arena, "%.*s, gone: the program freed it since the last look", Str8Expand(more));
        Pen_Put(&pen, more, Paint_Comment);
        Pen_Newline(&pen);
        if (c->size && !gone) {
            Paged of = { at, c->addr, c->size, where };
            String8 key_tail = Str8F(arena, "@%llx", (unsigned long long)c->addr);
            Page_Rows(&pen, map, p,
                      &(PageRows){ .of = &of,
                                   .said = &said,
                                   .off0 = offs[i],
                                   .bytes = bytes[i],
                                   .got = got[i],
                                   .len = lens[i],
                                   .tab = tab,
                                   .key_tail = key_tail,
                                   .digits = digits });
        }
    }
    *text = Str8Copy(arena, OutString(&pen.out));
    *spans = Spans_Text(arena, &pen.spans);
    OutRelease(&pen.out);
    return b_true;
}

b32 Map_OfChunks(Map *map, Arena *arena, String8 id) {
    TypeAbout about;
    if (Str8HasPrefix(id, Str8Lit("line/")) || Str8HasPrefix(id, Str8Lit("made/")))
        return b_false; /* (by call site: what a runtime made) */
    if (Str8HasPrefix(id, Str8Lit("thousand/")))
        return b_false; /* (a part of a type's objects: as those of a runtime's, whoever says them) */
    return !Str8HasPrefix(id, Str8Lit("type/")) || (Types_About(map, arena, id, &about) && about.type.chunks);
}

b32 Map_PageMoves(Map *map, Arena *arena, String8 id) {
    Build *b = &map->builds[map->cur];
    Paged of;
    if (!b->look)
        return b_false;
    if (Str8HasPrefix(id, Str8Lit("0x")) && Page_Find(b, id, &of) && of.chunk >= 0) {
        u32 allocator = b->look->chunks[of.chunk].allocator;
        Runtime const *rt = allocator ? Look_RuntimeOf(b->look, allocator) : 0;
        return rt && rt->moves;
    }
    if (Str8HasPrefix(id, Str8Lit("type/")) && Map_OfChunks(map, arena, id))
        return b_false; /* (by debug info: malloc's) */
    for (u32 i = 1; i < Alloc_Count() && i < 64; i++) {
        Runtime const *rt = b->look->runtimes >> i & 1 ? Runtime_Of(i) : 0;
        if (rt && rt->moves)
            return b_true;
    }
    return b_false;
}

b32 Map_Page(Map *map, Proc *p, b32 paused, Arena *arena, String8 id, u64 k, b32 tab, String8 *text, String8 *spans) {
    Build *b = &map->builds[map->cur];
    Paged of;
    if (!Page_Find(b, id, &of))
        return block_page(map, p, paused, arena, id, k, tab, text, spans);
    i64 ci = of.chunk;
    u64 addr = of.addr, size = of.size;
    String8 where = of.where;
    u64 pages = (size + PAGE_BYTES - 1) / PAGE_BYTES;
    if (!k || k > pages)
        return b_false;
    u64 off0 = (k - 1) * PAGE_BYTES;
    u32 len = (u32)Min((u64)PAGE_BYTES, size - off0);
    u32 got;
    u8 *bytes = page_bytes(p, arena, addr + off0, len, &got);
    /* what its bytes are, field by field: its runtime's say, then pointers and code anyone's are */
    PageFields said =
        Page_FieldsOf(map, p, arena, ci >= 0 ? &b->look->chunks[ci] : 0,
                      ci >= 0 ? b->look->sites[b->look->site[ci]].pc : 0, addr, addr + size, off0, bytes, got);

    Pen pen = { .arena = arena, .out = OutMake(), .line = 1, .col = 1 };
    String8 header = malloc_header(b, p, arena, &of);
    String8 malloc_head = header.size ? Str8F(arena, "  (%.*s)", Str8Expand(header)) : Str8(0, 0);
    if (said.type.size)
        malloc_head =
            Str8F(arena, "  %.*s%s%.*s", Str8Expand(said.type),
                  Str8FindSubstr(said.type, Str8Lit("as you chose")) == STR8_NOT_FOUND ? " (its debug info)" : "",
                  Str8Expand(malloc_head));
    /* its first line: which page, where, of what; read now (a pause holds the map, not this) */
    String8 head = Str8F(arena, "page %llu of %llu  +%llx..+%llx  of 0x%llx  %.*s  %.*s%.*s%s", (unsigned long long)k,
                         (unsigned long long)pages, (unsigned long long)off0, (unsigned long long)(off0 + len),
                         (unsigned long long)addr, Str8Expand(where), Str8Expand(Map_SizeText(arena, size)),
                         Str8Expand(malloc_head), paused ? "  (read now, not at the pause)" : "");
    u32 head_len = (u32)Str8F(arena, "page %llu of %llu", (unsigned long long)k, (unsigned long long)pages).size;
    if (tab) {
        /* the window says which page itself, and the panel the rest */
        String8 what = said.type.size ? said.type : ci >= 0 ? where : Str8Lit("a mapping");
        head = Str8F(arena, "%.*s, %.*s at 0x%llx%s%.*s%s", Str8Expand(what), Str8Expand(Map_SizeText(arena, size)),
                     (unsigned long long)addr, header.size ? "; " : "", Str8Expand(header),
                     paused ? "; read now, not at the pause" : "");
        head = Str8F(arena, "%.*s%.*s", Str8Expand(head), Str8Expand(Edit_Said(arena, p, b, ci, addr)));
        head_len = (u32)head.size;
    }
    Pen_Put(&pen, Str8Prefix(head, head_len), tab ? Paint_Comment : Paint_Keyword);
    OutStr(&pen.out, Str8Skip(head, head_len));
    Pen_Newline(&pen);
    /* A chunk's links to it are those found in the chunks that are shown: a pointer is known by reading
     * the chunk it is in, and only chunks in sight are read. So none shown is not none: said here, or a
     * chunk that is held reads as one that is lost */
    if (ci >= 0 && k == 1 && !tab) {
        /* (what is not looked for is said, where silence would read as "nothing does") */
        String8 note = Str8Lit("What points to it: only looked for among the chunks on screen. A variable or a "
                               "thread's stack may hold it too: which one is not looked for.");
        Pen_Put(&pen, note, Paint_Comment);
        Pen_Newline(&pen);
    }
    if (tab && got)
        Page_Ruler(&pen, Offset_Digits(size));
    Page_Rows(&pen, map, p,
              &(PageRows){ .of = &of,
                           .said = &said,
                           .off0 = off0,
                           .bytes = bytes,
                           .got = got,
                           .len = len,
                           .tab = tab,
                           .digits = Offset_Digits(size) });
    *text = Str8Copy(arena, OutString(&pen.out));
    *spans = Spans_Text(arena, &pen.spans);
    OutRelease(&pen.out);
    return b_true;
}

/* the way to a chunk; by type there are no boxes of chunks, and it leads to the object there, if its type is known */
internal void chunk_link(Pen *pen, Build *b, Proc *p, Span *span, i64 chunk, u64 at) {
    Arena *arena = pen->arena;
    if (b->bucket_of) {
        span_link(b, arena, span, chunk, at);
        return;
    }
    if (!pen->from_asked) {
        TypeSource *from = PushStruct(arena, TypeSource);
        pen->from = Source_Of(b->look, p, arena, from) ? from : 0;
        pen->from_asked = b_true;
    }
    HeapObject there;
    if (pen->from && Source_ObjectAt(pen->from, arena, at, &there))
        span->dst = Types_ObjectId(arena, there.addr, there.mark, there.when, there.place, there.key);
}

Span *Panel_Pointer(Pen *pen, Map *map, Proc *p, u64 to, String8 edit) {
    Build *b = &map->builds[map->cur];
    i64 chunk = to ? Look_ChunkAt(b->look->chunks, b->look->count, to) : -1;
    String8 shown = to ? Str8F(pen->arena, "0x%llx", (unsigned long long)to) : Str8Lit("NULL");
    Span *span = Pen_Put(pen, shown, chunk >= 0 ? Paint_Type : Paint_Number);
    span->edit = edit;
    if (to)
        span->note = Page_WordSays(map, p, pen->arena, to);
    if (chunk >= 0)
        chunk_link(pen, b, p, span, chunk, to);
    return span;
}

void Panel_ChunkLink(Pen *pen, Build *b, Proc *p, i64 chunk) {
    if (!pen->key_tail.size || chunk < 0 || (b->bucket_of && !b->buckets[b->bucket_of[chunk]].promoted))
        return;
    u64 addr = b->look->chunks[chunk].addr;
    Pen_Put(pen, Str8Lit("its own box: "), Paint_Comment);
    Span *link = Pen_Put(pen, Str8F(pen->arena, "0x%llx", (unsigned long long)addr), Paint_Type);
    chunk_link(pen, b, p, link, chunk, addr);
    Pen_Newline(pen);
}
