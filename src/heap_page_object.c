/*
 * One object of a type, whole: its fields, those in them unfolded, and who holds it, and who holds that.
 */

#define _GNU_SOURCE
#include "heap_page.h"
#include "heap_whose.h"

#include <stdlib.h>

#define HELD_ON 6 /* so many holders of holders are looked for, */

#define HELD_ON_MS 400 /* as long as it takes no longer */

/* beside the head of a column: what it is, by the rows of this page. False: there are none */
internal b32 panel_column(Pen *pen, Map *map, HeapObject const *rows, u32 count, String8 which) {
    enum {
        TYPES = 8
    };
    Arena *arena = pen->arena;
    if (!count)
        return b_false;
    if (Str8Match(which, Str8Lit("#"))) {
        Pen_Topic(pen, which, Str8Lit("which one of them it is, counted as they lie in memory. No field of theirs"));
        return b_true;
    }
    if (Str8Match(which, Str8Lit("bytes"))) {
        u64 all = 0;
        for (u32 i = 0; i < count; i++)
            all += Object_Bytes(&rows[i]);
        Pen_Topic(pen, which,
                  Str8F(arena,
                        "what each takes, with what belongs to it alone (a list's table), without what else it points "
                        "to. On this page %.*s",
                        Str8Expand(Types_Size(arena, all))));
        return b_true;
    }
    ObjectColumns cols = Object_Columns(arena, rows, count);
    u32 c = (u32)Str8ToU64(which, 10), have = 0, different = 0, waiting = 0, types = 0;
    String8 name = Str8(0, 0), keys[TYPES], *said = PushArray(arena, String8, count);
    u32 of_type[TYPES] = { 0 };
    if (c >= cols.count)
        return b_false;
    for (u32 i = 0; i < count; i++) {
        u32 f = cols.at[i * OBJECT_COLUMNS + c];
        if (f == ~0u)
            continue;
        ObjectField const *field = &rows[i].fields[f];
        name = cols.names[c];
        have++;
        if (field->kind == Type_Thunk) {
            waiting++;
            continue;
        }
        String8 says = Field_Says(map, arena, field);
        b32 seen = b_false;
        for (u32 q = 0; q < different && !seen; q++)
            seen = Str8Match(said[q], says);
        if (!seen)
            said[different++] = says;
        u32 t = 0;
        while (t < types && !Str8Match(keys[t], field->to_key))
            t++;
        if (field->to_key.size && t < TYPES) {
            if (t == types) {
                keys[t] = field->to_key;
                types++;
            }
            of_type[t]++;
        }
    }
    if (!have)
        return b_false;
    Pen_Topic(pen, name,
              different ? Str8F(arena, "a field; on this page %u of them, %u different", have, different)
                        : Str8F(arena, "a field; on this page %u of them", have));
    if (waiting)
        Pen_Line(pen, Str8F(arena, "%u not computed yet", waiting), 0);
    for (u32 t = 0; t < types; t++) {
        Pen_To(pen, 0);
        Pen_Put(pen, Key_Name(map, arena, keys[t]), Paint_Type)->dst = Str8F(arena, "type/%.*s", Str8Expand(keys[t]));
        Pen_To(pen, 0);
        Pen_Put(pen, Str8F(arena, "%u", of_type[t]), Paint_Comment);
        Pen_Newline(pen);
    }
    return b_true;
}

