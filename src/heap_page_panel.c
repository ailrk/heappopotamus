/*
 * The editor's panel beside a chunk's bytes: the field under the cursor, all fields of the object, where it was made,
 * what types it can be read as, and what points to it.
 */

#define _GNU_SOURCE
#include "heap_page.h"

Span *Pen_Field(Pen *pen, Map *map, Proc *p, Paged const *of, TypedField const *f, b32 writable, String8 whose,
                u32 width) {
    Arena *arena = pen->arena;
    /* an id has the bytes the value was made from, not what is there by now: it is what is shown that may be
     * written over. A value cut short has none, as what is typed is meant for all of it: the panel has it whole */
    u8 const *bytes = f->bytes;
    b32 cut = f->kind != Value_Pointer && f->value.size > width;
    String8 edit = Str8(0, 0);
    if (cut || f->len > WRITE_MAX)
        writable = b_false;
    if (bytes && writable && (f->kind == Value_Enum || f->kind == Value_Bool))
        edit = Str8F(arena, "%.*s=%.*s",
                     Str8Expand(Edit_Id(arena, f->kind == Value_Bool ? Write_Bool : Write_Enum, of->addr + f->off,
                                        bytes, f->len, whose)),
                     Str8Expand(f->names));
    else if (bytes && writable && f->kind != Value_Other)
        edit = Field_Edit(arena, f->kind, of->addr + f->off, bytes, f->len, whose);
    if (f->kind == Value_Pointer && bytes)
        return Panel_Pointer(pen, map, p, GetLE(bytes, 8), edit);
    String8 value = f->value;
    if (cut) {
        u32 kept = width - 3;
        while (kept && (value.str[kept] & 0xc0) == 0x80)
            kept--; /* not through the middle of a letter */
        value = Str8F(arena, "%.*s...", (int)kept, value.str);
    }
    u32 cls = f->kind == Value_Text ? Paint_String : f->kind == Value_Other ? 0 : Paint_Number;
    Span *span = Pen_Put(pen, value, cls);
    span->edit = edit;
    return span;
}

#define PANEL_FIELDS 1000 /* shown of an object; if it has more, those around the cursor */

/* a field's row: name, offset, size, type, value */
internal void field_row(Pen *pen, Map *map, Proc *p, FieldRow const *row, u32 const *cols) {
    Arena *arena = pen->arena;
    TypedField const *f = row->field;
    b32 group = f->kind == Value_Group;
    /* its name and its value have the key its bytes have on the page: which are which is seen by it. (A group's bytes
     * are its fields') */
    String8 key = row->told          ? row->key
                  : f->len && !group ? Str8F(arena, "f%llx%.*s", (unsigned long long)f->off, Str8Expand(row->key_tail))
                                     : Str8(0, 0);
    u32 in = 2 * (row->level + 1);
    OutF(&pen->out, "%*s", (int)in, "");
    pen->col += in;
    Pen_Put(pen, f->name.size ? f->name : Str8Lit("(it)"), 0)->key = key;
    Pen_To(pen, cols[0]);
    if (f->len) {
        Pen_Put(pen, Str8F(arena, "0x%02llx", (unsigned long long)f->off), Paint_Comment);
        Pen_To(pen, cols[1]);
        Pen_Put(pen, Str8F(arena, "%u", f->len), Paint_Comment);
    }
    if (cols[3] > cols[2]) { /* (else no type is known) */
        Pen_To(pen, cols[2]);
        Pen_Put(pen, row->told ? Pen_CutTo(arena, f->type, cols[3] - cols[2] - 2) : f->type, Paint_Comment)->note =
            row->type_note;
    }
    Pen_To(pen, cols[3]);
    if (group) {
        Span *value = Pen_Put(pen, f->value, f->range ? Paint_Type : Paint_Comment);
        if (f->range && pen->box.size) { /* to its first: then the place is in it, and it is gone into */
            value->dst = pen->box;
            value->tab_page = (pen->box_at + f->off) / PAGE_BYTES + 1;
            value->at = Str8F(arena, "f%llx%.*s", (unsigned long long)f->off, Str8Expand(row->key_tail));
        }
    } else if (row->told) {
        Span *value = Pen_Put(pen, f->value, row->paint);
        value->key = key;
        value->dst = row->dst;
        value->note = row->note;
    } else {
        Pen_Field(pen, map, p, &row->of, f, row->writable, row->whose, ~0u)->key = key;
        if (f->leads.size) {
            Pen_To(pen, 0);
            Pen_Put(pen, f->leads, Paint_Comment);
        }
    }
    Pen_Newline(pen);
}

