/*
 * All texts in the program's memory, and what the reader looked for in it: each place, and what stands around it.
 */

#define _GNU_SOURCE
#include "heap_page.h"
#include "heap_whose.h"

#include <stdlib.h>

/* ---- all texts of the program ---- */

/* how far a search is, in a few words; empty: at its end */
internal String8 search_far(Arena *arena, SearchState const *is) {
    if (is->ended)
        return Str8(0, 0);
    return Str8F(arena, "still reading, %llu %% so far", (unsigned long long)(is->all ? is->done * 100 / is->all : 0));
}

/* what of a program attached to wasn't read, and why: a line, or empty */
internal String8 search_unread(Arena *arena, SearchState const *is) {
    if (is->unseen)
        return Str8F(
            arena,
            "%snot read: the system tells only root which of its pages are there, and reading the others would "
            "change the program",
            is->read ? "some of it was " : "");
    if (is->swapped)
        return Str8F(arena, "%.*s of it is in swap and wasn't read: that would bring it back into the program's memory",
                     Str8Expand(Types_Size(arena, is->swapped)));
    return Str8(0, 0);
}

/* `parse_row`, or `parse_row, others`: in so many places at most */
internal String8 whose_short(Whose *whose, Arena *arena, u32 who, b32 others, u32 places) {
    String8 more = others ? Str8Lit(", others") : Str8(0, 0);
    return Str8F(arena, "%.*s%.*s", Str8Expand(Pen_CutTo(arena, Whose_Name(whose, who), places - (u32)more.size)),
                 Str8Expand(more));
}

/* whose the places of a search are, the most first: `parse_row 290   main 20   freed 2`. At most `shown` of them by name */
internal void pen_whose(Pen *pen, Whose *whose, HeapSearch *const *of, u32 searches, u32 shown) {
    enum {
        AT_ONCE = 4096,
        COUNTED = 1 << 22 /* so many are looked at each time the page is shown */
    };
    ArenaTemp t = ScratchGet(&pen->arena, 1);
    u64 *counts = Whose_Counts(t.arena), rest = 0;
    SearchHit *hits = PushArrayNoZero(t.arena, SearchHit, AT_ONCE);
    for (u32 s = 0; s < searches; s++) {
        if (!of[s])
            continue;
        u64 at = 0;
        for (u32 n; at < COUNTED && (n = Search_Hits(of[s], at, AT_ONCE, hits)); at += n)
            for (u32 i = 0; i < n; i++)
                counts[Whose_At(whose, hits[i].addr)]++;
        rest += Search_Now(of[s]).hits - at;
    }
    u32 n;
    WhoseCount *each = Whose_Counted(whose, t.arena, counts, &n);
    u64 others = 0;
    char const *between = "";
    for (u32 i = 0; i < n; i++) {
        b32 last = each[i].whose <= WHOSE_FREED; /* (those are always told) */
        others += i >= shown && !last ? each[i].count : 0;
        if (others && (last || i + 1 == n)) {
            Pen_Put(pen, Str8F(pen->arena, "%sothers ", between), 0);
            Pen_Put(pen, Types_Number(pen->arena, others), Paint_Number);
            others = 0;
        }
        if (i >= shown && !last)
            continue;
        String8 name = Pen_CutTo(pen->arena, Whose_Name(whose, each[i].whose), 32);
        Pen_Put(pen, Str8F(pen->arena, "%s%.*s ", between, Str8Expand(name)), last ? Paint_Comment : 0);
        Pen_Put(pen, Types_Number(pen->arena, each[i].count), Paint_Number);
        between = "   ";
    }
    if (rest)
        Pen_Put(pen, Str8F(pen->arena, "   not looked at %.*s", Str8Expand(Types_Number(pen->arena, rest))),
                Paint_Comment);
    Pen_Newline(pen);
    ScratchRelease(t);
}

