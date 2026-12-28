/*
 * The search through all of the program's memory (heap_search.h).
 *
 * The memory is read in pieces, one behind the other. What may go on in the next one (a text that reaches the end, the
 * beginning of what is looked for) is kept at the front of the buffer and looked at again with it. So nothing depends on
 * where the pieces end.
 */
#define _GNU_SOURCE
#include "heap_search.h"
#include "heap_rt.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum {
    PIECE = 128 << 10,
    LONGEST = 1 << 20, /* a longer text is told in parts of so much */
    ASKED_MOST = 64 << 10,
    BLOCK = 4096, /* what is looked for is looked for in so much at a time: its hits are sorted by address after each */
    PAGES = 4096, /* of so many the system is asked at once whether there is anything */
    SHARDS = 64,
    HEAD = 32,
    SAYS = 256,
    TOLD = (LONGEST + PIECE) / 8,
    KIND_HALF = 8,
    OTHERS = SEARCH_WHOSE,
};

typedef struct {
    u64 lo, hi, before;
    b32 file, ours; /* ours: without the pages' own word, it is taken for what the program made */
} Region;

typedef struct {
    u8 *bytes;
    u32 len, align;
    SearchAs as;
} Needle;

typedef struct {
    u64 hash, addr;
    u32 count, bytes, letters;
    u8 as, head_len;
    u16 whose; /* the first one's; OTHERS: some are another's */
    u8 head[HEAD];
} Entry;

/* where a text in UTF-16 stands */
typedef struct {
    u64 lo, hi;
} Told;

/* The texts are in SHARDS tables by their hash, each with its own share of the memory: what a full or a growing one costs is
 * then a small thing each time, and no step takes long */
typedef struct {
    Entry *items;
    u32 *index; /* 1 + the item's place; 0: free */
    u32 count, slots;
    b32 full;
} Shard;

struct HeapSearch {
    Arena *arena;
    Memory *mem;
    SearchKind kind;
    Region *regions;
    u32 region_count, region;
    u64 at; /* read next */
    /* which pages are there (/proc/PID/pagemap); fd < 0: not known */
    i32 pages_fd;
    /* A program somebody else started stays as it is: a page it never touched, read, takes a page table of it, and one in swap
     * comes back into its memory, which may be at its limit. So only what is known to be there is read */
    b32 careful;
    u64 page, pages_from;
    u32 pages_n;
    u64 *pages;
    /* the buffer: `have` bytes from the address `base` on; those before from8, from16 are done with */
    u8 *buf;
    u64 base;
    u32 have, from8, from16;
    SearchState state;
    /* what is looked for */
    Needle needles[8];
    u32 needle_count, longest;
    u32 *folded, folded_count; /* any case: its letters; the needles say only their length then */
    u8 begins8[256], begins16[256];
    u64 *hits; /* the address << 8 | as */
    u64 hits_most;
    /* texts */
    u32 (*whose)(void *whose_of, u64 addr);
    void *whose_of;
    u32 min_letters;
    u8 never[256]; /* the bytes no text has */
    u8 *kinds;     /* letter_kind of each letter of two bytes; KIND_HALF: half of one of four */
    Told *told;    /* the Chinese, Japanese and Korean ones not yet looked at as ASCII, too */
    u32 told_count, told_at;
    b32 zero16; /* a 0 stands before from16 */
    u8 *table;
    usize table_size;
    u32 shard_most, slots_most;
    Shard shards[SHARDS];
    u32 *order, order_count; /* the most costly ones, as they were at `order_at` */
    u64 order_at, changes;
    /* the one text */
    SearchText same;
    u8 *same_bytes;
    b32 same_known;
};

/* ---- letters ---- */

/* the letter at p; its length, 0: none; ~0: it may be one, but it goes on beyond the end */
internal u32 letter8(u8 const *p, u8 const *end, u32 *cp) {
    u32 c = p[0], n = c < 0x80 ? 1 : c >= 0xc2 && c < 0xe0 ? 2 : (c & 0xf0) == 0xe0 ? 3 : c >= 0xf0 && c < 0xf5 ? 4 : 0;
    if (n <= 1) {
        *cp = c;
        return n;
    }
    c &= 0x7fu >> n;
    for (u32 i = 1; i < n; i++) {
        if (p + i >= end)
            return ~0u;
        if ((p[i] & 0xc0) != 0x80)
            return 0;
        c = c << 6 | (p[i] & 0x3f);
    }
    *cp = c;
    return (n == 3 && (c < 0x800 || (c >= 0xd800 && c < 0xe000))) || (n == 4 && (c < 0x10000 || c > 0x10ffff)) ? 0 : n;
}

internal u32 letter16(u8 const *p, u8 const *end, u32 *cp) {
    if (p + 2 > end)
        return ~0u;
    u32 c = p[0] | (u32)p[1] << 8;
    *cp = c;
    if (c < 0xd800 || c >= 0xe000)
        return 2;
    if (c >= 0xdc00)
        return 0;
    if (p + 4 > end)
        return ~0u;
    u32 d = p[2] | (u32)p[3] << 8;
    *cp = 0x10000 + ((c - 0xd800) << 10) + (d - 0xdc00);
    return d >= 0xdc00 && d < 0xe000 ? 4 : 0;
}

internal u32 letter_put8(u8 *p, u32 c) {
    if (c < 0x80)
        return p[0] = (u8)c, 1;
    if (c < 0x800)
        return p[0] = (u8)(0xc0 | c >> 6), p[1] = (u8)(0x80 | (c & 63)), 2;
    if (c < 0x10000)
        return p[0] = (u8)(0xe0 | c >> 12), p[1] = (u8)(0x80 | (c >> 6 & 63)), p[2] = (u8)(0x80 | (c & 63)), 3;
    return p[0] = (u8)(0xf0 | c >> 18), p[1] = (u8)(0x80 | (c >> 12 & 63)), p[2] = (u8)(0x80 | (c >> 6 & 63)),
           p[3] = (u8)(0x80 | (c & 63)), 4;
}

