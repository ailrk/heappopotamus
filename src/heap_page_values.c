/*
 * The editor's tab of values: the chunks of a box as tables, a row each.
 */

#define _GNU_SOURCE
#include "heap_page.h"

#include <errno.h>

/* ---- the editor's tab of values: a box's chunks as tables ---- */

#define VALUES_COLUMNS 24 /* the first fields; the panel has the others */

/* a row: an object in a chunk (one of several, if the chunk is an array), or a chunk of no known type */
typedef struct {
    u32 chunk; /* its index in the look */
    b32 typed;
    TypedObject object;
    String8 says; /* of no known type: what else is known */
    u32 left;     /* the array goes on: so many are not shown */
    u32 table;    /* which of the page's tables it is in, from 1; 0: none yet */
    b32 gone;     /* the program freed it since the look */
} ValueRow;

/* where a chunk of no known type can be told from another: what its runtime says of its first fields, else the
 * letters in its first bytes */
internal String8 value_says(Map *map, Proc *p, Arena *arena, Chunk const *c, Site const *site) {
    enum {
        READ = 256,
        NOTES = 3,
        LETTERS = 32
    };
    u32 len = (u32)Min(c->size, (u64)READ);
    u8 *bytes = len ? Rt_ReadBytes(p, arena, c->addr, len) : 0;
    if (!bytes)
        return len ? Str8Lit("(not readable)") : Str8(0, 0);
    PageFields said = Page_FieldsOf(map, p, arena, c, site->pc, c->addr, c->addr + c->size, 0, bytes, len);
    String8 says = Str8(0, 0);
    for (u32 i = 0; i < said.by_runtime && i < NOTES; i++)
        says = Str8F(arena, "%.*s%s%.*s", Str8Expand(says), i ? "; " : "", Str8Expand(said.items[i].note));
    return says.size ? says : Rt_Text(arena, bytes, Min(len, (u32)LETTERS), LETTERS);
}

/* a type may go by two names (`Customer`, and `struct Customer` in itself): the same if declared at one place */
internal b32 same_type(TypedObject const *a, TypedObject const *b) {
    if (a->size != b->size || a->field_count != b->field_count)
        return b_false;
    b32 one_place = a->decl_line && a->decl_line == b->decl_line && Str8Match(a->decl_path, b->decl_path);
    return one_place || Str8Match(a->type, b->type);
}

/* a table's columns are values: no groups, and of a union the first member alone */
internal void values_only(TypedObject *object) {
    u32 kept = 0;
    for (u32 i = 0; i < object->field_count; i++)
        if (object->fields[i].kind != Value_Group && !object->fields[i].other)
            object->fields[kept++] = object->fields[i];
    object->field_count = kept;
}

