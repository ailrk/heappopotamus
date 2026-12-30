/*
 * The words `is`, `where` and `paths` (heap_links.h). Which lines code comes from heap_code.c says, which chunks a box has the map;
 * and of what a runtime made the map's own boxes are lines.
 */

#define _GNU_SOURCE
#include "heap_links.h"
#include "heap_code.h"

#define BOXES_MOST 500 /* in an answer, whatever is asked for */
#define PATHS_MOST 100000

internal void file_say(Out *o, b32 first, String8 file, u32 line, String8 name) {
    OutStr(o, first ? Str8Lit("file\t") : Str8Lit("\nfile\t"));
    OutField(o, file);
    OutF(o, "\t%u\t%u", line, line);
    if (name.size) {
        OutStr(o, Str8Lit("\t"));
        OutField(o, name);
    }
}

/* the last name of a runtime's function: `load` of "Shop.load" */
internal String8 last_name(String8 in) {
    usize dot = Str8FindByteRev(in, '.');
    return dot == STR8_NOT_FOUND || dot + 1 == in.size ? in : Str8Skip(in, dot + 1);
}

/* a runtime's file as addresses have it, without `.` and `..`: GHC says `./Shop/Cart.hs`, Python `/home/me/tools/../shop.py`. One whose
 * beginning isn't known has no `/` in front. Empty: it is none, but `<string>` or what was built into the runtime */
internal String8 plain_file(Arena *arena, String8 file) {
    if (!Types_IsFile(file))
        return Str8(0, 0);
    b32 whole = file.str[0] == '/';
    while (!whole && (Str8HasPrefix(file, Str8Lit("./")) || Str8HasPrefix(file, Str8Lit("../"))))
        file = Str8Skip(file, Str8FindByte(file, '/') + 1);
    String8 plain = Str8PathResolve(arena, Str8(0, 0), file);
    /* (more `..` than there are folders: as it is said) */
    return !plain.size ? file : whole ? Str8F(arena, "/%.*s", Str8Expand(plain)) : plain;
}

/* a page's cell is of one chunk: its key says which, `...@ADDRESS`. Only if the box has it */
internal b32 chunk_of_key(Look const *look, String8 key, u32 *its, u32 count) {
    usize at = Str8FindByteRev(key, '@');
    if (at == STR8_NOT_FOUND)
        return b_false;
    u64 addr = 0;
    for (usize i = at + 1; i < key.size; i++) {
        u8 c = key.str[i];
        u32 digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10u : 16;
        if (digit == 16)
            break;
        addr = addr << 4 | digit;
    }
    for (u32 i = 0; i < count; i++)
        if (look->chunks[its[i]].addr == addr) {
            its[0] = its[i];
            return b_true;
        }
    return b_false;
}

void Links_Is(Map *map, Proc *p, Arena *arena, String8 body, Out *o) {
    Look const *look = Map_LookOf(map);
    String8 id = Str8Unescape(arena, Str8Eat(&body, '\t'));
    Str8Eat(&body, '\t'); /* (which page: the cell's key says enough) */
    String8 key = Str8Unescape(arena, Str8Eat(&body, '\t'));
    LineBox *lines;
    u32 line_count = Types_LineBoxes(map, arena, &lines);
    for (u32 i = 0; i < line_count; i++)
        if (Str8Match(lines[i].id, id)) {
            HeapPlace const *at = lines[i].at;
            String8 file = plain_file(arena, at->file);
            if (file.size)
                file_say(o, b_true, file, at->line, last_name(at->in));
            else
                OutStr(o, Str8Lit("none\tthis code is in no file"));
            return;
        }
    u32 *its, count = Map_ChunksIn(map, p, arena, id, &its);
    if (count && chunk_of_key(look, key, its, count))
        count = 1;
    CodePlace *places;
    /* a type first where it is declared, then where its objects come from */
    TypeBox *types;
    u32 type_count = Str8HasPrefix(id, Str8Lit("type/")) ? Types_DeclaredBoxes(map, p, arena, &types) : 0, said = 0;
    for (u32 i = 0; i < type_count && !said; i++)
        if (Str8Match(types[i].id, id))
            file_say(o, !said++, types[i].at.file, types[i].at.line, types[i].at.name);
    u32 from = count ? Code_Of(look, p, its, count, arena, &places) : 0;
    for (u32 i = 0; i < from && said < CODE_PLACES; i++)
        file_say(o, !said++, places[i].file, places[i].line, places[i].name);
    if (said)
        return;
    u32 before = 0, of_runtime = 0;
    b32 cut = count > 0;
    for (u32 i = 0; i < count; i++) {
        Chunk const *c = &look->chunks[its[i]];
        of_runtime += c->allocator != 0;
        before += !c->allocator && c->born_ns == BORN_BEFORE;
        cut = cut && !c->allocator && look->model && Model_Stack(look->model, c->stack).cut;
    }
    OutStr(o, Str8Lit("none\t"));
    /* (no chunk is known in a runtime's type, however many objects it has: that says nothing of their being alive) */
    b32 type = Str8HasPrefix(id, Str8Lit("type/")), runtimes = type && Types_OfRuntime(map);
    b32 of_chunks = type || Str8HasPrefix(id, Str8Lit("site-"));
    OutStr(o, !count && of_chunks && !runtimes ? Str8Lit("nothing of it is known to be alive now")
              : !count && !runtimes            ? Str8Lit("no one place in the source is known of this")
              : of_runtime == count            ? Str8Lit("which line made it isn't known here")
              : before == count                ? Str8Lit("it was there before heappopotamus looked")
              : cut                            ? Str8Lit("who asked for it couldn't be found")
                                               : Str8Lit("no line is known: built without debug info"));
}