internal u32 letter_put16(u8 *p, u32 c) {
    if (c < 0x10000)
        return p[0] = (u8)c, p[1] = (u8)(c >> 8), 2;
    u32 hi = 0xd800 + ((c - 0x10000) >> 10), lo = 0xdc00 + ((c - 0x10000) & 0x3ff);
    return p[0] = (u8)hi, p[1] = (u8)(hi >> 8), p[2] = (u8)lo, p[3] = (u8)(lo >> 8), 4;
}

/* the small letter of a large one, where both are as long in UTF-8 and in UTF-16 */
internal u32 letter_fold(u32 c) {
    if (c < 0x80)
        return c >= 'A' && c <= 'Z' ? c + 32 : c;
    if ((c >= 0xc0 && c <= 0xde && c != 0xd7) || (c >= 0x391 && c <= 0x3a9 && c != 0x3a2) || (c >= 0x410 && c <= 0x42f))
        return c + 32;
    return c >= 0x400 && c <= 0x40f ? c + 80 : c;
}

/* is it one a text is made of? */
internal b32 letter_shown(u32 c) {
    return c < 0x80 ? (c >= 0x20 && c != 0x7f) || c == '\t' || c == '\n' || c == '\r'
                    : c >= 0xa0 && (c & 0xfffe) != 0xfffe && !(c >= 0xe000 && c < 0xf900) &&
                          !(c >= 0xfdd0 && c < 0xfdf0) && c < 0xe0000;
}

/* Any two bytes are nearly always a letter in UTF-16, so a text there is one of letters that go together: 1 the alphabets,
 * 2 Chinese and Japanese, 4 Korean; 0: no letter */
internal u32 letter_kind(u32 c) {
    if (!letter_shown(c))
        return 0;
    if (c < 0x80 || (c >= 0x2010 && c < 0x2040) || c >= 0x10000)
        return 7;
    if (c < 0x2c00)
        return 1;
    if ((c >= 0x3000 && c < 0x3100) || (c >= 0x4e00 && c < 0xa000) || (c >= 0xff00 && c < 0xfff0))
        return 2 | (c < 0x3020 ? 4 : 0);
    return c >= 0xac00 && c < 0xd7a4 ? 4 : 0;
}

/* ---- the texts there are ---- */

internal u32 *shard_slot(Shard *sh, u64 hash, u32 bytes, u8 as) {
    u32 slot = (u32)(((hash & 0xffffffff) * sh->slots) >> 32);
    for (;; slot = slot + 1 == sh->slots ? 0 : slot + 1) {
        u32 k = sh->index[slot];
        if (!k)
            return &sh->index[slot];
        Entry const *e = &sh->items[k - 1];
        if (e->hash == hash && e->bytes == bytes && e->as == as)
            return &sh->index[slot];
    }
}

internal void shard_index(Shard *sh, u32 slots) {
    MemZero(sh->index, (usize)Max(slots, sh->slots) * sizeof(u32));
    sh->slots = slots;
    for (u32 i = 0; i < sh->count; i++)
        *shard_slot(sh, sh->items[i].hash, sh->items[i].bytes, sh->items[i].as) = i + 1;
}

internal void text_add(HeapSearch *s, u64 hash, u64 addr, u8 const *p, u32 len, u32 letters, SearchAs as) {
    Shard *sh = &s->shards[hash >> 58];
    u32 *slot = shard_slot(sh, hash, len, (u8)as);
    s->changes++;
    if (*slot) {
        Entry *e = &sh->items[*slot - 1];
        e->count += e->count != ~0u;
        if (s->whose && !(e->whose & OTHERS) && s->whose(s->whose_of, addr) != e->whose)
            e->whose |= OTHERS;
        return;
    }
    if (sh->count == s->shard_most && !sh->full) {
        /* no more room: those seen once make place, and what stands there often stays */
        u32 kept = 0;
        for (u32 i = 0; i < sh->count; i++)
            if (sh->items[i].count > 1)
                sh->items[kept++] = sh->items[i];
        s->state.texts -= sh->count - kept;
        sh->count = kept;
        shard_index(sh, sh->slots);
        sh->full = kept > s->shard_most - s->shard_most / 4;
        s->state.cut = b_true;
        slot = shard_slot(sh, hash, len, (u8)as);
    }
    if (sh->full && sh->count == s->shard_most)
        return;
    if (sh->count >= sh->slots - sh->slots / 3 && sh->slots < s->slots_most) {
        shard_index(sh, Min(sh->slots * 2, s->slots_most));
        slot = shard_slot(sh, hash, len, (u8)as);
    }
    Entry *e = &sh->items[sh->count++];
    *e = (Entry){ .hash = hash, .addr = addr, .count = 1, .bytes = len, .letters = letters, .as = (u8)as };
    e->whose = s->whose ? (u16)s->whose(s->whose_of, addr) : 0;
    e->head_len = (u8)Min(len, (u32)HEAD);
    MemCopy(e->head, p, e->head_len);
    *slot = sh->count;
    s->state.texts++;
}

internal void hit_add(HeapSearch *s, u64 addr, SearchAs as) {
    s->state.hits++;
    if (s->state.kept < s->hits_most)
        s->hits[s->state.kept++] = addr << 8 | (u64)as;
    else
        s->state.cut = b_true;
}

