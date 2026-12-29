/*
 * A page as it is written: a text, line by line, and what is said of each piece of it (lopan's protocol 3): its colour,
 * its key, its note, where it leads. The panel's parts and tables, too. It knows nothing of memory.
 */

#define _GNU_SOURCE
#include "heap_page.h"

Span *Span_Add(Spans *sp, Arena *arena, u32 line, u32 col, u32 len, u32 cls) {
    if (sp->count == sp->cap) {
        u32 cap = sp->cap ? sp->cap * 2 : 1024;
        Span *more = PushArrayNoZero(arena, Span, cap);
        MemCopy(more, sp->items, (usize)sp->count * sizeof(Span));
        sp->items = more;
        sp->cap = cap;
    }
    Span *x = &sp->items[sp->count++];
    *x = (Span){ .line = line, .col = col, .len = len, .cls = cls };
    return x;
}

/* by line, then column, a wider one before the narrower ones it covers */
internal int span_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    Span const *x = a, *y = b;
    if (x->line != y->line)
        return x->line < y->line ? -1 : 1;
    if (x->col != y->col)
        return x->col < y->col ? -1 : 1;
    return x->len > y->len ? -1 : x->len < y->len;
}

String8 Spans_Text(Arena *arena, Spans *sp) {
    Sort(sp->items, sp->count, sizeof(Span), span_cmp, 0);
    Out o = OutMake();
    for (u32 i = 0; i < sp->count; i++) {
        Span *x = &sp->items[i];
        OutF(&o, "%u\t%u\t%u\t", x->line, x->col, x->len);
        if (x->cls)
            OutF(&o, "%u", x->cls);
        u32 last = x->at.size     ? 8
                   : x->tab_page  ? 7
                   : x->page      ? 5
                   : x->edit.size ? 4
                   : x->dst.size  ? 3
                   : x->note.size ? 2
                   : x->key.size  ? 1
                                  : 0;
        String8 more[4] = { x->key, x->note, x->dst, x->edit };
        for (u32 f = 1; f <= last; f++) {
            OutStr(&o, Str8Lit("\t"));
            if (f <= 4)
                OutField(&o, more[f - 1]);
            else if (f == 5 && x->page)
                OutF(&o, "%llu", (unsigned long long)x->page);
            else if (f == 6)
                OutStr(&o, Str8Lit(TAB_BYTES));
            else if (f == 7)
                OutF(&o, "%llu", (unsigned long long)x->tab_page);
            else if (f == 8)
                OutField(&o, x->at);
        }
        OutStr(&o, Str8Lit("\n"));
    }
    String8 text = Str8Copy(arena, OutString(&o));
    OutRelease(&o);
    return text;
}

u32 Pen_Cells(String8 text) {
    u32 places = 0;
    for (usize i = 0; i < text.size; i++)
        if ((text.str[i] & 0xc0) != 0x80) /* where a letter begins */
            places += Utf8Cells(text.str + i, text.size - i);
    return places;
}

String8 Pen_OneLine(Arena *arena, String8 text) {
    for (usize i = 0; i < text.size; i++)
        if (text.str[i] < 32 || text.str[i] == 127) {
            String8 clean = Str8Copy(arena, text);
            for (usize k = i; k < clean.size; k++)
                if (clean.str[k] < 32 || clean.str[k] == 127)
                    clean.str[k] = ' ';
            return clean;
        }
    return text;
}

Span *Pen_Put(Pen *pen, String8 text, u32 cls) {
    text = Pen_OneLine(pen->arena, text);
    Span *span = Span_Add(&pen->spans, pen->arena, pen->line, pen->col, (u32)text.size, cls);
    OutStr(&pen->out, text);
    pen->col += (u32)text.size;
    pen->wider += (u32)text.size - Pen_Cells(text);
    return span;
}

void Pen_Newline(Pen *pen) {
    OutStr(&pen->out, Str8Lit("\n"));
    pen->line++;
    pen->col = 1;
    pen->wider = 0;
}

void Pen_To(Pen *pen, u32 col) {
    u32 place = pen->col - pen->wider;
    u32 spaces = col > place + 1 ? col - place : 2;
    OutF(&pen->out, "%*s", (int)spaces, "");
    pen->col += spaces;
}

void Pen_Part(Pen *pen, String8 name) {
    if (pen->parted)
        Pen_Newline(pen);
    pen->parted = b_true;
    Pen_Put(pen, name, Paint_Heading);
    Pen_Newline(pen);
}

void Pen_Columns(Pen *pen, String8 names) {
    Pen_Put(pen, names, Paint_Heading);
    Pen_Newline(pen);
}

void Pen_Lines(Pen *pen, String8 text) {
    while (text.size) {
        usize end = Str8FindByte(text, '\n');
        String8 line = end == STR8_NOT_FOUND ? text : Str8Prefix(text, end);
        text = end == STR8_NOT_FOUND ? Str8(0, 0) : Str8Skip(text, end + 1);
        if (line.size)
            Pen_Put(pen, line, 0);
        Pen_Newline(pen);
    }
}

void Pen_Topic(Pen *pen, String8 topic, String8 says) {
    Pen_Put(pen, topic, Paint_Type);
    if (says.size) {
        Pen_To(pen, 0);
        Pen_Put(pen, says, Paint_Comment);
    }
    Pen_Newline(pen);
}

void Pen_Line(Pen *pen, String8 text, u32 cls) {
    Pen_To(pen, 0);
    Pen_Put(pen, text, cls);
    Pen_Newline(pen);
}

String8 Pen_PathName(String8 path) {
    usize slash = Str8FindByteRev(path, '/');
    return slash == STR8_NOT_FOUND ? path : Str8Skip(path, slash + 1);
}

String8 First_Of(String8 text, u32 places) {
    usize end = 0;
    for (u32 have = 0; end < text.size;) {
        usize next = end + 1;
        while (next < text.size && (text.str[next] & 0xc0) == 0x80)
            next++;
        have += Pen_Cells(Str8Skip(Str8Prefix(text, next), end));
        if (have > places)
            break;
        end = next;
    }
    return Str8Prefix(text, end);
}

String8 Pen_CutTo(Arena *arena, String8 text, u32 places) {
    return Pen_Cells(text) <= places ? text : Str8F(arena, "%.*s...", Str8Expand(First_Of(text, Max(places, 3u) - 3)));
}
