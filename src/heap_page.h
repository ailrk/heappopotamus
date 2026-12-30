#ifndef HEAP_PAGE_H
#define HEAP_PAGE_H

/*
 * What the files of the pages have of each other (heap_pen.c, heap_page*.c); heap_map.h has what the others ask of them.
 */

#include "heap_map.h"
#include "heap_rt.h"
#include "heap_search.h"
#include "heap_spread.h"

/* ---- heap_pen.c ---- */

/* a piece of the text (a line, columns from 1) and what is said of it: its colour, the key the cursor
 * takes it by (pieces of one key light together), its note, where it leads (a node, and a page of it) */
typedef struct {
    u32 line, col, len;
    u32 cls; /* a colour (Paint_*); 0 none */
    String8 key, note, dst;
    String8 edit; /* an id for Map_PageWrite, if its bytes may be written */
    u64 page;
    u64 tab_page; /* that page as one of the editor's tab of bytes (the node has it); 0: it says none */
    String8 at;   /* and the cell on it, by its key */
} Span;

typedef struct {
    Span *items;
    u32 count, cap;
} Spans;

Span *Span_Add(Spans *sp, Arena *arena, u32 line, u32 col, u32 len, u32 cls);

/* LINE COL LEN CLASS [KEY [NOTE [DST [EDIT [PAGE [TAB [K]]]]]]], a line each: each field escaped as a field, the
 * fields after CLASS left out from the end when empty */
String8 Spans_Text(Arena *arena, Spans *sp);

/* a text being written, with what is said of its pieces */
typedef struct {
    Arena *arena;
    Out out;
    Spans spans;
    u32 line, col;    /* where the next piece goes, from 1 */
    u32 wider;        /* so many more bytes than places are on this line (é is two bytes in one place) */
    String8 key_tail; /* a panel's: whose its fields' keys are, where the page beside it has several chunks */
    b32 parted;       /* a part has begun: before the next a line stays empty */
    String8 box;      /* a panel's: the box it stands beside, */
    u64 box_at;       /* and where in its bytes the chunk begins that it is about */
    TypeSource
        *from; /* who says the heap by type, once a link has asked (chunk_link): it has a list of all chunks with it */
    b32 from_asked;
} Pen;

/* how many places a text takes on its line */
u32 Pen_Cells(String8 text);

/* A text in one line: a line's end or a tab in a value of the program's would break the row in two, and put every span after
 * it on another line. As many bytes as before, so that nothing else has to know */
String8 Pen_OneLine(Arena *arena, String8 text);

Span *Pen_Put(Pen *pen, String8 text, u32 cls);

void Pen_Newline(Pen *pen);

/* on to a column (from 1), two spaces from what is before it at least */
void Pen_To(Pen *pen, u32 col);

/* A part of the panel: its name, alone on a line. lopan shows the parts as tabs (the tab's flag `parts`), or, if it knows
 * nothing of that, one below the other */
void Pen_Part(Pen *pen, String8 name);

/* the names of a table's columns: one heading from the line's beginning to its end, which is how lopan knows a table */
void Pen_Columns(Pen *pen, String8 names);

/* a text of the program's, with its own lines */
void Pen_Lines(Pen *pen, String8 text);

/* something in a part, and what is said of it on its line */
void Pen_Topic(Pen *pen, String8 topic, String8 says);

/* a line, a little in */
void Pen_Line(Pen *pen, String8 text, u32 cls);

String8 Pen_PathName(String8 path);

/* as many letters of a text as so many places have room for */
String8 First_Of(String8 text, u32 places);

/* no more than so many places of a text, cut with dots */
String8 Pen_CutTo(Arena *arena, String8 text, u32 places);

/* ---- heap_page.c ---- */

/* what a word that may be a pointer points to, said short: a chunk on the map, code (its function), or
 * a mapping; empty if none of these */
String8 Page_WordSays(Map *map, Proc *p, Arena *arena, u64 v);

typedef struct {
    ChunkField *items;
    u32 count;
    u32 by_runtime; /* the first of them are a runtime's: how many */
    String8 type;   /* by its debug info; empty if not known */
} PageFields;