/* a text, whole */
internal void text_found(HeapSearch *s, u32 at, u32 len, u32 letters, SearchAs as) {
    u8 const *p = s->buf + at;
    if (letters < s->min_letters)
        return;
    if (s->kind == Search_AllTexts) {
        text_add(s, Str8Hash(Str8(p, len)), s->base + at, p, len, letters, as);
        return;
    }
    if (len != s->same.bytes || as != s->same.as || Str8Hash(Str8(p, len)) != s->same.hash)
        return;
    if (!s->same_known) {
        /* the one it was asked by has gone meanwhile: the first with its hash stands for it */
        MemCopy(s->same_bytes, p, len);
        s->same_known = b_true;
    }
    if (MemMatch(p, s->same_bytes, len))
        hit_add(s, s->base + at, as);
}

internal inline u64 word_at(u8 const *p) {
    u64 w;
    MemCopy(&w, p, 8);
    return w;
}

internal inline u32 unit_at(u8 const *p) {
    u16 u;
    MemCopy(&u, p, 2);
    return u;
}

/* Two letters of ASCII are a letter of UTF-16 too, a Chinese one mostly. (With a 0 as the second it is a Japanese one, and no
 * text of ASCII has a 0 at every other place) */
internal b32 pair_at(u8 const *p) {
    return p[0] >= 0x20 && p[0] < 0x7f && p[1] >= 0x20 && p[1] < 0x7f && !(p[1] == 0x30 && p[0] > 0x40);
}

/* What says that these are Chinese or Japanese letters, and not bytes of anything: many that are no pair_at, or a few kana, which
 * have two hundred numbers of 65536 */
typedef struct {
    u32 letters, sure, kana; /* all of them; and those that say it */
    b32 begun,
        ended; /* a 0 stands before it, and behind: then two that no ASCII has, and one in six, are enough, as all of it is one text */
} Cjk;

internal void cjk_add(Cjk *x, u32 kind, u32 c) {
    x->sure += kind && !(kind & 1) && (c & 0xff);
    x->kana += c > 0x3040 && c < 0x3100;
}

internal b32 cjk_is(Cjk const *x) {
    return x->sure >= 8 || x->kana >= 3 || (x->begun && x->ended && x->sure >= 2 && x->sure * 6 >= x->letters);
}

/* a text in UTF-16 that read as ASCII has letters as well (`0W0~0`): it is not told a second time as that */
internal void text16_found(HeapSearch *s, u32 at, u32 len, u32 letters, u32 kinds, u32 pairs, u32 rare, Cjk const *is) {
    if (rare * 2 > letters || (pairs * 2 > letters && !cjk_is(is)))
        return;
    if (!(kinds & 1) && cjk_is(is) && s->told_count < TOLD)
        s->told[s->told_count++] = (Told){ s->base + at, s->base + at + len };
    text_found(s, at, len, letters, As_Utf16);
}

internal void text8_found(HeapSearch *s, u32 at, u32 len, u32 letters) {
    u64 lo = s->base + at, hi = lo + len;
    while (s->told_at < s->told_count && s->told[s->told_at].hi + 1 < hi)
        s->told_at++;
    if (s->told_at < s->told_count && s->told[s->told_at].lo <= lo + 1)
        return;
    text_found(s, at, len, letters, As_Utf8);
}

/* The texts from from16 on. last: nothing follows what is there.
 *
 * Nearly every two bytes are a letter, so what is a text has to be told from what only looks like one:
 * - Its letters go together (letter_kind).
 * - Not half of them are rare: a byte twice (01 01 01...), a 0 and a letter of ASCII (UTF-16 that begins at an odd place, or the
 *   other byte first), or the Latin letters with rarer marks (00 01 is one), which in a text
 *   stand between others.
 * - Some letters of ASCII, two and two, look Chinese (pair_at). PAIRS of them one behind the other are a text of ASCII, unless
 *   there are enough Chinese ones round them that aren't such pairs; and PAIRS_MOST are it in any case */
internal void texts16(HeapSearch *s, b32 last) {
    enum {
        PAIRS = 4,
        PAIRS_MOST = 12,
        AHEAD = 40
    };
    u8 const *buf = s->buf, *end = buf + s->have;
    u32 i = s->from16 + (u32)((s->base + s->from16) & 1), have = s->have, min = Min(s->min_letters, 4u) * 2;
    u32 const start = i;
    while (i + 2 <= have) {
        while (i + min <= have && !s->kinds[unit_at(buf + i + min - 2)] && !pair_at(buf + i + min - 2))
            i += min;
        u32 from = i, letters = 0, kinds = 7, c = 0, n = 0, run = 0, pairs = 0, rare = 0;
        Cjk is = { .begun = from >= start + 2 ? !unit_at(buf + from - 2) : from == start && s->zero16 };
        b32 ascii = b_false;
        while (i + 2 <= have) {
            u32 kind = s->kinds[c = unit_at(buf + i)];
            n = 2;
            if (kind == KIND_HALF) {
                n = letter16(buf + i, end, &c);
                kind = n == ~0u || !n ? 0 : letter_kind(c);
            }
            b32 pair = n == 2 && pair_at(buf + i);
            if (!(kinds & kind) && !(pair && !cjk_is(&is)))
                break;
            kinds = kinds & kind ? kinds & kind : kinds;
            run = pair ? run + 1 : 0;
            pairs += pair;
            rare += !pair &&
                    ((c >= 0x100 && c < 0x250) || (n == 2 && ((c & 0xff) == c >> 8 || (c >= 0x250 && !(c & 0xff)))));
            if (!pair)
                cjk_add(&is, kind, c);
            i += n, letters++;
            if (run == PAIRS && !cjk_is(&is)) {
                /* what stands behind them? */
                u32 j = i;
                Cjk seen = is;
                while (j + 2 <= have && j - i < (PAIRS_MOST - PAIRS) * 2 && pair_at(buf + j))
                    j += 2;
                u32 to = j + AHEAD * 2;
                if (to > have && !last) {
                    s->from16 = from, s->zero16 = is.begun;
                    return;
                }
                for (; j + 2 <= Min(to, have); j += 2) {
                    u32 next = s->kinds[unit_at(buf + j)];
                    if (!(next & 7) || (next & 1))
                        break;
                    if (!pair_at(buf + j))
                        cjk_add(&seen, next, unit_at(buf + j));
                }
                seen.letters = letters + (j - i) / 2;
                seen.ended = j + 2 <= have ? !unit_at(buf + j) : last;
                ascii = !cjk_is(&seen) || !(kinds & 2);
                is = ascii ? is : seen;
            }
            ascii = ascii || run == PAIRS_MOST;
            if (ascii)
                break;
            if (i - from > LONGEST - 4) {
                text16_found(s, from, i - from, letters, kinds, pairs, rare, &is);
                from = i, letters = pairs = rare = 0, kinds = 7, is = (Cjk){ 0 };
            }
        }
        if (ascii) {
            u32 to = i - run * 2;
            if (to > from)
                text16_found(s, from, to - from, letters - run, kinds, pairs - run, rare, &is);
            /* past all of it, and past its last letter with the 0 behind it */
            while (i + 2 <= have && pair_at(buf + i))
                i += 2;
            if (i + 2 > have && !last) {
                s->from16 = i - PAIRS * 2, s->zero16 = b_false;
                return;
            }
            if (i + 2 <= have && !buf[i + 1])
                i += 2;
            continue;
        }
        if ((i + 2 > have || n == ~0u) && !last) {
            s->from16 = from, s->zero16 = is.begun;
            return;
        }
        is.letters = letters;
        is.ended = i + 2 <= have ? !unit_at(buf + i) : last;
        if (i > from)
            text16_found(s, from, i - from, letters, kinds, pairs, rare, &is);
        /* (a letter of another kind begins the next text) */
        if (i + 2 <= have && (i == from || !n || n == ~0u || !letter_kind(c)))
            i += 2;
    }
    s->zero16 = i >= start + 2 && i <= have && !unit_at(buf + i - 2);
    s->from16 = Min(i, have);
}