/* the rows of one type from `first` on, as a table: a line of names, then a line each */
/* of_type: the type the page is of, empty if it isn't a type's */
internal void values_table(Pen *pen, Map *map, Proc *p, ValueRow *rows, u32 count, u32 first, u32 table,
                           String8 of_type) {
    enum {
        WIDEST = 24
    };
    Arena *arena = pen->arena;
    Build *b = &map->builds[map->cur];
    Look *look = b->look;
    TypedObject const *shape = &rows[first].object;
    b32 typed = rows[first].typed;
    u32 columns = typed ? Min(shape->field_count, (u32)VALUES_COLUMNS) : 0;
    u32 widths[VALUES_COLUMNS], ways = 0, chunk_width = 5;

    /* which rows, and how wide each column is */
    for (u32 c = 0; c < columns; c++)
        widths[c] = Max((u32)shape->fields[c].path.size, 4u);
    for (u32 i = first; i < count; i++) {
        ValueRow *row = &rows[i];
        b32 same = row->typed == typed && !row->table && (!typed || same_type(&row->object, shape));
        if (!same)
            continue;
        ways++;
        row->table = table;
        String8 name = Str8F(arena, "0x%llx", (unsigned long long)look->chunks[row->chunk].addr);
        chunk_width = Max(chunk_width, (u32)name.size + (typed && row->object.count > 1 ? 6 : 0));
        for (u32 c = 0; c < columns; c++) {
            TypedField *f = &row->object.fields[c];
            u32 width = f->kind == Value_Pointer ? 14 : Min(Pen_Cells(f->value), (u32)WIDEST);
            widths[c] = Max(widths[c], width);
        }
    }

    if (pen->line > 1)
        Pen_Newline(pen);
    b32 gone = b_true; /* (of those nothing is read: they are what the look said) */
    for (u32 i = first; i < count; i++)
        gone = gone && (rows[i].table != table || rows[i].gone);
    String8 what = typed ? shape->type : gone && of_type.size ? of_type : Str8Lit("type not known");
    Pen_Put(pen,
            Str8F(arena, "%.*s, %u row%s%s", Str8Expand(what), ways, ways == 1 ? "" : "s",
                  typed && shape->more ? "; its first fields: the panel has all" : ""),
            Paint_Comment);
    Pen_Newline(pen);
    Pen_Put(pen, Str8Lit("chunk"), Paint_Heading);
    u32 col = 1 + chunk_width + 2;
    for (u32 c = 0; c < columns; c++) {
        Pen_To(pen, col);
        Span *head = Pen_Put(pen, shape->fields[c].path.size ? shape->fields[c].path : Str8Lit("(it)"), Paint_Heading);
        head->note = shape->fields[c].type;
        /* (a column is told by its first row's) */
        if (shape->fields[c].len)
            head->key = Str8F(arena, "h%llx@%llx", (unsigned long long)shape->fields[c].off,
                              (unsigned long long)look->chunks[rows[first].chunk].addr);
        col += widths[c] + 2;
    }
    if (!typed) {
        Pen_To(pen, col);
        Pen_Put(pen, Str8Lit("size"), Paint_Heading);
        Pen_To(pen, col + 10);
        Pen_Put(pen, Str8Lit("allocated by"), Paint_Heading);
        Pen_To(pen, col + 10 + 26);
        Pen_Put(pen, Str8Lit("begins with"), Paint_Heading);
    }
    Pen_Newline(pen);

    for (u32 i = first; i < count; i++) {
        ValueRow *row = &rows[i];
        if (row->table != table)
            continue;
        Chunk const *c = &look->chunks[row->chunk];
        Site const *site = &look->sites[look->site[row->chunk]];
        String8 where = Look_Walked(site->name) ? Str8Lit("walked") : site->name;
        Paged of = { row->chunk, c->addr, c->size, where };
        String8 whose = Edit_Whose(b, p, arena, row->chunk);

        /* No cell is a link: a click chooses, and the panel beside has the ways on. The chunk's cell is the object's first
         * byte, as is all of the row that is no field */
        String8 row_key = Str8F(arena, "+%llx@%llx", (unsigned long long)row->object.off, (unsigned long long)c->addr);
        Span *name = Pen_Put(pen, Str8F(arena, "0x%llx", (unsigned long long)c->addr), Paint_Type);
        name->key = row_key;
        name->note = Str8F(arena, "%.*s, %.*s", Str8Expand(Map_SizeText(arena, c->size)), Str8Expand(where));
        if (typed && row->object.count > 1)
            Pen_Put(pen, Str8F(arena, "[%llu]", (unsigned long long)row->object.index), Paint_Comment)->key = row_key;
        col = 1 + chunk_width + 2;
        for (u32 k = 0; k < columns; k++) {
            TypedField *f = &row->object.fields[k];
            Pen_To(pen, col);
            Span *cell = Pen_Field(pen, map, p, &of, f, Edit_May(p, b, row->chunk, c->addr), whose, WIDEST);
            cell->dst = Str8(0, 0);
            cell->page = cell->tab_page = 0;
            cell->key =
                f->len ? Str8F(arena, "f%llx@%llx", (unsigned long long)f->off, (unsigned long long)c->addr) : row_key;
            String8 more = f->leads.size ? f->leads : cell->note.size ? cell->note : f->value;
            cell->note = Str8F(arena, "%.*s = %.*s (%.*s)", Str8Expand(f->path), Str8Expand(more), Str8Expand(f->type));
            col += widths[k] + 2;
        }
        if (!typed) {
            Pen_To(pen, col);
            Pen_Put(pen, Map_SizeText(arena, c->size), Paint_Number)->key = row_key;
            Pen_To(pen, col + 10);
            Pen_Put(pen, where.size > 24 ? Str8F(arena, "%.*s...", Str8Expand(Str8PrefixUtf8(where, 21))) : where, 0)
                ->key = row_key;
            Pen_To(pen, col + 10 + 26);
            Pen_Put(pen, row->says, Paint_Comment)->key = row_key;
        }
        Pen_Newline(pen);
        if (row->left) {
            Pen_Put(pen, Str8F(arena, "(%u more in this chunk: open it for them)", row->left), Paint_Comment)->key =
                row_key;
            Pen_Newline(pen);
        }
    }
}

