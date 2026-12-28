#include "base_string.h"

#include <stdarg.h>
#include <stdio.h>  /* vsnprintf only */
#include <string.h> /* memchr, memmem: the C library's are vectorized */

internal b32 is_space(u8 c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

String8 Str8C(char const *cstr) {
    usize len = 0;
    while (cstr[len])
        len++;
    return Str8((u8 *)cstr, len);
}

String8 Str8Range(u8 *first, u8 *opl) {
    Assert(opl >= first);
    return Str8(first, (usize)(opl - first));
}

String8 Str8Prefix(String8 s, usize n) {
    return Str8(s.str, Min(n, s.size));
}

String8 Str8PrefixUtf8(String8 s, usize n) {
    if (n >= s.size)
        return s;
    while (n && (s.str[n] & 0xc0) == 0x80)
        n--;
    return Str8Prefix(s, n);
}
String8 Str8Suffix(String8 s, usize n) {
    n = Min(n, s.size);
    return Str8(s.str + s.size - n, n);
}
String8 Str8Skip(String8 s, usize n) {
    n = Min(n, s.size);
    return Str8(s.str + n, s.size - n);
}
String8 Str8Chop(String8 s, usize n) {
    n = Min(n, s.size);
    return Str8(s.str, s.size - n);
}

String8 Str8Substr(String8 s, usize lo, usize hi) {
    lo = Min(lo, s.size);
    hi = Min(hi, s.size);
    if (hi <= lo)
        return Str8(s.str, 0);
    return Str8(s.str + lo, hi - lo);
}

String8 Str8Trim(String8 s) {
    while (s.size > 0 && is_space(s.str[0])) {
        s.str++;
        s.size--;
    }
    while (s.size > 0 && is_space(s.str[s.size - 1])) {
        s.size--;
    }
    return s;
}

usize Str8FindByte(String8 s, u8 byte) {
    if (!s.size)
        return STR8_NOT_FOUND;
    u8 const *at = (u8 const *)memchr(s.str, byte, s.size);
    return at ? (usize)(at - s.str) : STR8_NOT_FOUND;
}

usize Str8FindByteRev(String8 s, u8 byte) {
    for (usize i = s.size; i > 0; i--)
        if (s.str[i - 1] == byte)
            return i - 1;
    return STR8_NOT_FOUND;
}

usize Str8FindSubstr(String8 hay, String8 needle) {
    if (needle.size == 0)
        return 0;
    if (needle.size > hay.size)
        return STR8_NOT_FOUND;
    /* where the first byte is, then whether the rest follows */
    usize at = 0, limit = hay.size - needle.size;
    while (at <= limit) {
        u8 const *p = (u8 const *)memchr(hay.str + at, needle.str[0], limit - at + 1);
        if (!p)
            break;
        at = (usize)(p - hay.str);
        if (MemMatch(hay.str + at, needle.str, needle.size))
            return at;
        at++;
    }
    return STR8_NOT_FOUND;
}

b32 Str8Match(String8 a, String8 b) {
    return a.size == b.size && (!a.size || MemMatch(a.str, b.str, a.size));
}

u32 CodepointCells(u32 cp) {
    if (cp < 0x1100)
        return 1;
    return (cp <= 0x115f) ||                                                             /* Hangul jamo */
                   (cp >= 0x2e80 && cp <= 0x303e) ||                                     /* CJK radicals, punctuation */
                   (cp >= 0x3041 && cp <= 0x33ff) ||                                     /* kana, CJK symbols */
                   (cp >= 0x3400 && cp <= 0x4dbf) ||                                     /* CJK extension A */
                   (cp >= 0x4e00 && cp <= 0x9fff) ||                                     /* CJK */
                   (cp >= 0xa000 && cp <= 0xa4cf) ||                                     /* Yi */
                   (cp >= 0xac00 && cp <= 0xd7a3) ||                                     /* Hangul syllables */
                   (cp >= 0xf900 && cp <= 0xfaff) ||                                     /* CJK compatibility */
                   (cp >= 0xfe30 && cp <= 0xfe4f) ||                                     /* CJK compatibility forms */
                   (cp >= 0xff00 && cp <= 0xff60) ||                                     /* fullwidth forms */
                   (cp >= 0xffe0 && cp <= 0xffe6) || (cp >= 0x1f300 && cp <= 0x1f64f) || /* emoji */
                   (cp >= 0x1f900 && cp <= 0x1f9ff) || (cp >= 0x20000 && cp <= 0x3fffd)
               ? 2
               : 1; /* CJK extensions B on */
}

u32 Utf8Cells(u8 const *s, usize n) {
    u8 c = s[0];
    if (c < 0xe1 || n < 3)
        return 1; /* below U+1100 */
    if (c < 0xf0)
        return CodepointCells(((u32)(c & 0x0f) << 12) | ((u32)(s[1] & 0x3f) << 6) | (s[2] & 0x3f));
    if (n < 4)
        return 1;
    return CodepointCells(((u32)(c & 0x07) << 18) | ((u32)(s[1] & 0x3f) << 12) | ((u32)(s[2] & 0x3f) << 6) |
                          (s[3] & 0x3f));
}

b32 Str8HasPrefix(String8 s, String8 prefix) {
    return prefix.size <= s.size && (!prefix.size || MemMatch(s.str, prefix.str, prefix.size));
}

i32 Str8Cmp(String8 a, String8 b) {
    usize n = Min(a.size, b.size);
    i32 c = n ? MemCmp(a.str, b.str, n) : 0;
    if (c)
        return c;
    return (a.size > b.size) - (a.size < b.size);
}

/* Eight bytes at a time, mixed well enough that strings differing in one
 * letter land apart. */
u64 Str8Hash(String8 s) {
    u64 h = 0x9e3779b97f4a7c15ull ^ s.size;
    usize i = 0;
    for (; i + 8 <= s.size; i += 8) {
        u64 w;
        MemCopy(&w, s.str + i, 8);
        h = (h ^ w) * 0xff51afd7ed558ccdull;
        h ^= h >> 32;
    }
    u64 w = 0;
    for (usize k = 0; i + k < s.size; k++)
        w |= (u64)s.str[i + k] << (8 * k);
    h = (h ^ w) * 0xc4ceb9fe1a85ec53ull;
    return h ^ (h >> 29);
}

String8 Str8Eat(String8 *s, u8 sep) {
    usize at = Str8FindByte(*s, sep);
    String8 head;
    if (at == STR8_NOT_FOUND) {
        head = *s;
        *s = Str8(s->str + s->size, 0);
    } else {
        head = Str8Prefix(*s, at);
        *s = Str8Skip(*s, at + 1);
    }
    return head;
}

void Str8ListPush(Arena *arena, String8List *list, String8 str) {
    String8Node *node = PushStruct(arena, String8Node);
    node->string = str;
    SLLQueuePush(list->first, list->last, node);
    list->node_count++;
    list->total_size += str.size;
}

internal String8 str8_fv(Arena *arena, char const *fmt, va_list args) {
    if (!fmt)
        return Str8(0, 0);
    va_list copy;
    va_copy(copy, args);
    char probe[1];
    int need = vsnprintf(probe, sizeof(probe), fmt, copy);
    va_end(copy);
    Assert(need >= 0);
    u8 *buf = (u8 *)ArenaPushAligned(arena, (usize)need + 1, 1);
    vsnprintf((char *)buf, (usize)need + 1, fmt, args);
    return Str8(buf, (usize)need);
}

String8 Str8F(Arena *arena, char const *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    String8 s = str8_fv(arena, fmt, args);
    va_end(args);
    return s;
}

void Str8ListPushF(Arena *arena, String8List *list, char const *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    String8 s = str8_fv(arena, fmt, args);
    va_end(args);
    Str8ListPush(arena, list, s);
}

String8 Str8ListJoin(Arena *arena, String8List *list, String8 sep) {
    usize total = list->total_size;
    if (list->node_count > 1)
        total += sep.size * (list->node_count - 1);
    u8 *buf = (u8 *)ArenaPushAligned(arena, total + 1, 1);
    u8 *cur = buf;
    for (String8Node *n = list->first; n; n = n->next) {
        MemCopy(cur, n->string.str, n->string.size);
        cur += n->string.size;
        if (n->next && sep.size) {
            MemCopy(cur, sep.str, sep.size);
            cur += sep.size;
        }
    }
    *cur = 0;
    return Str8(buf, total);
}

String8 Str8Cat2(Arena *arena, String8 a, String8 b) {
    return Str8Cat3(arena, a, b, Str8(0, 0));
}

String8 Str8Cat3(Arena *arena, String8 a, String8 b, String8 c) {
    usize total = a.size + b.size + c.size;
    u8 *buf = (u8 *)ArenaPushAligned(arena, total + 1, 1);
    if (a.size)
        MemCopy(buf, a.str, a.size);
    if (b.size)
        MemCopy(buf + a.size, b.str, b.size);
    if (c.size)
        MemCopy(buf + a.size + b.size, c.str, c.size);
    buf[total] = 0;
    return Str8(buf, total);
}

String8 Str8Copy(Arena *arena, String8 s) {
    return Str8Cat3(arena, s, Str8(0, 0), Str8(0, 0));
}

char *Str8CStr(Arena *arena, String8 s) {
    return (char *)Str8Copy(arena, s).str;
}

String8 Str8PathJoin(Arena *arena, String8 a, String8 b) {
    if (a.size == 0)
        return Str8Copy(arena, b);
    if (b.size == 0)
        return Str8Copy(arena, a);
    if (a.str[a.size - 1] == '/')
        return Str8Cat2(arena, a, b);
    return Str8Cat3(arena, a, Str8Lit("/"), b);
}

String8 Str8PathDir(String8 path) {
    usize at = Str8FindByteRev(path, '/');
    return at == STR8_NOT_FOUND ? Str8(path.str, 0) : Str8Prefix(path, at);
}

String8 Str8PathBase(String8 path) {
    usize at = Str8FindByteRev(path, '/');
    return at == STR8_NOT_FOUND ? path : Str8Skip(path, at + 1);
}

String8 Str8PathResolve(Arena *arena, String8 dir, String8 rel) {
    String8 joined = dir.size ? Str8Cat3(arena, dir, Str8Lit("/"), rel) : Str8Copy(arena, rel);
    u8 *out = (u8 *)ArenaPushAligned(arena, joined.size + 1, 1);
    usize n = 0;
    while (joined.size) {
        String8 part = Str8Eat(&joined, '/');
        if (!part.size || Str8Match(part, Str8Lit(".")))
            continue;
        if (Str8Match(part, Str8Lit(".."))) {
            if (!n)
                return Str8(0, 0);
            while (n && out[n - 1] != '/')
                n--;
            if (n)
                n--;
            continue;
        }
        if (n)
            out[n++] = '/';
        MemCopy(out + n, part.str, part.size);
        n += part.size;
    }
    return Str8(out, n);
}

u64 Str8ToU64(String8 s, u32 base) {
    u64 result = 0;
    for (usize i = 0; i < s.size; i++) {
        u8 c = s.str[i];
        u64 digit;
        if (c >= '0' && c <= '9')
            digit = (u64)(c - '0');
        else if (c >= 'a' && c <= 'f')
            digit = (u64)(10 + c - 'a');
        else if (c >= 'A' && c <= 'F')
            digit = (u64)(10 + c - 'A');
        else
            break;
        if (digit >= base)
            break;
        result = result * base + digit;
    }
    return result;
}

i64 Str8ToI64(String8 s) {
    if (s.size > 0 && s.str[0] == '-')
        return -(i64)Str8ToU64(Str8Skip(s, 1), 10);
    return (i64)Str8ToU64(s, 10);
}

b32 Str8IsHex(String8 s) {
    for (usize i = 0; i < s.size; i++) {
        u8 c = s.str[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            return b_false;
    }
    return s.size > 0;
}

u8 *PutU64(u8 *p, u64 v) {
    u8 tmp[20];
    u32 n = 0;
    do {
        tmp[n++] = (u8)('0' + v % 10);
        v /= 10;
    } while (v);
    while (n)
        *p++ = tmp[--n];
    return p;
}

String8 Str8U64(Arena *arena, u64 v) {
    u8 buf[20];
    return Str8Copy(arena, Str8(buf, PutU64(buf, v) - buf));
}

u8 *PutBytes(u8 *p, String8 s) {
    if (s.size)
        MemCopy(p, s.str, s.size);
    return p + s.size;
}

String8 Str8Unescape(Arena *arena, String8 s) {
    u8 *out = PushArrayNoZero(arena, u8, s.size + 1);
    usize n = 0;
    for (usize i = 0; i < s.size; i++) {
        u8 c = s.str[i];
        if (c == '\\' && i + 1 < s.size) {
            u8 d = s.str[++i];
            c = d == 't' ? '\t' : d == 'n' ? '\n' : d == 'r' ? '\r' : d;
        }
        out[n++] = c;
    }
    out[n] = 0;
    return Str8(out, n);
}