void Fields_Table(Pen *pen, Map *map, Proc *p, FieldRow const *rows, u32 count, u32 before, b32 more) {
    enum {
        WIDEST_NAME = 34,
        WIDEST_TYPE = 30
    };
    Arena *arena = pen->arena;
    u32 name = 4, type = 4, sizes = 4, offs = 6;
    for (u32 i = 0; i < count; i++) {
        TypedField const *f = rows[i].field;
        name = Max(name, Min(2 * (rows[i].level + 1) + Pen_Cells(f->name), (u32)WIDEST_NAME));
        type = Max(type, Min(Pen_Cells(f->type), (u32)WIDEST_TYPE));
        offs = Max(offs, (u32)Str8F(arena, "0x%02llx", (unsigned long long)f->off).size);
        sizes = Max(sizes, (u32)Str8F(arena, "%u", f->len).size);
    }
    u32 cols[4] = { name + 3, 0, 0, 0 };
    cols[1] = cols[0] + offs + 2;
    cols[2] = cols[1] + sizes + 2;
    /* a runtime that knows no type of any field: no column of nothing */
    b32 types = !count;
    for (u32 i = 0; i < count && !types; i++)
        types = !rows[i].told || !Str8Match(rows[i].field->type, Str8Lit("-"));
    cols[3] = types ? cols[2] + type + 2 : cols[2];

    Pen_Columns(pen, Str8F(arena, "%-*s%-*s%-*s%-*s%s", (int)cols[0] - 1, "name", (int)(cols[1] - cols[0]), "offset",
                           (int)(cols[2] - cols[1]), "size", (int)(cols[3] - cols[2]), types ? "type" : "", "value"));
    if (before)
        Pen_Line(pen, Str8F(arena, "(%u fields before)", before), Paint_Comment);
    for (u32 i = 0; i < count; i++)
        field_row(pen, map, p, &rows[i], cols);
    if (more)
        Pen_Line(pen, Str8Lit("(more fields after)"), Paint_Comment);
}

/* the fields of the object the cursor is in, a table: what is in a struct of its own under that, a place further in,
 * and what a pointer leads to under the pointer, one step, for the first of them */
internal void panel_fields(Pen *pen, Map *map, Proc *p, Paged const *of, TypedObject const *object, u64 at,
                           b32 writable, String8 whose) {
    enum {
        FOLLOWED = 8,
        OF_EACH = 8
    };
    Build *b = &map->builds[map->cur];
    Look *look = b->look;
    Arena *arena = pen->arena;
    u32 cap = object->field_count + (FOLLOWED + 1) * OF_EACH, count = 0, followed = 0;
    FieldRow *rows = PushArray(arena, FieldRow, cap + 1);
    for (u32 i = 0; i < object->field_count; i++) {
        TypedField const *f = &object->fields[i];
        rows[count++] = (FieldRow){
            .field = f, .of = *of, .level = f->level, .writable = writable, .key_tail = pen->key_tail, .whose = whose
        };
        b32 here = at >= f->off && at < f->off + f->len;
        /* (a union may have many at the cursor's bytes: one more than the first few is all there is room for) */
        if (f->kind != Value_Pointer || !f->bytes || followed >= FOLLOWED + (here ? 1u : 0u))
            continue;
        u64 to = GetLE(f->bytes, 8);
        i64 chunk = to ? Look_ChunkAt(look->chunks, look->count, to) : -1;
        TypedObject *target = PushStruct(arena, TypedObject);
        if (chunk < 0 ||
            !Dwarf_Object(p, look->maps, &look->chunks[chunk], look->sites[look->site[chunk]].pc, look->chunks,
                          look->count, to - look->chunks[chunk].addr, OF_EACH, b_false, arena, target))
            continue;
        followed++;
        Chunk const *c = &look->chunks[chunk];
        Paged its = { chunk, c->addr, c->size, look->sites[look->site[chunk]].name };
        String8 tail = Str8F(arena, "@%llx", (unsigned long long)c->addr), its_whose = Edit_Whose(b, p, arena, chunk);
        for (u32 k = 0; k < target->field_count && k < OF_EACH && count < cap; k++) {
            TypedField const *t = &target->fields[k];
            if (!t->level) /* what is directly in it, and no deeper */
                rows[count++] = (FieldRow){ .field = t,
                                            .of = its,
                                            .level = f->level + 1,
                                            .writable = Edit_May(p, b, chunk, c->addr),
                                            .key_tail = tail,
                                            .whose = its_whose };
        }
    }

    Pen_Part(pen, Str8Lit("fields"));
    Fields_Table(pen, map, p, rows, count, object->before, object->more);
}