void Links_LinesSay(Out *o, CodeLines const *at) {
    OutStr(o, Str8Lit("file\t"));
    OutField(o, at->file);
    OutF(o, "\t%u\t%u", at->line0, at->line1);
    if (at->name.size) {
        OutStr(o, Str8Lit("\t"));
        OutField(o, at->name);
    }
}

b32 Links_Lines(Arena *arena, String8 line, CodeLines *out) {
    if (!Str8Match(Str8Eat(&line, '\t'), Str8Lit("file")))
        return b_false;
    out->file = Str8Unescape(arena, Str8Eat(&line, '\t'));
    out->line0 = (u32)Str8ToU64(Str8Eat(&line, '\t'), 10);
    out->line1 = (u32)Str8ToU64(Str8Eat(&line, '\t'), 10);
    out->line1 = Max(out->line1, out->line0);
    out->name = Str8Unescape(arena, Str8Eat(&line, '\t'));
    return out->file.size > 0;
}

/* the answer to `where`, as it grows */
typedef struct {
    Out *o;
    u32 most, said;
    b32 more;
} Boxes;

internal void box_say(Boxes *to, u32 n, String8 id, f64 share, b32 through, b32 moved) {
    if (to->said == to->most) {
        to->more = b_true;
        return;
    }
    to->said++;
    OutF(to->o, "\nat\t%u\t", n);
    OutField(to->o, id);
    OutF(to->o, "\t%.4g", Clamp(0.001, share, 1.0));
    if (through || moved)
        OutF(to->o, "\t%s%s%s", through ? "through" : "", through && moved ? " " : "", moved ? "moved" : "");
}

/* of what a runtime made: its lines' boxes. Is the file one that it names? */
internal b32 runtime_lines(LineBox const *lines, u32 count, CodeLines const *of, u32 n, Boxes *to, b32 *any) {
    ArenaTemp t = ScratchGet(0, 0);
    u8 *there = PushArray(t.arena, u8, count + 1); /* is it of that file? */
    b32 file = b_false, named = b_false, several = b_false;
    String8 elsewhere = { 0 };
    for (u32 i = 0; i < count; i++) {
        HeapPlace const *at = lines[i].at;
        String8 its = plain_file(t.arena, at->file);
        there[i] = its.size && Code_SameFile(its, of->file);
        if (!there[i])
            continue;
        file = b_true;
        if (!of->name.size || !Str8Match(last_name(at->in), of->name))
            continue;
        if (at->line >= of->line0 && at->line <= of->line1)
            named = b_true;
        several = several || (elsewhere.size && !Str8Match(elsewhere, at->in));
        elsewhere = at->in;
    }
    /* (of one line alone nobody knows whether it is that function's) */
    b32 moved = of->line1 > of->line0 && !named && elsewhere.size && !several;
    for (u32 i = 0; i < count; i++) {
        HeapPlace const *at = lines[i].at;
        b32 here = there[i] && (moved ? Str8Match(at->in, elsewhere)
                                      : !of->line0 || (at->line >= of->line0 && at->line <= of->line1 &&
                                                       (!named || Str8Match(last_name(at->in), of->name))));
        b32 said = b_false; /* (a line that makes several types is there for each) */
        for (u32 k = 0; here && k < i && !said; k++)
            said = Str8Match(lines[k].id, lines[i].id);
        if (!here || said)
            continue;
        box_say(to, n, lines[i].id, 1, b_false, moved);
        *any = b_true;
    }
    ScratchRelease(t);
    return file;
}

