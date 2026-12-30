/*
 * Line numbers from debug info (DWARF 2 to 5, .debug_line): which file and line an address was compiled
 * from, and which file a declaration's number means.
 *
 * Each unit has a table: a header with its directories and files, then a program for a small machine
 * whose rows say "from this address on, that line". What a type or an address is, heap_dwarf.c says.
 */

#define _GNU_SOURCE
#include "heap_lines.h"
#include "base_sort.h"

#include <string.h>

enum {
    Path_name = 1, /* what a file's or directory's entry holds (DW_LNCT_*) */
    Path_dir = 2,
};

/* a place in a section; what is read past its end is 0, and `bad` says so */
typedef struct {
    String8 s;
    u64 at;
    b32 bad;
} Reader;

internal u64 rd_fixed(Reader *r, u32 n) {
    if (n > r->s.size || r->at > r->s.size - n) {
        r->bad = b_true;
        return 0;
    }
    u64 v = GetLE(r->s.str + r->at, n);
    r->at += n;
    return v;
}

internal u64 rd_uleb(Reader *r) {
    u64 v = 0;
    for (u32 shift = 0; !r->bad; shift += 7) {
        u64 b = rd_fixed(r, 1);
        if (shift < 64)
            v |= (b & 0x7f) << shift;
        if (!(b & 0x80))
            break;
    }
    return v;
}

internal i64 rd_sleb(Reader *r) {
    u64 v = 0;
    for (u32 shift = 0; !r->bad;) {
        u64 b = rd_fixed(r, 1);
        if (shift < 64)
            v |= (b & 0x7f) << shift;
        shift += 7;
        if (!(b & 0x80)) {
            if (shift < 64 && (b & 0x40))
                v |= ~0ull << shift;
            break;
        }
    }
    return (i64)v;
}

internal String8 rd_string(Reader *r) {
    if (r->at >= r->s.size) {
        r->bad = b_true;
        return Str8(0, 0);
    }
    String8 rest = Str8Skip(r->s, r->at);
    String8 text = Str8(rest.str, strnlen((char const *)rest.str, rest.size));
    r->at += text.size + 1;
    return text;
}

/* one value of an entry of version 5: a text, or a number; `bad` if its form is not known */
internal void rd_form(Reader *r, String8 line_str, u64 form, String8 *text, u64 *number) {
    *text = Str8(0, 0);
    *number = 0;
    switch (form) {
    case 0x08: /* string */
        *text = rd_string(r);
        break;
    case 0x1f: { /* line_strp */
        Reader named = { line_str, rd_fixed(r, 4), b_false };
        *text = rd_string(&named);
        break;
    }
    case 0x0e: /* strp: in .debug_str, which is not kept: a file without a name */
        rd_fixed(r, 4);
        break;
    case 0x0b: /* data1 */
        *number = rd_fixed(r, 1);
        break;
    case 0x05: /* data2 */
        *number = rd_fixed(r, 2);
        break;
    case 0x06: /* data4 */
        *number = rd_fixed(r, 4);
        break;
    case 0x07: /* data8 */
        *number = rd_fixed(r, 8);
        break;
    case 0x0f: /* udata */
        *number = rd_uleb(r);
        break;
    case 0x1e: /* data16: a checksum */
        rd_fixed(r, 8);
        rd_fixed(r, 8);
        break;
    default:
        r->bad = b_true;
    }
}

/* a unit's table: its header read, `r` where its program starts and ending where the table does */
typedef struct {
    Reader r;
    u32 version, address_size;
    u32 least_step, line_range, opcode_base;
    i32 line_base;
    u8 const *operands; /* of each standard opcode, how many it has */
    Reader names;       /* the directories and files, not read yet */
} Table;