/* what a runtime says of the bytes around the cursor, a line each */
internal void panel_runtime(Pen *pen, PageFields const *said, u64 at) {
    enum {
        SHOWN = 40
    };
    u32 under = 0;
    for (u32 i = 0; i < said->by_runtime; i++)
        if (at >= said->items[i].off && at < said->items[i].off + said->items[i].len)
            under = i;
    u32 first = under > SHOWN / 2 ? under - SHOWN / 2 : 0;
    u32 end = Min(said->by_runtime, first + SHOWN);
    Pen_Part(pen, Str8Lit("fields"));
    Pen_Line(pen, Str8Lit("as its runtime has them"), Paint_Comment);
    if (first)
        Pen_Line(pen, Str8F(pen->arena, "(%u before, on this page)", first), Paint_Comment);
    for (u32 i = first; i < end; i++) {
        ChunkField *f = &said->items[i];
        b32 here = at >= f->off && at < f->off + f->len;
        Pen_To(pen, 0);
        Pen_Put(pen, Str8F(pen->arena, "+0x%llx", (unsigned long long)f->off), Paint_Comment);
        Pen_To(pen, 0);
        Pen_Put(pen, f->note, here ? Paint_Keyword : 0)->key =
            Str8F(pen->arena, "f%llx%.*s", (unsigned long long)f->off, Str8Expand(pen->key_tail));
        Pen_Newline(pen);
    }
    if (end < said->by_runtime)
        Pen_Line(pen, Str8F(pen->arena, "(%u after, on this page)", said->by_runtime - end), Paint_Comment);
}