/* the texts from from8 on, up to `have`: as far as it is known what is UTF-16 */
internal void texts8(HeapSearch *s, u32 have, b32 last) {
    u64 const ones = 0x0101010101010101ull, tops = ones * 0x80;
    u8 const *buf = s->buf, *end = buf + have;
    u32 i = s->from8, min = s->min_letters;
    while (i < have) {
        /* a text of so many letters that begins here has this byte: if no text has it, the next one can only begin behind it */
        while (i + min <= have && s->never[buf[i + min - 1]])
            i += min;
        u32 from = i, letters = 0, c = 0, n = 0;
        while (i < have) {
            while (i + 8 <= have && i - from <= LONGEST - 16) {
                /* eight letters of ASCII at once, none of them below a space nor 0x7f */
                u64 w = word_at(buf + i);
                if ((w | (w - ones * 0x20) | (w + ones)) & tops)
                    break;
                i += 8, letters += 8;
            }
            if (i >= have)
                break;
            n = letter8(buf + i, end, &c);
            if (n == ~0u || !n || !letter_shown(c))
                break;
            i += n, letters++;
            if (i - from > LONGEST - 8) {
                /* (cut where it is told from its beginning only, so that copies are cut alike) */
                text8_found(s, from, i - from, letters);
                from = i, letters = 0;
            }
        }
        if ((i >= have || n == ~0u) && !last) {
            s->from8 = from;
            return;
        }
        if (i > from)
            text8_found(s, from, i - from, letters);
        i++;
    }
    s->from8 = have;
}

/* ---- what is looked for ---- */

/* whether the letters asked for stand at p, large or small */
internal b32 folded_at(HeapSearch *s, u8 const *p, u8 const *end, b32 wide) {
    for (u32 i = 0; i < s->folded_count; i++) {
        u32 c = 0, n = p < end ? (wide ? letter16 : letter8)(p, end, &c) : 0;
        if (!n || n == ~0u || letter_fold(c) != s->folded[i])
            return b_false;
        p += n;
    }
    return b_true;
}

/* one number in the places from `a` to `b` of the buffer, whose addresses are its width's */
#define NUMBER_IN(T)                                                                                                   \
    do {                                                                                                               \
        T want, has[64 / sizeof(T)];                                                                                   \
        MemCopy(&want, n->bytes, sizeof(T));                                                                           \
        for (; i + 64 <= b + sizeof(T) - 1 && i + 64 <= s->have; i += 64) {                                            \
            MemCopy(has, s->buf + i, 64);                                                                              \
            u32 any = 0;                                                                                               \
            for (u32 k = 0; k < ArrayCount(has); k++)                                                                  \
                any |= has[k] == want;                                                                                 \
            for (u32 k = 0; any && k < ArrayCount(has); k++)                                                           \
                if (has[k] == want)                                                                                    \
                    hit_add(s, s->base + i + k * sizeof(T), n->as);                                                    \
        }                                                                                                              \
        for (; i < b && i + sizeof(T) <= s->have; i += sizeof(T))                                                      \
            if (MemMatch(s->buf + i, n->bytes, sizeof(T)))                                                             \
                hit_add(s, s->base + i, n->as);                                                                        \
    } while (0)