/* the boxes of types that are declared there: into `boxes`, their ids. How many */
internal u32 types_there(TypeBox const *types, u32 count, CodeLines const *of, Arena *arena, String8 **boxes,
                         b32 *moved) {
    b32 named = b_false, several = b_false;
    CodePlace const *elsewhere = 0;
    for (u32 i = 0; i < count && of->name.size; i++) {
        CodePlace const *at = &types[i].at;
        if (!Str8Match(at->name, of->name) || !Code_SameFile(at->file, of->file))
            continue;
        named = named || (at->line >= of->line0 && at->line <= of->line1);
        several = several || (elsewhere && elsewhere->line != at->line);
        elsewhere = at;
    }
    *moved = of->line0 && elsewhere && !named && !several;
    *boxes = PushArray(arena, String8, count + 1);
    u32 n = 0;
    for (u32 i = 0; i < count; i++) {
        CodePlace const *at = &types[i].at;
        b32 there = !of->line0 || (at->line >= of->line0 && at->line <= of->line1);
        if (Code_SameFile(at->file, of->file) &&
            (*moved || (named && of->line0) ? Str8Match(at->name, of->name) && (*moved || there) : there))
            (*boxes)[n++] = types[i].id;
    }
    return n;
}

StaticAssert(TAP_FRAMES == 12, as_links_where_says);

void Links_Where(Map *map, Proc *p, Arena *arena, String8 body, Out *o) {
    Look const *look = Map_LookOf(map);
    usize more_at = OutString(o).size;
    OutStr(o, Str8Lit("0"));
    u64 most = Str8ToU64(Str8Eat(&body, '\n'), 10);
    Boxes to = { .o = o, .most = (u32)Min(most, (u64)BOXES_MOST) };
    LineBox *lines;
    u32 line_count = Types_LineBoxes(map, arena, &lines);
    TypeBox *types;
    u32 type_count = Types_DeclaredBoxes(map, p, arena, &types);
    for (u32 n = 0; look && body.size && n < CODE_PLACES; n++) {
        CodeLines of;
        ArenaTemp t = ScratchGet(&arena, 1);
        if (Links_Lines(t.arena, Str8Eat(&body, '\n'), &of)) {
            b32 any = b_false, file = runtime_lines(lines, line_count, &of, n, &to, &any);
            String8 *declared;
            b32 moved;
            u32 declared_count = types_there(types, type_count, &of, t.arena, &declared, &moved);
            for (u32 i = 0; i < declared_count; i++)
                /* (one line alone may be one of the type's own, further down) */
                box_say(&to, n, declared[i], 1, b_false, moved && of.line1 > of.line0);
            any = any || declared_count;
            CodeFrom from;
            Code_From(look, p, &of, t.arena, &from);
            if (from.any) {
                u8 *here = PushArray(t.arena, u8, look->count + 1), *through = PushArray(t.arena, u8, look->count + 1);
                for (u32 i = 0; i < look->count; i++) {
                    CodeBy by = Code_ChunkBy(look, &from, i);
                    here[i] = by == CodeBy_Here;
                    through[i] = by == CodeBy_Through;
                }
                BoxShare *boxes;
                u32 count = Map_Shares(map, p, t.arena, here, through, &boxes);
                for (u32 i = 0; i < count; i++) {
                    b32 said = b_false;
                    for (u32 k = 0; k < declared_count && !said; k++)
                        said = Str8Match(declared[k], boxes[i].id);
                    if (said)
                        continue;
                    box_say(&to, n, boxes[i].id,
                            (f64)(boxes[i].here + boxes[i].through) / (f64)Max(boxes[i].bytes, 1ull), !boxes[i].here,
                            from.moved);
                }
                any = any || count;
            }
            if (!any && (file || from.any || from.known.file)) {
                b32 code = file || from.any || from.known.code || from.known.named_there || from.moved;
                b32 since = from.before && Proc_Attached(p);
                OutF(o, "\nnone\t%u\t%s", n,
                     !code         ? "no code from these lines is in this program"
                     : from.unsure ? "none known from here (some callers aren't known)"
                     : from.far    ? since ? "nothing from here since attaching (up to 12 calls out)"
                                           : "nothing alive from here (up to 12 calls out)"
                     : since       ? "nothing from here since attaching"
                                   : "nothing alive from here");
            }
        }
        ScratchRelease(t);
    }
    if (to.more)
        OutString(o).str[more_at] = '1';
}

void Links_Paths(Map *map, Proc *p, Arena *arena, String8 body, Out *o) {
    Look const *look = Map_LookOf(map);
    u32 count = 0, most = (u32)Min(Str8ToU64(Str8Trim(body), 10), (u64)PATHS_MOST);
    String8 *files = look ? Code_Files(look, p, arena, &count) : 0;
    String8 const *named;
    u32 more = Types_FilesNamed(map, &named), all = count + more;
    OutF(o, "%u", all);
    /* (some from all over the list, if there are more) */
    u32 said = Min(most, all);
    for (u32 i = 0; i < said; i++) {
        u32 at = (u32)((u64)i * all / said);
        OutStr(o, Str8Lit("\n"));
        OutField(o, at < count ? files[at] : plain_file(arena, named[at - count]));
    }
}