b32 Map_Texts(Map *map, HeapSearch *texts, Whose *whose, Arena *arena, u64 k, String8 *text, String8 *spans) {
    enum {
        FROM = 31, /* the columns of whose it is, and of the text */
        TEXT = 57,
        WIDEST = 100
    };
    if (!k || k > Max(map->texts_pages, 1u))
        return b_false;
    SearchState is = Search_Now(texts);
    SearchText *rows = PushArray(arena, SearchText, TEXTS_ROWS);
    u64 first = (k - 1) * TEXTS_ROWS;
    u32 count = Search_Texts(texts, arena, first, TEXTS_ROWS, rows);
    Pen pen = { .arena = arena, .out = OutMake(), .line = 1, .col = 1 };
    String8 far = search_far(arena, &is);
    String8 unread = search_unread(arena, &is);
    if (is.ended && !is.read && (is.failed || is.unseen)) {
        Pen_Put(&pen, unread.size ? unread : Str8Lit("its memory can't be read"), Paint_Comment);
        Pen_Newline(&pen);
        goto done;
    }
    Pen_Put(&pen,
            Str8F(arena,
                  "the texts of 8 letters or more in %.*s of its memory%s%.*s, those first whose copies take the most",
                  Str8Expand(Types_Size(arena, is.read)), far.size ? ", " : "", Str8Expand(far)),
            Paint_Comment);
    Pen_Newline(&pen);
    if (is.gone) {
        Pen_Put(&pen, Str8Lit("the program ended while it was read: this is not all of it"), Paint_Comment);
        Pen_Newline(&pen);
    }
    Pen_Put(&pen,
            is.cut ? Str8Lit("there are more than could be counted: the counts may be too low")
                   : Str8Lit("also of what nobody uses any more, as long as nothing is written over it"),
            Paint_Comment);
    Pen_Newline(&pen);
    if (unread.size) {
        Pen_Put(&pen, unread, Paint_Comment);
        Pen_Newline(&pen);
    }
    Pen_Newline(&pen);
    Pen_Put(&pen, Str8Lit("times  copies take  each      from                      text"), Paint_Heading);
    Pen_Newline(&pen);
    for (u32 i = 0; i < count; i++) {
        SearchText const *t = &rows[i];
        String8 key = Str8F(arena, "t%llx.%u", (unsigned long long)t->hash, (u32)t->as);
        Pen_Put(&pen, Types_Number(arena, t->count), Paint_Number)->key = key;
        Pen_To(&pen, 8);
        Pen_Put(&pen, t->cost ? Types_Size(arena, t->cost) : Str8Lit("-"), t->cost ? 0 : Paint_Comment)->key = key;
        Pen_To(&pen, 21);
        Pen_Put(&pen, Types_Size(arena, t->bytes), Paint_Comment)->key = key;
        Pen_To(&pen, FROM);
        Pen_Put(&pen, whose_short(whose, arena, t->whose, t->others, TEXT - FROM - 2),
                t->whose <= WHOSE_FREED ? Paint_Comment : 0)
            ->key = key;
        Pen_To(&pen, TEXT);
        String8 says = Str8F(arena, "\"%.*s\"", Str8Expand(Ends_Shown(arena, t->says)));
        Pen_Put(&pen, Value_Short(arena, says, t->whole ? 0 : t->letters, WIDEST), Paint_String)->key = key;
        Pen_Newline(&pen);
    }
    if (!count) {
        Pen_Put(&pen, is.ended ? Str8Lit("none") : Str8Lit("none yet"), Paint_Comment);
        Pen_Newline(&pen);
    }
done:
    *text = Str8Copy(arena, OutString(&pen.out));
    *spans = Spans_Text(arena, &pen.spans);
    OutRelease(&pen.out);
    return b_true;
}

b32 Map_TextOf(HeapSearch *texts, Arena *arena, u64 k, String8 key, SearchText *of) {
    enum {
        AT_ONCE = 1024
    };
    SearchText *rows = PushArray(arena, SearchText, AT_ONCE);
    if (!key.size) /* the page's first */
        return k && Search_Texts(texts, arena, (k - 1) * TEXTS_ROWS, 1, of) == 1;
    usize dot = Str8FindByte(key, '.');
    if (key.str[0] != 't' || dot == STR8_NOT_FOUND)
        return b_false;
    u64 hash = Str8ToU64(Str8Skip(Str8Prefix(key, dot), 1), 16);
    u32 as = (u32)Str8ToU64(Str8Skip(key, dot + 1), 10);
    /* on its page mostly; elsewhere if the search has gone on since */
    u64 near = k ? (k - 1) * TEXTS_ROWS : 0;
    for (u32 way = 0; way < 2; way++)
        for (u64 at = way ? 0 : near; at < SEARCH_LISTED; at += AT_ONCE) {
            u32 n = Search_Texts(texts, arena, at, way ? AT_ONCE : TEXTS_ROWS, rows);
            for (u32 i = 0; i < n; i++)
                if (rows[i].hash == hash && (u32)rows[i].as == as) {
                    *of = rows[i];
                    return b_true;
                }
            if (!way || n < AT_ONCE)
                break;
        }
    return b_false;
}

/* UTF-16 as UTF-8; what is no letter: a dot */
internal String8 from_utf16(Arena *arena, u8 const *bytes, u64 size) {
    u8 *out = PushArrayNoZero(arena, u8, size * 2 + 4);
    usize at = 0;
    for (u64 i = 0; i + 2 <= size; i += 2) {
        u32 c = (u32)GetLE(bytes + i, 2);
        if (c >= 0xd800 && c < 0xdc00 && i + 4 <= size && (GetLE(bytes + i + 2, 2) & 0xfc00) == 0xdc00) {
            c = 0x10000 + ((c - 0xd800) << 10) + ((u32)GetLE(bytes + i + 2, 2) - 0xdc00);
            i += 2;
        } else if (c >= 0xd800 && c < 0xe000) {
            c = '.';
        }
        if (c < 0x80) {
            out[at++] = (u8)c;
        } else if (c < 0x800) {
            out[at++] = (u8)(0xc0 | c >> 6);
            out[at++] = (u8)(0x80 | (c & 63));
        } else if (c < 0x10000) {
            out[at++] = (u8)(0xe0 | c >> 12);
            out[at++] = (u8)(0x80 | (c >> 6 & 63));
            out[at++] = (u8)(0x80 | (c & 63));
        } else {
            out[at++] = (u8)(0xf0 | c >> 18);
            out[at++] = (u8)(0x80 | (c >> 12 & 63));
            out[at++] = (u8)(0x80 | (c >> 6 & 63));
            out[at++] = (u8)(0x80 | (c & 63));
        }
    }
    return Str8(out, at);
}

#define PLACE_IN 48 /* letters for the thing a place is in */

/* what is asked about the places of one page */
typedef struct {
    Map *map;
    Proc *p;
    Whose *whose;
    TypeSource from; /* by type: who says which thing an address is in */
    b32 things;
    /* a runtime is asked once for all of them (places_ask) */
    u64 *asked;
    Object *in;
    Field *field_of;
    ObjectLife *life;
    u32 count;
} Places;