internal void needle_in(HeapSearch *s, Needle const *n, u32 a, u32 b) {
    u32 i = a;
    if (n->align > 1)
        i += (u32)(-(s->base + a) & (n->align - 1));
    if (s->kind == Search_Number) {
        switch (n->len) {
        case 1:
            NUMBER_IN(u8);
            break;
        case 2:
            NUMBER_IN(u16);
            break;
        case 4:
            NUMBER_IN(u32);
            break;
        default:
            NUMBER_IN(u64);
            break;
        }
        return;
    }
    u8 const *end = s->buf + s->have;
    if (s->folded) {
        b32 wide = n->as == As_Utf16;
        u8 const *begins = wide ? s->begins16 : s->begins8;
        for (; i < b; i += n->align)
            if (begins[s->buf[i]] && i + n->len <= s->have && folded_at(s, s->buf + i, end, wide))
                hit_add(s, s->base + i, n->as);
        return;
    }
    while (i < b && i + n->len <= s->have) {
        u8 const *p = memmem(s->buf + i, Min(b - i + n->len - 1, s->have - i), n->bytes, n->len);
        if (!p)
            return;
        i = (u32)(p - s->buf);
        if (!((s->base + i) & (n->align - 1)))
            hit_add(s, s->base + i, n->as);
        i++;
    }
}

internal int hit_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = *(u64 const *)a, y = *(u64 const *)b;
    return x < y ? -1 : x > y;
}

internal void needles(HeapSearch *s, b32 last) {
    u32 to = last ? s->have : s->have >= s->longest ? s->have - s->longest + 1 : 0;
    for (u32 a = s->from8; a < to;) {
        u32 b = Min(a + BLOCK, to);
        u64 first = s->state.kept;
        for (u32 i = 0; i < s->needle_count; i++)
            needle_in(s, &s->needles[i], a, b);
        if (s->needle_count > 1 && s->state.kept > first + 1) {
            Sort(s->hits + first, s->state.kept - first, sizeof(u64), hit_cmp, 0);
            /* a place that can be read in more than one width is told as the widest */
            u64 kept = first + 1;
            for (u64 i = first + 1; i < s->state.kept; i++)
                if (s->hits[i] >> 8 != s->hits[kept - 1] >> 8)
                    s->hits[kept++] = s->hits[i];
            s->state.hits -= s->state.kept - kept;
            s->state.kept = kept;
        }
        a = b;
    }
    s->from8 = s->from16 = Max(s->from8, to);
}

/* ---- reading on ---- */

/* what is in the buffer is looked at, and what the next piece may go on with stays at its front */
internal void look(HeapSearch *s, b32 last) {
    if (s->needle_count) {
        needles(s, last);
    } else {
        texts16(s, last);
        texts8(s, last ? s->have : s->from16, last);
        /* those that texts8 is past are done with */
        u32 kept = 0;
        for (u32 i = 0; i < s->told_count; i++)
            if (s->told[i].hi > s->base + s->from8)
                s->told[kept++] = s->told[i];
        s->told_count = kept;
        s->told_at = 0;
    }
    u32 done = last ? s->have : Min(s->from8, s->from16);
    MemMove(s->buf, s->buf + done, s->have - done);
    s->base += done;
    s->have -= done;
    s->from8 -= Min(done, s->from8);
    s->from16 -= Min(done, s->from16);
}

typedef enum {
    Page_Read,
    Page_Nothing,
    Page_LeftOut,
    Page_Swapped,
    Page_Unseen
} PageIs;

/* what is taken for a page of which it isn't known whether it is there */
internal PageIs page_unknown(HeapSearch *s, Region const *r) {
    return s->careful ? Page_Unseen : r->ours ? Page_Read : Page_LeftOut;
}

internal PageIs page_is(HeapSearch *s, Region const *r, u64 addr) {
    if (s->pages_fd < 0)
        return page_unknown(s, r);
    if (addr < s->pages_from || addr >= s->pages_from + s->pages_n * s->page) {
        u64 n = Min((r->hi - addr + s->page - 1) / s->page, (u64)PAGES);
        isize got = pread(s->pages_fd, s->pages, n * 8, (off_t)(addr / s->page * 8));
        s->pages_from = addr;
        s->pages_n = got > 0 ? (u32)(got / 8) : 0;
        if (!s->pages_n) {
            if (s->careful) { /* (nor will the rest be seen: not asked again page by page) */
                close(s->pages_fd);
                s->pages_fd = -1;
            }
            return page_unknown(s, r);
        }
    }
    u64 page = s->pages[(addr - s->pages_from) / s->page];
    if (!(page >> 62)) /* neither there nor swapped out */
        return r->file ? Page_LeftOut : Page_Nothing;
    if (page >> 61 & 1)
        return Page_LeftOut; /* a file's page as it is in the file, or one that is shared */
    return s->careful && !(page >> 63) ? Page_Swapped : Page_Read;
}

b32 Search_Step(HeapSearch *s, u32 ms) {
    SearchState *st = &s->state;
    u64 until = OS_NowMs() + ms;
    if (!st->ended && s->mem->live && !Proc_Alive(s->mem->live))
        st->ended = st->gone = b_true;
    while (!st->ended) {
        if (s->region == s->region_count) {
            look(s, b_true);
            st->ended = b_true;
            break;
        }
        Region const *r = &s->regions[s->region];
        s->at = Max(s->at, r->lo);
        PageIs is = page_is(s, r, s->at);
        /* as far as the pages are alike: a piece of them, or all that are to be passed over */
        u64 to = Min(r->hi, (s->at / s->page + 1) * s->page);
        while (to < r->hi &&
               (is == Page_Read ? to - s->at < PIECE : s->pages_fd < 0 || to < s->pages_from + s->pages_n * s->page) &&
               page_is(s, r, to) == is)
            to = Min(r->hi, is != Page_Read && s->pages_fd < 0 ? r->hi : to + s->page);
        if (is != Page_Read) {
            st->left_out += is == Page_LeftOut ? to - s->at : 0;
            st->swapped += is == Page_Swapped ? to - s->at : 0;
            st->unseen |= is == Page_Unseen;
            s->at = to;
        } else {
            if (s->base + s->have != s->at) {
                look(s, b_true);
                s->base = s->at;
                s->have = s->from8 = s->from16 = 0;
                s->zero16 = b_true;
            }
            u32 len = (u32)Min(to - s->at, (u64)PIECE), got = 0;
            u8 *dst = s->buf + s->have;
            b32 late = b_false;
            s->mem->read(s->mem, &s->at, &dst, &len, &got, &late, 1);
            s->have += got;
            s->at += got;
            st->read += got;
            if (got < len) { /* the page it stopped at isn't to be had */
                u64 next = Min((s->at / s->page + 1) * s->page, r->hi);
                st->failed += next - s->at;
                s->at = next;
            }
            if (got)
                look(s, b_false);
        }
        st->done = r->before + (s->at - r->lo);
        s->region += s->at >= r->hi;
        if (OS_NowMs() >= until)
            break;
    }
    if (st->ended && !st->gone)
        st->done = st->all;
    return st->ended;
}

