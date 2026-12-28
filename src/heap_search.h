/*
 * A search through all of the program's memory: a text, a number, bytes; or every text there is, how often it stands
 * there and what the copies cost.
 *
 * It reads on a little at each Search_Step, as long as whoever asks likes, and so is stopped by not being called again.
 * The program runs on meanwhile: what is found is of the moment its piece was read, and is read again before it is shown.
 * Nothing of what is searched for or found is written anywhere, nor said in `wrong`: there may be secrets among it.
 *
 * Read is what the program made: its anonymous memory, and of files' pages those it changed. Left out are a file's pages
 * as the file has them, memory shared with others, devices, and pages it reserved and never touched.
 */
#pragma once
#include "heap_memory.h"

typedef struct HeapSearch HeapSearch;

typedef enum {
    Search_Text,     /* `what` anywhere, as UTF-8 and as UTF-16 */
    Search_Number,   /* `what` as people write it (42, -7, 0xff, 2.5), at places aligned to its width. A whole number is
                      * looked for as an integer and as a float, one with a point or an exponent as a float only: the very
                      * one that is written, 0.3 and not 0.30000000000000004 */
    Search_Bytes,    /* `what` in hex, "de ad be ef" */
    Search_AllTexts, /* every text of min_letters or more: Search_Texts. Chance makes some, too, of what is no text: they
                      * stand there once, and so far behind */
    Search_SameText, /* where one of those stands (`same`): the whole text, not as a part of a longer one */
} SearchKind;

typedef enum { /* (of one place the first of these it can be is told) */
    As_Bytes,
    As_Utf8,
    As_Utf16, /* little-endian, as Java, .NET and JavaScript have it */
    As_I64,
    As_U64, /* unsigned: only what doesn't fit the signed one */
    As_F64,
    As_I32,
    As_U32,
    As_F32,
    As_I16,
    As_U16,
    As_I8,
    As_U8,
} SearchAs;

typedef struct {
    u64 addr;
    u32 len; /* bytes */
    SearchAs as;
} SearchHit;

typedef struct SearchText {
    String8 says; /* its beginning, as UTF-8 */
    b32 whole;    /* `says` is all of it */
    u64 letters, bytes;
    u64 count; /* how often it stands there */
    u64 cost;  /* what the copies take: all but one */
    u64 addr;  /* the first of them */
    u64 hash;
    SearchAs as;
    u32 whose;  /* SearchAsk.whose's answer for the first of them */
    b32 others; /* and for some it was another */
} SearchText;

typedef struct {
    SearchKind kind;
    String8 what;
    b32 any_case; /* Search_Text: A is a (Latin, Greek and Cyrillic letters) */
    u32 widths; /* Search_Number: in how many bytes, 1 | 2 | 4 | 8; 0: all. A small number in one byte is everywhere */
    u32 min_letters; /* Search_AllTexts; 0: 8. Never less than 4 */
    SearchText same; /* Search_SameText: from Search_Texts */
    /* Search_AllTexts: whose is the text at an address (a number below SEARCH_WHOSE)? Asked of each as it is found, mostly by
     * address; 0: nobody is asked */
    u32 (*whose)(void *whose_of, u64 addr);
    void *whose_of;
    u64 most_memory; /* 0: a quarter of what the machine has free, at most 256 MB */
} SearchAsk;

typedef struct {
    u64 done, all; /* how far it is, in bytes of addresses: most of them may be of nothing */
    u64 read;      /* so many bytes were read */
    u64 left_out;  /* files' pages as the file has them, shared memory, devices */
    u64 swapped; /* of a program attached to: only in swap, and left there, as reading would bring it back into its memory */
    b32 unseen; /* of a program attached to: which pages are there couldn't be seen, of all or of some, and those weren't read */
    u64 failed;     /* were to be read and couldn't be: gone since, or not to be read by anybody */
    u64 hits, kept; /* places found, and those of them Search_Hits can tell: the first ones */
    u64 texts;      /* Search_AllTexts: different ones it knows */
    b32 cut;   /* The memory it may take is full. Search_AllTexts: texts seen once only were forgotten, or new ones not
                     * taken up: counts may be too low, and `texts` is */
    b32 ended; /* all is read, or the program is gone */
    b32 gone;
} SearchState;

#define SEARCH_WHOSE 0x8000u

/* 0: `wrong` says why, without saying what was asked. The mappings needn't outlive the call, `mem` must */
HeapSearch *Search_Begin(Memory *mem, Mappings maps, SearchAsk ask, String8 *wrong);
/* reads on for at most about `ms`; true: at the end */
b32 Search_Step(HeapSearch *s, u32 ms);
SearchState Search_Now(HeapSearch *s);
/* the places found, by address: from the `skip`th on at most max. Returns how many */
u32 Search_Hits(HeapSearch *s, u64 skip, u32 max, SearchHit *out);
/* the texts so far, those whose copies cost most first, and of those without copies the longest: of the first SEARCH_LISTED */
#define SEARCH_LISTED (1u << 16)
u32 Search_Texts(HeapSearch *s, Arena *arena, u64 skip, u32 max, SearchText *out);
void Search_Release(HeapSearch *s);
