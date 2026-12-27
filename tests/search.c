/*
 * search made SEED ROUNDS          the search through memory (src/heap_search.h) on made-up memories, against the plain way
 *                                  of finding the same: a loop over every byte
 * search run ASK WHAT -- PROGRAM the same asked of a program that is started: text, anycase, number, bytes, texts
 */
#define _GNU_SOURCE
#include "heap_search.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

global u64 g_seed;
internal u64 rnd(u64 n) {
    g_seed ^= g_seed << 13, g_seed ^= g_seed >> 7, g_seed ^= g_seed << 17;
    return (g_seed * 0x2545f4914f6cdd1dull >> 11) % n;
}

/* a memory of a few regions, some of whose pages can't be read */
typedef struct {
    Memory memory;
    u64 lo[8];
    u32 size[8], count;
    u8 *bytes[8], *holes[8]; /* holes: a byte for each page */
} Made;

internal void made_read(Memory *mem, u64 const *addr, u8 *const *dst, u32 const *len, u32 *got, b32 *late, u32 count) {
    Made *m = (Made *)mem;
    for (u32 i = 0; i < count; i++) {
        got[i] = 0, late[i] = b_false;
        /* (on over regions that lie one behind the other, as the system does) */
        for (u32 r = 0; r < m->count; r++) {
            u64 at = addr[i] + got[i] - m->lo[r];
            while (got[i] < len[i] && at < m->size[r] && !m->holes[r][at / 4096])
                dst[i][got[i]++] = m->bytes[r][at++];
        }
    }
}

global u32 g_bad;
#define SAY(...)                                                                                                       \
    do {                                                                                                               \
        if (g_bad++ < 10)                                                                                              \
            printf("WRONG " __VA_ARGS__), printf("\n");                                                                \
    } while (0)

/* the bytes of a memory that hang together, one stretch after another */
typedef void Stretch(u8 const *p, u32 n, u64 addr, void *ctx);
internal void stretches(Made *m, Stretch *each, void *ctx) {
    u64 from = 0;
    u8 *all = malloc(MB(16));
    u32 n = 0;
    for (u32 r = 0; r < m->count; r++)
        for (u32 at = 0; at < m->size[r]; at += 4096) {
            if (m->holes[r][at / 4096])
                continue;
            if (from + n != m->lo[r] + at) {
                each(all, n, from, ctx);
                from = m->lo[r] + at, n = 0;
            }
            MemCopy(all + n, m->bytes[r] + at, 4096);
            n += 4096;
        }
    each(all, n, from, ctx);
    free(all);
}

typedef struct {
    u8 what[64];
    u32 len, align;
    b32 fold;
    u64 *at;
    u32 count;
} Plain;
internal void plain_find(u8 const *p, u32 n, u64 addr, void *ctx) {
    Plain *f = ctx;
    for (u32 i = 0; i + f->len <= n; i++) {
        if ((addr + i) % f->align)
            continue;
        u32 k = 0;
        while (k < f->len && (p[i + k] == f->what[k] || (f->fold && (p[i + k] | 32) == (f->what[k] | 32) &&
                                                         (p[i + k] | 32) >= 'a' && (p[i + k] | 32) <= 'z')))
            k++;
        if (k == f->len && f->count < 1u << 20)
            f->at[f->count++] = addr + i;
    }
}

/* the texts of ASCII, plainly: the alphabet of the made-up memory has no other letters of one byte */
typedef struct {
    String8 *texts;
    u32 count;
} Texts;
internal void plain_texts(u8 const *p, u32 n, u64 addr, void *ctx) {
    Unused(addr);
    Texts *t = ctx;
    for (u32 i = 0; i < n;) {
        u32 from = i;
        while (i < n && ((p[i] >= 0x20 && p[i] < 0x7f) || p[i] == '\t' || p[i] == '\n' || p[i] == '\r'))
            i++;
        if (i - from >= 5) {
            t->texts[t->count++] = Str8(malloc(i - from), i - from);
            MemCopy(t->texts[t->count - 1].str, p + from, i - from);
        }
        i++;
    }
}