b32 Panel_HeldByObjects(Pen *pen, Map *map, TypeSource const *from, HeapObject const *it) {
    enum {
        HOLDERS = 60
    };
    Arena *arena = pen->arena;
    HeapObject *holders = PushArray(arena, HeapObject, HOLDERS);
    ObjectField *by = PushArray(arena, ObjectField, HOLDERS);
    u32 holding = Source_HeldBy(from, arena, it->addr, HOLDERS, holders, by);
    /* (a collection in the meantime, and these are of what is at that address now) */
    HeapObject still = { 0 };
    b32 same = !it->key.size || (Source_ValueAt(from, arena, it->key, it->addr, it->mark, it->when, &still) &&
                                 still.addr == it->addr && still.when == it->when);
    b32 of_malloc = !from->allocator;
    if (!same)
        Pen_Line(pen,
                 of_malloc ? Str8Lit("it is gone by now: the program freed it")
                           : Str8Lit("the heap was collected as it was read: it is read again at the next look"),
                 Paint_Comment);
    else if (!holding)
        Pen_Line(pen,
                 of_malloc
                     ? Str8Lit("nothing was found that holds it: it may be lost, and nobody can free it any more; or "
                               "it is held from where nobody looked")
                     : Str8Lit("nothing was found that holds it: an old one that nobody uses any more, which goes "
                               "with the next collection; or it is held from where nobody looked"),
                 Paint_Comment);
    else {
        u32 type_wide = 4;
        for (u32 i = 0; i < Min(holding, (u32)HOLDERS); i++)
            if (holders[i].key.size)
                type_wide = Max(type_wide, Min(Pen_Cells(Key_Name(map, arena, holders[i].key)), 44u));
        Pen_Columns(pen, Str8F(arena, "%-*s  %-12s  itself", (int)type_wide, "type", "by its field"));
        for (u32 i = 0; i < Min(holding, (u32)HOLDERS); i++) {
            HeapObject const *h = &holders[i];
            if (!h->key.size) { /* no object: a stack, a constant */
                Pen_Put(pen, h->says, 0);
                Pen_Newline(pen);
                continue;
            }
            Pen_Put(pen, Pen_CutTo(arena, Key_Name(map, arena, h->key), 44), Paint_Type)->dst =
                Types_ObjectId(arena, h->addr, h->mark, h->when, h->place, h->key);
            Pen_To(pen, type_wide + 3);
            Pen_Put(pen, by[i].name.size ? Pen_CutTo(arena, by[i].name, 12) : Str8F(arena, "+0x%x", by[i].off),
                    Paint_Comment);
            Pen_To(pen, type_wide + 3 + 14);
            Pen_Put(pen, h->says.size ? Pen_CutTo(arena, h->says, 60) : Str8Lit("-"), 0);
            Pen_Newline(pen);
        }
        if (holding > HOLDERS)
            Pen_Line(pen, Str8F(arena, "and %u more", holding - HOLDERS), Paint_Comment);
        /* one that is held by a single thing of the libraries' (a `Just`, a list's cell): who that is held by is what
         * one wants to know, and so on, up to one of the program's */
        HeapObject up = holders[0];
        u64 begun = Map_Clock();
        for (u32 step = 0; holding == 1 && up.key.size && step < HELD_ON && Map_Clock() - begun < HELD_ON_MS; step++) {
            HeapType is;
            if (Types_Known(map, up.key, &is) && is.whose == Whose_Own)
                break;
            HeapObject next = { 0 };
            ObjectField through = { 0 };
            holding = Source_HeldBy(from, arena, up.addr, 1, &next, &through);
            HeapObject there = { 0 };
            if (!holding || !Source_ValueAt(from, arena, up.key, up.addr, up.mark, up.when, &there) ||
                there.when != up.when || there.addr != up.addr)
                break;
            if (!step)
                Pen_Newline(pen);
            Pen_Put(pen, Str8Lit("which is held by"), Paint_Comment);
            Pen_To(pen, 19);
            if (next.key.size)
                Pen_Put(pen, Pen_CutTo(arena, Key_Name(map, arena, next.key), 44), Paint_Type)->dst =
                    Types_ObjectId(arena, next.addr, next.mark, next.when, next.place, next.key);
            else
                Pen_Put(pen, next.says, 0);
            if (next.says.size && next.key.size) {
                Pen_To(pen, 0);
                Pen_Put(pen, Pen_CutTo(arena, next.says, 60), 0);
            }
            if (holding > 1) {
                Pen_To(pen, 0);
                Pen_Put(pen, Str8F(arena, "and %u others", holding - 1), Paint_Comment);
            }
            Pen_Newline(pen);
            up = next;
        }
    }
    return same;
}