/* the fields of a page of chunk c, or (c 0) of the mapping [lo, hi): its runtime's, then each aligned
 * word that points somewhere the others leave */
PageFields Page_FieldsOf(Map *map, Proc *p, Arena *arena, Chunk const *c, u64 site_pc, u64 lo, u64 hi, u64 off0,
                         u8 const *bytes, u32 got);

/* what a node with pages is: a chunk (its index in the look), or a mapping without chunks (chunk -1) */
typedef struct {
    i64 chunk;
    u64 addr, size;
    String8 where; /* who allocated it */
} Paged;

b32 Page_Find(Build *b, String8 id, Paged *out);

/* some bytes of a chunk (or a mapping), to be written as rows */
typedef struct {
    Paged const *of;
    PageFields const *said; /* what they are */
    u64 off0;               /* from where in it */
    u8 const *bytes;
    u32 got, len; /* how many could be read, of how many */
    b32 tab;
    String8 key_tail; /* after each cell's key: whose it is, where a page has several */
    int digits;       /* an offset's, on all of the page: the rows stand under the numbers at its top (page_ruler) */
    /* of a runtime's object: each field's key and whether it leads anywhere, by its place in `said`, and the key of what is
     * no field (the object's own). It is only read */
    String8 const *keys;
    b32 const *leads;
    String8 rest_key;
} PageRows;

/* as many digits as the last offset in so many bytes has: the rows line up on every page */
int Offset_Digits(u64 size);

/* over the rows, which byte of the 16 stands where: `00 01 ... 0f`, and over the letters. A ruler, no title: as quiet as
 * the offsets beside it. Only the empty place over those is a heading, by which lopan keeps the line in sight */
void Page_Ruler(Pen *pen, int digits);

/* the bytes in rows of 16, a cell for each byte or field */
void Page_Rows(Pen *pen, Map *map, Proc *p, PageRows const *rows);

/* the chunks under a box that is no chunk (a block's, a region's, a call site's), by address, as one long
 * row of bytes: each begins where the one before ends, whatever lies between them in memory */
typedef struct {
    u32 *chunks; /* their indexes in the look */
    u64 *starts; /* where each begins in that row */
    u32 count;
    u64 total; /* how long it is (a chunk of no bytes takes one, to have a place) */
    b32 apart; /* chunks of other boxes lie between them */
} Block;

b32 Block_Find(Build *b, Proc *p, Arena *arena, String8 id, Block *out);

/* the last of its chunks that begins at `at` of the row or before */
u32 Block_At(Block const *block, u64 at);

/* A page of a type's that has none of its chunks: the count is of a look before this one if counting takes longer than a look (a
 * slow machine), and a program that makes and frees all the time may have freed them all by then. b_false: no such page (a
 * runtime's types have none of chunks) */
b32 None_Left(Map *map, Arena *arena, String8 id, u64 k, u64 page, b32 bytes, String8 *text, String8 *spans);

/* A part of a chunk alone, page k of it: the object that is the chunk or one of many in it. Where its bytes are is said from the chunk's
 * beginning, as in the panel. False: no such page */
b32 Page_Part(Pen *pen, Map *map, Proc *p, b32 paused, i64 chunk, u64 off, u64 size, u64 k);

/* what an address is: a link to the chunk it is in, with where in it; else what else is known of it */
Span *Panel_Pointer(Pen *pen, Map *map, Proc *p, u64 to, String8 edit);

/* beside a page of several chunks: the way to the one it is about, which has a box of its own if there is room for it */
void Panel_ChunkLink(Pen *pen, Build *b, Proc *p, i64 chunk);

/* ---- heap_page_write.c ---- */

/* the most bytes one write may be of (a text) */
#define WRITE_MAX 256

/* what a write is of, the first letter of its id: what is typed is read by it */
enum {
    Write_Byte = 'b',  /* its two hex digits */
    Write_Whole = 'n', /* a whole number */
    Write_Real = 'r',  /* a float or a double */
    Write_Field = 'f', /* a number of a kind not known: a point in what is typed says it */
    Write_Enum = 'e',  /* one of the names at the id's end (`=NAME:VALUE,...`), or a number */
    Write_Bool = 'y',  /* one of the names, or its number: no other */
    Write_Text = 't',  /* letters; a 0 after them, and the rest stays */
    Write_Raw = 'x',   /* bytes in hex after `x:` (how a text is put back) */
};

