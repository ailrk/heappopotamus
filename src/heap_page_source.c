/*
 * Lines of the program's source: a file found and read, a declaration shown, and the page of a line of the map.
 */

#define _GNU_SOURCE
#include "heap_page.h"
#include "heap_whose.h"
#include "heap_halts.h"

#include <limits.h>
#include <stdlib.h>

/* does a file's name end as a source's does? A program says itself what its sources are called: it could name
 * any file of the user's, and have a piece of it shown to who looks at the screen */
internal b32 source_name(String8 path) {
    String8 name = Pen_PathName(path);
    usize dot = Str8FindByteRev(name, '.');
    String8 ending = dot == STR8_NOT_FOUND ? Str8(0, 0) : Str8Skip(name, dot + 1);
    String8 known = Str8Lit("c h cc cpp cxx c++ hh hpp hxx h++ inc inl ipp tcc m mm rs go ml mli hs zig nim d di swift "
                            "f f90 f95 f03 f08 java kt scala cs fs py pyi rb php erl hrl ex exs js ts ads adb pas pp "
                            "cr odin vala s S asm y l re ");
    while (known.size) {
        if (Str8Match(Str8Eat(&known, ' '), ending))
            return ending.size > 0;
    }
    return b_false;
}

Source Source_Read(Arena *arena, String8 path, String8 program) {
    enum {
        SOURCE_MAX = 8 << 20
    };
    Source source = { 0 };
    char real[PATH_MAX];
    if (!path.size || path.str[0] != '/' || !realpath((char const *)Str8Copy(arena, path).str, real)) {
        source.trouble = Str8Lit("the file is not on this machine");
        return source;
    }
    OS_Stat stat = OS_StatPath(Str8C(real));
    if (stat.kind != OS_Kind_File || stat.size > SOURCE_MAX || !source_name(Str8C(real))) {
        source.trouble = Str8Lit("not a source file that can be read");
        return source;
    }
    source.text = OS_FileRead(arena, Str8Copy(arena, Str8C(real)));
    if (!source.text.size)
        source.trouble = Str8Lit("the file can't be read");
    else if (program.size && stat.mtime > OS_StatPath(program).mtime)
        source.trouble = Str8Lit("the file is newer than the program: its lines may have moved");
    return source;
}

String8 Source_Line(String8 text, u32 line) {
    for (u32 i = 1; i < line && text.size; i++)
        Str8Eat(&text, '\n');
    return Str8Eat(&text, '\n');
}

String8 Source_Shown(Arena *arena, String8 line) {
    enum {
        LINE_MAX_SHOWN = 160
    };
    Out o = OutMake();
    for (usize i = 0; i < line.size && i < LINE_MAX_SHOWN; i++) {
        u8 c = line.str[i];
        if (c == '\t')
            OutStr(&o, Str8Lit("    "));
        else if (c >= 32 && c != 127)
            OutStr(&o, Str8(&line.str[i], 1));
        else if (c != '\r')
            OutStr(&o, Str8Lit("."));
    }
    String8 shown = Str8Copy(arena, OutString(&o));
    OutRelease(&o);
    return shown;
}

void Panel_Declaration(Pen *pen, String8 text, u32 first, u32 marked) {
    enum {
        DECL_LINES = 40
    };
    i32 depth = 0;
    b32 opened = b_false;
    for (u32 i = 0; i < DECL_LINES; i++) {
        String8 line = Source_Line(text, first + i);
        OutStr(&pen->out, Str8Lit("  "));
        pen->col += 2;
        Pen_Put(pen, Source_Shown(pen->arena, line), marked == first + i ? Paint_Keyword : 0);
        Pen_Newline(pen);
        for (usize j = 0; j < line.size; j++) {
            depth += line.str[j] == '{' ? 1 : line.str[j] == '}' ? -1 : 0;
            opened = opened || line.str[j] == '{';
        }
        if ((opened && depth <= 0) || (!opened && i == 2))
            return;
    }
    Pen_Line(pen, Str8Lit("..."), Paint_Comment);
}

String8 Source_CallPlace(Arena *arena, Proc *p, Mappings maps, u64 pc, String8 *path, u32 *line) {
    Symbol in = Proc_Symbol(p, maps, pc - 1, arena);
    String8 function = in.name.size ? in.name : in.module.size ? in.module : Str8Lit("?");
    *line = 0;
    *path = Str8(0, 0);
    if (Dwarf_Line(p, maps, pc - 1, arena, path, line))
        return Str8F(arena, "%.*s:%u, in %.*s", Str8Expand(Pen_PathName(*path)), *line, Str8Expand(function));
    return Str8F(arena, "in %.*s", Str8Expand(function));
}