/* a value of an object's whole, as far as one reads: its text with its lines, or the first of its items. part: `says`, what
 * its runtime says of it at once, is not all of it */
internal void panel_whole(Pen *pen, TypeSource const *from, HeapObject const *of, u32 field, String8 says, b32 part) {
    enum {
        MOST = 20000
    };
    Arena *arena = pen->arena;
    u64 all = 0, letters = 0;
    String8 whole = Str8(0, 0);
    if (part && from->value_whole)
        whole = Source_ValueWhole(from, arena, of, field, MOST, &all);
    else if (!part)
        whole = says;
    if (!whole.size)
        return; /* (it can't: the short one is all there is) */
    Pen_Part(pen, Str8Lit("value"));
    for (usize i = 0; i < whole.size; i++)
        letters += (whole.str[i] & 0xc0) != 0x80;
    Pen_Lines(pen, whole);
    if (all > letters)
        Pen_Line(pen, Str8F(arena, "and %.*s more", Str8Expand(Types_Number(arena, all - letters))), Paint_Comment);
}

#define FIELD_WIDEST 60 /* of a value in the panel's table */

#define UNFOLDED_ROWS 150 /* of the records in a record, all together */

#define UNFOLDED_DEEP 3 /* levels of them */

#define UNFOLDED_MS 100 /* as long as finding them takes no longer */

/* the rows of an object's fields, as they are made */
typedef struct {
    Map *map;
    TypeSource const *from;
    FieldRow *rows;
    u32 count, cap;
    u64 begun;
    u64 way[UNFOLDED_DEEP +
            1]; /* the objects one is in, by address: one that leads back to itself isn't gone into again */
} Unfolding;

/* The object a field leads to, if its fields say more than the field does: a text or a number says itself; and so does a list,
 * whose cells have no names for what is in them */
internal b32 field_inside(Unfolding *u, Arena *arena, HeapObject const *of, ObjectField const *f, u32 level,
                          HeapObject *out) {
    if (level >= UNFOLDED_DEEP || !f->to || !f->to_key.size || f->kind == Type_Thunk || f->kind == Type_Function ||
        Map_Clock() - u->begun > UNFOLDED_MS)
        return b_false;
    u8 first = f->says.size ? f->says.str[0] : 0;
    if (first == '"' || first == '\'' || first == '-' || (first >= '0' && first <= '9'))
        return b_false;
    for (u32 i = 0; i <= level; i++)
        if (u->way[i] == f->to)
            return b_false;
    /* (of the same moment: what a collection moved since is not looked for) */
    if (!Source_ValueAt(u->from, arena, f->to_key, f->to, f->to_mark, of->when, out) || out->addr != f->to ||
        out->when != of->when || out->data_len)
        return b_false;
    b32 any = b_false;
    for (u32 i = 0; i < out->field_count; i++) {
        if (Field_Aside(&out->fields[i]))
            continue;
        if ((first == '[' || first == '{') && !out->fields[i].name.size)
            return b_false;
        any = b_true;
    }
    return any;
}

/* how much of a field's name is the record it was unpacked from, from the `at`th letter on, with its dot (`from.` of `from.px`),
 * if the next field is of that one, too; 0: none */
internal usize name_group(String8 name, String8 next, usize at) {
    usize dot = Str8FindByte(Str8Skip(name, at), '.');
    if (dot == STR8_NOT_FOUND || !dot || at + dot + 1 >= name.size)
        return 0;
    return Str8HasPrefix(next, Str8Prefix(name, at + dot + 1)) ? dot + 1 : 0;
}

/* the type of the record that is the `at`th, from outside, of those a field was unpacked from; `-`: it isn't known */
internal String8 record_type(ObjectField const *f, u32 at) {
    String8 rest = f->within, type = Str8(0, 0);
    for (u32 i = 0; i <= at; i++)
        type = Str8Eat(&rest, '.');
    return type.size ? type : Str8Lit("-");
}