internal b32 table_open(LineSections const *sections, u64 unit, Table *t) {
    MemZero(t, sizeof(*t));
    Reader r = { sections->line, unit, b_false };
    u64 length = rd_fixed(&r, 4);
    if (r.bad || length >= 0xfffffff0 || length > r.s.size - r.at)
        return b_false; /* 64-bit DWARF: not read */
    r.s = Str8Prefix(r.s, r.at + length);

    t->version = (u32)rd_fixed(&r, 2);
    if (t->version < 2 || t->version > 5)
        return b_false;
    t->address_size = 8;
    if (t->version >= 5) {
        t->address_size = (u32)rd_fixed(&r, 1);
        rd_fixed(&r, 1); /* a segment selector's size */
    }
    u64 header = rd_fixed(&r, 4);
    u64 program = r.at + header;
    t->least_step = (u32)rd_fixed(&r, 1);
    if (t->version >= 4)
        rd_fixed(&r, 1); /* operations in an instruction: 1 on the machines known here */
    rd_fixed(&r, 1);     /* whether a row begins a statement */
    t->line_base = (i8)rd_fixed(&r, 1);
    t->line_range = (u32)rd_fixed(&r, 1);
    t->opcode_base = (u32)rd_fixed(&r, 1);
    if (r.bad || !t->opcode_base || !t->line_range || program > r.s.size || r.at + t->opcode_base - 1 > program)
        return b_false;
    t->operands = r.s.str + r.at;
    r.at += t->opcode_base - 1;

    t->names = r;
    t->names.s = Str8Prefix(r.s, program);
    t->r = r;
    t->r.at = program;
    return b_true;
}

/* DIR/NAME, or NAME alone if it says where it is from the root */
internal String8 path_join(Arena *arena, String8 dir, String8 name) {
    if (!dir.size || (name.size && name.str[0] == '/'))
        return name;
    return Str8F(arena, "%.*s/%.*s", Str8Expand(dir), Str8Expand(name));
}

/* entry `want` of the list at r (version 5: the directories, or the files): its name and its directory */
internal b32 entry_v5(Reader *r, String8 line_str, u64 want, String8 *name, u64 *dir) {
    u64 content[16], form[16];
    u32 formats = (u32)rd_fixed(r, 1);
    if (formats > 16)
        r->bad = b_true;
    for (u32 i = 0; i < formats && !r->bad; i++) {
        content[i] = rd_uleb(r);
        form[i] = rd_uleb(r);
    }
    u64 count = rd_uleb(r);
    b32 found = b_false;
    for (u64 e = 0; e < count && formats && !r->bad; e++) {
        for (u32 i = 0; i < formats && !r->bad; i++) {
            String8 text;
            u64 number;
            rd_form(r, line_str, form[i], &text, &number);
            if (e == want && content[i] == Path_name)
                *name = text;
            if (e == want && content[i] == Path_dir)
                *dir = number;
        }
        found = found || (e == want && !r->bad);
    }
    return found && !r->bad;
}

/* where a file is, from its directory's and its unit's */
internal String8 path_whole(Arena *arena, String8 unit_dir, String8 dir, String8 name) {
    return Str8Copy(arena, path_join(arena, path_join(arena, unit_dir, dir), name));
}

/* all entries of such a list, up to `most`; dirs: of each its directory, 0: not asked. How many */
internal u32 entries_v5(Reader *r, String8 line_str, String8 *names, u64 *dirs, u32 most) {
    u64 content[16], form[16];
    u32 formats = (u32)rd_fixed(r, 1), n = 0;
    if (formats > 16)
        r->bad = b_true;
    for (u32 i = 0; i < formats && !r->bad; i++) {
        content[i] = rd_uleb(r);
        form[i] = rd_uleb(r);
    }
    u64 count = rd_uleb(r);
    for (u64 e = 0; e < count && formats && !r->bad; e++) {
        for (u32 i = 0; i < formats && !r->bad; i++) {
            String8 text;
            u64 number;
            rd_form(r, line_str, form[i], &text, &number);
            if (e < most && content[i] == Path_name)
                names[e] = text;
            if (e < most && dirs && content[i] == Path_dir)
                dirs[e] = number;
        }
        n += e < most && !r->bad;
    }
    return n;
}

