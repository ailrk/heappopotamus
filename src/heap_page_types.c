/*
 * The map by type: a type's page, and its objects as a table or as bytes, a row each.
 */

#define _GNU_SOURCE
#include "heap_page.h"
#include "heap_whose.h"

#include <errno.h>

String8 Type_Whole(Arena *arena, HeapType const *t, b32 by_file) {
    String8 name = t->kind == Type_Thunk && t->made.size ? t->made : t->name.size ? t->name : t->key;
    if (by_file || !t->module.size)
        return name;
    return Str8F(arena, "%.*s.%.*s", Str8Expand(t->module), Str8Expand(name));
}

internal void type_ends(Pen *pen, String8 topic, String8 none, TypeEnd const *ends, u32 count, b32 by_file) {
    enum {
        SHOWN = 200,
        WIDEST = 60
    };
    Arena *arena = pen->arena;
    Pen_Newline(pen);
    Pen_Topic(pen, topic, count ? Str8(0, 0) : none);
    if (!count)
        return;
    u32 shown = Min(count, (u32)SHOWN), wide = 4;
    for (u32 i = 0; i < shown; i++)
        wide = Max(wide, Min(Pen_Cells(Type_Whole(arena, &ends[i].type, by_file)), (u32)WIDEST));
    u32 cols[3] = { wide + 3, wide + 3 + 14, wide + 3 + 28 };
    Pen_Columns(pen, Str8F(arena, "%-*s%-14s%-14s%s", (int)wide + 2, "type", "pointers", "of these", "bytes"));
    for (u32 i = 0; i < shown; i++) {
        HeapType const *t = &ends[i].type;
        Pen_Put(pen, Type_Whole(arena, t, by_file), Paint_Type)->dst = ends[i].id;
        Pen_To(pen, cols[0]);
        Pen_Put(pen, Types_Number(arena, ends[i].count), Paint_Number);
        Pen_To(pen, cols[1]);
        Pen_Put(pen, Types_Number(arena, t->count + t->young_count), 0);
        Pen_To(pen, cols[2]);
        Pen_Put(pen, Types_Size(arena, t->bytes + t->young_bytes), 0);
        Pen_Newline(pen);
    }
    if (count > shown)
        Pen_Line(pen, Str8F(arena, "and %u types more", count - shown), Paint_Comment);
}