/* how what is typed for a field is to be read, by what the page says of it: its note ends in its value, and
 * that is one of its bytes' readings. Taken for a whole number as it had no point, 600 typed into a double was
 * 2.96e-321 in the program, and -3 no number at all */
char Edit_Kind(String8 note, u8 const *bytes, u32 len);

/* an id for a write: its kind (Write_*), where, its bytes as they are now, and
 * (`of`) the chunk they are in: where it begins and when it was born, and how many programs the process
 * has been (`~EXECS`). The bytes alone do not say whose
 * they are: a chunk freed and another allocated at its address, with the same bytes there (zeros, as a
 * rule), took a write or an undo meant for the first */
String8 Edit_Id(Arena *arena, char kind, u64 addr, u8 const *bytes, u32 len, String8 of);

/* may what is there be changed from here? */
b32 Edit_May(Proc *p, Build const *b, i64 chunk, u64 addr);

/* the same for a page's first line; empty if it may */
String8 Edit_Said(Arena *arena, Proc *p, Build const *b, i64 chunk, u64 addr);

/* what a field of a known kind is written by (its bytes: `len` of them); empty if it is of no size that can be */
String8 Field_Edit(Arena *arena, ValueKind kind, u64 addr, u8 const *bytes, u32 len, String8 of);

/* the part of an id that says whose its bytes are: the chunk, and the program */
String8 Edit_Whose(Build *b, Proc *p, Arena *arena, i64 chunk);

#define PICK_ID "as:" /* begins an id that is no write: `as:SCOPE:ADDR:BORN:SIZE:PC~EXECS`, SCOPE c or s (Map_Choose) */

/* ---- heap_page_source.c ---- */

/* a source file as it is on this machine now. The path is what the program's debug info says, so it is only
 * read if it is a plain file of a source's size */
typedef struct {
    String8 text;
    String8 trouble; /* why there is none, or why it may not be the one that was compiled */
} Source;

Source Source_Read(Arena *arena, String8 path, String8 program);

/* a text's line, from 1; empty if it has none such */
String8 Source_Line(String8 text, u32 line);

/* a line of a source file, for a panel: its tabs as spaces, what can't be shown as dots */
String8 Source_Shown(Arena *arena, String8 line);

/* a struct's declaration from its first line to the one its last brace is on; the member at `marked` marked */
void Panel_Declaration(Pen *pen, String8 text, u32 first, u32 marked);

/* where a call was made: the file and line, or the function and how far in it */
String8 Source_CallPlace(Arena *arena, Proc *p, Mappings maps, u64 pc, String8 *path, u32 *line);
/* what stands under the last of a stack's calls where it isn't whole; empty: it is */
String8 Source_CallsMissing(Stack const *stack);

/* ---- heap_page_read.c ---- */

/* what the bytes at the cursor may be, the likelier first: from there on, and from the beginning of the 8 they are in,
 * as one points into the middle of a number as often as at its start. What they can't well be isn't said */
void Panel_ReadAs(Pen *pen, Map *map, Proc *p, Paged const *of, u64 at, b32 writable, String8 whose);

/* ---- heap_page_panel.c ---- */

/* what stands beside a page of Page_Part's: what a chunk's own panel says of the cell. id: the box it is the page of */
b32 Panel_Part(Map *map, Proc *p, Model *model, Arena *arena, String8 id, i64 chunk, HeapObject const *it, u64 k,
               String8 key, String8 *text, String8 *spans);

/* a field's value, to be changed there if it can be; at most `width` letters of it */
Span *Pen_Field(Pen *pen, Map *map, Proc *p, Paged const *of, TypedField const *f, b32 writable, String8 whose,
                u32 width);