/* the line that allocated the chunk, and the calls that led there. false: it has no line there */
internal b32 panel_allocated(Pen *pen, Map *map, Proc *p, Model *model, i64 chunk) {
    enum {
        CALLERS = 3
    };
    Look *look = map->builds[map->cur].look;
    Arena *arena = pen->arena;
    String8 heading = Str8Lit("allocated"), site = look->sites[look->site[chunk]].name;
    Stack stack = Model_Stack(model, look->chunks[chunk].stack);

    /* its own call site: of the calls that led to it, the one its box is named after */
    u32 at = stack.nframes;
    for (u32 i = 0; i < stack.nframes && at == stack.nframes; i++) {
        Symbol sym = Proc_Symbol(p, look->maps, stack.frames[i], arena);
        String8 unnamed = Look_Unnamed(p, look->maps, arena, sym.module, stack.frames[i]);
        if (Str8Match(sym.name.size ? sym.name : unnamed, site))
            at = i;
    }
    if (at == stack.nframes) {
        /* (a stack's frame is a chunk on the map, and nobody allocated it) */
        Runtime const *rt = Look_RuntimeOf(look, look->chunks[chunk].allocator);
        if (!(rt && rt->regions_first))
            Pen_Topic(pen, heading, Str8Lit("where is not known: it was not seen being allocated"));
        return b_false;
    }

    String8 path, program = Str8(0, 0);
    u32 line;
    u64 unused;
    String8 place = Source_CallPlace(arena, p, look->maps, stack.frames[at], &path, &line);
    Pen_Topic(pen, heading, Str8(0, 0));
    Pen_To(pen, 0);
    Pen_Put(pen, place, 0)->note = path;
    Pen_Newline(pen);
    if (line) {
        Proc_FileAddress(p, look->maps, stack.frames[at] - 1, &program, &unused);
        Source source = Source_Read(arena, path, program);
        if (source.text.size)
            Pen_Line(pen, Source_Shown(arena, Str8Trim(Source_Line(source.text, line))), Paint_String);
        if (source.trouble.size)
            Pen_Line(pen, source.trouble, Paint_Comment);
    } else {
        Pen_Line(pen, Str8Lit("its line is not known: no debug info there (cc -g)"), Paint_Comment);
    }
    b32 began = Str8Match(site, Str8Lit("main"));
    u32 up = at + 1;
    for (; up < stack.nframes && up <= at + CALLERS && !began; up++) {
        String8 caller_path;
        u32 caller_line;
        Symbol sym = Proc_Symbol(p, look->maps, stack.frames[up] - 1, arena);
        if (!sym.name.size)
            break;
        String8 caller = Source_CallPlace(arena, p, look->maps, stack.frames[up], &caller_path, &caller_line);
        String8 in = Str8Lit("in ");
        if (Str8HasPrefix(caller, in))
            caller = Str8Skip(caller, in.size); /* no line: the function alone */
        Pen_Line(pen, Str8F(arena, "called from %.*s", Str8Expand(caller)), Paint_Comment);
        began = Str8Match(sym.name, Str8Lit("main"));
    }
    String8 missing = up == stack.nframes && !began ? Source_CallsMissing(&stack) : Str8(0, 0);
    if (missing.size)
        Pen_Line(pen, missing, Paint_Comment);
    return line != 0;
}

/* "read these bytes as Account": what this chunk is read as, and all of its call site's, each a cell to type a type
 * into; and the types that fit, by their numbers */
internal void panel_types(Pen *pen, Map *map, Proc *p, i64 chunk) {
    enum {
        SHOWN = 10
    };
    Look *look = map->builds[map->cur].look;
    Arena *arena = pen->arena;
    Chunk const *c = &look->chunks[chunk];
    Site const *site = &look->sites[look->site[chunk]];
    TypeName *types;
    u32 count = Dwarf_Types(p, look->maps, site->pc, c->size, arena, &types);
    if (!count) {
        Pen_Topic(pen, Str8Lit("read as a type"), Str8Lit("no debug info with a type that fits (cc -g)"));
        return;
    }
    Pen_Topic(pen, Str8Lit("read as a type"), Str8Lit("only shown so, nothing is written"));
    b32 of_site;
    String8 chosen = Dwarf_Chosen(p, c, site->pc, &of_site, arena);
    for (u32 all = 0; all < (site->pc ? 2u : 1u); all++) {
        b32 here = chosen.size && of_site == (all == 1);
        Pen_To(pen, 0);
        Pen_Put(pen, all ? Str8Lit("all of this call site") : Str8Lit("this chunk"), 0);
        Pen_To(pen, 26);
        Pen_Put(pen, here ? chosen : Str8Lit("as found"), here ? Paint_Type : Paint_Comment)->edit = Str8F(
            arena, PICK_ID "%c:%llx:%llx:%llx:%llx~%u", all ? 's' : 'c', (unsigned long long)c->addr,
            (unsigned long long)c->born_ns, (unsigned long long)c->size, (unsigned long long)site->pc, Proc_Execs(p));
        Pen_Newline(pen);
    }
    for (u32 i = 0; i < count && i < SHOWN; i++) {
        u64 fits = c->size % types[i].size ? 1 : c->size / types[i].size, left = c->size - fits * types[i].size;
        Pen_To(pen, 0);
        Pen_Put(pen, Str8F(arena, "%2u", i + 1), Paint_Number);
        Pen_To(pen, 0);
        Pen_Put(pen, types[i].name, 0);
        Pen_To(pen, 26);
        Pen_Put(pen,
                left       ? Str8F(arena, "%.*s, the rest as bytes", Str8Expand(Map_SizeText(arena, types[i].size)))
                : fits > 1 ? Str8F(arena, "%llu of them", (unsigned long long)fits)
                           : Str8Lit("fits"),
                Paint_Comment);
        Pen_Newline(pen);
    }
    if (count > SHOWN)
        Pen_Line(pen, Str8F(arena, "and %u more, by their names", count - SHOWN), Paint_Comment);
    Pen_Line(pen, Str8Lit("e on the line above them, then a name, its beginning or a number; - takes it back"),
             Paint_Comment);
}