b32 Map_TypePage(Map *map, Proc *p, Arena *arena, String8 id, u64 k, String8 *text, String8 *spans) {
    TypeAbout about = { 0 };
    if (k != 1 || !Types_About(map, arena, id, &about))
        return b_false;
    HeapType const *t = &about.type;
    Pen pen = { .arena = arena, .out = OutMake(), .line = 1, .col = 1 };
    char const *whose = t->whose_unsaid             ? "whose isn't known: the program's own or a library's"
                        : t->whose == Whose_Own     ? "the program's own"
                        : t->whose == Whose_Library ? "a library's"
                                                    : "the runtime's own";
    char const *kind = t->kind == Type_Thunk      ? "not computed yet"
                       : t->kind == Type_Function ? "a function"
                       : t->kind == Type_Array    ? "an array"
                       : t->kind == Type_Unknown  ? "what it made, and nothing says for sure of what type"
                                                  : "a type";
    b32 unknown = t->kind == Type_Unknown;
    b32 in_file = about.by_file && t->module.size && !unknown && t->kind != Type_Array && t->kind != Type_Bytes;
    Pen_Topic(&pen, Type_Whole(arena, t, about.by_file),
              Str8F(arena, "%s%s%s%s%.*s", kind, unknown ? "" : ", ", unknown ? "" : whose,
                    in_file ? ", declared in " : "", Str8Expand(in_file ? t->module : Str8(0, 0))));
    Pen_Put(&pen, Types_Number(arena, t->count), Paint_Number);
    Pen_Put(&pen,
            Str8F(arena, "%s, %.*s", about.counted ? " of them" : " outlived a collection",
                  Str8Expand(Types_Size(arena, t->bytes))),
            0);
    if (t->count)
        Pen_Put(&pen, Str8F(arena, ", %.*s each", Str8Expand(Types_Size(arena, t->bytes / t->count))), 0);
    Pen_Newline(&pen);
    if (t->young_count) {
        Pen_Put(&pen, Types_Number(arena, t->young_count), Paint_Number);
        Pen_Put(&pen,
                Str8F(arena, " just made, %.*s: some of them nobody uses any more, which the next collection finds",
                      Str8Expand(Types_Size(arena, t->young_bytes))),
                0);
        Pen_Newline(&pen);
    }
    if (t->count && !about.counted) {
        Pen_Put(&pen, Str8Lit("those that nobody uses any more are among them until all of the heap is collected"),
                Paint_Comment);
        Pen_Newline(&pen);
    }
    if (about.holds) {
        Pen_Put(&pen,
                Str8F(arena, "%s%.*s of the libraries' types are held through these", about.holds_known ? "" : "about ",
                      Str8Expand(Types_Size(arena, about.holds))),
                0);
        Pen_Newline(&pen);
    }
    if (t->made.size) {
        Pen_Put(&pen, Str8F(arena, "made by %.*s", Str8Expand(t->made)), 0);
        Pen_Newline(&pen);
    }
    TypeSource from;
    if (Source_Of(map->builds[map->cur].look, p, arena, &from))
        Panel_MadePlaces(&pen, map, &from, t->key, 30, b_false, 0);
    if (!unknown) {
        type_ends(&pen, Str8Lit("pointed to by"), Str8Lit("no type: a variable or a stack may hold them"), about.from,
                  about.from_count, about.by_file);
        type_ends(&pen, Str8Lit("points to"), Str8Lit("no type"), about.to, about.to_count, about.by_file);
    }
    *text = Str8Copy(arena, OutString(&pen.out));
    *spans = Spans_Text(arena, &pen.spans);
    OutRelease(&pen.out);
    return b_true;
}

#define OBJECT_WIDEST 34 /* of a value in the table; whole beside it */

String8 Ends_Shown(Arena *arena, String8 text) {
    u32 more = 0;
    for (usize i = 0; i < text.size; i++)
        more += text.str[i] == '\n' || text.str[i] == '\t' || text.str[i] == '\r';
    if (!more)
        return Pen_OneLine(arena, text);
    u8 *out = PushArrayNoZero(arena, u8, text.size + more);
    usize at = 0;
    for (usize i = 0; i < text.size; i++) {
        u8 c = text.str[i];
        if (c == '\n' || c == '\t' || c == '\r') {
            out[at++] = '\\';
            c = c == '\n' ? 'n' : c == '\t' ? 't' : 'r';
        }
        out[at++] = c;
    }
    return Pen_OneLine(arena, Str8(out, at));
}

internal b32 ends_in(String8 text, String8 end) {
    return text.size >= end.size && Str8Match(Str8Skip(text, text.size - end.size), end);
}

b32 Says_Part(String8 says, u64 full) {
    return full || ends_in(says, Str8Lit("...")) || ends_in(says, Str8Lit("...\""));
}

String8 Value_Short(Arena *arena, String8 says, u64 full, u32 places) {
    b32 part = Says_Part(says, full);
    if (!part && Pen_Cells(says) <= places)
        return says;
    b32 quoted = says.size > 1 && says.str[0] == '"';
    /* (`4 of them`: said in other words, and not the beginning of it) */
    if (!quoted && Pen_Cells(says) <= places && !ends_in(says, Str8Lit("...")))
        return says;
    String8 body = quoted ? Str8Skip(says, 1) : says;
    if (quoted && ends_in(body, Str8Lit("\"")))
        body = Str8Prefix(body, body.size - 1);
    if (ends_in(body, Str8Lit("...")))
        body = Str8Prefix(body, body.size - 3);
    u64 all = full;
    for (usize i = 0; !part && i < body.size; i++)
        all += (body.str[i] & 0xc0) != 0x80;
    String8 tail = all ? Str8F(arena, " %.*s", Str8Expand(Types_Number(arena, all))) : Str8(0, 0);
    u32 taken = (u32)tail.size + 3 + (quoted ? 2 : 0), room = places > taken + 4 ? places - taken : 4;
    body = First_Of(body, room);
    char const *quote = quoted ? "\"" : "";
    return Str8F(arena, "%s%.*s...%s%.*s", quote, Str8Expand(body), quote, Str8Expand(tail));
}