b32 Map_Values(Map *map, Proc *p, b32 paused, Arena *arena, String8 id, u64 k, String8 *text, String8 *spans) {
    enum {
        ELEMENTS = 16 /* of an array, in one chunk */
    };
    Build *b = &map->builds[map->cur];
    Look *look = b->look;
    Block block = { 0 };
    if (!k || !Block_Find(b, p, arena, id, &block) || (k - 1) * VALUES_ROWS >= block.count)
        return !block.count && None_Left(map, arena, id, k, VALUES_ROWS, b_false, text, spans);
    u32 first = (u32)(k - 1) * VALUES_ROWS, end = Min(block.count, first + VALUES_ROWS);

    TypeAbout about;
    String8 of =
        Str8HasPrefix(id, Str8Lit("type/")) && Types_About(map, arena, id, &about) ? about.type.name : Str8(0, 0);
    ValueRow *rows = PushArray(arena, ValueRow, (usize)(end - first) * ELEMENTS);
    u32 count = 0;
    for (u32 i = first; i < end; i++) {
        u32 at = block.chunks[i];
        Chunk const *c = &look->chunks[at];
        Site const *site = &look->sites[look->site[at]];
        Runtime const *rt = Look_RuntimeOf(look, c->allocator);
        TypedObject object;
        b32 typed = !(rt && rt->fields) &&
                    Dwarf_Object(p, look->maps, c, site->pc, look->chunks, look->count, 0, VALUES_COLUMNS, b_true,
                                 arena, &object) &&
                    object.field_count;
        if (!typed) {
            rows[count++] = (ValueRow){ .chunk = at, .says = value_says(map, p, arena, c, site) };
            if (!Look_Lives(look, at))
                rows[count - 1].says = Str8Lit("gone: the program freed it since the last look"),
                             rows[count - 1].gone = b_true;
            continue;
        }
        u32 shown = (u32)Min(object.count, (u64)ELEMENTS), begun = count;
        for (u32 e = 0; e < shown; e++) {
            if (e && !Dwarf_Object(p, look->maps, c, site->pc, look->chunks, look->count, e * object.size,
                                   VALUES_COLUMNS, b_true, arena, &object))
                break;
            values_only(&object);
            rows[count++] = (ValueRow){ .chunk = at, .typed = b_true, .object = object };
        }
        if (!Look_Lives(look, at)) { /* (another's values, maybe) */
            count = begun;
            rows[count++] = (ValueRow){ .chunk = at,
                                        .says = Str8Lit("gone: the program freed it since the last look"),
                                        .gone = b_true };
            continue;
        }
        rows[count - 1].left = (u32)Min(object.count - shown, (u64)~0u);
    }

    Pen pen = { .arena = arena, .out = OutMake(), .line = 1, .col = 1 };
    if (paused) {
        Pen_Put(&pen, Str8Lit("read now, not at the pause"), Paint_Comment);
        Pen_Newline(&pen);
    }
    u32 tables = 0;
    for (u32 i = 0; i < count; i++)
        if (!rows[i].table)
            values_table(&pen, map, p, rows, count, i, ++tables, of);
    *text = Str8Copy(arena, OutString(&pen.out));
    *spans = Spans_Text(arena, &pen.spans);
    OutRelease(&pen.out);
    return b_true;
}