/* ---- what is asked ---- */

internal void needle_add(HeapSearch *s, void const *bytes, u32 len, u32 align, SearchAs as) {
    Needle *n = &s->needles[s->needle_count++];
    *n = (Needle){ PushArrayNoZero(s->arena, u8, len + 1), len, align, as };
    MemCopy(n->bytes, bytes, len);
    s->longest = Max(s->longest, len);
}

internal String8 ask_text(HeapSearch *s, String8 what, b32 any_case) {
    if (!what.size)
        return Str8Lit("nothing to look for");
    if (what.size > ASKED_MOST)
        return Str8Lit("too long: 64 KB at most");
    u8 *wide = PushArrayNoZero(s->arena, u8, what.size * 2);
    u32 *cps = PushArrayNoZero(s->arena, u32, what.size), count = 0, wide_len = 0;
    for (usize i = 0; i < what.size;) {
        u32 c, n = letter8(what.str + i, what.str + what.size, &c);
        if (!n || n == ~0u)
            return Str8Lit("no text in UTF-8");
        i += n;
        cps[count++] = letter_fold(c);
        wide_len += letter_put16(wide + wide_len, c);
    }
    needle_add(s, what.str, (u32)what.size, 1, As_Utf8);
    needle_add(s, wide, wide_len, 2, As_Utf16);
    if (!any_case)
        return Str8(0, 0);
    s->folded = cps;
    s->folded_count = count;
    for (u32 c = 0; c < 0x530; c++)
        if (letter_fold(c) == cps[0] || c == 0) {
            u8 b[4];
            u32 as = c ? c : cps[0];
            letter_put8(b, as), s->begins8[b[0]] = 1;
            letter_put16(b, as), s->begins16[b[0]] = 1;
        }
    return Str8(0, 0);
}

internal String8 ask_number(HeapSearch *s, String8 what, u32 widths) {
    String8 const no = Str8Lit("no number: 42, -7, 0xff or 2.5");
    String8 t = Str8Trim(what);
    char z[400];
    if (!t.size || t.size >= sizeof z)
        return no;
    MemCopy(z, t.str, t.size);
    z[t.size] = 0;
    char const *digits = z + (z[0] == '-' || z[0] == '+');
    b32 hex = digits[0] == '0' && (digits[1] | 32) == 'x', whole = b_true;
    if (!(digits[0] >= '0' && digits[0] <= '9') && digits[0] != '.')
        return no; /* (strtod would take "inf" and spaces) */
    for (char const *p = digits; *p; p++)
        whole &= hex || (*p >= '0' && *p <= '9');
    b32 zero = b_true; /* is it written as one? 1e-400 only becomes one */
    for (char const *p = digits; *p && (*p | 32) != 'e'; p++)
        zero &= *p == '0' || *p == '.';
    char *end;
    errno = 0;
    u64 u = strtoull(digits, &end, hex ? 16 : 10);
    b32 fits = whole && !*end && !errno;
    f64 v = strtod(z, 0);
    if (whole ? *end != 0 : (strtod(z, &end), *end || end == z || (v == 0 && !zero)))
        return no;
    b32 minus = z[0] == '-';
    widths = widths ? widths : 15;
    if (fits && !(minus && u > 1ull << 63)) {
        i64 i = (i64)(minus ? 0 - u : u);
        b32 is_signed = minus || i >= 0;
        SearchAs const as[4][2] = { { As_I8, As_U8 }, { As_I16, As_U16 }, { As_I32, As_U32 }, { As_I64, As_U64 } };
        for (u32 k = 0; k < 4; k++) {
            u32 bits = 8u << k;
            b32 fits_signed = is_signed && i >= INT64_MIN >> (64 - bits) && i <= INT64_MAX >> (64 - bits);
            b32 fits_unsigned = !minus && (bits == 64 || !(u >> bits));
            if ((widths & 1u << k) && (fits_signed || fits_unsigned))
                needle_add(s, &i, 1u << k, 1u << k, as[k][!fits_signed]);
        }
        if (!u && !minus) /* (0 as a float is the same bytes) */
            return s->needle_count ? Str8(0, 0) : no;
        /* as a float, if one is just that */
        if (fabs(v) >= 0x1p64 || (u64)fabs(v) != u)
            v = NAN;
    }
    f32 f = fabs(v) > 3.5e38 ? INFINITY : (f32)v;
    b32 exact = !fits || (f64)f == v;
    if ((widths & 8) && isfinite(v))
        needle_add(s, &v, 8, 8, As_F64);
    if ((widths & 4) && isfinite(f) && (f != 0 || v == 0) && exact)
        needle_add(s, &f, 4, 4, As_F32);
    return s->needle_count ? Str8(0, 0) : Str8Lit("no number of that width can be this one");
}