internal HeapSearch *whole(Made *m, SearchAsk ask) {
    Mapping list[8];
    for (u32 r = 0; r < m->count; r++)
        list[r] = (Mapping){
            .lo = m->lo[r], .hi = m->lo[r] + m->size[r], .readable = b_true, .writable = b_true, .anonymous = b_true
        };
    Mappings maps = { list, m->count };
    String8 wrong;
    HeapSearch *s = Search_Begin(&m->memory, maps, ask, &wrong);
    if (!s) {
        SAY("asked: %.*s", Str8Expand(wrong));
        exit(1);
    }
    while (!Search_Step(s, 0))
        ;
    SearchState st = Search_Now(s);
    u64 all = 0, holes = 0;
    for (u32 r = 0; r < m->count; r++) {
        all += m->size[r];
        for (u32 k = 0; k < m->size[r] / 4096; k++)
            holes += m->holes[r][k] ? 4096 : 0;
    }
    if (st.read != all - holes || st.failed != holes || st.done != st.all || st.all != all)
        SAY("read %llu of %llu, failed %llu of %llu", (unsigned long long)st.read, (unsigned long long)all,
            (unsigned long long)st.failed, (unsigned long long)holes);
    return s;
}

internal void compare(Made *m, char const *name, SearchAsk ask, Plain *plain, SearchAs as) {
    plain->at = malloc(sizeof(u64) << 20);
    plain->count = 0;
    stretches(m, plain_find, plain);
    HeapSearch *s = whole(m, ask);
    SearchHit *hits = malloc(sizeof(SearchHit) << 20);
    u32 n = s ? Search_Hits(s, 0, 1u << 20, hits) : 0, k = 0;
    for (u32 i = 0; i < n; i++) {
        if (i && hits[i].addr <= hits[i - 1].addr && ask.kind != Search_Text)
            SAY("%s: not by address", name);
        if (hits[i].as != as)
            continue;
        if (k >= plain->count || hits[i].addr != plain->at[k] || hits[i].len != plain->len)
            SAY("%s: found at %llx, there at %llx", name, (unsigned long long)hits[i].addr,
                (unsigned long long)(k < plain->count ? plain->at[k] : 0));
        k++;
    }
    if (k != plain->count)
        SAY("%s: %u found of %u", name, k, plain->count);
    free(hits), free(plain->at);
    Search_Release(s);
}

internal int text_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    return Str8Cmp(*(String8 const *)a, *(String8 const *)b);
}