String8 Key_Name(Map *map, Arena *arena, String8 key) {
    HeapType is;
    if (Types_Known(map, key, &is)) {
        if (is.kind == Type_Thunk && is.made.size)
            return Pen_OneLine(arena, is.made);
        if (is.name.size)
            return Pen_OneLine(arena, is.name);
    }
    /* (a type without a box: a constant's, or one of which none is counted. Its package says little) */
    usize colon = Str8FindByte(key, ':');
    if (colon != STR8_NOT_FOUND && colon + 1 < key.size)
        key = Str8Skip(key, colon + 1);
    /* nor do its modules: `GHC.Internal.Maybe.Nothing` */
    for (usize i = 0; i + 1 < key.size; i++) {
        u8 c = key.str[i];
        if (c == '.' && i) {
            key = Str8Skip(key, i + 1);
            i = ~(usize)0;
        } else if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
                     c == '\'')) {
            break;
        }
    }
    return Pen_OneLine(arena, key);
}

String8 Field_Says(Map *map, Arena *arena, ObjectField const *f) {
    if (f->kind == Type_Thunk)
        return Str8Lit("not computed yet");
    if (f->says.size)
        return Ends_Shown(arena, f->says);
    return f->to_key.size ? Key_Name(map, arena, f->to_key) : Str8Lit("-");
}

u32 Value_Paint(ObjectField const *f, String8 says) {
    if (f->kind == Type_Thunk || !says.size || Str8Match(says, Str8Lit("-")))
        return Paint_Comment;
    if (says.str[0] == '"' || says.str[0] == '\'')
        return Paint_String;
    if ((says.str[0] >= '0' && says.str[0] <= '9') || says.str[0] == '-')
        return Paint_Number;
    return f->to ? Paint_Type : 0;
}

b32 Field_Aside(ObjectField const *f) {
    return Str8HasPrefix(f->name, Str8Lit("("));
}

String8 Field_Name(Arena *arena, HeapObject const *of, u32 at) {
    if (of->fields[at].name.size)
        return Pen_OneLine(arena, of->fields[at].name);
    u32 number = at + 1;
    for (u32 i = 0; i < at; i++)
        number -= (u32)Field_Aside(&of->fields[i]);
    return Str8F(arena, "%u", number);
}

/* a page of a type's objects: what its tabs are written from */
typedef struct {
    TypeAbout about;
    TypeSource from;
    u64 first;    /* the how manyeth of all the first is, from 0 */
    b32 of_place; /* of a line's box, or of the one without a line (TypePage) */
    HeapObject *rows;
    ObjectRow *kept;
    String8
        *tails; /* what each one's keys end in: its mark, and which of those that say the same it is. So a cell has the
                     * same key when its object has moved */
    u32 count;
} ObjectsPage;

u32 Page_Values(TypeSource const *from, Arena *arena, TypePage const *page, u32 most, HeapObject *rows) {
    String8 key = page->about.type.key;
    if (page->of_place) /* (what was made since they were counted comes behind them, and is on no page) */
        most = (u32)Min((u64)most, page->about.type.count - page->first);
    return page->of_place ? Source_ValuesMade(from, arena, key, page->place, page->first, most, rows)
                          : Source_Values(from, arena, key, page->first, most, rows);
}

