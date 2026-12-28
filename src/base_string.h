#ifndef BASE_STRING_H
#define BASE_STRING_H

#include "base_types.h"
#include "base_arena.h"

/* Length-prefixed byte strings. Never assume a trailing NUL; use Str8CStr
 * at the OS boundary. */

typedef struct String8 String8;
typedef struct String8Node String8Node;
typedef struct String8List String8List;

struct String8 {
    u8 *str;
    usize size;
};

struct String8Node {
    String8Node *next;
    String8 string;
};

struct String8List {
    String8Node *first;
    String8Node *last;
    usize node_count;
    usize total_size;
};

#define Str8(p, n)     ((String8){ (u8 *)(p), (usize)(n) })
#define Str8Lit(s)     ((String8){ (u8 *)(s), sizeof(s) - 1 })
#define Str8Expand(s)  (int)(s).size, (char *)(s).str
#define STR8_NOT_FOUND (~(usize)0)

String8 Str8C(char const *cstr);
String8 Str8Range(u8 *first, u8 *opl);

/* slicing */
String8 Str8Prefix(String8 s, usize n);
String8 Str8PrefixUtf8(String8 s, usize n); /* n bytes at most, and no letter cut in two */
String8 Str8Suffix(String8 s, usize n);
String8 Str8Skip(String8 s, usize n);
String8 Str8Chop(String8 s, usize n);
String8 Str8Substr(String8 s, usize lo, usize hi);
String8 Str8Trim(String8 s);

/* search / compare */
usize Str8FindByte(String8 s, u8 byte);
usize Str8FindByteRev(String8 s, u8 byte);
usize Str8FindSubstr(String8 haystack, String8 needle);
b32 Str8Match(String8 a, String8 b);
b32 Str8HasPrefix(String8 s, String8 prefix);

/* how many cells of a grid of code a character takes: 2 for the wide ones
 * (CJK, Hangul, kana, fullwidth forms, most emoji), else 1 */
u32 CodepointCells(u32 cp);
/* the same for the character whose first byte is at s, n bytes from there to the end */
u32 Utf8Cells(u8 const *s, usize n);
i32 Str8Cmp(String8 a, String8 b); /* bytewise, shorter first on tie */
u64 Str8Hash(String8 s);           /* for tables in memory only: not the same on every machine */

/* tokenizing: pops up to (not including) `sep` from *s, consuming sep */
String8 Str8Eat(String8 *s, u8 sep);

/* building */
void Str8ListPush(Arena *arena, String8List *list, String8 str);
void Str8ListPushF(Arena *arena, String8List *list, char const *fmt, ...) __attribute__((format(printf, 3, 4)));
String8 Str8ListJoin(Arena *arena, String8List *list, String8 sep);
String8 Str8Cat2(Arena *arena, String8 a, String8 b);
String8 Str8Cat3(Arena *arena, String8 a, String8 b, String8 c);
String8 Str8Copy(Arena *arena, String8 s);
String8 Str8F(Arena *arena, char const *fmt, ...) __attribute__((format(printf, 2, 3)));
char *Str8CStr(Arena *arena, String8 s); /* NUL-terminated copy */

/* path helpers (always '/') */
String8 Str8PathJoin(Arena *arena, String8 a, String8 b);
String8 Str8PathDir(String8 path);  /* "" if no slash */
String8 Str8PathBase(String8 path); /* what follows the last slash; all of it if none */
/* dir/rel with . and .. worked out; empty if .. climbs above dir's start */
String8 Str8PathResolve(Arena *arena, String8 dir, String8 rel);
/* \t \n \r \\ (and \x for any other x) undone, as lopan's files write them; a copy, with a NUL after it */
String8 Str8Unescape(Arena *arena, String8 s);

/* raw writers for hot loops: write at p, return the new end. No checks;
 * caller sizes the buffer (U64 needs <= 20 bytes). */
u8 *PutU64(u8 *p, u64 v);
u8 *PutBytes(u8 *p, String8 s);
String8 Str8U64(Arena *arena, u64 v); /* v in decimal, as "%llu" writes it */

/* numeric conversions */
u64 Str8ToU64(String8 s, u32 base);
i64 Str8ToI64(String8 s);
b32 Str8IsHex(String8 s);

#endif /* BASE_STRING_H */