internal Places places_of(Map *map, Proc *p, Whose *whose, Arena *arena) {
    Build *b = &map->builds[map->cur];
    Places of = { .map = map, .p = p, .whose = whose };
    of.things = !b->bucket_of && Source_Of(b->look, p, arena, &of.from) && (!of.from.rt || of.from.rt->objects_at);
    return of;
}

/* Whose these are, by a runtime's word: each question may cost it a reading of its heap, so it is one for all, in the moment the page
 * is made in, as what stands there is. What the search found may be gone by now: then it is nobody's, or what is there now */
internal void places_ask(Places *of, Arena *arena, SearchHit const *hits, u32 count) {
    if (!of->things || !of->from.rt || !count)
        return;
    of->asked = PushArray(arena, u64, count);
    of->in = PushArray(arena, Object, count);
    of->field_of = PushArray(arena, Field, count);
    of->life = PushArray(arena, ObjectLife, count);
    of->count = count;
    for (u32 i = 0; i < count; i++)
        of->asked[i] = hits[i].addr;
    for (u32 at = 0; at < count; at += RUNTIME_ADDRS)
        (void)Source_ObjectsAt(&of->from, arena, of->asked + at, Min(count - at, (u32)RUNTIME_ADDRS), of->in + at,
                               of->field_of + at, of->life + at);
}

/* the object of a runtime a place is in, as places_ask was told; ~0: in none */
internal u32 object_asked(Places const *of, u64 addr) {
    for (u32 i = 0; i < of->count; i++)
        if (of->asked[i] == addr)
            return of->in[i].key.size ? i : ~0u;
    return ~0u;
}

/* A field as its writer knows it: `name`, not `name.(anonymous)._M_local_buf`. What has no name is passed over, and at a name that
 * is kept for the compiler and its library (_M_impl, __r_) it ends */
internal String8 field_told(Arena *arena, String8 field) {
    String8 told = Str8(0, 0);
    while (field.size) {
        usize dot = Str8FindByte(field, '.');
        String8 part = dot == STR8_NOT_FOUND ? field : Str8Prefix(field, dot);
        field = Str8Skip(field, dot == STR8_NOT_FOUND ? field.size : dot + 1);
        u8 second = part.size > 1 && part.str[0] == '_' ? part.str[1] : 0;
        if ((second >= 'A' && second <= 'Z') || second == '_')
            break;
        if (!Str8Match(part, Str8Lit("(anonymous)")))
            told = told.size ? Str8F(arena, "%.*s.%.*s", Str8Expand(told), Str8Expand(part)) : part;
    }
    return told;
}

/* `Box<std::__cxx11::basic_string<char, ...> >` -> `Box<...>`: what it is made of goes before its field would */
internal String8 without_arguments(Arena *arena, String8 type) {
    usize from = Str8FindByte(type, '<'), to = Str8FindByteRev(type, '>');
    if (from == STR8_NOT_FOUND || !from || to == STR8_NOT_FOUND || to < from)
        return type;
    return Str8F(arena, "%.*s<...%.*s", Str8Expand(Str8Prefix(type, from)), Str8Expand(Str8Skip(type, to)));
}

/* The thing a place is in, by debug info: `Order.who`, or `Order` if it is in no field that is known. Empty: not said. *it: the
 * thing itself. room: where it is longer, what a type is made of is left out */
internal String8 thing_at(Places const *of, Arena *arena, u64 addr, usize room, HeapObject *it) {
    HeapObject there;
    if (of->things && of->from.rt) {
        u32 at = object_asked(of, addr);
        if (at == ~0u)
            return Str8(0, 0);
        *it = of->in[at];
        String8 type = Key_Name(of->map, arena, it->key), field = of->field_of[at].name;
        b32 item = field.size && field.str[0] == '[';
        if (!field.size || (item && field.str[field.size - 1] == ']'))
            return type; /* (one of a row: which one, how far in it is says) */
        return Str8F(arena, "%.*s%s%.*s", Str8Expand(type), item ? "" : ".", Str8Expand(field));
    }
    if (!of->things || !Source_ObjectAt(&of->from, arena, addr, &there) || !there.key.size ||
        !Source_ValueAt(&of->from, arena, there.key, there.addr, there.mark, there.when, it))
        return Str8(0, 0);
    String8 name = Key_Name(of->map, arena, there.key), field = Str8(0, 0);
    /* (one in another comes after it: the last one with the place in it is the innermost) */
    for (u32 i = 0; i < it->field_count; i++)
        if (it->fields[i].len && addr - there.addr - it->fields[i].off < it->fields[i].len)
            field = it->fields[i].name;
    if (field.size && field.str[0] == '[' && field.str[field.size - 1] == ']')
        return name; /* (one of a row, `u8[]`: which one, how far in it is says) */
    /* (of a union the fields have the first member only: another may be there) */
    String8 around;
    if (Source_InUnion(&of->from, arena, addr, &around))
        field = around;
    field = field_told(arena, field);
    if (name.size + field.size >= room)
        name = without_arguments(arena, name);
    return field.size ? Str8F(arena, "%.*s.%.*s", Str8Expand(name), Str8Expand(field)) : name;
}

/* What the runtime says a chunk of its own is: `Person`, `stock <0.93.0>`. Empty: nothing, or it is a block of many things, told by
 * what most of them are (`gen 1: Main.Person x40`): the place may be in another */