internal void round_made(void) {
    char const *const words[] = { "customer",
                                  "cust",
                                  "Session token",
                                  "omer",
                                  "aaaaaaaa",
                                  "CUSTOMER",
                                  "x",
                                  "a longer text, of more than thirty-two bytes, which isn't kept whole" };
    Made m = { { made_read, 0, 0 }, .count = 1 + (u32)rnd(4) };
    u64 lo = 0x10000;
    for (u32 r = 0; r < m.count; r++) {
        lo += rnd(2) * 4096 * (1 + rnd(5)); /* one right behind the other, or not */
        m.lo[r] = lo;
        m.size[r] = 4096 * (u32)(1 + rnd(rnd(3) ? 20 : 400));
        lo += m.size[r];
        m.bytes[r] = calloc(1, m.size[r]);
        m.holes[r] = calloc(1, m.size[r] / 4096);
        for (u32 k = 0; k < m.size[r] / 4096; k++)
            m.holes[r][k] = !rnd(12);
        b32 dense = !rnd(4);
        for (u32 at = 0; at < m.size[r];) {
            u8 *p = m.bytes[r] + at;
            u32 left = m.size[r] - at;
            char const *w = words[rnd(ArrayCount(words))];
            u32 n = (u32)strlen(w);
            u64 number = rnd(2) ? 4711 : (u64)-7;
            f64 f = 2.5;
            f32 g = 2.5f;
            switch (rnd(8)) {
            case 0:
            case 1:
                MemCopy(p, w, Min(n, left));
                break;
            case 2:
                for (u32 i = 0; i < n * 2 && i < left; i++)
                    p[i] = i & 1 ? 0 : (u8)w[i / 2];
                n *= 2;
                break;
            case 3:
                MemCopy(p, &number, Min(left, (u32)(1u << rnd(4)))), n = 8;
                break;
            case 4:
                rnd(2) ? MemCopy(p, &f, Min(left, 8u)) : MemCopy(p, &g, Min(left, 4u)), n = 8;
                break;
            case 5: /* noise, but for what would be letters of more than one byte */
                for (u32 i = 0; i < n && i < left; i++)
                    p[i] = i % 10 >= 8 || i < 2 || i + 2 >= n
                               ? 1
                               : (u8)rnd(0xc0); /* (never long enough to be Chinese by chance) */
                break;
            case 6:
                n = (u32)rnd(4096) * !dense;
                break;
            default:
                if (!rnd(200)) { /* one that goes over pieces */
                    n = (u32)rnd(300000);
                    for (u32 i = 0; i < n && i < left; i++)
                        p[i] = (u8)('a' + i % 26);
                }
            }
            at += n + (u32)rnd(dense ? 2 : 9);
        }
    }
    Plain p = { .align = 1 };
    char const *w = words[rnd(ArrayCount(words))];
    p.len = (u32)strlen(w);
    if (p.len < sizeof p.what) {
        MemCopy(p.what, w, p.len);
        compare(&m, "a text", (SearchAsk){ .kind = Search_Text, .what = Str8C(w) }, &p, As_Utf8);
        p.fold = b_true;
        compare(&m, "a text in any case", (SearchAsk){ .kind = Search_Text, .what = Str8C(w), .any_case = b_true }, &p,
                As_Utf8);
        p.fold = b_false;
    }
    if (p.len > 1 &&
        p.len < sizeof p.what / 2) { /* (one letter in UTF-16 is the same letter in UTF-8, and told as that) */
        for (u32 i = 0; i < p.len; i++)
            p.what[i * 2] = (u8)w[i], p.what[i * 2 + 1] = 0;
        p.len *= 2, p.align = 2;
        compare(&m, "a text in UTF-16", (SearchAsk){ .kind = Search_Text, .what = Str8C(w) }, &p, As_Utf16);
        p.fold = b_true;
        compare(&m, "one in any case", (SearchAsk){ .kind = Search_Text, .what = Str8C(w), .any_case = b_true }, &p,
                As_Utf16);
        p.fold = b_false;
    }
    i64 const seven = -7, many = 4711;
    f64 const half = 2.5;
    f32 const halff = 2.5f;
    for (u32 k = 0; k < 4; k++) {
        SearchAs const as[] = { As_I8, As_I16, As_I32, As_I64 };
        p = (Plain){ .len = 1u << k, .align = 1u << k };
        MemCopy(p.what, &seven, 8);
        compare(&m, "-7", (SearchAsk){ .kind = Search_Number, .what = Str8Lit("-7"), .widths = 1u << k }, &p, as[k]);
        MemCopy(p.what, &many, 8);
        if (k)
            compare(&m, "4711", (SearchAsk){ .kind = Search_Number, .what = Str8Lit("4711"), .widths = 1u << k }, &p,
                    as[k]);
    }
    p = (Plain){ .len = 8, .align = 8 };
    MemCopy(p.what, &half, 8);
    compare(&m, "2.5", (SearchAsk){ .kind = Search_Number, .what = Str8Lit("2.5") }, &p, As_F64);
    p = (Plain){ .len = 4, .align = 4 };
    MemCopy(p.what, &halff, 4);
    compare(&m, "2.5 in four", (SearchAsk){ .kind = Search_Number, .what = Str8Lit("2.5") }, &p, As_F32);
    p = (Plain){ .what = { 0, 'a', 'a' }, .len = 3, .align = 1 };
    compare(&m, "bytes", (SearchAsk){ .kind = Search_Bytes, .what = Str8Lit("00 6161") }, &p, As_Bytes);

    /* every text, how often, and where */
    Texts t = { malloc(sizeof(String8) << 20), 0 };
    stretches(&m, plain_texts, &t);
    Sort(t.texts, t.count, sizeof(String8), text_cmp, 0);
    Arena *arena = ArenaAlloc(GB(4));
    HeapSearch *s = whole(&m, (SearchAsk){ .kind = Search_AllTexts, .min_letters = 5 });
    SearchText *got = malloc(sizeof(SearchText) * SEARCH_LISTED);
    u32 n = Search_Texts(s, arena, 0, SEARCH_LISTED, got), known = 0;
    for (u32 i = 0; i < t.count;) {
        u32 k = i, at = 0;
        while (k < t.count && Str8Match(t.texts[k], t.texts[i]))
            k++;
        String8 says = Str8Prefix(t.texts[i], 256);
        while (at < n &&
               !(got[at].as == As_Utf8 && got[at].bytes == t.texts[i].size && got[at].hash == Str8Hash(t.texts[i])))
            at++;
        if (at == n)
            SAY("the text %.*s isn't told", Str8Expand(says));
        else if (got[at].count != k - i || got[at].cost != (u64)(k - i - 1) * t.texts[i].size ||
                 !Str8Match(got[at].says, says) || got[at].whole != (t.texts[i].size <= 256))
            SAY("the text %.*s: %llu of %u, `%.*s`", Str8Expand(says), (unsigned long long)got[at].count, k - i,
                Str8Expand(got[at].says));
        known++;
        i = k;
    }
    for (u32 i = 0; i < n; i++) {
        known -= got[i].as == As_Utf8;
        if (i && (got[i].cost > got[i - 1].cost || (got[i].cost == got[i - 1].cost && got[i].bytes > got[i - 1].bytes)))
            SAY("not the most costly first");
    }
    if (known)
        SAY("%d texts told that aren't there", -(i32)known);
    for (u32 k = 0; k < 3 && n; k++) {
        SearchText const *one = &got[k ? rnd(n) : 0];
        HeapSearch *places = whole(&m, (SearchAsk){ .kind = Search_SameText, .same = *one });
        SearchHit first;
        if (Search_Now(places).hits != one->count || Search_Hits(places, 0, 1, &first) != 1 ||
            first.addr != one->addr || first.len != one->bytes)
            SAY("%llu places of a text there is %llu times", (unsigned long long)Search_Now(places).hits,
                (unsigned long long)one->count);
        Search_Release(places);
    }
    Search_Release(s);
    ArenaRelease(arena);
    for (u32 i = 0; i < t.count; i++)
        free(t.texts[i].str);
    free(t.texts), free(got);
    for (u32 r = 0; r < m.count; r++)
        free(m.bytes[r]), free(m.holes[r]);
}