/* the chunks on screen that hold a pointer into this one, from what the last build read of them */
internal void panel_held_by(Pen *pen, Map *map, Proc *p, Paged const *of) {
    enum {
        SHOWN = 12
    };
    Build *b = &map->builds[map->cur];
    Look *look = b->look;
    Arena *arena = pen->arena;
    Pen_Topic(pen, Str8Lit("pointed to by"), Str8Lit("only looked for among the chunks on screen"));
    u32 found = 0;
    for (u32 i = 0; i < b->read_count; i++) {
        i64 holder = Look_ChunkAt(look->chunks, look->count, b->read_addr[i]);
        if (holder < 0)
            continue;
        for (u32 off = 0; off + 8 <= b->read_got[i]; off += 8) {
            u64 to = GetLE(b->read_bytes[i] + off, 8);
            if (to < of->addr || to >= of->addr + of->size)
                continue;
            if (++found > SHOWN)
                continue;
            Chunk const *c = &look->chunks[holder];
            Site const *site = &look->sites[look->site[holder]];
            u64 at = b->read_addr[i] + off - c->addr;
            String8 says = Str8F(arena, "%.*s +0x%llx", Str8Expand(site->name), (unsigned long long)at);
            Runtime const *rt = Look_RuntimeOf(look, c->allocator);
            TypedObject object;
            if (!(rt && rt->fields) &&
                Dwarf_Object(p, look->maps, c, site->pc, look->chunks, look->count, at, 1, b_false, arena, &object))
                for (u32 f = 0; f < object.field_count; f++)
                    if (object.fields[f].off == at && object.fields[f].len && object.fields[f].kind != Value_Group)
                        says = Str8F(arena, "%.*s.%.*s", Str8Expand(object.type), Str8Expand(object.fields[f].path));
            Pen_To(pen, 0);
            Panel_Pointer(pen, map, p, c->addr, Str8(0, 0));
            Pen_To(pen, 0);
            Pen_Put(pen, says, 0);
            Pen_Newline(pen);
        }
    }
    if (found > SHOWN)
        Pen_Line(pen, Str8F(arena, "and %u more", found - SHOWN), Paint_Comment);
    if (!found)
        Pen_Line(pen, Str8Lit("none found there; a variable or a stack may hold it"), Paint_Comment);
}

/* where the pointers of these bytes lead, those to chunks: the first of them */
internal void panel_leads_to(Pen *pen, Map *map, Proc *p, TypedObject const *object, u64 off0, u8 const *bytes,
                             u32 got) {
    enum {
        SHOWN = 16
    };
    Look *look = map->builds[map->cur].look;
    Arena *arena = pen->arena;
    Pen_Topic(pen, Str8Lit("points to"), Str8(0, 0));
    u32 found = 0;
    for (u32 w = 0; w + 8 <= got; w += 8) {
        u64 to = GetLE(bytes + w, 8), off = off0 + w;
        i64 chunk = to ? Look_ChunkAt(look->chunks, look->count, to) : -1;
        if (chunk < 0 || ++found > SHOWN)
            continue;
        String8 from = Str8F(arena, "+0x%llx", (unsigned long long)off);
        for (u32 f = 0; f < object->field_count; f++)
            if (object->fields[f].off == off && object->fields[f].kind == Value_Pointer)
                from = object->fields[f].path;
        Pen_To(pen, 0);
        Panel_Pointer(pen, map, p, to, Str8(0, 0));
        Pen_To(pen, 19);
        Pen_Put(pen, from, 0);
        Pen_To(pen, 0);
        Pen_Put(pen, look->sites[look->site[chunk]].name, Paint_Comment);
        Pen_Newline(pen);
    }
    if (found > SHOWN)
        Pen_Line(pen, Str8F(arena, "and %u more on this page", found - SHOWN), Paint_Comment);
    if (!found)
        Pen_Line(pen, Str8Lit("no chunk, as far as this page goes"), Paint_Comment);
}