internal String8 table_file(LineSections const *sections, Table const *t, String8 unit_dir, u64 file, Arena *arena) {
    Reader r = t->names;
    String8 name = Str8(0, 0), dir = Str8(0, 0);
    u64 dir_at = 0;
    if (t->version >= 5) {
        /* the files come after the directories: those are passed over first, and read again for the one meant */
        u64 unused;
        Reader dirs = r;
        entry_v5(&r, sections->line_str, ~0ull, &name, &unused);
        if (!entry_v5(&r, sections->line_str, file, &name, &dir_at) ||
            !entry_v5(&dirs, sections->line_str, dir_at, &dir, &unused))
            return Str8(0, 0);
    } else {
        /* directories, each a text, an empty one the last; then files: a text and three numbers. Both are
         * counted from 1; directory 0 is the unit's */
        Reader dirs = r;
        while (rd_string(&r).size) {
        }
        for (u64 i = 1; !r.bad; i++) {
            String8 text = rd_string(&r);
            if (!text.size)
                return Str8(0, 0);
            u64 in = rd_uleb(&r);
            rd_uleb(&r);
            rd_uleb(&r);
            if (i == file) {
                name = text;
                dir_at = in;
                break;
            }
        }
        for (u64 i = 1; i <= dir_at && !dirs.bad; i++)
            dir = rd_string(&dirs);
    }
    if (!name.size)
        return Str8(0, 0);
    return path_whole(arena, unit_dir, dir, name);
}

String8 Lines_File(LineSections const *sections, u64 unit, String8 unit_dir, u64 file, Arena *arena) {
    Table t;
    return table_open(sections, unit, &t) ? table_file(sections, &t, unit_dir, file, arena) : Str8(0, 0);
}

String8 *Lines_Files(LineSections const *sections, u64 unit, String8 unit_dir, Arena *arena, u32 *count) {
    Table t;
    *count = 0;
    if (!table_open(sections, unit, &t))
        return 0;
    ArenaTemp tmp = ScratchGet(&arena, 1);
    Reader r = t.names;
    /* (an entry takes a byte at least) */
    u32 most = (u32)Min(r.s.size - Min(r.at, r.s.size) + 1, (u64)LINE_FILES);
    String8 *dirs = PushArray(tmp.arena, String8, most + 1), *files = PushArray(arena, String8, most + 1);
    u32 dir_count = 0, n = 0;
    if (t.version >= 5) {
        dir_count = entries_v5(&r, sections->line_str, dirs, 0, most);
        u64 *in = PushArray(tmp.arena, u64, most + 1);
        n = entries_v5(&r, sections->line_str, files, in, most);
        for (u32 i = 0; i < n; i++) {
            String8 dir = in[i] < dir_count ? dirs[in[i]] : Str8(0, 0);
            files[i] = files[i].size ? path_whole(arena, unit_dir, dir, files[i]) : files[i];
        }
    } else {
        /* (counted from 1, both; directory 0 is the unit's) */
        dir_count = n = 1;
        for (String8 dir = rd_string(&r); dir.size && dir_count < most; dir = rd_string(&r))
            dirs[dir_count++] = dir;
        for (String8 name = rd_string(&r); name.size && !r.bad && n < most; name = rd_string(&r)) {
            u64 in = rd_uleb(&r);
            rd_uleb(&r);
            rd_uleb(&r);
            files[n++] = path_whole(arena, unit_dir, in < dir_count ? dirs[in] : Str8(0, 0), name);
        }
    }
    ScratchRelease(tmp);
    *count = n;
    return files;
}

/* a run through a table's program: what the last row said, which holds until the next */
typedef struct {
    u64 address, file;
    i64 line;
} Row;
typedef struct {
    Table t;
    Row now, before;
    b32 has_before; /* a row of this run of addresses came before */
} Walk;
internal Row const row_start = { 0, 1, 1 };

internal b32 walk_open(LineSections const *sections, u64 unit, Walk *w) {
    *w = (Walk){ .now = row_start, .before = row_start };
    return table_open(sections, unit, &w->t);
}