/* what is asked wrongly is said, and never repeated */
internal void asked(void) {
    struct {
        SearchKind kind;
        char const *what;
        u32 widths;
        b32 fine;
    } const asks[] = {
        { Search_Number, "hunter2", 0, 0 }, { Search_Number, "", 0, 0 },
        { Search_Number, "inf", 0, 0 },     { Search_Number, "4 2", 0, 0 },
        { Search_Number, "300", 1, 0 },     { Search_Number, "255", 1, 1 },
        { Search_Number, "-129", 1, 0 },    { Search_Number, "-128", 1, 1 },
        { Search_Number, "0x", 0, 0 },      { Search_Number, "0xff", 0, 1 },
        { Search_Number, "1e999", 0, 0 },   { Search_Number, "18446744073709551615", 0, 1 },
        { Search_Number, "1e-400", 0, 0 },  { Search_Number, "2.5", 2, 0 },
        { Search_Number, " 7 ", 0, 1 },     { Search_Number, "99999999999999999999", 0, 1 },
        { Search_Bytes, "hunter2", 0, 0 },  { Search_Bytes, "de a", 0, 0 },
        { Search_Bytes, "DEad bE", 0, 1 },  { Search_Bytes, " ", 0, 0 },
        { Search_Text, "", 0, 0 },          { Search_Text, "\xff\xfe", 0, 0 },
        { Search_Text, "\xc3\xa4", 0, 1 },  { Search_Number, "-0x10", 0, 1 },
    };
    Made m = { { made_read, 0, 0 }, .count = 0 };
    for (u32 i = 0; i < ArrayCount(asks); i++) {
        String8 wrong = { 0 };
        HeapSearch *s = Search_Begin(
            &m.memory, (Mappings){ 0 },
            (SearchAsk){ .kind = asks[i].kind, .what = Str8C(asks[i].what), .widths = asks[i].widths }, &wrong);
        if (!s != !asks[i].fine || !s != !!wrong.size || Str8FindSubstr(wrong, Str8Lit("hunter2")) != STR8_NOT_FOUND)
            SAY("asked `%s`: %.*s", asks[i].what, Str8Expand(wrong));
        Search_Release(s);
    }
}