/* false: no such page */
internal b32 objects_read(Map *map, Proc *p, Arena *arena, String8 id, u64 k, ObjectsPage *out) {
    MemZero(out, sizeof(*out));
    TypePage page;
    if (!Types_PageOf(map, arena, id, k, &page) || !Source_Of(map->builds[map->cur].look, p, arena, &out->from) ||
        !out->from.values)
        return b_false;
    out->about = page.about;
    out->of_place = page.of_place;
    out->first = page.first;
    out->rows = PushArray(arena, HeapObject, OBJECTS_ROWS);
    out->count = Page_Values(&out->from, arena, &page, OBJECTS_ROWS, out->rows);
    out->kept = PushArray(arena, ObjectRow, out->count + 1);
    out->tails = PushArray(arena, String8, out->count + 1);
    for (u32 i = 0; i < out->count; i++) {
        HeapObject const *row = &out->rows[i];
        out->kept[i] = (ObjectRow){ row->addr, row->mark, row->when, 0 };
        for (u32 q = 0; q < i; q++)
            out->kept[i].twin += out->rows[q].mark == row->mark;
        out->tails[i] = Str8F(arena, "@%llx.%u", (unsigned long long)row->mark, out->kept[i].twin);
    }
    return b_true;
}

/* what is said above them on both tabs; false: there are none to show */
internal b32 objects_head(Pen *pen, ObjectsPage const *page, b32 paused) {
    Arena *arena = pen->arena;
    if (!page->count) {
        Pen_Put(pen,
                page->from.rt
                    ? Str8Lit("none could be read just now: the heap changed while it was read, they are gone, or "
                              "the heap is too big to show single ones. It is tried again at the next look.")
                    : Str8Lit("none could be read just now: the program has freed them, or changed them while "
                              "they were read. It is tried again at the next look."),
                Paint_Comment);
        Pen_Newline(pen);
        return b_false;
    }
    b32 unnamed = b_false;
    for (u32 f = 0; f < page->rows[0].field_count; f++)
        unnamed = unnamed || !page->rows[0].fields[f].name.size;
    if (page->of_place) { /* (its box is called by the line, and may be of several types) */
        Pen_Put(pen, Type_Whole(arena, &page->about.type, b_false), Paint_Heading);
        Pen_Newline(pen);
    }
    Pen_Put(pen,
            Str8F(arena, "%.*s to %.*s of %.*s, %sas they lie in memory at this moment, only to look at%s%s",
                  Str8Expand(Types_Number(arena, page->first + 1)),
                  Str8Expand(Types_Number(arena, page->first + page->count)),
                  Str8Expand(Types_Number(arena, page->about.type.count + page->about.type.young_count)),
                  paused ? "read now, not at the pause; " : "",
                  page->about.counted ? "" : ". A collection puts them in another order",
                  unnamed ? ". 1, 2, 3: fields as they lie in memory, which may not be the source's order" : ""),
            Paint_Comment);
    Pen_Newline(pen);
    b32 certain = b_true;
    for (u32 i = 0; i < page->count; i++)
        for (u32 f = 0; f < page->rows[i].field_count; f++)
            certain = certain && (page->rows[i].fields[f].certain || Field_Aside(&page->rows[i].fields[f]));
    if (page->about.values_told.size && !certain) {
        Pen_Put(pen, page->about.values_told, Paint_Comment);
        Pen_Newline(pen);
    }
    return b_true;
}

u32 Object_Header(TypeSource const *from, HeapObject const *of) {
    if (!from->rt)
        return 0; /* (what no field is at there is room, or a part of one) */
    u32 first = ~0u;
    for (u32 i = 0; i < of->field_count; i++)
        if (of->fields[i].len)
            first = Min(first, of->fields[i].off);
    return first == ~0u ? 0 : Min(first, of->size);
}