/* its fields, each a row; and under one that is a record itself that one's, a level further in, which the window folds
 * away. before: the fields that led here, in a key: `0/2/`; in: how far in the rows stand */
internal void object_fields(Unfolding *u, Arena *arena, HeapObject const *of, String8 before, String8 tail, u32 level,
                            u32 in) {
    enum {
        OF_EACH = 40,
        SHORT = 24 /* a record that is to be unfolded says no more of itself than so much, else its name alone */
    };
    u->way[level] = of->addr;
    String8 group = Str8(0, 0); /* the records unpacked into this one that one is in: `first.from.` */
    u32 groups = 0;
    for (u32 i = 0; i < of->field_count && u->count < u->cap; i++) {
        ObjectField const *f = &of->fields[i];
        String8 says = Field_Says(u->map, arena, f), called = Field_Name(arena, of, i);
        /* out of those it isn't in, and into those it is, a row for each */
        while (group.size && !Str8HasPrefix(called, group)) {
            usize dot = Str8FindByteRev(Str8Prefix(group, group.size - 1), '.');
            group = dot == STR8_NOT_FOUND ? Str8(0, 0) : Str8Prefix(group, dot + 1);
            groups--;
        }
        String8 next = i + 1 < of->field_count ? Field_Name(arena, of, i + 1) : Str8(0, 0);
        for (usize more; f->name.size && u->count + 1 < u->cap && (more = name_group(called, next, group.size)) != 0;) {
            TypedField *record = PushStruct(arena, TypedField);
            *record =
                (TypedField){ .kind = Value_Other, .type = record_type(f, groups), .value = Str8Lit("unpacked here") };
            record->name = Str8Prefix(Str8Skip(called, group.size), more - 1);
            u->rows[u->count++] =
                (FieldRow){ .field = record, .level = in + groups, .told = b_true, .paint = Paint_Comment };
            group = Str8Prefix(called, group.size + more);
            groups++;
        }
        TypedField *shown = PushStruct(arena, TypedField);
        *shown = (TypedField){ .off = f->off, .len = f->len, .kind = Value_Other, .path = called };
        shown->name = Str8Skip(called, group.size);
        FieldRow *row = &u->rows[u->count++];
        *row = (FieldRow){ .field = shown, .level = in + groups, .told = b_true };
        row->key = Str8F(arena, "f%.*s%u%.*s", Str8Expand(before), i, Str8Expand(tail));
        if (level && i == OF_EACH) {
            shown->name = Str8F(arena, "and %u more", of->field_count - i);
            shown->len = 0;
            shown->type = shown->value = Str8Lit("-");
            row->paint = Paint_Comment;
            return;
        }
        shown->type = f->type.size ? f->type : f->to_key.size ? Key_Name(u->map, arena, f->to_key) : Str8Lit("-");
        HeapObject inside = { 0 };
        b32 opens = field_inside(u, arena, of, f, level, &inside);
        if (opens && Pen_Cells(says) > SHORT) /* (its constructor, where the type is called otherwise) */
            says = Key_Name(u->map, arena, f->to_key);
        shown->value = Value_Short(arena, says, opens ? 0 : f->full, FIELD_WIDEST);
        row->paint = Value_Paint(f, says);
        /* (where a type is called by what made the value, as GHC's are, it says nothing that the value doesn't) */
        if (Str8HasPrefix(says, shown->type) && (says.size == shown->type.size || says.str[shown->type.size] == ' '))
            shown->type = Str8Lit("-");
        row->type_note = f->to_key;
        if (f->to && f->to_key.size)
            row->dst = Types_ObjectId(arena, f->to, f->to_mark, of->when, f->to_place, f->to_key);
        if (f->made.size)
            row->note = Str8F(arena, "made by %.*s", Str8Expand(f->made));
        if (opens)
            object_fields(u, arena, &inside, Str8F(arena, "%.*s%u/", Str8Expand(before), i), tail, level + 1,
                          in + groups + 1);
    }
}

#define BOX_GONE                                                                                                       \
    "this one is gone, or it can't be told any more which one it is: nothing in it tells it from others for sure"