/* letters of other alphabets, in both ways of writing them, and no text made of ASCII read as Chinese */
internal void letters(void) {
    char const *const says[] = {
        "\xc3\x84rger im B\xc3\xbcro", "\xd0\x9f\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82 \xd0\xbc\xd0\xb8\xd1\x80",
        "\xe6\x9c\xaa\xe7\x9f\xa5\xe3\x81\xae\xe3\x82\xa8\xe3\x83\xa9\xe3\x83\xbc\xe3\x81\xa7\xe3\x81\x99",
        "smile \xf0\x9f\x98\x80 and wave", "plain letters only",
        /* as letters of ASCII these are `0W0~0`, `n-N*N`, and much of them, as they lie in UTF-16 */
        "\xe3\x81\x99\xe3\x81\x90\xe3\x81\xab\xe5\x8f\x8d\xe6\x98\xa0\xe3\x81\x95\xe3\x82\x8c\xe3\x81\xbe\xe3\x81\x99",
        "\xe5\x85\xb6\xe4\xb8\xad\xe4\xb8\x80\xe4\xb8\xaa\xe5\x8c\x85\xe5\x90\xab\xe5\x8f\xa6\xe4\xb8\x80\xe4\xb8\xaa",
        "\xe6\x98\xbe\xe7\xa4\xba\xe5\x88\xb0\xe6\xad\xa4\xe5\xa4\x84\xe7\x9a\x84\xe8\xb7\xaf\xe5\xbe\x84",
        "\xe6\x9c\xaa\xe8\xaf\xb4\xe6\x98\x8e\xe5\x8d\x8f\xe8\xae\xae\xe7\x89\x88\xe6\x9c\xac\xe5\x8f\xb7"
    };
    u8 *bytes = calloc(1, 8192), hole[2] = { 0 };
    u32 at = 0;
    for (u32 k = 0; k < ArrayCount(says); k++) {
        at += (u32)strlen(strcpy((char *)bytes + at, says[k])) + 1;
        at += (at & 1) + 2; /* (a 0 before it, or the upper half of its length) */
        /* (in UTF-16 by hand) */
        for (u8 const *p = (u8 const *)says[k]; *p;) {
            u32 n = *p < 0x80 ? 1 : *p < 0xe0 ? 2 : *p < 0xf0 ? 3 : 4, c = n == 1 ? *p : *p & (0x7fu >> n);
            for (u32 i = 1; i < n; i++)
                c = c << 6 | (p[i] & 63);
            u32 units[2] = { c, 0 };
            if (c > 0xffff)
                units[0] = 0xd7c0 + (c >> 10), units[1] = 0xdc00 + (c & 0x3ff);
            for (u32 u = 0; u < 2 && units[u]; u++)
                bytes[at++] = (u8)units[u], bytes[at++] = (u8)(units[u] >> 8);
            p += n;
        }
        at += 2;
    }
    /* flags, each a byte: no text */
    MemSet(bytes + 4096, 1, 300);
    for (u32 i = 0; i < 300; i++)
        bytes[5000 + i] = i % 7 != 3;
    MemSet(bytes + 6000, 4, 100);
    Made m = { { made_read, 0, 0 }, .lo = { 0x1000 },   .size = { 8192 },
               .count = 1,          .bytes = { bytes }, .holes = { hole } };
    Arena *arena = ArenaAlloc(MB(64));
    HeapSearch *s = whole(&m, (SearchAsk){ .kind = Search_AllTexts });
    SearchText got[32];
    u32 n = Search_Texts(s, arena, 0, 32, got);
    for (u32 k = 0; k < ArrayCount(says); k++)
        for (u32 as = As_Utf8; as <= As_Utf16; as++) {
            u32 i = 0;
            while (i < n && !(got[i].as == (SearchAs)as && Str8Match(got[i].says, Str8C(says[k]))))
                i++;
            if (i == n)
                SAY("`%s` as %u isn't told", says[k], as);
        }
    if (n != 2 * ArrayCount(says))
        SAY("%u texts of %u", n, 2 * (u32)ArrayCount(says));
    Search_Release(s);
    s = whole(&m,
              (SearchAsk){ .kind = Search_Text, .what = Str8Lit("\xc3\xa4RGER IM b\xc3\x9cRO"), .any_case = b_true });
    if (Search_Now(s).hits != 2)
        SAY("in any case: %llu", (unsigned long long)Search_Now(s).hits);
    Search_Release(s);
    ArenaRelease(arena);
    free(bytes);
}