/* a row of the fields: one of the object, or, a level deeper, of what a pointer of it leads to */
typedef struct {
    TypedField const *field;
    Paged of; /* the chunk it is in */
    u32 level;
    b32 writable;
    String8 key_tail, whose;
    /* of an object of a runtime's (told): its value is said in `field`, as text */
    b32 told;
    String8 key, dst, note, type_note;
    u32 paint;
} FieldRow;

/* a table of fields, each column as wide as its widest. before, more: there are others, not shown */
void Fields_Table(Pen *pen, Map *map, Proc *p, FieldRow const *rows, u32 count, u32 before, b32 more);

/* ---- heap_page_types.c ---- */

/* its module before it, as the language writes it. by_file: that is a file, and no part of the name */
String8 Type_Whole(Arena *arena, HeapType const *t, b32 by_file);

#define OBJECT_COLUMNS 24

/* a value in one line, whose line ends and tabs are to be seen: `one\ntwo` */
String8 Ends_Shown(Arena *arena, String8 text);

/* is it only the beginning of a value, by what its runtime says of it? */
b32 Says_Part(String8 says, u64 full);

/* a value in so many places. If it is cut, by us or by its runtime, how long it is stands after it: `"Mozilla/5.0..." 1,024` */
String8 Value_Short(Arena *arena, String8 says, u64 full, u32 places);

/* a type's name from its key's, for a pointer to an object of it: without what stands before the last module */
String8 Key_Name(Map *map, Arena *arena, String8 key);

String8 Field_Says(Map *map, Arena *arena, ObjectField const *f);

u32 Value_Paint(ObjectField const *f, String8 says);

/* a place in the object that is no field of the program's: a runtime calls it so in brackets, `(free)` */
b32 Field_Aside(ObjectField const *f);

/* the name of an object's field; by number where it has none, 1 the first */
String8 Field_Name(Arena *arena, HeapObject const *of, u32 at);

/* the first of the objects a page is of, at most so many */
u32 Page_Values(TypeSource const *from, Arena *arena, TypePage const *page, u32 most, HeapObject *rows);

/* how many bytes at an object's beginning are the runtime's: before its first field. 0: not known */
u32 Object_Header(TypeSource const *from, HeapObject const *of);

/* an object's bytes, as they were read, or the beginning of them */
typedef struct {
    u8 const *bytes, *data;
    u32 got, len, data_got, data_len; /* so many of so many that were asked for */
} ObjectBytes;

/* the bytes of some objects, at most so many of each, and what is their content where that lies elsewhere */
ObjectBytes *Objects_Bytes(Proc *p, Arena *arena, HeapObject const *rows, u32 count, u32 most);

/* An object's bytes in rows, as C's are: its header and its fields with the keys they have in the table and in the panel; then
 * its content, if that lies elsewhere, and only that (alone) of one that is nothing but its bytes */
void Object_Rows(Pen *pen, Map *map, TypeSource const *from, HeapObject const *of, ObjectBytes const *read,
                 String8 tail, int digits, b32 alone);

/* what its type counts for it, which may be more than there is to read at its address */
u64 Object_Bytes(HeapObject const *of);

/* The columns of a page of objects: a field's name each. Two objects of one class may have different ones (Python), so what
 * stands under a name is what has it, wherever in its object that is */
typedef struct {
    u32 count;
    String8 names[OBJECT_COLUMNS];
    u32 *at;    /* row * OBJECT_COLUMNS + column: which of the row's fields; ~0: it has none of that name */
    b32 others; /* there are more than have room */
} ObjectColumns;

ObjectColumns Object_Columns(Arena *arena, HeapObject const *rows, u32 count);

/* The places in the source where objects of a type are made: how many each made, and its line, if the file is here. *part: whether the
 * part `source` has begun; it does here, if there is something to say (0: it is no part) */
void Panel_MadePlaces(Pen *pen, Map *map, TypeSource const *from, String8 key, u32 most, u32 *part);

/* ---- heap_page_object.c ---- */

/* who holds an object: by which field, and on up to the first of the program's own. False: it was gone, or moved, as it was
 * asked */
b32 Panel_HeldByObjects(Pen *pen, Map *map, TypeSource const *from, HeapObject const *it);

#endif