internal String8 chunk_kind(Places const *of, Arena *arena, Chunk const *c) {
    Runtime const *rt = c->allocator ? Look_RuntimeOf(of->map->builds[of->map->cur].look, c->allocator) : 0;
    u32 got = rt && rt->describe ? (u32)Min(c->size, (u64)rt->read_max) : 0;
    u8 *bytes = got ? Rt_ReadBytes(of->p, arena, c->addr, got) : 0;
    if (!bytes)
        return Str8(0, 0);
    Described is = { 0 };
    rt->describe(of->p, c, (u8 *const *)&bytes, &got, 1, arena, &is);
    usize digits = is.kind.size;
    while (digits && is.kind.str[digits - 1] >= '0' && is.kind.str[digits - 1] <= '9')
        digits--;
    b32 many = digits < is.kind.size && digits >= 2 && is.kind.str[digits - 1] == 'x' && is.kind.str[digits - 2] == ' ';
    return many ? Str8(0, 0) : is.kind;
}

/* what a place is in, in a few words: `parse_row, 96 B, +8`; by type the thing it is in, if that is known, and of a row of
 * letters, whose type says nothing, who made it, too; a variable by its name; else whose it is. In at most `room` places: of a long
 * name the end goes, and not how big it is and how far in it one is. 0: as long as it is */
internal String8 place_in(Places const *of, Arena *arena, u64 addr, u32 room) {
    Look const *look = of->map->builds[of->map->cur].look;
    String8 name = Whose_Name(of->whose, Whose_At(of->whose, addr)), behind = Str8(0, 0);
    i64 at = Look_ChunkAt(look->chunks, look->count, addr);
    HeapObject own;
    String8 object = of->from.rt ? thing_at(of, arena, addr, PLACE_IN, &own) : Str8(0, 0);
    if (object.size) {
        /* (how big the object is, not the block it shares with others) */
        String8 far = addr < own.addr               ? Str8Lit("in front of it")
                      : addr - own.addr >= own.size ? Str8Lit("in what it keeps apart")
                                                    : Str8F(arena, "+%llu", (unsigned long long)(addr - own.addr));
        b32 dead = of->life[object_asked(of, addr)] == Life_Dead;
        behind = Str8F(arena, ", %.*s, %.*s%s", Str8Expand(Map_SizeText(arena, own.size)), Str8Expand(far),
                       dead ? ", not used any more" : "");
        name = Pen_CutTo(arena, Pen_OneLine(arena, object),
                         room > behind.size + 8 ? room - (u32)behind.size
                         : room                 ? 8
                                                : PLACE_IN);
        return Str8Cat2(arena, name, behind);
    }
    if (Look_IsPage(look, at)) /* (which object of it, is not known without asking for all) */
        return room ? Pen_CutTo(arena, name, room) : name;
    if (at >= 0 && !Str8HasPrefix(look->sites[look->site[at]].name, Str8Lit(SITE_STACKS))) {
        Chunk const *c = &look->chunks[at];
        behind = Str8F(arena, ", %.*s, +%llu", Str8Expand(Map_SizeText(arena, c->size)),
                       (unsigned long long)(addr - c->addr));
        usize most = room ? room - Min((usize)room, behind.size) : PLACE_IN;
        HeapObject it;
        String8 thing = c->allocator ? chunk_kind(of, arena, c) : thing_at(of, arena, addr, most, &it);
        if (thing.size && Str8Match(Str8Suffix(thing, 2), Str8Lit("[]")))
            name = Str8F(arena, "%.*s of %.*s", Str8Expand(thing), Str8Expand(name));
        else if (thing.size)
            name = Pen_CutTo(arena, Pen_OneLine(arena, thing), PLACE_IN);
    } else {
        String8 variable = Whose_Variable(of->whose, arena, addr);
        if (variable.size)
            name = Str8F(arena, "%.*s, in %.*s", Str8Expand(variable), Str8Expand(name));
    }
    if (room)
        name = Pen_CutTo(arena, name, room > behind.size + 8 ? room - (u32)behind.size : 8);
    return Str8F(arena, "%.*s%.*s", Str8Expand(name), Str8Expand(behind));
}