ObjectBytes *Objects_Bytes(Proc *p, Arena *arena, HeapObject const *rows, u32 count, u32 most) {
    u64 *src = PushArray(arena, u64, 2 * count + 1);
    u8 **to = PushArray(arena, u8 *, 2 * count + 1);
    u32 *lens = PushArray(arena, u32, 2 * count + 1), *got = PushArray(arena, u32, 2 * count + 1);
    ObjectBytes *out = PushArray(arena, ObjectBytes, count + 1);
    for (u32 i = 0; i < count; i++) {
        HeapObject const *of = &rows[i];
        b32 apart = of->data_len && !(of->data >= of->addr && of->data < of->addr + of->size);
        src[2 * i] = of->addr;
        lens[2 * i] = Min(of->size, most);
        src[2 * i + 1] = of->data;
        lens[2 * i + 1] = apart ? (u32)Min(of->data_len, (u64)most) : 0;
        for (u32 k = 0; k < 2; k++)
            to[2 * i + k] = PushArray(arena, u8, lens[2 * i + k] + 8);
    }
    Proc_ReadMany(p, src, to, lens, got, 2 * count);
    for (u32 i = 0; i < count; i++)
        out[i] = (ObjectBytes){ to[2 * i], to[2 * i + 1], got[2 * i], lens[2 * i], got[2 * i + 1], lens[2 * i + 1] };
    return out;
}

void Object_Rows(Pen *pen, Map *map, TypeSource const *from, HeapObject const *of, ObjectBytes const *read,
                 String8 tail, int digits, b32 alone) {
    Proc *p = from->p;
    Arena *arena = pen->arena;
    String8 rest = Str8F(arena, "o%.*s", Str8Expand(tail));
    String8 *keys = PushArray(arena, String8, of->field_count + 2);
    b32 *leads = PushArray(arena, b32, of->field_count + 2);
    PageFields said = { .items = PushArray(arena, ChunkField, of->field_count + 2) };
    Paged in = { -1, of->addr, of->size, Str8(0, 0) };
    if (!(alone && read->data_len)) {
        u32 header = Object_Header(from, of);
        if (header) {
            keys[said.count] = Str8F(arena, "fh%.*s", Str8Expand(tail));
            said.items[said.count++] = (ChunkField){ .off = 0, .len = header, .note = Str8Lit("header") };
        }
        for (u32 i = 0; i < of->field_count; i++) {
            ObjectField const *f = &of->fields[i];
            if (!f->len)
                continue;
            keys[said.count] = Str8F(arena, "f%u%.*s", i, Str8Expand(tail));
            leads[said.count] = f->to && f->to_key.size;
            said.items[said.count++] =
                (ChunkField){ .off = f->off,
                              .len = f->len,
                              .note = Str8F(arena, "%.*s = %.*s", Str8Expand(Field_Name(arena, of, i)),
                                            Str8Expand(Field_Says(map, arena, f))) };
        }
        if (of->data_len && !read->data_len) { /* its content is in it */
            keys[said.count] = rest;
            said.items[said.count++] = (ChunkField){ .off = of->data - of->addr,
                                                     .len = (u32)Min(of->data_len, (u64)of->size),
                                                     .note = Str8Lit("content") };
        }
        Page_Rows(pen, map, p,
                  &(PageRows){ .of = &in,
                               .said = &said,
                               .bytes = read->bytes,
                               .got = read->got,
                               .len = read->len,
                               .tab = b_true,
                               .digits = digits,
                               .keys = keys,
                               .leads = leads,
                               .rest_key = rest });
        if (of->size > read->len) {
            Pen_Put(pen, Str8F(arena, "and %.*s more", Str8Expand(Types_Size(arena, of->size - read->len))),
                    Paint_Comment);
            Pen_Newline(pen);
        }
        if (!read->data_len)
            return;
        Pen_Put(pen, Str8F(arena, "content, %.*s", Str8Expand(Types_Size(arena, of->data_len))), Paint_Comment)->key =
            rest;
        Pen_Newline(pen);
    }
    in = (Paged){ -1, of->data, of->data_len, Str8(0, 0) };
    keys[0] = rest;
    leads[0] = b_false;
    said.count = 1;
    said.items[0] = (ChunkField){ .off = 0, .len = read->data_len, .note = Str8Lit("content") };
    Page_Rows(pen, map, p,
              &(PageRows){ .of = &in,
                           .said = &said,
                           .bytes = read->data,
                           .got = read->data_got,
                           .len = read->data_len,
                           .tab = b_true,
                           .digits = digits,
                           .keys = keys,
                           .leads = leads,
                           .rest_key = rest });
    if (of->data_len > read->data_len) {
        Pen_Put(pen, Str8F(arena, "and %.*s more", Str8Expand(Types_Size(arena, of->data_len - read->data_len))),
                Paint_Comment);
        Pen_Newline(pen);
    }
}

