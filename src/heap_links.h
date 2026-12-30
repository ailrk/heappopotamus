/*
 * What a box of the map is outside of it, and which boxes are of something outside: the words `is`, `where` and `paths` of lopan's
 * protocol (heap_links.c). Of all kinds of addresses only `file` is known here.
 */
#pragma once
#include "heap_look.h"

/* `is ID [TAB K KEY]`: the lines its chunks come from, the nearest first; or why there are none */
void Links_Is(Map *map, Proc *p, Arena *arena, String8 body, Out *o);
/* `where MOST` and a line for each address: the boxes that have something from there */
void Links_Where(Map *map, Proc *p, Arena *arena, String8 body, Out *o);
/* an address `file PATH LINE0 LINE1 [NAME]`; false: it is of another kind, or none */
b32 Links_Lines(Arena *arena, String8 address, CodeLines *out);
/* and one written, as a field's fields */
void Links_LinesSay(Out *o, CodeLines const *at);
/* `paths MOST`: the files that addresses may name */
void Links_Paths(Map *map, Proc *p, Arena *arena, String8 body, Out *o);