internal String8 ask_bytes(HeapSearch *s, String8 what) {
    String8 const no = Str8Lit("no bytes: two digits of hex for each, as in \"de ad be ef\"");
    u8 *b = PushArrayNoZero(s->arena, u8, what.size / 2 + 1);
    u32 n = 0;
    for (usize i = 0; i < what.size;) {
        if (what.str[i] == ' ' || what.str[i] == '\t' || what.str[i] == '\n') {
            i++;
            continue;
        }
        String8 two = Str8Substr(what, i, i + 2);
        u32 byte = 0;
        for (u32 k = 0; k < 2; k++) {
            u8 c = k < two.size ? two.str[k] : 0;
            if (!(c >= '0' && c <= '9') && !((c | 32) >= 'a' && (c | 32) <= 'f'))
                return no;
            byte = byte << 4 | (u32)(c <= '9' ? c - '0' : (c | 32) - 'a' + 10);
        }
        b[n++] = (u8)byte;
        i += 2;
    }
    if (!n || n > ASKED_MOST)
        return n ? Str8Lit("too long: 64 KB at most") : no;
    needle_add(s, b, n, 1, As_Bytes);
    return Str8(0, 0);
}

internal void letters_make(HeapSearch *s) {
    for (u32 c = 0; c < 256; c++)
        s->never[c] = c < 0x80 ? !letter_shown(c) : c == 0xc0 || c == 0xc1 || c > 0xf4;
    s->told = PushArrayNoZero(s->arena, Told, TOLD);
    s->kinds = PushArrayNoZero(s->arena, u8, 1 << 16);
    for (u32 c = 0; c < 1 << 16; c++)
        s->kinds[c] = (u8)(c >= 0xd800 && c < 0xe000 ? KIND_HALF : letter_kind(c));
}

HeapSearch *Search_Begin(Memory *mem, Mappings maps, SearchAsk ask, String8 *wrong) {
    u64 most = ask.most_memory ? ask.most_memory : Min((Rt_MemoryFree() ? Rt_MemoryFree() : GB(1)) / 4, MB(256));
    most = Max(most, MB(8));
    Arena *arena = ArenaAlloc(most + MB(8) + maps.count * sizeof(Region));
    HeapSearch *s = PushStruct(arena, HeapSearch);
    s->arena = arena;
    s->mem = mem;
    s->kind = ask.kind;
    s->whose = ask.whose;
    s->whose_of = ask.whose_of;
    s->pages_fd = -1;
    s->careful = mem->live && Proc_Attached(mem->live);
    String8 no = { 0 };
    switch (ask.kind) {
    case Search_Text:
        no = ask_text(s, ask.what, ask.any_case);
        break;
    case Search_Number:
        no = ask_number(s, ask.what, ask.widths);
        break;
    case Search_Bytes:
        no = ask_bytes(s, ask.what);
        break;
    case Search_AllTexts:
        s->min_letters = Max(ask.min_letters ? ask.min_letters : 8, 4u);
        break;
    case Search_SameText:
        s->same = ask.same;
        s->min_letters = (u32)ask.same.letters;
        if (!ask.same.bytes || ask.same.bytes > LONGEST || (ask.same.as != As_Utf8 && ask.same.as != As_Utf16))
            no = Str8Lit("no text that was found");
        break;
    }
    if (wrong)
        *wrong = no;
    if (no.size) {
        Search_Release(s);
        return 0;
    }
    /* where to look */
    s->page = (u64)sysconf(_SC_PAGESIZE);
    s->regions = PushArray(arena, Region, maps.count + 1);
    for (u32 i = 0; i < maps.count; i++) {
        Mapping const *m = &maps.maps[i];
        if (!m->readable || m->hi <= m->lo || Str8HasPrefix(m->path, Str8Lit("[v"))) /* (the system's own: [vdso]) */
            continue;
        if (Str8HasPrefix(m->path, Str8Lit("/dev/")) && !Str8HasPrefix(m->path, Str8Lit("/dev/zero")) &&
            !Str8HasPrefix(m->path, Str8Lit("/dev/shm/"))) {
            s->state.left_out += m->hi - m->lo;
            continue;
        }
        b32 file = !m->anonymous && m->path.size && m->path.str[0] == '/';
        s->regions[s->region_count++] = (Region){ m->lo, m->hi, s->state.all, file, m->writable || !file };
        s->state.all += m->hi - m->lo;
    }
    if (mem->live) {
        ArenaTemp t = ScratchGet(&arena, 1);
        s->pages_fd =
            open(Str8CStr(t.arena, Str8F(t.arena, "/proc/%d/pagemap", Proc_Pid(mem->live))), O_RDONLY | O_CLOEXEC);
        ScratchRelease(t);
        s->pages = PushArrayNoZero(arena, u64, PAGES);
    }
    s->buf = PushArrayNoZero(arena, u8, LONGEST + PIECE + 64);
    if (ask.kind == Search_AllTexts) {
        letters_make(s);
        /* (fresh memory from the system is zero, and isn't taken before it is used) */
        u64 each = (most - MB(2)) / SHARDS;
        s->shard_most = (u32)(each / (sizeof(Entry) + 6));
        s->slots_most = s->shard_most + s->shard_most / 2;
        usize one = (usize)s->shard_most * sizeof(Entry) + (usize)s->slots_most * sizeof(u32) + 64;
        one &= ~(usize)63;
        s->table_size = one * SHARDS;
        s->table = OS_MemReserve(s->table_size);
        OS_MemCommit(s->table, s->table_size);
        for (u32 i = 0; i < SHARDS; i++) {
            Shard *sh = &s->shards[i];
            sh->items = (Entry *)(s->table + one * i);
            sh->index = (u32 *)(sh->items + s->shard_most);
            sh->slots = Min(64u, s->slots_most);
        }
        s->order = PushArrayNoZero(arena, u32, SEARCH_LISTED);
        return s;
    }
    if (ask.kind == Search_SameText) {
        u32 len = (u32)ask.same.bytes, got = 0;
        b32 late;
        s->same_bytes = PushArrayNoZero(arena, u8, len);
        mem->read(mem, &ask.same.addr, &s->same_bytes, &len, &got, &late, 1);
        s->same_known = got == len && Str8Hash(Str8(s->same_bytes, len)) == ask.same.hash;
    }
    if (s->min_letters)
        letters_make(s);
    s->hits_most = (most - MB(4)) / sizeof(u64);
    s->hits = PushArrayNoZero(arena, u64, s->hits_most);
    return s;
}