b32 Map_ObjectsBytes(Map *map, Proc *p, b32 paused, Arena *arena, String8 id, u64 k, String8 *text, String8 *spans) {
    enum {
        EACH = 512,        /* of an object, */
        EACH_OF_BIG = 128, /* and if they are together more than */
        ALL = 32 << 10,
        TRIES = 3
    };
    ObjectsPage page;
    ObjectBytes *read = 0;
    /* what was read is theirs only if they are still where they were after it */
    b32 same = b_false;
    for (u32 try = 0; try < TRIES && !same; try++) {
        if (!objects_read(map, p, arena, id, k, &page))
            return b_false;
        if (!page.count)
            break;
        u64 all = 0;
        for (u32 i = 0; i < page.count; i++)
            all += Min(page.rows[i].size, (u32)EACH) + Min(page.rows[i].data_len, (u64)EACH);
        read = Objects_Bytes(p, arena, page.rows, page.count, all > ALL ? EACH_OF_BIG : EACH);
        HeapObject const *it = &page.rows[0];
        HeapObject still = { 0 };
        same =
            !page.from.value_at || (Source_ValueAt(&page.from, arena, it->key, it->addr, it->mark, it->when, &still) &&
                                    still.addr == it->addr && still.when == it->when);
    }
    if (!same)
        page.count = 0;
    Pen pen = { .arena = arena, .out = OutMake(), .line = 1, .col = 1 };
    if (objects_head(&pen, &page, paused)) {
        int digits = 4;
        for (u32 i = 0; i < page.count; i++)
            digits = Max(digits, Offset_Digits(Max(page.rows[i].size, page.rows[i].data_len)));
        Page_Ruler(&pen, digits);
        String8 name = Key_Name(map, arena, page.about.type.key);
        for (u32 i = 0; i < page.count; i++) {
            HeapObject const *of = &page.rows[i];
            String8 row_key = Str8F(arena, "o%.*s", Str8Expand(page.tails[i]));
            /* Whose the rows under it are, a title as over C's (block_page): its name, and what it says of itself besides, as
             * the words of it are mostly pointers */
            String8 says = Ends_Shown(arena, of->says);
            if (Str8HasPrefix(says, name) && (says.size == name.size || says.str[name.size] == ' '))
                says = Str8Skip(says, Min(name.size + 1, says.size));
            Pen_Put(&pen, name, Paint_Heading);
            Pen_To(&pen, 0);
            Pen_Put(&pen, Str8F(arena, "0x%llx", (unsigned long long)of->addr), Paint_Type)->key = row_key;
            Pen_To(&pen, 0);
            u64 size = page.about.type.kind == Type_Bytes && of->data_len ? of->data_len : of->size;
            Pen_Put(&pen, Types_Size(arena, size), Paint_Comment);
            if (says.size) {
                Pen_To(&pen, 0);
                Pen_Put(&pen, Value_Short(arena, says, of->full, OBJECT_WIDEST), says.str[0] == '"' ? Paint_String : 0);
            }
            Pen_Newline(&pen);
            Object_Rows(&pen, map, &page.from, of, &read[i], page.tails[i], digits, page.about.type.kind == Type_Bytes);
        }
        Types_PageKeep(map, id, k, page.kept, page.count);
    }
    *text = Str8Copy(arena, OutString(&pen.out));
    *spans = Spans_Text(arena, &pen.spans);
    OutRelease(&pen.out);
    return b_true;
}

u64 Object_Bytes(HeapObject const *of) {
    return Max(of->bytes, (u64)of->size);
}