/* an object that has a page of its own, found again by its node's id */
typedef struct {
    ObjectId of;
    TypeSource from;
    HeapObject it;
    String8 name;    /* its type's */
    String8 trouble; /* why it can't be shown; empty: here it is */
    b32 perhaps;     /* it may be another by now */
} OneObject;

b32 Map_OfOne(String8 id) {
    return Str8HasPrefix(id, Str8Lit("object/")) || Str8HasPrefix(id, Str8Lit("box/"));
}

internal String8 one_missing(Look const *look, ObjectId const *of) {
    if (of->mark)
        return Str8Lit("this one is gone, can't be read just now, or there are now several that say the same");
    if (!look->alive)
        return Str8Lit("the program has ended, and this one wasn't read before");
    return Str8Lit("where this one is now can't be told: the heap was collected since, and nothing in it tells it from "
                   "others");
}

/* false: it is no object's id, or nobody can say what one is */
internal b32 one_find(Map *map, Proc *p, Arena *arena, String8 id, OneObject *out) {
    MemZero(out, sizeof(*out));
    b32 gone = b_false, closed = b_false, boxed = Types_BoxOf(map, id, &out->of, &gone, &closed);
    if (gone || closed) {
        out->trouble = closed ? Str8Lit("its type doesn't show its objects now: move near it, and choose one again")
                              : Str8Lit(BOX_GONE);
        return b_true;
    }
    Look const *look = map->builds[map->cur].look;
    if ((!boxed && !Types_ObjectOf(id, &out->of)) || !Source_Of(look, p, arena, &out->from) || !out->from.value_at)
        return b_false;
    ObjectId const *of = &out->of;
    out->name = Key_Name(map, arena, of->key);
    if (!Source_ValueAt(&out->from, arena, of->key, of->addr, of->mark, of->when, &out->it)) {
        out->trouble = one_missing(look, of);
        return b_true;
    }
    SameHow still = boxed ? Types_BoxStill(map, id, &out->from, &out->it) : Same_Known;
    out->perhaps = still == Same_Perhaps;
    if (still != Same_Known && !out->perhaps)
        out->trouble = Str8Lit(BOX_GONE);
    return b_true;
}

internal void one_trouble(Pen *pen, OneObject const *one) {
    if (one->name.size)
        Pen_Topic(pen, one->name, one->trouble);
    else
        Pen_Line(pen, one->trouble, Paint_Comment);
}

internal void one_perhaps(Pen *pen, OneObject const *one) {
    if (one->perhaps)
        Pen_Line(pen,
                 Str8Lit("this is what stands there now: whether it is still the same one can't be told, as nearly all "
                         "of them change"),
                 Paint_Comment);
}

/* the chunk of malloc's that it is in, or is: that has a page and a panel already, with more in them than is known of a runtime's. -1:
 * it is a runtime's */
internal i64 one_chunk(Look const *look, OneObject const *one) {
    return one->from.rt || one->trouble.size ? -1 : Look_ChunkAt(look->chunks, look->count, one->it.addr);
}