String8 Source_CallsMissing(Stack const *stack) {
    return stack->cut              ? Str8Lit("who called that couldn't be found")
           : !Stack_IsWhole(stack) ? Str8Lit("the calls further out aren't kept")
                                   : Str8(0, 0);
}

void Map_HaltPage(Map *map, Proc *p, Arena *arena, HaltRow const *rows, u32 count, String8 why, Stack const *stack,
                  Stack const *before, String8 gdb, String8 *text, String8 *spans) {
    enum {
        CALLS = 6
    };
    Look *look = map->builds[map->cur].look;
    Pen pen = { .arena = arena, .out = OutMake(), .line = 1, .col = 1 };
    if (why.size) {
        Pen_Topic(&pen, Str8Lit("the program stands still"), why);
        Stack const *both[] = { stack, before };
        for (u32 s = 0; s < 2; s++) {
            if (!both[s])
                continue;
            if (s)
                Pen_Line(&pen, Str8Lit("it was freed before in"), Paint_Heading);
            for (u32 i = 0; i < Min(both[s]->nframes, (u32)CALLS); i++) {
                String8 path;
                u32 line;
                String8 place = Source_CallPlace(arena, p, look->maps, both[s]->frames[i], &path, &line);
                Pen_To(&pen, 0);
                Pen_Put(&pen, place, 0)->note = path;
                Pen_Newline(&pen);
            }
            String8 missing = both[s]->nframes <= CALLS ? Source_CallsMissing(both[s]) : Str8(0, 0);
            if (missing.size)
                Pen_Line(&pen, missing, Paint_Comment);
        }
        Pen_Newline(&pen);
    }
    if (gdb.size) {
        Pen_Line(&pen,
                 why.size ? Str8Lit("from there on in gdb: type in a terminal")
                          : Str8Lit("this block in gdb: type in a terminal"),
                 Paint_Heading);
        Pen_To(&pen, 0);
        Span *command = Pen_Put(&pen, gdb, Paint_String);
        command->key = gdb;
        command->note = Str8Lit(
            "gdb gets the program, with the block as $block; the map goes on beside it, and the program when gdb ends");
        Pen_Newline(&pen);
        Pen_Line(&pen, Str8Lit("`next` and `step` in gdb go on in your own lines. If gdb seems to hang there,"),
                 Paint_Comment);
        Pen_Line(&pen, Str8Lit("the map has halted the program again: press Space here"), Paint_Comment);
        Pen_Newline(&pen);
    }
    Pen_Columns(&pen, Str8Lit("halt the program when"));
    u32 wide = 0;
    for (u32 i = 0; i < count; i++)
        wide = Max(wide, Pen_Cells(rows[i].says));
    for (u32 i = 0; i < count; i++) {
        Pen_Put(&pen, rows[i].says, 0);
        Pen_To(&pen, wide + 3);
        Span *value =
            Pen_Put(&pen, rows[i].value, Str8Match(rows[i].value, Str8Lit("no")) ? Paint_Comment : Paint_Number);
        value->key = value->edit = rows[i].edit;
        value->note = Str8Lit("it is halted in that very call. With Space it runs on (lopan 0.11: press Space, wait a "
                              "second, and press it again)");
        if (rows[i].beside.size) {
            Pen_To(&pen, wide + 3 + 12);
            Pen_Put(&pen, rows[i].beside, Paint_Comment);
        }
        Pen_Newline(&pen);
    }
    *text = Str8Copy(arena, OutString(&pen.out));
    *spans = Spans_Text(arena, &pen.spans);
    OutRelease(&pen.out);
}

/* who made a call, as a sentence has it; empty: nobody knows */
internal String8 made_by(Look const *look, Proc *p, Stack const *stack, Arena *arena) {
    Stack calls = look ? Halts_Calls(look, p, stack) : (Stack){ 0 };
    String8 path;
    u32 line;
    return calls.nframes ? Str8F(arena, " by %.*s",
                                 Str8Expand(Source_CallPlace(arena, p, look->maps, calls.frames[0], &path, &line)))
                         : Str8(0, 0);
}