ObjectColumns Object_Columns(Arena *arena, HeapObject const *rows, u32 count) {
    ObjectColumns out = { .at = PushArrayNoZero(arena, u32, (usize)(count + 1) * OBJECT_COLUMNS) };
    MemSet(out.at, 0xff, (usize)(count + 1) * OBJECT_COLUMNS * sizeof(u32));
    for (u32 i = 0; i < count; i++) {
        u32 *at = out.at + (usize)i * OBJECT_COLUMNS;
        u32 next = 0; /* most often the one after the last */
        for (u32 f = 0; f < rows[i].field_count; f++) {
            if (Field_Aside(&rows[i].fields[f]))
                continue; /* (beside the row it is told) */
            String8 name = Field_Name(arena, &rows[i], f);
            u32 c = next < out.count && at[next] == ~0u && Str8Match(out.names[next], name) ? next : 0;
            while (c < out.count && !(at[c] == ~0u && Str8Match(out.names[c], name)))
                c++;
            if (c == OBJECT_COLUMNS) {
                out.others = b_true;
                continue;
            }
            if (c == out.count)
                out.names[out.count++] = name;
            at[c] = f;
            next = c + 1;
        }
    }
    return out;
}

b32 Map_Objects(Map *map, Proc *p, b32 paused, Arena *arena, String8 id, u64 k, String8 *text, String8 *spans) {
    ObjectsPage page;
    if (!objects_read(map, p, arena, id, k, &page))
        return b_false;
    HeapObject const *rows = page.rows;
    u32 count = page.count;
    u64 first = page.first;
    Pen pen = { .arena = arena, .out = OutMake(), .line = 1, .col = 1 };
    if (objects_head(&pen, &page, paused)) {
        Pen_Newline(&pen);
        ObjectColumns cols = Object_Columns(arena, rows, count);
        u32 widths[OBJECT_COLUMNS] = { 0 };
        for (u32 i = 0; i < count; i++)
            for (u32 c = 0; c < cols.count; c++) {
                u32 f = cols.at[i * OBJECT_COLUMNS + c];
                if (f == ~0u)
                    continue;
                ObjectField const *field = &rows[i].fields[f];
                widths[c] =
                    Max(widths[c],
                        Pen_Cells(Value_Short(arena, Field_Says(map, arena, field), field->full, OBJECT_WIDEST)));
            }
        u32 number = (u32)Types_Number(arena, first + count).size;
        /* a column's name is a cell, too: the panel says what the column is */
        Pen_Put(&pen, Str8Lit("#"), Paint_Heading)->key = Str8Lit("c#");
        u32 at = number + 3;
        for (u32 c = 0; c < cols.count; c++) {
            widths[c] = Max(widths[c], Pen_Cells(cols.names[c]));
            Pen_To(&pen, at);
            Pen_Put(&pen, cols.names[c], Paint_Heading)->key = Str8F(arena, "c%u", c);
            at += widths[c] + 2;
        }
        Pen_To(&pen, at);
        Pen_Put(&pen, Str8Lit("bytes"), Paint_Heading)->key = Str8Lit("cbytes");
        Pen_Newline(&pen);
        for (u32 i = 0; i < count; i++) {
            HeapObject const *row = &rows[i];
            String8 whose = page.tails[i];
            /* No cell is a link: a click chooses, and the panel beside has the ways on */
            String8 row_key = Str8F(arena, "o%.*s", Str8Expand(whose));
            Span *itself = Pen_Put(&pen, Types_Number(arena, first + i + 1), Paint_Comment);
            itself->key = row_key;
            itself->note = row->says;
            u32 col = number + 3;
            for (u32 c = 0; c < cols.count; c++) {
                u32 f = cols.at[i * OBJECT_COLUMNS + c];
                if (f == ~0u) {
                    col += widths[c] + 2;
                    continue;
                }
                ObjectField const *field = &row->fields[f];
                Pen_To(&pen, col);
                String8 says = Field_Says(map, arena, field);
                Span *cell =
                    Pen_Put(&pen, Value_Short(arena, says, field->full, OBJECT_WIDEST), Value_Paint(field, says));
                cell->key = Str8F(arena, "f%u%.*s", f, Str8Expand(whose));
                cell->note = Str8F(arena, "%.*s = %.*s%s%.*s", Str8Expand(Field_Name(arena, &rows[i], f)),
                                   Str8Expand(says), field->made.size ? ", made by " : "", Str8Expand(field->made));
                col += widths[c] + 2;
            }
            Pen_To(&pen, col);
            Pen_Put(&pen, Str8F(arena, "%llu", (unsigned long long)Object_Bytes(row)), Paint_Comment)->key = row_key;
            Pen_Newline(&pen);
        }
        if (cols.others) {
            Pen_Newline(&pen);
            Pen_Line(&pen, Str8Lit("(they have more fields: all of one are seen beside its row)"), Paint_Comment);
        }
        Types_PageKeep(map, id, k, page.kept, count);
    }
    *text = Str8Copy(arena, OutString(&pen.out));
    *spans = Spans_Text(arena, &pen.spans);
    OutRelease(&pen.out);
    return b_true;
}