b32 Map_TextPanel(Map *map, Proc *p, SearchText const *of, HeapSearch *places, Whose *whose, Arena *arena,
                  String8 *text, String8 *spans) {
    enum {
        BYTES = 60000,
        PLACES = 60
    };
    Pen pen = { .arena = arena, .out = OutMake(), .line = 1, .col = 1 };
    Pen_Topic(&pen, Str8F(arena, "%.*s time%s", Str8Expand(Types_Number(arena, of->count)), of->count == 1 ? "" : "s"),
              Str8F(arena, "%.*s letters in %.*s%s", Str8Expand(Types_Number(arena, of->letters)),
                    Str8Expand(Types_Size(arena, of->bytes)),
                    of->as == As_Utf16 ? ", two bytes a letter (UTF-16)" : ""));
    Pen_Part(&pen, Str8Lit("value"));
    u32 size = (u32)Min(of->bytes, (u64)BYTES);
    u8 const *bytes = Rt_ReadBytes(p, arena, of->addr, size);
    String8 whole = !bytes ? Str8(0, 0) : of->as == As_Utf16 ? from_utf16(arena, bytes, size) : Str8((u8 *)bytes, size);
    /* (the program ran on: another thing may be there now) */
    if (!whole.size || !Str8HasPrefix(whole, of->whole ? of->says : Str8Prefix(of->says, Min(of->says.size, 8ull)))) {
        Pen_Put(&pen, of->says, 0);
        Pen_Newline(&pen);
        Pen_Line(&pen, Str8Lit("(as it was found: it isn't there any more)"), Paint_Comment);
    } else {
        while (whole.size && of->bytes > size && (whole.str[whole.size - 1] & 0xc0) == 0x80)
            whole.size--; /* (cut in the middle of a letter) */
        Pen_Lines(&pen, whole);
        if (of->bytes > size)
            Pen_Line(&pen, Str8F(arena, "and %.*s more", Str8Expand(Types_Size(arena, of->bytes - size))),
                     Paint_Comment);
    }
    if (places && Search_Now(places).hits) {
        Pen_Part(&pen, Str8Lit("from"));
        Pen_To(&pen, 0);
        pen_whose(&pen, whose, &places, 1, 12);
    }
    Pen_Part(&pen, Str8Lit("places"));
    if (places) {
        SearchState is = Search_Now(places);
        SearchHit *hits = PushArray(arena, SearchHit, PLACES);
        u32 n = Search_Hits(places, 0, PLACES, hits);
        Places in = places_of(map, p, whose, arena);
        places_ask(&in, arena, hits, n);
        for (u32 i = 0; i < n; i++) {
            Pen_To(&pen, 0);
            Panel_Pointer(&pen, map, p, hits[i].addr, Str8(0, 0));
            Pen_To(&pen, 0);
            Pen_Put(&pen, place_in(&in, arena, hits[i].addr, 0), Paint_Comment);
            Pen_Newline(&pen);
        }
        String8 far = search_far(arena, &is);
        if (is.hits > n)
            Pen_Line(&pen, Str8F(arena, "and %.*s more", Str8Expand(Types_Number(arena, is.hits - n))), Paint_Comment);
        String8 unread = search_unread(arena, &is);
        if (unread.size)
            Pen_Line(&pen, unread, Paint_Comment);
        if (far.size)
            Pen_Line(&pen, far, Paint_Comment);
        else if (!n)
            Pen_Line(&pen, Str8Lit("none any more: it was written over since, or the program has ended"),
                     Paint_Comment);
    } else {
        Pen_Line(&pen, Str8Lit("they can't be looked for"), Paint_Comment);
    }
    *text = Str8Copy(arena, OutString(&pen.out));
    *spans = Spans_Text(arena, &pen.spans);
    OutRelease(&pen.out);
    return b_true;
}

/* ---- what was looked for ---- */

/* so many places of the one search and the other can be told: the numbers first, if it is one */
internal u64 found_kept(FoundPart part) {
    return part.search ? Search_Now(part.search).kept : 0;
}

void Map_FoundOrder(FoundPart *part, Whose *whose) {
    enum {
        AT_ONCE = 4096,
        ORDERED = 1 << 22
    };
    u32 n = (u32)Min(found_kept(*part), (u64)ORDERED), next[3] = { 0 }, count[3] = { 0 };
    u8 *rank = malloc(n + 1);
    u32 *order = malloc((n + 1) * sizeof(u32));
    if (!rank || !order) { /* (then they stand by address, as before) */
        free(rank);
        free(order);
        return;
    }
    ArenaTemp t = ScratchGet(0, 0);
    SearchHit *hits = PushArrayNoZero(t.arena, SearchHit, AT_ONCE);
    for (u32 at = 0, got; at < n && (got = Search_Hits(part->search, at, Min((u32)AT_ONCE, n - at), hits)); at += got)
        for (u32 i = 0; i < got; i++) {
            u32 who = Whose_At(whose, hits[i].addr);
            count[rank[at + i] = who == WHOSE_FREED ? 2 : who == WHOSE_UNKNOWN ? 1 : 0]++;
        }
    next[1] = count[0];
    next[2] = count[0] + count[1];
    for (u32 i = 0; i < n; i++)
        order[next[rank[i]]++] = i;
    ScratchRelease(t);
    free(rank);
    part->order = order;
    part->ordered = n;
}

u32 Map_FoundCount(FoundWord const *of) {
    u64 rows = 0;
    for (u32 i = 0; i < FOUND_PARTS; i++)
        rows += found_kept(of->parts[i]);
    return (u32)Clamp(1ull, (rows + FOUND_ROWS - 1) / FOUND_ROWS, 10000ull);
}

internal String8 as_word(SearchAs as) {
    static char const *const words[] = {
        [As_Bytes] = "bytes",         [As_Utf8] = "text",           [As_Utf16] = "text, UTF-16",
        [As_I64] = "number, 8 bytes", [As_U64] = "number, 8 bytes", [As_F64] = "double",
        [As_I32] = "number, 4 bytes", [As_U32] = "number, 4 bytes", [As_F32] = "float",
        [As_I16] = "number, 2 bytes", [As_U16] = "number, 2 bytes", [As_I8] = "number, 1 byte",
        [As_U8] = "number, 1 byte",
    };
    return Str8C(words[as]);
}

/* how long the letter in UTF-8 at p is; 0: none is, or not all of it */
internal u32 letter_at(u8 const *p, usize left) {
    u32 n = p[0] < 0x80                   ? 1
            : p[0] >= 0xc2 && p[0] < 0xe0 ? 2
            : (p[0] & 0xf0) == 0xe0       ? 3
            : p[0] >= 0xf0 && p[0] < 0xf5 ? 4
                                          : 0;
    if (!n || n > left || p[0] < 32 || p[0] == 127)
        return 0;
    for (u32 i = 1; i < n; i++)
        if ((p[i] & 0xc0) != 0x80)
            return 0;
    if ((p[0] == 0xe0 && p[1] < 0xa0) || (p[0] == 0xed && p[1] >= 0xa0) || (p[0] == 0xf0 && p[1] < 0x90) ||
        (p[0] == 0xf4 && p[1] >= 0x90))
        return 0; /* (longer than it need be, or no letter's number) */
    return n;
}