/* the next stretch of addresses that are of one row, from->address up to *to; false: there are no more */
internal b32 walk_next(Walk *w, Row *from, u64 *to) {
    Table const *t = &w->t;
    Reader *r = &w->t.r;
    while (r->at < r->s.size && !r->bad) {
        b32 row = b_false, ends = b_false;
        u32 op = (u32)rd_fixed(r, 1);
        if (op >= t->opcode_base) {
            /* one that moves both, and makes a row */
            u32 both = op - t->opcode_base;
            w->now.address += (u64)(both / t->line_range) * t->least_step;
            w->now.line += t->line_base + (i32)(both % t->line_range);
            row = b_true;
        } else if (op == 0) {
            u64 size = rd_uleb(r);
            if (!size || r->bad || size > r->s.size - r->at)
                return b_false;
            u64 next = r->at + size;
            u32 what = (u32)rd_fixed(r, 1);
            if (what == 1)
                row = ends = b_true;
            else if (what == 2)
                w->now.address = rd_fixed(r, Min((u32)size - 1, 8u));
            r->at = next;
        } else if (op == 1) {
            row = b_true;
        } else if (op == 2) {
            w->now.address += rd_uleb(r) * t->least_step;
        } else if (op == 3) {
            w->now.line += rd_sleb(r);
        } else if (op == 4) {
            w->now.file = rd_uleb(r);
        } else if (op == 8) {
            w->now.address += (u64)((255 - t->opcode_base) / t->line_range) * t->least_step;
        } else if (op == 9) {
            w->now.address += rd_fixed(r, 2);
        } else {
            for (u32 i = 0; i < t->operands[op - 1]; i++)
                rd_uleb(r);
        }
        if (!row)
            continue;
        /* the row before holds from its address up to this one's */
        b32 some = w->has_before && w->before.address < w->now.address;
        *from = w->before;
        *to = w->now.address;
        w->before = w->now;
        w->has_before = !ends;
        if (ends)
            w->now = row_start;
        if (some)
            return b_true;
    }
    return b_false;
}

b32 Lines_At(LineSections const *sections, u64 unit, String8 unit_dir, u64 address, Arena *arena, String8 *path,
             u32 *line) {
    Walk w;
    Row from;
    u64 to;
    if (!walk_open(sections, unit, &w))
        return b_false;
    while (walk_next(&w, &from, &to))
        if (from.address <= address && address < to) {
            *path = table_file(sections, &w.t, unit_dir, from.file, arena);
            *line = (u32)from.line;
            return path->size && from.line > 0; /* (line 0: the compiler's own, of no line) */
        }
    return b_false;
}

internal int stretch_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    LineStretch const *x = a, *y = b;
    return x->low != y->low ? (x->low < y->low ? -1 : 1) : x->high < y->high ? -1 : x->high > y->high;
}

LineStretch *Lines_All(LineSections const *sections, u64 unit, Arena *arena, u32 *count) {
    Walk w;
    Row from;
    u64 to;
    u32 n = 0, cap = 0;
    ArenaTemp t = ScratchGet(&arena, 1);
    LineStretch *all = 0;
    for (b32 more = walk_open(sections, unit, &w); more && walk_next(&w, &from, &to);) {
        u32 line = from.line > 0 ? (u32)from.line : 0, file = (u32)Min(from.file, (u64)~0u);
        LineStretch *last = n ? &all[n - 1] : 0;
        if (last && last->high == from.address && last->line == line && last->file == file) {
            last->high = to;
            continue;
        }
        if (n == cap) {
            LineStretch *grown = PushArrayNoZero(t.arena, LineStretch, cap ? cap * 2 : 1024);
            if (n)
                MemCopy(grown, all, n * sizeof(*all));
            all = grown;
            cap = cap ? cap * 2 : 1024;
        }
        all[n++] = (LineStretch){ from.address, to, file, line };
    }
    LineStretch *out = PushArrayNoZero(arena, LineStretch, n + 1);
    if (n)
        MemCopy(out, all, n * sizeof(*all));
    ScratchRelease(t);
    Sort(out, n, sizeof(*out), stretch_cmp, 0);
    *count = n;
    return out;
}