/* more texts than it may keep: those that stand there often are still told, and that it was too much */
internal void crowded(void) {
    u32 size = MB(48);
    u8 *bytes = calloc(1, size), *holes = calloc(1, size / 4096);
    u32 at = 0, n = 0, copies = 0;
    for (; at + 64 < size; n++) {
        at += 1 + (n % 5 ? (u32)sprintf((char *)bytes + at, "only once %u", n)
                         : (u32)sprintf((char *)bytes + at, "again and again"));
        copies += n % 5 == 0;
    }
    Made m = { { made_read, 0, 0 }, .lo = { 0x1000 },   .size = { size },
               .count = 1,          .bytes = { bytes }, .holes = { holes } };
    Arena *arena = ArenaAlloc(MB(64));
    HeapSearch *s = whole(&m, (SearchAsk){ .kind = Search_AllTexts, .most_memory = MB(8) });
    SearchText first = { 0 };
    Search_Texts(s, arena, 0, 1, &first);
    SearchState st = Search_Now(s);
    if (!st.cut || first.count > copies || first.count < copies - 2 ||
        !Str8Match(first.says, Str8Lit("again and again")))
        SAY("crowded: %llu of %u, `%.*s`, %llu texts, cut %u", (unsigned long long)first.count, copies,
            Str8Expand(first.says), (unsigned long long)st.texts, st.cut);
    Search_Release(s);
    ArenaRelease(arena);
    free(bytes), free(holes);
}

internal f64 now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (f64)t.tv_sec * 1e3 + (f64)t.tv_nsec / 1e6;
}