/* a place found is read again as it is shown, and the program ran on meanwhile */
typedef enum {
    Again_Unread, /* it can't be read any more */
    Again_NoText, /* something else was written there, which is no text */
    Again_Text,
} ReadAgain;

internal String8 again_word(ReadAgain is) {
    return is == Again_NoText ? Str8Lit("(no text any more: it was written over)")
                              : Str8Lit("(can't be read any more)");
}

/* how far there are only letters, ends of lines and tabs, for `len` bytes and to the end of the last letter, of `there` that were
 * read; 0: something among them is none */
internal u32 letters_to(u8 const *p, u32 len, u32 there, u32 wide) {
    u32 at = 0;
    for (u32 n; at < len; at += n) {
        u64 c = wide == 2 ? GetLE(p + at, 2) : p[at];
        if (c == '\n' || c == '\t' || c == '\r')
            n = wide;
        else if (wide == 2)
            n = c >= 32 && c != 127 ? 2 : 0;
        else
            n = letter_at(p + at, there - at);
        if (!n)
            return 0;
    }
    return at;
}

/* the text a place is in: what of it stands before it, and it with what comes after. Up to `most` bytes to each side */
internal ReadAgain found_around(Proc *p, Arena *arena, SearchHit const *hit, u32 most, String8 *before,
                                String8 *after) {
    u32 wide = hit->as == As_Utf16 ? 2 : 1;
    u64 back = Min(hit->addr, (u64)most / wide * wide);
    u32 len = hit->len + most / wide * wide;
    /* (each side by itself; the memory may begin or end there: then as far as its page goes) */
    enum {
        PAGE = 4096
    };
    u8 const *behind = back ? Rt_ReadBytes(p, arena, hit->addr - back, (u32)back) : 0;
    if (!behind) {
        back = Min(back, hit->addr % PAGE);
        behind = back ? Rt_ReadBytes(p, arena, hit->addr - back, (u32)back) : 0;
        back = behind ? back : 0;
    }
    u8 const *here = Rt_ReadBytes(p, arena, hit->addr, len);
    if (!here) {
        len = Max(hit->len, (u32)Min((u64)len, PAGE - hit->addr % PAGE));
        here = Rt_ReadBytes(p, arena, hit->addr, len);
    }
    if (!here)
        return Again_Unread;
    u32 from = (u32)back, to = letters_to(here, hit->len, len, wide);
    if (!to)
        return Again_NoText;
    behind = back ? behind : here;
    for (u32 n = 1; wide == 1 && n;) {
        u32 at = from;
        while (at && from - at < 4 && (at == from || (behind[at] & 0xc0) == 0x80))
            at--;
        n = from && letter_at(behind + at, from - at) == from - at ? from - at : 0;
        from -= n;
    }
    for (u32 n; wide == 1 && to < len && (n = letter_at(here + to, len - to));)
        to += n;
    while (wide == 2 && from >= 2 && GetLE(behind + from - 2, 2) >= 32 && GetLE(behind + from - 2, 2) != 127)
        from -= 2;
    while (wide == 2 && to + 2 <= len && GetLE(here + to, 2) >= 32 && GetLE(here + to, 2) != 127)
        to += 2;
    *before = Str8Copy(arena, Str8((u8 *)behind + from, back - from));
    *after = Str8Copy(arena, Str8((u8 *)here, to));
    if (wide == 2) {
        *before = from_utf16(arena, before->str, before->size);
        *after = from_utf16(arena, after->str, after->size);
    }
    return Again_Text;
}

/* a number as it stands there now, or bytes, and those after them; empty: it can't be read */
internal String8 found_number(Proc *p, Arena *arena, SearchHit const *hit, b32 address) {
    enum {
        BYTES = 16
    };
    u8 const *b = Rt_ReadBytes(p, arena, hit->addr, hit->len);
    if (!b)
        return Str8(0, 0);
    if (hit->as == As_Bytes) {
        u8 const *more = hit->len < BYTES ? Rt_ReadBytes(p, arena, hit->addr, BYTES) : 0;
        u32 n = more ? BYTES : Min(hit->len, (u32)BYTES);
        String8 says = Str8(0, 0);
        for (u32 i = 0; i < n; i++)
            says = Str8F(arena, "%.*s%s%02x", Str8Expand(says),
                         i == hit->len ? "  "
                         : i           ? " "
                                       : "",
                         (more ? more : b)[i]);
        return hit->len > n ? Str8Cat2(arena, says, Str8Lit(" ...")) : says;
    }
    if (address && hit->len == 8)
        return Str8F(arena, "0x%llx", (unsigned long long)GetLE(b, 8));
    u64 v = GetLE(b, hit->len);
    if (hit->as == As_F64 || hit->as == As_F32) {
        f64 d;
        f32 f;
        MemCopy(&d, &v, sizeof(d));
        MemCopy(&f, &v, sizeof(f));
        return hit->as == As_F64 ? Str8F(arena, "%.17g", d) : Str8F(arena, "%.9g", (f64)f);
    }
    if (hit->as == As_U64 || hit->as == As_U32 || hit->as == As_U16 || hit->as == As_U8)
        return Str8F(arena, "%llu", (unsigned long long)v);
    u32 unused = 64 - 8 * hit->len;
    return Str8F(arena, "%lld", (long long)((i64)(v << unused) >> unused));
}