b32 Map_ObjectBytes(Map *map, Proc *p, b32 paused, Arena *arena, String8 id, u64 k, String8 *text, String8 *spans) {
    enum {
        BYTES = 4096, /* of itself, and of its content */
        TRIES = 3
    };
    OneObject one;
    if (!k || !one_find(map, p, arena, id, &one))
        return b_false;
    Look const *look = map->builds[map->cur].look;
    HeapObject const *it = &one.it;
    Pen pen = { .arena = arena, .out = OutMake(), .line = 1, .col = 1 };
    b32 known = b_true;
    i64 chunk = one_chunk(look, &one);
    if (!one.trouble.size)
        Types_ObjectSays(map, id, it->says.size ? it->says : one.name, it->size);
    if (one.trouble.size) {
        one_trouble(&pen, &one);
    } else if (chunk >= 0) {
        one_perhaps(&pen, &one);
        known = Page_Part(&pen, map, p, paused, chunk, it->addr - look->chunks[chunk].addr, it->size, k);
    } else if (k > 1) {
        known = b_false;
    } else {
        /* what was read is its own only if it is still where it was after that */
        ObjectBytes const *read = 0;
        b32 same = b_false;
        for (u32 try = 0; try < TRIES && !same; try++) {
            if (try && (!one_find(map, p, arena, id, &one) || one.trouble.size))
                break;
            read = Objects_Bytes(p, arena, it, 1, BYTES);
            HeapObject still = { 0 };
            same = read->got && Source_ValueAt(&one.from, arena, it->key, it->addr, it->mark, it->when, &still) &&
                   still.addr == it->addr && still.when == it->when;
        }
        String8 besides = Object_Bytes(it) > it->size ? Str8F(arena, ", %.*s with what belongs to it alone",
                                                              Str8Expand(Types_Number(arena, Object_Bytes(it))))
                                                      : Str8(0, 0);
        Pen_Put(&pen,
                Str8F(arena, "%.*s, %u bytes%.*s%s%s", Str8Expand(one.name), it->size, Str8Expand(besides),
                      one.from.moves ? ", only to look at: the collector moves it" : ", only to look at",
                      paused ? "; read now, not at the pause" : ""),
                Paint_Comment);
        Pen_Newline(&pen);
        one_perhaps(&pen, &one);
        if (same) {
            int digits = Offset_Digits(Max((u64)it->size, it->data_len));
            Page_Ruler(&pen, digits);
            Object_Rows(&pen, map, &one.from, it, read, Str8(0, 0), digits, b_false);
        } else {
            Pen_Line(&pen, Str8Lit("(moved as it was read)"), Paint_Comment);
        }
    }
    *text = Str8Copy(arena, OutString(&pen.out));
    *spans = Spans_Text(arena, &pen.spans);
    OutRelease(&pen.out);
    return known;
}