/* The parts of a chunk's long arrays that the reader opened stay open while the panel is about that chunk: else the rows of the
 * one that is left would go, and all below it would jump */
internal OpenParts const *parts_open(Map *map, Chunk const *c) {
    if (map->parts_of != c->addr || map->parts_born != c->born_ns) {
        MemZero(&map->parts, sizeof(map->parts));
        map->parts_of = c->addr;
        map->parts_born = c->born_ns;
    }
    return &map->parts;
}

internal void part_opened(Map *map, TypedObject const *object) {
    OpenParts *open = &map->parts;
    for (u32 i = 0; i < open->count; i++)
        if (open->at[i] >= object->part && open->at[i] < object->part + object->part_size)
            return;
    if (open->count == ArrayCount(open->at)) /* the oldest goes */
        MemMove(open->at, open->at + 1, --open->count * sizeof(u64));
    open->at[open->count++] = object->part;
}

internal b32 panel_of(Map *map, Proc *p, Model *model, Arena *arena, String8 id, b32 values, u64 k, String8 key,
                      String8 box, u64 box_at, String8 *text, String8 *spans) {
    Build *b = &map->builds[map->cur];
    Paged of;
    if (!Page_Find(b, id, &of)) {
        /* a box of several chunks: the cell's key ends in whose it is (`f18@ADDR`); no key: the page's first */
        Block block;
        if (!k || !Block_Find(b, p, arena, id, &block))
            return b_false;
        /* each tab has its own number of pages: of small chunks there are more of values than of bytes */
        u64 pages =
            values ? (block.count + VALUES_ROWS - 1) / VALUES_ROWS : (block.total + PAGE_BYTES - 1) / PAGE_BYTES;
        if (k > pages)
            return b_false;
        usize whose_at = Str8FindByte(key, '@');
        u32 first = values ? (u32)(k - 1) * VALUES_ROWS : Block_At(&block, (k - 1) * PAGE_BYTES);
        u64 chunk = b->look->chunks[block.chunks[first]].addr;
        u64 off = values ? 0 : (k - 1) * PAGE_BYTES - block.starts[first];
        if (whose_at != STR8_NOT_FOUND && whose_at) {
            chunk = Str8ToU64(Str8Skip(key, whose_at + 1), 16);
            off = Str8ToU64(Str8Skip(Str8Prefix(key, whose_at), 1), 16);
        } else if (key.size) {
            return b_false;
        }
        u64 begins = 0;
        for (u32 i = first; i < block.count && !begins; i++)
            if (b->look->chunks[block.chunks[i]].addr == chunk)
                begins = block.starts[i] + 1;
        return panel_of(map, p, model, arena, Str8F(arena, "0x%llx", (unsigned long long)chunk), b_false,
                        off / PAGE_BYTES + 1,
                        Str8F(arena, "%c%llx@%llx", key.size && key.str[0] == 'h' ? 'h' : '+', (unsigned long long)off,
                              (unsigned long long)chunk),
                        id, begins ? begins - 1 : 0, text, spans);
    }
    if (!of.size || !k || (k - 1) * PAGE_BYTES >= of.size)
        return b_false;
    /* the cell: a field's (`f18`) or a byte's (`+18`), from the chunk's start; none: where the page begins */
    u64 page_at = (k - 1) * PAGE_BYTES;
    u64 at = key.size > 1 ? Str8ToU64(Str8Skip(key, 1), 16) : page_at;
    if (at >= of.size)
        return b_false;

    Look *look = b->look;
    b32 writable = Edit_May(p, b, of.chunk, of.addr + at);
    String8 whose = Edit_Whose(b, p, arena, of.chunk);
    b32 column = key.size && key.str[0] == 'h'; /* the head of one, in the table of values */
    Chunk const *c = of.chunk >= 0 ? &look->chunks[of.chunk] : 0;
    u64 site_pc = c ? look->sites[look->site[of.chunk]].pc : 0;
    usize tail_at = Str8FindByte(key, '@');
    Pen pen = { .arena = arena,
                .out = OutMake(),
                .line = 1,
                .col = 1,
                .key_tail = tail_at == STR8_NOT_FOUND ? Str8(0, 0) : Str8Skip(key, tail_at),
                .box = box,
                .box_at = box_at };

    /* what it is: by its runtime, else its debug info, else by the bytes alone */
    u32 page_len = (u32)Min((u64)PAGE_BYTES, of.size - page_at), got = 0;
    u8 *bytes = PushArray(arena, u8, page_len + 8);
    u64 from = of.addr + page_at;
    Proc_ReadOwn(p, &from, &bytes, &page_len, &got, 1);
    /* (the program runs on: what was read may be another's by now, at the same address) */
    if (c && !Look_Lives(look, (u32)of.chunk)) {
        Pen_Line(&pen, Str8Lit("this one is gone: the program freed it since the last look"), Paint_Comment);
        goto done;
    }
    PageFields said = Page_FieldsOf(map, p, arena, c, site_pc, of.addr, of.addr + of.size, page_at, bytes, got);
    TypedObject object = { 0 };
    b32 typed = c && !said.by_runtime &&
                Dwarf_ObjectWhole(p, look->maps, c, site_pc, look->chunks, look->count, at, PANEL_FIELDS,
                                  parts_open(map, c), arena, &object);
    /* (and so its fields, which were read after that) */
    if (typed && !Look_Lives(look, (u32)of.chunk)) {
        Pen_Line(&pen, Str8Lit("this one is gone: the program freed it since the last look"), Paint_Comment);
        goto done;
    }
    if (typed && object.part_size)
        part_opened(map, &object);
    /* What says most about a cell comes first: that part is what opens. Before the parts, what it is, which is seen
     * with each */
    if (typed && column) {
        for (u32 i = 0; i < object.field_count; i++) {
            TypedField const *f = &object.fields[i];
            if (f->off != at || f->kind == Value_Group || f->other)
                continue;
            Pen_Topic(&pen, f->path.size ? f->path : Str8Lit("(it)"),
                      Str8F(arena, "a field of %.*s: %.*s, %u byte%s at 0x%02llx", Str8Expand(object.type),
                            Str8Expand(f->type), f->len, f->len == 1 ? "" : "s",
                            (unsigned long long)(f->off - object.off)));
            break;
        }
    } else if (typed) {
        String8 which = object.count > 1 ? Str8F(arena, "%llu of %llu in this chunk",
                                                 (unsigned long long)object.index + 1, (unsigned long long)object.count)
                                         : Str8(0, 0);
        if (object.chosen)
            which = Str8F(arena, "%.*s%sread so as you chose", Str8Expand(which), which.size ? "; " : "");
        Pen_Topic(&pen, object.type, which);
        Panel_ChunkLink(&pen, b, p, of.chunk);
        panel_fields(&pen, map, p, &of, &object, at, writable, whose);
    } else if (said.by_runtime) {
        panel_runtime(&pen, &said, at);
    } else if (c) {
        Pen_Topic(&pen, of.where, Str8Lit("of what type is not known"));
        Panel_ChunkLink(&pen, b, p, of.chunk);
    }
    if (!column)
        Panel_ReadAs(&pen, map, p, &of, at, writable, whose);
    if (!c)
        goto done; /* a mapping: nobody allocated it as a chunk, and nothing is known to point into it */
    if (!said.by_runtime && !column) {
        Pen_Newline(&pen);
        panel_types(&pen, map, p, of.chunk);
    }

    Pen_Part(&pen, Str8Lit("source"));
    /* (letters, numbers and pointers by themselves are declared nowhere) */
    b32 plain = typed && object.field_count == 1 && !object.fields[0].path.size;
    if (typed && !plain) {
        String8 program = Str8(0, 0);
        u64 unused;
        Proc_FileAddress(p, look->maps, site_pc, &program, &unused);
        String8 place = object.decl_path.size
                            ? Str8F(arena, "%.*s:%u", Str8Expand(Pen_PathName(object.decl_path)), object.decl_line)
                            : Str8Lit("where is not said by its debug info");
        Pen_Topic(&pen, Str8Lit("declared"), place);
        if (object.decl_path.size) {
            u32 marked = 0;
            for (u32 i = 0; i < object.field_count; i++)
                if (at >= object.fields[i].off && at < object.fields[i].off + object.fields[i].len)
                    marked = object.fields[i].decl_line;
            Source source = Source_Read(arena, object.decl_path, program);
            if (source.trouble.size)
                Pen_Line(&pen, source.trouble, Paint_Comment);
            if (source.text.size)
                Panel_Declaration(&pen, source.text, object.decl_line, marked);
        }
        Pen_Newline(&pen);
    }
    if (column)
        goto done;
    b32 has_line = panel_allocated(&pen, map, p, model, of.chunk);
    if (!typed && !said.by_runtime && has_line)
        Pen_Line(&pen, Str8Lit("its type is not known: its debug info doesn't settle it"), Paint_Comment);

    TypeSource source;
    HeapObject itself;
    if (!b->bucket_of && Source_Of(look, p, arena, &source)) {
        if (!Source_ObjectAt(&source, arena, of.addr + at, &itself))
            itself = (HeapObject){ .addr = of.addr, .size = (u32)Min(of.size, (u64)~0u) }; /* of no known type */
        /* by type it is known of all chunks who holds this one, and not only of those on screen */
        Pen_Part(&pen, Str8Lit("held by"));
        Panel_HeldByObjects(&pen, map, &source, &itself);
        goto done;
    }
    Pen_Part(&pen, Str8Lit("pointers"));
    panel_held_by(&pen, map, p, &of);
    Pen_Newline(&pen);
    panel_leads_to(&pen, map, p, &object, page_at, bytes, got);
done:
    *text = Str8Copy(arena, OutString(&pen.out));
    *spans = Spans_Text(arena, &pen.spans);
    OutRelease(&pen.out);
    return b_true;
}