internal b32 found_as_text(SearchHit const *hit) {
    return hit->as == As_Utf8 || hit->as == As_Utf16;
}

internal u32 part_rows(FoundPart part, u64 first, u32 max, SearchHit *out) {
    u32 n = 0;
    for (; n < max && first + n < part.ordered; n++)
        if (!Search_Hits(part.search, part.order[first + n], 1, &out[n]))
            break;
    return n < max && part.search ? n + Search_Hits(part.search, first + n, max - n, out + n) : n;
}

internal u32 found_rows(FoundWord const *of, u64 first, u32 max, SearchHit *out) {
    u32 n = 0;
    for (u32 i = 0; i < FOUND_PARTS && n < max; i++) {
        u64 kept = found_kept(of->parts[i]);
        if (first < kept)
            n += part_rows(of->parts[i], first, max - n, out + n);
        first -= Min(first, kept);
    }
    return n;
}

b32 Map_Found(Map *map, Proc *p, FoundWord const *of, Arena *arena, u64 k, String8 *text, String8 *spans) {
    enum {
        BEFORE = 12, /* letters of the text around, */
        THERE = 48,  /* and of all that is shown of it */
        IN = 32      /* of whose it is, which stands before that: one looks for it first, and a window may be narrow */
    };
    if (!k || k > Max(map->found_pages, 1u))
        return b_false;
    Pen pen = { .arena = arena, .out = OutMake(), .line = 1, .col = 1 };
    HeapSearch *searches[FOUND_PARTS];
    SearchState is[FOUND_PARTS];
    u64 all = 0, kept = 0, begins[FOUND_PARTS + 1] = { 0 }; /* each part's first row */
    String8 says = Str8(0, 0), far = says, unread = says;
    b32 gone = b_false, none_read = b_false;
    u32 some = 0;
    for (u32 i = 0; i < FOUND_PARTS; i++) {
        searches[i] = of->parts[i].search;
        is[i] = searches[i] ? Search_Now(searches[i]) : (SearchState){ .ended = b_true };
        all += is[i].hits;
        kept += is[i].kept;
        begins[i + 1] = kept;
        some += is[i].kept != 0;
        gone = gone || is[i].gone;
        if (!far.size)
            far = search_far(arena, &is[i]);
        if (!unread.size)
            unread = search_unread(arena, &is[i]);
        none_read = none_read || (is[i].unseen && !is[i].read);
        if (!searches[i] || (of->held && i != Found_Number && !is[i].hits))
            continue;
        String8 times = Types_Number(arena, is[i].hits);
        char const *s = is[i].hits == 1 ? "" : "s", *comma = says.size ? ", " : "";
        says = i == Found_Number && of->held
                   ? Str8F(arena, "held at %.*s place%s", Str8Expand(times), s)
                   : Str8F(arena, "%.*s%s%.*s time%s as %s", Str8Expand(says), comma, Str8Expand(times), s,
                           i == Found_Number  ? "a number"
                           : i == Found_Bytes ? "bytes"
                           : of->any_case     ? "text, in capitals or not"
                                              : "text");
    }
    Pen_Topic(&pen, Value_Short(arena, Str8F(arena, "\"%.*s\"", Str8Expand(Ends_Shown(arena, of->word))), 0, 60),
              none_read ? Str8Lit("not looked for")
                        : Str8F(arena, "%.*s%s%.*s", Str8Expand(says), far.size ? "; " : "", Str8Expand(far)));
    Pen_Line(&pen,
             none_read  ? unread
             : gone     ? Str8Lit("the program ended while it was read: this is not all of it")
             : of->held ? Str8Lit("only this very value: what points into the middle of something isn't found by it")
                        : Str8Lit("also in what nobody uses any more, as long as nothing is written over it"),
             Paint_Comment);
    if (unread.size && !none_read)
        Pen_Line(&pen, unread, Paint_Comment);
    if (all) {
        Pen_Put(&pen, Str8Lit("in  "), Paint_Heading);
        pen_whose(&pen, of->whose, searches, FOUND_PARTS, 6);
    }
    Pen_Newline(&pen);

    SearchHit *rows = PushArray(arena, SearchHit, FOUND_ROWS);
    Places in = places_of(map, p, of->whose, arena);
    u32 count = found_rows(of, (k - 1) * FOUND_ROWS, FOUND_ROWS, rows);
    places_ask(&in, arena, rows, count);
    if (count)
        Pen_Columns(&pen, Str8F(arena, "%-16s%-*s%-*s%s", "at", IN + 2, "in", THERE + 2, "what stands there", "as"));
    for (u32 i = 0; i < count; i++) {
        SearchHit const *hit = &rows[i];
        String8 key = Str8F(arena, "h%llx.%u", (unsigned long long)hit->addr, (u32)hit->as);
        u64 row = (k - 1) * FOUND_ROWS + i;
        for (u32 part = 0; part < FOUND_PARTS && some > 1; part++)
            if (is[part].kept && (row == begins[part] || (!i && row > begins[part] && row < begins[part + 1])))
                Pen_Part(&pen, part == Found_Text    ? Str8Lit("as text")
                               : part == Found_Bytes ? Str8Lit("as bytes")
                               : of->held            ? Str8Lit("who holds it")
                                                     : Str8Lit("as a number"));
        Pen_Put(&pen, Str8F(arena, "0x%llx", (unsigned long long)hit->addr), Paint_Type)->key = key;
        Pen_To(&pen, 17);
        u32 who = Whose_At(of->whose, hit->addr);
        Pen_Put(&pen, place_in(&in, arena, hit->addr, IN), who <= WHOSE_FREED ? Paint_Comment : 0)->key = key;
        Pen_To(&pen, 17 + IN + 2);
        String8 before, after;
        ReadAgain again = Again_Unread;
        if (!found_as_text(hit)) {
            String8 now = found_number(p, arena, hit, of->held);
            Pen_Put(&pen, now.size ? now : Str8Lit("(can't be read any more)"), now.size ? Paint_Number : Paint_Comment)
                ->key = key;
        } else if ((again = found_around(p, arena, hit, 4 * THERE, &before, &after)) == Again_Text) {
            before = Ends_Shown(arena, before);
            usize from = before.size > BEFORE ? before.size - BEFORE : 0;
            while (from < before.size && (before.str[from] & 0xc0) == 0x80)
                from++;
            before = Str8F(arena, "%s%.*s", from ? "..." : "", Str8Expand(Str8Skip(before, from)));
            if (before.size)
                Pen_Put(&pen, before, Paint_Comment)->key = key;
            Pen_Put(&pen, Pen_CutTo(arena, Ends_Shown(arena, after), THERE - Pen_Cells(before)), Paint_String)->key =
                key;
        } else {
            Pen_Put(&pen, again_word(again), Paint_Comment)->key = key;
        }
        Pen_To(&pen, 17 + IN + 2 + THERE + 2);
        Pen_Put(&pen, as_word(hit->as), Paint_Comment)->key = key;
        Pen_Newline(&pen);
    }
    if (!count && !none_read)
        Pen_Line(&pen, far.size ? Str8Lit("none yet") : Str8Lit("none"), Paint_Comment);
    if (all > kept && k == Map_FoundCount(of))
        Pen_Line(&pen, Str8F(arena, "and %.*s more, which aren't kept", Str8Expand(Types_Number(arena, all - kept))),
                 Paint_Comment);
    *text = Str8Copy(arena, OutString(&pen.out));
    *spans = Spans_Text(arena, &pen.spans);
    OutRelease(&pen.out);
    return b_true;
}