String8 Map_FreedTwice(Look const *look, Proc *p, WhenMet const *gone, Arena *arena) {
    String8 first = gone->freed_before ? made_by(look, p, &gone->before, arena) : Str8(0, 0);
    return Str8F(arena, "**0x%llx was freed a second time**%.*s, before the program could be halted%s%.*s",
                 (unsigned long long)gone->addr, Str8Expand(made_by(look, p, &gone->stack, arena)),
                 first.size ? ". The first time it was freed" : "", Str8Expand(first));
}

b32 Map_LinePage(Map *map, Arena *arena, String8 id, u64 k, String8 *text, String8 *spans) {
    enum {
        AROUND = 6, /* lines of the source above and below */
        WIDEST = 60
    };
    TypeLine line;
    if (k != 1 || !Types_Line(map, arena, id, &line))
        return b_false;
    HeapPlace const *at = &line.made[0];
    Pen pen = { .arena = arena, .out = OutMake(), .line = 1, .col = 1 };
    String8 in = at->in.size ? at->in : at->module;
    Pen_Topic(&pen, Str8F(arena, "%.*s:%u", Str8Expand(Pen_PathName(at->file)), at->line),
              Str8F(arena, "%.*s%s%s", Str8Expand(in), in.size ? ", " : "",
                    at->whose == Whose_Own ? "the program's own" : "a library's"));
    Pen_Newline(&pen);
    u32 wide = 4;
    for (u32 i = 0; i < line.count; i++)
        wide = Max(wide, Min(Pen_Cells(Type_Whole(arena, &line.types[i], b_false)), (u32)WIDEST));
    Pen_Columns(&pen, Str8F(arena, "%-*s  %-12s  bytes", (int)wide, "what it made", "how many"));
    for (u32 i = 0; i < line.count; i++) {
        Pen_Put(&pen, Pen_CutTo(arena, Type_Whole(arena, &line.types[i], b_false), WIDEST), Paint_Type);
        Pen_To(&pen, wide + 3);
        Pen_Put(&pen, Types_Number(arena, line.made[i].count), Paint_Number);
        Pen_To(&pen, wide + 3 + 14);
        Pen_Put(&pen, Types_Size(arena, line.made[i].bytes), 0);
        Pen_Newline(&pen);
    }
    if (!line.counted)
        Pen_Line(&pen, Str8Lit("those that nobody uses any more are among them until all of the heap is collected"),
                 Paint_Comment);

    Pen_Newline(&pen);
    Pen_Topic(&pen, Str8Lit("source"), at->file);
    String8 path = at->file;
    if (path.size && path.str[0] != '/') /* (as its compiler was told it: from where it is run, often) */
        path = Str8F(arena, "/proc/%d/cwd/%.*s", map->builds[map->cur].look->pid, Str8Expand(path));
    /* (a compiled one's is as old as the program; an interpreter is older than all it runs) */
    Source source = Source_Read(
        arena, path, line.counted ? Str8(0, 0) : Str8F(arena, "/proc/%d/exe", map->builds[map->cur].look->pid));
    u32 lines = 0;
    for (usize i = 0; i < source.text.size; i++)
        lines += source.text.str[i] == '\n';
    if (source.trouble.size)
        Pen_Line(&pen,
                 source.text.size || (at->file.size && at->file.str[0] == '/')
                     ? source.trouble
                     : Str8Lit("the file is not found from the folder the program runs in"),
                 Paint_Comment);
    if (source.text.size && at->line > lines + 1)
        Pen_Line(&pen, Str8Lit("it has no such line: it is another by now"), Paint_Comment);
    else
        for (u32 n = at->line > AROUND ? at->line - AROUND : 1;
             source.text.size && n <= Min(at->line + AROUND, Max(lines, 1u)); n++) {
            Pen_Put(&pen, Str8F(arena, "%5u  ", n), n == at->line ? Paint_Number : Paint_Comment);
            Pen_Put(&pen, Source_Shown(arena, Source_Line(source.text, n)), n == at->line ? Paint_String : 0);
            Pen_Newline(&pen);
        }
    Pen_Newline(&pen);
    Pen_Line(&pen, line.told, Paint_Comment);
    *text = Str8Copy(arena, OutString(&pen.out));
    *spans = Spans_Text(arena, &pen.spans);
    OutRelease(&pen.out);
    return b_true;
}