void Search_Release(HeapSearch *s) {
    if (!s)
        return;
    if (s->pages_fd >= 0)
        close(s->pages_fd);
    if (s->table)
        OS_MemRelease(s->table, s->table_size);
    ArenaRelease(s->arena);
}

/* ---- what was found ---- */

SearchState Search_Now(HeapSearch *s) {
    return s->state;
}

u32 Search_Hits(HeapSearch *s, u64 skip, u32 max, SearchHit *out) {
    u32 n = 0;
    for (u64 i = skip; i < s->state.kept && n < max; i++) {
        SearchHit h = { s->hits[i] >> 8, (u32)s->same.bytes, (SearchAs)(s->hits[i] & 0xff) };
        for (u32 k = 0; k < s->needle_count; k++)
            if (s->needles[k].as == h.as)
                h.len = s->needles[k].len;
        out[n++] = h;
    }
    return n;
}

internal Entry *entry_of(HeapSearch *s, u32 which) {
    return &s->shards[which >> 26].items[which & ((1u << 26) - 1)];
}

/* below 0: a stands before b */
internal int entry_cmp(void const *a, void const *b, void *ctx) {
    Entry const *x = entry_of(ctx, *(u32 const *)a), *y = entry_of(ctx, *(u32 const *)b);
    u64 cx = (u64)(x->count - 1) * x->bytes, cy = (u64)(y->count - 1) * y->bytes;
    if (cx != cy)
        return cx > cy ? -1 : 1;
    if (x->bytes != y->bytes)
        return x->bytes > y->bytes ? -1 : 1;
    return x->addr < y->addr ? -1 : x->addr > y->addr;
}

/* the first `most` of them, in order: a heap with the last of those it has on top */
internal void order_make(HeapSearch *s, u32 most) {
    u32 *heap = s->order, n = 0;
    for (u32 sh = 0; sh < SHARDS; sh++)
        for (u32 i = 0; i < s->shards[sh].count; i++) {
            u32 which = sh << 26 | i, at;
            if (n < most) {
                for (at = n++; at && entry_cmp(&which, &heap[(at - 1) / 2], s) > 0; at = (at - 1) / 2)
                    heap[at] = heap[(at - 1) / 2];
            } else {
                if (entry_cmp(&which, &heap[0], s) >= 0)
                    continue;
                for (at = 0; at * 2 + 1 < n;) {
                    u32 kid = at * 2 + 1;
                    kid += kid + 1 < n && entry_cmp(&heap[kid + 1], &heap[kid], s) > 0;
                    if (entry_cmp(&heap[kid], &which, s) <= 0)
                        break;
                    heap[at] = heap[kid];
                    at = kid;
                }
            }
            heap[at] = which;
        }
    Sort(heap, n, sizeof(u32), entry_cmp, s);
    s->order_count = n;
    s->order_at = s->changes;
}

/* the beginning of a text's bytes, as UTF-8 */
internal String8 text_says(Arena *arena, u8 const *p, u32 len, b32 wide) {
    u8 const *end = p + len;
    u8 *out = PushArrayNoZero(arena, u8, SAYS + 4);
    u32 n = 0;
    while (p < end && n < SAYS) {
        u32 c, k = (wide ? letter16 : letter8)(p, end, &c);
        if (!k || k == ~0u)
            break;
        n += letter_put8(out + n, c);
        p += k;
    }
    return Str8(out, n);
}

u32 Search_Texts(HeapSearch *s, Arena *arena, u64 skip, u32 max, SearchText *out) {
    if (!s->order || skip >= SEARCH_LISTED || !max)
        return 0;
    u32 need = (u32)Min(skip + max, (u64)SEARCH_LISTED);
    if (s->order_at != s->changes || (s->order_count < need && s->order_count < s->state.texts))
        order_make(s, Min(Max(need * 2, 1024u), SEARCH_LISTED));
    u32 n = 0;
    u64 left = MB(16);
    for (u64 i = skip; i < Min(s->order_count, need); i++) {
        Entry const *e = entry_of(s, s->order[i]);
        SearchText *t = &out[n++];
        *t = (SearchText){ .letters = e->letters,
                           .bytes = e->bytes,
                           .count = e->count,
                           .cost = (u64)(e->count - 1) * e->bytes,
                           .addr = e->addr,
                           .hash = e->hash,
                           .as = (SearchAs)e->as,
                           .whose = e->whose & ~(u32)OTHERS,
                           .others = (e->whose & OTHERS) != 0 };
        /* only the first few bytes are kept here: the rest is read again, if it is still the same */
        ArenaTemp scratch = ScratchGet(&arena, 1);
        u8 const *p = e->head;
        u32 len = e->head_len;
        if (e->bytes > HEAD && e->bytes <= left) {
            u8 *now = PushArrayNoZero(scratch.arena, u8, e->bytes);
            u32 want = e->bytes, got = 0;
            b32 late;
            s->mem->read(s->mem, &e->addr, &now, &want, &got, &late, 1);
            left -= e->bytes;
            if (got == want && Str8Hash(Str8(now, want)) == e->hash)
                p = now, len = want;
        }
        t->says = text_says(arena, p, len, e->as == As_Utf16);
        u32 told = 0;
        for (usize k = 0; k < t->says.size; k++)
            told += (t->says.str[k] & 0xc0) != 0x80;
        t->whole = told == e->letters;
        ScratchRelease(scratch);
    }
    return n;
}