b32 Map_FoundPanel(Map *map, Proc *p, FoundWord const *of, Arena *arena, u64 k, String8 key, String8 *text,
                   String8 *spans) {
    enum {
        AROUND = 4000
    };
    SearchHit *rows = PushArray(arena, SearchHit, FOUND_ROWS), hit = { 0 };
    u32 count = k ? found_rows(of, (k - 1) * FOUND_ROWS, FOUND_ROWS, rows) : 0;
    usize dot = Str8FindByte(key, '.');
    if (key.size && (key.str[0] != 'h' || dot == STR8_NOT_FOUND))
        return b_false;
    u64 addr = key.size ? Str8ToU64(Str8Skip(Str8Prefix(key, dot), 1), 16) : 0;
    /* (the page may have others by now, as the search goes on: only what it found is read for it) */
    for (u64 at = 0; !hit.len;) {
        for (u32 i = 0; i < count && !hit.len; i++)
            if (!key.size || (rows[i].addr == addr && (u32)rows[i].as == (u32)Str8ToU64(Str8Skip(key, dot + 1), 10)))
                hit = rows[i];
        if (hit.len || !key.size)
            break;
        count = found_rows(of, at, FOUND_ROWS, rows);
        at += FOUND_ROWS;
        if (!count)
            break;
    }
    if (!hit.len)
        return b_false;
    Pen pen = { .arena = arena, .out = OutMake(), .line = 1, .col = 1 };
    Pen_Topic(&pen, as_word(hit.as), Str8F(arena, "%u byte%s", hit.len, hit.len == 1 ? "" : "s"));
    Pen_Part(&pen, Str8Lit("value"));
    String8 before, after;
    ReadAgain again = Again_Unread;
    if (!found_as_text(&hit)) {
        String8 now = found_number(p, arena, &hit, of->held);
        Pen_Line(&pen, now.size ? now : Str8Lit("(it can't be read any more)"),
                 now.size ? Paint_Number : Paint_Comment);
    } else if ((again = found_around(p, arena, &hit, AROUND, &before, &after)) == Again_Text) {
        Pen_Lines(&pen, Str8Cat2(arena, before, after));
    } else {
        Pen_Line(&pen, again_word(again), Paint_Comment);
    }
    Places in = places_of(map, p, of->whose, arena);
    places_ask(&in, arena, &hit, 1);
    Pen_Part(&pen, Str8Lit("place"));
    Pen_To(&pen, 0);
    Panel_Pointer(&pen, map, p, hit.addr, Str8(0, 0));
    Pen_To(&pen, 0);
    Pen_Put(&pen, place_in(&in, arena, hit.addr, 0), Paint_Comment);
    Pen_Newline(&pen);
    HeapObject it;
    if (thing_at(&in, arena, hit.addr, PLACE_IN, &it).size) {
        Pen_Part(&pen, Str8Lit("held by"));
        Panel_HeldByObjects(&pen, map, &in.from, &it);
    }
    *text = Str8Copy(arena, OutString(&pen.out));
    *spans = Spans_Text(arena, &pen.spans);
    OutRelease(&pen.out);
    return b_true;
}