internal int of_program(Proc *p, char const *kind, char const *what) {
    Arena *arena = ArenaAlloc(GB(1));
    Memory *mem = Memory_Live(p);
    SearchAsk ask = { .kind = !strcmp(kind, "number")  ? Search_Number
                              : !strcmp(kind, "bytes") ? Search_Bytes
                              : !strcmp(kind, "texts") ? Search_AllTexts
                                                       : Search_Text,
                      .what = Str8C(what),
                      .any_case = !strcmp(kind, "anycase"),
                      .min_letters = (u32)atoi(what) };
    String8 wrong;
    f64 from = now_ms(), longest = 0;
    HeapSearch *s = Search_Begin(mem, Proc_Maps(p, arena), ask, &wrong);
    if (!s)
        return printf("%.*s\n", Str8Expand(wrong)), 1;
    u32 steps = 0;
    for (b32 end = b_false; !end; steps++) {
        f64 a = now_ms();
        end = Search_Step(s, 20);
        longest = Max(longest, now_ms() - a);
    }
    f64 took = now_ms() - from;
    SearchState st = Search_Now(s);
    printf("read %llu, left out %llu, failed %llu, all %llu, hits %llu, texts %llu, cut %u, gone %u\n",
           (unsigned long long)st.read, (unsigned long long)st.left_out, (unsigned long long)st.failed,
           (unsigned long long)st.all, (unsigned long long)st.hits, (unsigned long long)st.texts, st.cut, st.gone);
    SearchHit hits[20];
    u32 n = Search_Hits(s, 0, 20, hits);
    for (u32 i = 0; i < n; i++)
        printf("hit\t%llx\t%u\t%d\n", (unsigned long long)hits[i].addr, hits[i].len, hits[i].as);
    from = now_ms();
    SearchText texts[40];
    n = Search_Texts(s, arena, 0, 40, texts);
    f64 listed = now_ms() - from;
    for (u32 i = 0; i < n; i++) {
        printf("text\t%llu\t%llu\t%llu\t%d\t", (unsigned long long)texts[i].cost, (unsigned long long)texts[i].count,
               (unsigned long long)texts[i].bytes, texts[i].as);
        for (usize k = 0; k < Min(texts[i].says.size, 60u); k++)
            putchar(texts[i].says.str[k] < ' ' ? '.' : texts[i].says.str[k]);
        printf("\n");
    }
    fprintf(stderr, "%.0f ms in %u steps of 20, the longest %.1f; the list in %.1f\n", took, steps, longest, listed);
    Search_Release(s);
    Memory_Release(mem);
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 4 && !strcmp(argv[1], "made")) {
        asked();
        letters();
        crowded();
        u32 rounds = (u32)atoi(argv[3]);
        for (u32 i = 0; i < rounds && g_bad < 10; i++) {
            u64 seed = strtoull(argv[2], 0, 10) + i;
            u32 before = g_bad;
            g_seed = (seed + 1) * 0x9e3779b97f4a7c15ull;
            round_made();
            if (g_bad > before)
                printf("  (seed %llu: search made %llu 1)\n", (unsigned long long)seed, (unsigned long long)seed);
        }
        return printf(g_bad ? "search: wrong\n" : "search: %u made-up memories, all as found plainly\n", rounds),
               g_bad != 0;
    }
    Arena *arena = ArenaAlloc(GB(1));
    String8 error = { 0 };
    if (argc >= 6 && !strcmp(argv[1], "run") && !strcmp(argv[4], "--")) {
        String8 *pargv = PushArray(arena, String8, argc);
        for (int i = 5; i < argc; i++)
            pargv[i - 5] = Str8C(argv[i]);
        Proc *p = Proc_Start(pargv, (u32)(argc - 5), Str8(0, 0), Str8(0, 0), 1u << 18, arena, &error);
        if (!p || !Proc_Continue(p, &error))
            return printf("search: %.*s\n", Str8Expand(error)), 1;
        char const *wait = getenv("WAIT_MS");
        usleep((useconds_t)(wait ? atoi(wait) : 1000) * 1000);
        int bad = of_program(p, argv[2], argv[3]);
        Proc_Stop(p);
        return bad;
    }
    return printf("search made SEED ROUNDS | run ASK WHAT -- PROGRAM...\n"), 2;
}