void Panel_MadePlaces(Pen *pen, Map *map, TypeSource const *from, String8 key, u32 most, b32 panel, u32 *part) {
    enum {
        WIDEST = 50
    };
    Arena *arena = pen->arena;
    HeapPlace const *places;
    String8 told;
    u32 all = Types_Places(map, from, key, &places, &told), count = Min(all, most), wide = 5;
    if (!count && !told.size)
        return;
    if (part && !(*part)++)
        Object_Part(pen, panel, "source");
    else if (part || count)
        Pen_Newline(pen);
    String8 *where = PushArray(arena, String8, count + 1);
    b32 counted = b_false;
    for (u32 i = 0; i < count; i++) {
        HeapPlace const *at = &places[i];
        String8 in = at->in.size ? at->in : at->module;
        where[i] = at->line ? Str8F(arena, "%.*s%s%.*s:%u", Str8Expand(in), in.size ? ", " : "",
                                    Str8Expand(Pen_PathName(at->file)), at->line)
                            : Str8F(arena, "%.*s", Str8Expand(in.size ? in : Pen_PathName(at->file)));
        where[i] = Pen_CutTo(arena, Pen_OneLine(arena, where[i]), WIDEST);
        wide = Max(wide, Pen_Cells(where[i]));
        counted = counted || at->count;
    }
    if (count)
        Pen_Columns(pen, Str8F(arena, "%-*s  %-9s  %-8s  the line", (int)wide, counted ? "made at" : "may be made at",
                               "of them", "bytes"));
    for (u32 i = 0; i < count; i++) {
        HeapPlace const *at = &places[i];
        Pen_Put(pen, where[i], at->whose == Whose_Own ? 0 : Paint_Comment)->note = at->file;
        Pen_To(pen, wide + 3);
        Pen_Put(pen, at->count ? Types_Number(arena, at->count) : Str8Lit("-"),
                at->count ? Paint_Number : Paint_Comment);
        Pen_To(pen, wide + 3 + 11);
        Pen_Put(pen, at->bytes ? Types_Size(arena, at->bytes) : Str8Lit("-"), Paint_Comment);
        Pen_To(pen, wide + 3 + 11 + 10);
        String8 path = at->file;
        if (at->line && path.size &&
            path.str[0] != '/') /* (as its compiler was told it: from where it is run, often) */
            path = Str8F(arena, "/proc/%d/cwd/%.*s", map->builds[map->cur].look->pid, Str8Expand(path));
        Source source = at->line ? Source_Read(arena, path, Str8(0, 0)) : (Source){ 0 };
        String8 line =
            source.text.size ? Source_Shown(arena, Str8Trim(Source_Line(source.text, at->line))) : Str8(0, 0);
        Pen_Put(pen, line.size ? Pen_CutTo(arena, line, 80) : Str8Lit("-"), line.size ? Paint_String : Paint_Comment);
        Pen_Newline(pen);
    }
    if (all > count)
        Pen_Line(pen, Str8F(arena, "and %.*s places more", Str8Expand(Types_Number(arena, all - count))),
                 Paint_Comment);
    if (told.size) {
        if (count)
            Pen_Newline(pen);
        Pen_Line(pen, told, Paint_Comment);
    }
}