b32 Panel_Part(Map *map, Proc *p, Model *model, Arena *arena, String8 id, i64 chunk, HeapObject const *it, u64 k,
               String8 key, String8 *text, String8 *spans) {
    Chunk const *c = &map->builds[map->cur].look->chunks[chunk];
    u64 first = it->addr - c->addr, at = first + (k - 1) * PAGE_BYTES;
    if (key.size > 1)
        at = Str8ToU64(Str8Skip(key, 1), 16);
    if (!k || at < first || at >= first + Max(it->size, 1u))
        return b_false;
    /* (its page begins with it, wherever in the chunk it is) */
    return panel_of(map, p, model, arena, Str8F(arena, "0x%llx", (unsigned long long)c->addr), b_false,
                    at / PAGE_BYTES + 1, Str8F(arena, "+%llx", (unsigned long long)at), id, 0 - first, text, spans);
}

b32 Map_Panel(Map *map, Proc *p, Model *model, Arena *arena, String8 id, b32 values, u64 k, String8 key, String8 *text,
              String8 *spans) {
    return panel_of(map, p, model, arena, id, values, k, key, id, 0, text, spans);
}

String8 Map_ChunkType(Map *map, Proc *p, Arena *arena, u64 addr) {
    Look *look = map->builds[map->cur].look;
    i64 at = look ? Look_ChunkAt(look->chunks, look->count, addr) : -1;
    if (at < 0 || look->chunks[at].addr != addr)
        return Str8(0, 0);
    TypeSource from;
    HeapObject there;
    if (Source_Of(look, p, arena, &from) && Source_ObjectAt(&from, arena, addr, &there))
        return there.key;
    Chunk const *c = &look->chunks[at];
    Runtime const *rt = Look_RuntimeOf(look, c->allocator);
    TypedObject object;
    if (!(rt && rt->fields) && Dwarf_Object(p, look->maps, c, look->sites[look->site[at]].pc, look->chunks, look->count,
                                            0, 1, b_false, arena, &object))
        return object.type;
    return Str8(0, 0);
}