b32 Map_ObjectPanel(Map *map, Proc *p, Model *model, b32 paused, Arena *arena, String8 id, u64 k, String8 key,
                    String8 *text, String8 *spans) {
    /* which: a page of its own, by the node's id; or beside its type's table a cell's key (`f2@MARK.TWIN`), of the page as it was
     * written */
    OneObject one = { 0 };
    b32 own = Map_OfOne(id);
    if (own ? !one_find(map, p, arena, id, &one)
            : !Source_Of(map->builds[map->cur].look, p, arena, &one.from) || !one.from.value_at)
        return b_false;
    ObjectId of = one.of;
    TypeSource from = one.from;
    u32 field = ~0u;
    i64 chunk = own ? one_chunk(map->builds[map->cur].look, &one) : -1;
    if (chunk >= 0)
        return Panel_Part(map, p, model, arena, id, chunk, &one.it, k, key, text, spans);
    Pen pen = { .arena = arena, .out = OutMake(), .line = 1, .col = 1 };
    if (own) {
        if (key.size > 1 && key.str[0] == 'f' && key.str[1] != 'h')
            field = (u32)Str8ToU64(Str8Skip(key, 1), 10);
    } else if (Str8FindByte(key, '@') == STR8_NOT_FOUND) {
        /* no cell of a row's: a column's head, or none, and then it is about the first of the page */
        TypePage page;
        if (!from.values || !Types_PageOf(map, arena, id, k, &page))
            return b_false;
        b32 column = key.size > 1 && key.str[0] == 'c';
        HeapObject *rows = PushArray(arena, HeapObject, OBJECTS_ROWS);
        u32 count = Page_Values(&from, arena, &page, column ? OBJECTS_ROWS : 1, rows);
        if (!count || column) {
            if (!column || !panel_column(&pen, map, rows, count, Str8Skip(key, 1)))
                Pen_Line(&pen, Str8Lit("none could be read just now"), Paint_Comment);
            goto done;
        }
        of = (ObjectId){ .addr = rows->addr, .mark = rows->mark, .when = rows->when, .key = page.about.type.key };
        key = Str8F(arena, "o@%llx.0", (unsigned long long)rows->mark);
    } else {
        usize at = Str8FindByte(key, '@'), dot = Str8FindByte(key, '.');
        TypePage page;
        b32 of_type = Str8HasPrefix(id, Str8Lit("type/"));
        if (at == STR8_NOT_FOUND || dot == STR8_NOT_FOUND || dot < at ||
            (!of_type && !Types_PageOf(map, arena, id, k, &page)))
            return b_false;
        of.mark = Str8ToU64(Str8Skip(Str8Prefix(key, dot), at + 1), 16);
        of.key = of_type ? Str8Skip(id, 5) : page.about.type.key;
        ObjectRow const *row = Types_PageRow(map, id, k, of.mark, (u32)Str8ToU64(Str8Skip(key, dot + 1), 10));
        /* (another page was written since: then by its mark, if one alone has it) */
        of.addr = row ? row->addr : 0;
        of.when = row ? row->when : ~0ull;
        if (key.str[0] == 'f' && !Str8HasPrefix(key, Str8Lit("fh")))
            field = (u32)Str8ToU64(Str8Skip(Str8Prefix(key, at), 1), 10);
    }
    /* its fields have the key of their cells in the table: which are which is seen by it */
    String8 tail = own ? Str8(0, 0) : Str8Skip(key, Str8FindByte(key, '@'));
    if (!own && !Source_ValueAt(&from, arena, of.key, of.addr, of.mark, of.when, &one.it))
        one.trouble = one_missing(map->builds[map->cur].look, &of);
    HeapObject it = one.it;
    String8 name = own ? one.name : Key_Name(map, arena, of.key);
    if (one.trouble.size) {
        one.name = name;
        one_trouble(&pen, &one);
    } else {
        String8 besides = Object_Bytes(&it) > it.size ? Str8F(arena, ", %.*s with what belongs to it alone",
                                                              Str8Expand(Types_Number(arena, Object_Bytes(&it))))
                                                      : Str8(0, 0);
        String8 where = Str8F(arena, "%u bytes%.*s%s%s", it.size, Str8Expand(besides),
                              from.moves ? ", only to look at: the collector moves it" : "",
                              paused ? ", read now and not at the pause" : "");
        Pen_Topic(&pen, it.says.size ? Value_Short(arena, Ends_Shown(arena, it.says), it.full, 60) : name, where);
        if (!own) {
            Pen_Put(&pen, Str8Lit("its own box: "), Paint_Comment);
            Pen_Put(&pen, name, Paint_Type)->dst = Types_ObjectId(arena, it.addr, it.mark, it.when, it.place, of.key);
            Pen_Newline(&pen);
        }
        one_perhaps(&pen, &one);
        Pen_Part(&pen, Str8Lit("fields"));
        u32 wide = 5, count = 0, header = Object_Header(&from, &it);
        FieldRow *fields = PushArray(arena, FieldRow, it.field_count + 2 + UNFOLDED_ROWS);
        if (header) {
            TypedField *shown = PushStruct(arena, TypedField);
            *shown =
                (TypedField){ .len = header, .kind = Value_Other, .name = Str8Lit("header"), .type = Str8Lit("-") };
            shown->value = name;
            fields[count++] = (FieldRow){ .field = shown, .told = b_true, .paint = Paint_Comment };
            fields[0].key = Str8F(arena, "fh%.*s", Str8Expand(tail));
        }
        Unfolding rows = { map, &from, fields, count, it.field_count + 2 + UNFOLDED_ROWS, Map_Clock(), { 0 } };
        object_fields(&rows, arena, &it, Str8(0, 0), tail, 0, 0);
        count = rows.count;
        for (u32 i = 0; i < it.field_count; i++)
            wide = Max(wide, Min(Pen_Cells(Field_Name(arena, &it, i)), 30u));
        if (it.field_count)
            Fields_Table(&pen, map, p, fields, count, 0, b_false);
        else
            Pen_Line(&pen, Str8Lit("it has none"), Paint_Comment);

        /* the value one stands on, if it was cut: it, whole */
        ObjectField const *on = field < it.field_count ? &it.fields[field] : 0;
        if (!on || on->says.size) {
            String8 says = on ? on->says : it.says;
            u64 full = on ? on->full : it.full;
            if (Says_Part(says, full) || Pen_Cells(says) > FIELD_WIDEST)
                panel_whole(&pen, &from, &it, on ? field : ~0u, says, Says_Part(says, full));
        }

        Pen_Part(&pen, Str8Lit("held by"));
        Panel_HeldByObjects(&pen, map, &from, &it);

        /* where what isn't computed yet was made: of the field one is on first, else of all */
        u32 made = 0;
        HeapType itself;
        if (Types_Known(map, of.key, &itself) && itself.made.size) {
            made++;
            Pen_Part(&pen, Str8Lit("source"));
            Pen_Put(&pen, Str8F(arena, "it was made by %.*s", Str8Expand(itself.made)), 0);
            Pen_Newline(&pen);
        }
        if (it.made.size) {
            if (!made++)
                Pen_Part(&pen, Str8Lit("source"));
            Pen_Put(&pen, Str8F(arena, "it was made by %.*s", Str8Expand(it.made)), 0);
            Pen_Newline(&pen);
        }
        for (u32 i = 0; i < it.field_count; i++) {
            ObjectField const *f = &it.fields[i];
            if (!f->made.size || (field < it.field_count && it.fields[field].made.size && i != field))
                continue;
            if (!made++)
                Pen_Part(&pen, Str8Lit("source"));
            Pen_Put(&pen, Field_Name(arena, &it, i), 0);
            Pen_To(&pen, wide + 3);
            Pen_Put(&pen, f->made, 0);
            Pen_Newline(&pen);
        }
        Panel_MadePlaces(&pen, map, &from, of.key, 8, &made);
    }
done:
    *text = Str8Copy(arena, OutString(&pen.out));
    *spans = Spans_Text(arena, &pen.spans);
    OutRelease(&pen.out);
    return b_true;
}

/* ---- what changes while a page is made ---- */

void Map_ChangesMark(Arena *arena, String8 was, b32 beyond, String8 *text, String8 *spans) {
    String8 const mark = Str8Lit("changes while it is read");
    Out lines = OutMake(), paint = OutMake();
    String8 now = *text, its = *spans;
    u32 line = 1, count = 0, before = 0;
    for (usize i = 0; i < was.size; i++)
        before += was.str[i] == '\n';
    for (usize i = 0; i < now.size; i++)
        count += now.str[i] == '\n';
    String8 all = was;
    for (; now.size; line++) {
        String8 l = Str8Eat(&now, '\n'), old = Str8Eat(&was, '\n');
        /* (lines came or went: then those that are nowhere in the other) */
        b32 same = before == count ? Str8Match(l, old) : !l.size || Str8FindSubstr(all, l) != STR8_NOT_FOUND;
        OutStr(&lines, l);
        while (its.size && Str8ToU64(its, 10) == line) {
            OutStr(&paint, Str8Eat(&its, '\n'));
            OutStr(&paint, Str8Lit("\n"));
        }
        if (!same) {
            OutF(&lines, "  %.*s", Str8Expand(mark));
            OutF(&paint, "%u\t%llu\t%llu\t%u\n", line, (unsigned long long)l.size + 3, (unsigned long long)mark.size,
                 (u32)Paint_Comment);
        }
        OutStr(&lines, Str8Lit("\n"));
    }
    if (beyond) {
        String8 say = Str8Lit("Where this leads to changed each time it was read: it is not all of one moment.");
        OutF(&paint, "%u\t1\t%llu\t%u\n", line, (unsigned long long)say.size, (u32)Paint_Comment);
        OutF(&lines, "%.*s\n", Str8Expand(say));
    }
    *text = Str8Copy(arena, OutString(&lines));
    *spans = Str8Copy(arena, OutString(&paint));
    OutRelease(&lines);
    OutRelease(&paint);
}
