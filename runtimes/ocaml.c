#define _GNU_SOURCE
#include "heap_rt.h"

#include <stdio.h>

/* ================================================================== */
/* OCaml 5                                                             */
/* ================================================================== */

/*
 * OCaml 5's major heap (runtime/shared_heap.c): small blocks in pools of
 * 4096 words, each mapped on its own (neighbours merge into one mapping),
 * a pool's blocks all of one size class; big blocks from malloc, with two
 * words (owner, next) before the header. A pool starts with
 *
 *   +0 next  +8 next_obj (its free list)  +16 owner  +24 sz (its size class)
 *
 * then its slots, after some words left over (wastage_sizeclass). A slot's
 * header is 0 when free; else tag (bits 0-7), colour (8-9), size in words
 * (10 up). A block whose colour is caml_global_heap_state.GARBAGE is dead,
 * not swept yet. The minor heaps (each domain's, where blocks are born) are
 * between caml_minor_heaps_start and caml_minor_heaps_end.
 */

#define OC_POOL_W    4096ull
#define OC_POOL      (OC_POOL_W * 8)
#define OC_POOL_HEAD 4
#define OC_CLASSES   32
#define OC_LIST      12

static unsigned int const oc_wsize[OC_CLASSES] = { 1,  2,  3,  4,  5,  6,  7,  8,  10, 12, 14, 16, 17, 19,  22,  25,
                                                   28, 32, 33, 37, 42, 47, 53, 59, 65, 73, 81, 89, 99, 108, 118, 128 };
static unsigned char const oc_wastage[OC_CLASSES] = { 0, 0,  0, 0,  2,  0, 4,  4,  2,  0, 4,  12, 12, 7,  0,  17,
                                                      4, 28, 0, 22, 18, 3, 11, 21, 62, 4, 42, 87, 33, 96, 80, 124 };

internal u64 oc_wosize(u64 hd) {
    return hd >> 10;
}

/* a header that fits a slot of class sz: the smallest class its block fits is sz */
internal b32 oc_fits(u64 hd, u32 sz) {
    if (!hd)
        return b_true;
    u64 whole = oc_wosize(hd) + 1;
    return whole <= oc_wsize[sz] && (sz == 0 || whole > oc_wsize[sz - 1]);
}

internal u64 oc_read_global(Proc *p, char const *name, u32 word) {
    u64 at = Proc_SymbolAddress(p, Str8C(name));
    b32 ok = b_false;
    return at ? Rt_ReadWord(p, at + word * 8, &ok) : 0;
}

#define OC_MINOR 0x100 /* a chunk's class: a piece of a minor heap, not a pool */

/* domain 0's minor heap, what is live in it (from young_ptr up to young_end, where it fills from):
 * all_domains[0].state, its young_ptr (+8) and young_end (+24). 0 if not found */
internal b32 oc_young(Proc *p, u64 *lo, u64 *hi) {
    u64 table = oc_read_global(p, "all_domains", 0);
    b32 ok = b_false;
    u64 state = table ? Rt_ReadWord(p, table + 8, &ok) : 0;
    if (!ok || !state)
        return b_false;
    u8 buf[32];
    u8 *dst = buf;
    u32 want = 32, got = 0;
    Proc_ReadMany(p, &state, &dst, &want, &got, 1);
    if (got != 32)
        return b_false;
    u64 ptr = GetLE(buf + 8, 8), start = GetLE(buf + 16, 8), end = GetLE(buf + 24, 8);
    if (!(start <= ptr && ptr <= end) || end - start > (1ull << 32))
        return b_false;
    *lo = ptr;
    *hi = end;
    return b_true;
}

/* the live part of the minor heap, in pieces: the blocks that start in each window of a pool's size,
 * the windows on fixed addresses (32 KB aligned). Blocks don't move while they are young and new ones
 * come below (the heap fills downward), so a piece keeps its address from one look to the next but
 * the lowest, the one being filled */
internal void oc_minor(Proc *p, u32 allocator, Arena *arena, Chunk **out, u32 *n, u32 *cap) {
    u64 lo, hi;
    if (!oc_young(p, &lo, &hi) || hi <= lo)
        return;
    u32 len = (u32)Min(hi - lo, (u64)(64 << 20));
    u8 *b = Rt_ReadBytes(p, arena, lo, len);
    if (!b)
        return;
    u64 piece = ~0ull, window = 0, at = 0;
    while (at + 8 <= len) {
        u64 hd = GetLE(b + at, 8), whole = (oc_wosize(hd) + 1) * 8;
        if (!hd || at + whole > len)
            break; /* not a block: the walk ends here (half written, or not OCaml's) */
        u64 w = (lo + at) & ~(OC_POOL - 1);
        if (piece != ~0ull && w != window) {
            if (*n == *cap) {
                Chunk *grown = PushArrayNoZero(arena, Chunk, *cap * 2);
                MemCopy(grown, *out, *n * sizeof(Chunk));
                *out = grown;
                *cap *= 2;
            }
            (*out)[(*n)++] = (Chunk){ lo + piece, at - piece, BORN_BEFORE, 0, (u16)allocator, OC_MINOR, 0 };
            piece = ~0ull;
        }
        if (piece == ~0ull) {
            piece = at;
            window = w;
        }
        at += whole;
        if (at + 8 > len || at >= len) {
            if (*n == *cap) {
                Chunk *grown = PushArrayNoZero(arena, Chunk, *cap * 2);
                MemCopy(grown, *out, *n * sizeof(Chunk));
                *out = grown;
                *cap *= 2;
            }
            (*out)[(*n)++] = (Chunk){ lo + piece, at - piece, BORN_BEFORE, 0, (u16)allocator, OC_MINOR, 0 };
            piece = ~0ull;
        }
    }
    if (piece != ~0ull && *n < *cap) /* the walk stopped short: what it had */
        (*out)[(*n)++] = (Chunk){ lo + piece, at - piece, BORN_BEFORE, 0, (u16)allocator, OC_MINOR, 0 };
}

internal Chunk *ocaml_walk(Proc *p, Mappings maps, u32 allocator, Arena *arena, u32 *count) {
    u64 young_lo = oc_read_global(p, "caml_minor_heaps_start", 0);
    u64 young_hi = oc_read_global(p, "caml_minor_heaps_end", 0);
    u32 cap = 1024, n = 0;
    Chunk *out = PushArrayNoZero(arena, Chunk, cap);
    oc_minor(p, allocator, arena, &out, &n, &cap);
    enum {
        BATCH = 512
    };
    u64 src[BATCH];
    u8 heads[BATCH][32];
    u8 *dst[BATCH];
    u32 want[BATCH], got[BATCH];
    for (u32 i = 0; i < maps.count; i++) {
        Mapping *m = &maps.maps[i];
        if (!m->anonymous || !m->readable || !m->writable || m->hi - m->lo < OC_POOL || m->hi - m->lo > (1ull << 34))
            continue;
        if (young_hi > young_lo && m->lo < young_hi && m->hi > young_lo)
            continue; /* the minor heaps */
        for (u64 page = m->lo; page + OC_POOL <= m->hi;) {
            u32 k = 0;
            for (u64 at = page; at + OC_POOL <= m->hi && k < BATCH; at += 4096, k++) {
                src[k] = at;
                dst[k] = heads[k];
                want[k] = 32;
                got[k] = 0;
            }
            if (!k)
                break;
            Proc_ReadMany(p, src, dst, want, got, k);
            u64 next = page + (u64)k * 4096;
            for (u32 j = 0; j < k; j++) {
                if (src[j] < page || got[j] != 32)
                    continue;
                u64 base = src[j], nx = GetLE(heads[j], 8), next_obj = GetLE(heads[j] + 8, 8);
                u64 sz = GetLE(heads[j] + 24, 4); /* a sizeclass: an unsigned int, then padding */
                if (sz >= OC_CLASSES || (nx & 4095))
                    continue;
                u64 first = base + (OC_POOL_HEAD + oc_wastage[sz]) * 8, slot = oc_wsize[sz] * 8ull;
                if (next_obj && (next_obj < first || next_obj >= base + OC_POOL || (next_obj - first) % slot))
                    continue;
                /* its first two slots must be of its class (or free) */
                u64 hs[2] = { first, first + slot };
                u8 hb[2][8];
                u8 *hd[2] = { hb[0], hb[1] };
                u32 hw[2] = { 8, 8 }, hg[2] = { 0, 0 };
                Proc_ReadMany(p, hs, hd, hw, hg, 2);
                if (hg[0] != 8 || hg[1] != 8 || !oc_fits(GetLE(hb[0], 8), (u32)sz) ||
                    !oc_fits(GetLE(hb[1], 8), (u32)sz))
                    continue;
                if (!GetLE(hb[0], 8) && !GetLE(hb[1], 8) && !next_obj)
                    continue; /* nothing to tell it from zeroes */
                if (n == cap) {
                    Chunk *grown = PushArrayNoZero(arena, Chunk, cap * 2);
                    MemCopy(grown, out, n * sizeof(Chunk));
                    out = grown;
                    cap *= 2;
                }
                out[n++] = (Chunk){ base, OC_POOL, BORN_BEFORE, 0, (u16)allocator, (u16)(sz + 1), 0 };
                page = base + OC_POOL;
                if (page > next)
                    next = page;
            }
            page = next;
        }
    }
    *count = n;
    return out;
}

typedef struct {
    Proc *p;
    Arena *arena;
    Mappings maps;
    RtCache names; /* a closure's code or a custom block's ops -> its name (String8 *) */
    u64 garbage;   /* the colour of the dead, not swept yet */
} OcCtx;

/* a block's kind, short: "String", "Closure camlFoo.bar_12", "Custom _bigarr02", "tag 0, 3 fields" */
internal String8 oc_kind(OcCtx *c, u64 hd, u8 const *fields, u32 have) {
    u32 tag = (u32)(hd & 0xff);
    u64 wo = oc_wosize(hd);
    switch (tag) {
    case 252:
        return Str8Lit("String");
    case 253:
        return Str8Lit("Double");
    case 254:
        return Str8Lit("Float array");
    case 251:
        return Str8Lit("Abstract");
    case 250:
        return Str8Lit("Forward");
    case 249:
        return Str8Lit("Infix");
    case 248:
        return Str8Lit("Object");
    case 246:
        return Str8Lit("Lazy");
    case 245:
        return Str8Lit("Continuation");
    case 244:
        return Str8Lit("Lazy (forcing)");
    case 247:
    case 255: {
        u64 key = have >= 8 ? GetLE(fields, 8) : 0;
        String8 what = tag == 247 ? Str8Lit("Closure") : Str8Lit("Custom");
        if (!key)
            return what;
        b32 found;
        u64 *slot = Rt_CacheSlot(&c->names, key, &found);
        String8 name = Str8(0, 0);
        if (found && *slot)
            name = *(String8 *)*slot;
        else if (!found) {
            if (tag == 247) {
                Symbol sym = Proc_Symbol(c->p, c->maps, key + 1, c->arena);
                name = sym.name;
            } else {
                b32 ok;
                u64 ident = Rt_ReadWord(c->p, key, &ok);
                if (ok && ident)
                    name = Rt_ReadCStr(c->p, c->arena, ident, 64);
            }
            if (slot) {
                String8 *kept = PushStruct(c->arena, String8);
                *kept = name;
                *slot = name.size ? (u64)kept : 0;
            }
        }
        return name.size ? Str8F(c->arena, "%.*s %.*s", Str8Expand(what), Str8Expand(name)) : what;
    }
    }
    return Str8F(c->arena, "tag %u, %llu field%s", tag, (unsigned long long)wo, wo == 1 ? "" : "s");
}

/* a line on a block: its kind, and a string's text or a double's value */
internal String8 oc_line(OcCtx *c, u32 at, u64 hd, u8 const *fields, u32 have, String8 kind) {
    u32 tag = (u32)(hd & 0xff);
    u64 bytes = oc_wosize(hd) * 8;
    if (tag == 252 && bytes && have >= bytes) {
        u64 len = bytes - 1 - fields[bytes - 1];
        Out o = OutMake();
        for (u64 i = 0; i < len && i < 40; i++) {
            u8 ch = fields[i];
            OutStr(&o, ch >= 32 && ch < 127 && ch != '"' && ch != '\\' ? Str8(&fields[i], 1) : Str8Lit("."));
        }
        String8 line =
            Str8F(c->arena, "+%04x  String \"%.*s\"%s", at, Str8Expand(OutString(&o)), len > 40 ? "..." : "");
        OutRelease(&o);
        return line;
    }
    if (tag == 253 && have >= 8) {
        f64 v;
        u64 raw = GetLE(fields, 8);
        MemCopy(&v, &raw, 8);
        return Str8F(c->arena, "+%04x  Double %g", at, v);
    }
    return Str8F(c->arena, "+%04x  %.*s", at, Str8Expand(kind));
}

internal void ocaml_describe(Proc *p, Chunk const *chunks, u8 *const *bytes, u32 const *got, u32 n, Arena *arena,
                             Described *out) {
    OcCtx c = { p, arena, Proc_Maps(p, arena), Rt_CacheMake(arena, 4096),
                oc_read_global(p, "caml_global_heap_state", 2) };
    for (u32 i = 0; i < n; i++) {
        Chunk const *ch = &chunks[i];
        u8 const *b = bytes[i];
        if (ch->cls == OC_MINOR) {
            /* a piece of the minor heap: its blocks one after another */
            RtTally tally[64];
            u32 tallies = 0, blocks = 0, listed = 0;
            Out lines = OutMake();
            for (u32 at = 0; at + 8 <= got[i];) {
                u64 hd = GetLE(b + at, 8), whole = (oc_wosize(hd) + 1) * 8;
                if (!hd || at + whole > ch->size)
                    break;
                u32 have = (u32)Min(whole - 8, (u64)(got[i] > at + 8 ? got[i] - at - 8 : 0));
                String8 kind = oc_kind(&c, hd, b + at + 8, have);
                blocks++;
                Rt_TallyAdd(tally, &tallies, 64, kind);
                if (listed < OC_LIST) {
                    OutStr(&lines, oc_line(&c, at, hd, b + at + 8, have, kind));
                    OutStr(&lines, Str8Lit("\n"));
                    listed++;
                }
                at += (u32)whole;
            }
            Rt_TallySort(tally, tallies);
            Out head = OutMake();
            OutF(&head, "young: %u blocks%s, not collected yet\n", blocks,
                 got[i] < ch->size ? " in what was read" : "");
            for (u32 k = 0; k < tallies && k < 4; k++)
                OutF(&head, "  %.*s x%u\n", Str8Expand(tally[k].name), tally[k].count);
            out[i].lines = Str8Cat2(arena, OutString(&head), OutString(&lines));
            out[i].no_bytes = blocks > 0;
            out[i].kind =
                tallies ? Str8F(arena, "young: %.*s x%u", Str8Expand(tally[0].name), tally[0].count) : Str8Lit("young");
            OutRelease(&head);
            OutRelease(&lines);
        } else if (ch->cls) {
            /* a pool: its slots */
            u32 sz = ch->cls - 1u;
            if (sz >= OC_CLASSES || got[i] < OC_POOL)
                continue;
            u32 slot = oc_wsize[sz] * 8, first = (OC_POOL_HEAD + oc_wastage[sz]) * 8;
            RtTally tally[64];
            u32 tallies = 0, live = 0, free = 0, dead = 0, listed = 0;
            Out lines = OutMake();
            for (u32 at = first; at + slot <= OC_POOL; at += slot) {
                u64 hd = GetLE(b + at, 8);
                if (!hd) {
                    free++;
                    continue;
                }
                if (c.garbage && (hd & (3ull << 8)) == c.garbage) {
                    dead++;
                    continue;
                }
                live++;
                String8 kind = oc_kind(&c, hd, b + at + 8, slot - 8);
                Rt_TallyAdd(tally, &tallies, 64, kind);
                if (listed < OC_LIST) {
                    OutStr(&lines, oc_line(&c, at, hd, b + at + 8, slot - 8, kind));
                    OutStr(&lines, Str8Lit("\n"));
                    listed++;
                }
            }
            Rt_TallySort(tally, tallies);
            Out head = OutMake();
            OutF(&head, "a pool of %u-word blocks: %u live, %u free", oc_wsize[sz], live, free);
            if (dead)
                OutF(&head, ", %u dead (not swept yet)", dead);
            OutStr(&head, Str8Lit("\n"));
            for (u32 k = 0; k < tallies && k < 4; k++)
                OutF(&head, "  %.*s x%u\n", Str8Expand(tally[k].name), tally[k].count);
            out[i].lines = Str8Cat2(arena, OutString(&head), OutString(&lines));
            out[i].no_bytes = live > 0;
            out[i].kind = tallies ? Str8F(arena, "%.*s x%u", Str8Expand(tally[0].name), tally[0].count)
                                  : Str8F(arena, "a pool of %u-word blocks, empty", oc_wsize[sz]);
            OutRelease(&head);
            OutRelease(&lines);
        } else if (got[i] >= 24 && ch->size >= 24) {
            /* one of malloc's: a big block, if two words and a header that fits it come first */
            u64 hd = GetLE(b + 16, 8);
            u64 whole = (oc_wosize(hd) + 1) * 8 + 16;
            if (!hd || oc_wosize(hd) <= 128 || whole > ch->size || whole + 64 < ch->size)
                continue;
            String8 kind = oc_kind(&c, hd, b + 24, got[i] - 24);
            out[i].kind = Str8F(arena, "OCaml %.*s", Str8Expand(kind));
            out[i].lines = Str8F(arena, "%.*s\n",
                                 Str8Expand(oc_line(&c, 16, hd, b + 24, got[i] - 24,
                                                    Str8F(arena, "a big OCaml block: %.*s", Str8Expand(kind)))));
        }
    }
}

/* ---- fields, for a page: each block's header and fields, said by its tag ---- */

typedef struct {
    ChunkField *items;
    u32 count, cap;
    u64 *ptr; /* a field's value, if it may be a pointer to a block (said once their headers are read) */
} OcFields;

internal void oc_add(OcFields *f, Arena *arena, u64 off, u32 len, String8 note, u64 ptr) {
    if (f->count == f->cap) {
        u32 cap = f->cap ? f->cap * 2 : 256;
        ChunkField *items = PushArrayNoZero(arena, ChunkField, cap);
        u64 *ptrs = PushArrayNoZero(arena, u64, cap);
        MemCopy(items, f->items, f->count * sizeof(ChunkField));
        MemCopy(ptrs, f->ptr, f->count * sizeof(u64));
        f->items = items;
        f->ptr = ptrs;
        f->cap = cap;
    }
    f->items[f->count] = (ChunkField){ off, len, note };
    f->ptr[f->count++] = ptr;
}

/* a field's value: an immediate (its int), or 0x.. to be said once read (ptr set) */
internal String8 oc_value(Arena *arena, u64 v, u64 *ptr) {
    *ptr = 0;
    if (v & 1) {
        i64 n = (i64)v >> 1;
        if (n == 0)
            return Str8Lit("int 0 (or false, [], None, (), a first constant constructor)");
        if (n == 1)
            return Str8Lit("int 1 (or true, a second constant constructor)");
        if (n >= 32 && n < 127)
            return Str8F(arena, "int %lld (or '%c')", (long long)n, (char)n);
        return Str8F(arena, "int %lld", (long long)n);
    }
    if (!v)
        return Str8Lit("0 (no value)");
    *ptr = v;
    return Str8F(arena, "-> 0x%llx", (unsigned long long)v);
}

/* the block whose header is at `at` (from the chunk's start; bytes from base): its header and the fields
 * of it that are in [from, to) */
internal void oc_block_fields(OcCtx *c, OcFields *f, u8 const *bytes, u32 got, u64 base, u64 at, u64 hd, u64 from,
                              u64 to) {
    Arena *arena = c->arena;
    u32 tag = (u32)(hd & 0xff);
    u64 wo = oc_wosize(hd);
    u64 fields_at = at + 8;
    u32 have = fields_at >= base && fields_at < base + got ? (u32)(base + got - fields_at) : 0;
    u8 const *fb = have ? bytes + (fields_at - base) : 0;
    String8 kind = oc_kind(c, hd, fb, have);
    if (at + 8 > from && at < to) {
        b32 dead = c->garbage && (hd & (3ull << 8)) == c->garbage;
        String8 what =
            tag < 244 ? Str8F(arena, "a block of tag %u, %llu field%s", tag, (unsigned long long)wo, wo == 1 ? "" : "s")
                      : Str8F(arena, "%.*s, %llu word%s", Str8Expand(kind), (unsigned long long)wo, wo == 1 ? "" : "s");
        oc_add(f, arena, at, 8,
               Str8F(arena, "header: %.*s (colour %llu%s)", Str8Expand(what), (unsigned long long)((hd >> 8) & 3),
                     dead ? ", dead: not swept yet" : ""),
               0);
    }
    /* a string's text, for each of its words */
    String8 text = Str8(0, 0);
    u64 len = 0;
    if (tag == 252 && wo && have >= wo * 8) {
        len = wo * 8 - 1 - fb[wo * 8 - 1];
        Out o = OutMake();
        for (u64 i = 0; i < len && i < 40; i++)
            OutStr(&o, fb[i] >= 32 && fb[i] < 127 && fb[i] != '"' ? Str8(&fb[i], 1) : Str8Lit("."));
        text = Str8F(arena, "\"%.*s\"%s", Str8Expand(OutString(&o)), len > 40 ? "..." : "");
        OutRelease(&o);
    }
    u64 env = 0; /* a closure's: the field its environment starts at */
    if (tag == 247 && have >= 16) {
        u64 info = GetLE(fb + 8, 8);
        env = (info << 8) >> 9;
    }
    for (u64 i = 0; i < wo; i++) {
        u64 off = fields_at + i * 8;
        if (off + 8 <= from || off >= to)
            continue;
        if (off < base || off + 8 > base + got)
            continue;
        u64 v = GetLE(bytes + (off - base), 8), ptr = 0;
        String8 note;
        switch (tag) {
        case 252:
            note = Str8F(arena, "String %.*s (%llu bytes): bytes %llu..%llu%s", Str8Expand(text),
                         (unsigned long long)len, (unsigned long long)(i * 8), (unsigned long long)(i * 8 + 7),
                         i + 1 == wo ? ", then padding" : "");
            break;
        case 253:
        case 254: {
            f64 d;
            MemCopy(&d, &v, 8);
            note = tag == 253 ? Str8F(arena, "Double %g", d)
                              : Str8F(arena, "Float array, float %llu of %llu: %g", (unsigned long long)i,
                                      (unsigned long long)wo, d);
        } break;
        case 247:
            if (i == 0) {
                note = Str8F(arena, "code: %.*s", Str8Expand(kind.size > 8 ? Str8Skip(kind, 8) : Str8Lit("?")));
            } else if (i == 1) {
                note = Str8F(arena, "closure info: arity %lld, environment from field %llu", (long long)((i64)v >> 56),
                             (unsigned long long)env);
            } else {
                String8 val = oc_value(arena, v, &ptr);
                note = Str8F(arena, "%s %llu of %.*s: %.*s", env && i >= env ? "environment, field" : "field",
                             (unsigned long long)i, Str8Expand(kind), Str8Expand(val));
            }
            break;
        case 255:
            note = i == 0 ? Str8F(arena, "custom ops: %.*s", Str8Expand(kind))
                          : Str8F(arena, "%.*s, data word %llu", Str8Expand(kind), (unsigned long long)i);
            break;
        case 251:
            note = Str8F(arena, "Abstract, data word %llu", (unsigned long long)i);
            break;
        default: {
            String8 val = oc_value(arena, v, &ptr);
            note = Str8F(arena, "field %llu of %.*s: %.*s", (unsigned long long)i, Str8Expand(kind), Str8Expand(val));
        }
        }
        oc_add(f, arena, off, 8, note, ptr);
    }
}

internal u32 ocaml_fields(Proc *p, Chunk const *ch, u8 const *bytes, u32 got, u64 base, u64 from, u64 to, Arena *arena,
                          ChunkField **out) {
    OcCtx c = { p, arena, Proc_Maps(p, arena), Rt_CacheMake(arena, 1024),
                oc_read_global(p, "caml_global_heap_state", 2) };
    OcFields f = { 0 };
    if (ch->allocator && ch->cls == OC_MINOR) {
        /* a piece of the minor heap: blocks one after another, from its start */
        if (base)
            return 0;
        for (u64 at = 0; at + 8 <= got && at < to;) {
            u64 hd = GetLE(bytes + at, 8), whole = (oc_wosize(hd) + 1) * 8;
            if (!hd || at + whole > ch->size)
                break;
            if (at + whole > from)
                oc_block_fields(&c, &f, bytes, got, base, at, hd, from, to);
            at += whole;
        }
    } else if (ch->allocator && ch->cls) {
        /* a pool: its header, then its slots */
        u32 sz = ch->cls - 1u;
        if (sz >= OC_CLASSES || base)
            return 0;
        static char const *const head[OC_POOL_HEAD] = { "pool: the next pool", "pool: its first free slot",
                                                        "pool: the domain it is owned by", "pool: its size class" };
        for (u32 w = 0; w < OC_POOL_HEAD; w++)
            if (w * 8 + 8 > from && w * 8 < to)
                oc_add(&f, arena, w * 8, 8,
                       w == 3 ? Str8F(arena, "pool: size class %u (%u-word slots)", sz, oc_wsize[sz]) : Str8C(head[w]),
                       0);
        u32 slot = oc_wsize[sz] * 8, first = (OC_POOL_HEAD + oc_wastage[sz]) * 8;
        if (first > OC_POOL_HEAD * 8 && first > from && OC_POOL_HEAD * 8 < to)
            oc_add(&f, arena, OC_POOL_HEAD * 8, first - OC_POOL_HEAD * 8, Str8Lit("pool: unused (its slots' slack)"),
                   0);
        for (u64 at = first; at + slot <= OC_POOL && at < to; at += slot) {
            if (at + slot <= from || at + 8 > got)
                continue;
            u64 hd = GetLE(bytes + at, 8);
            if (!hd) {
                oc_add(&f, arena, at, slot, Str8F(arena, "a free slot (%u words)", oc_wsize[sz]), 0);
                continue;
            }
            oc_block_fields(&c, &f, bytes, got, base, at, hd, from, to);
            u64 used = (oc_wosize(hd) + 1) * 8;
            if (used < slot && at + slot > from)
                oc_add(&f, arena, at + used, (u32)(slot - used), Str8Lit("the slot's slack, after its block"), 0);
        }
    } else {
        /* one of malloc's: a big block after two words (its owner, the next), if a header that fits it is there */
        u64 hd = 0;
        if (base == 0 && got >= 24)
            hd = GetLE(bytes + 16, 8);
        else {
            b32 ok;
            hd = Rt_ReadWord(p, ch->addr + 16, &ok);
        }
        u64 whole = (oc_wosize(hd) + 1) * 8 + 16;
        if (!hd || oc_wosize(hd) <= 128 || whole > ch->size || whole + 64 < ch->size)
            return 0;
        if (from < 16)
            oc_add(&f, arena, 0, 16, Str8Lit("big block: its owner and the next (OCaml's list of big blocks)"), 0);
        oc_block_fields(&c, &f, bytes, got, base, 16, hd, from, to);
    }
    /* what each pointer points to: a block's header before it, read all at once */
    u32 np = 0;
    for (u32 i = 0; i < f.count; i++)
        np += f.ptr[i] != 0;
    if (np) {
        u64 *src = PushArrayNoZero(arena, u64, np);
        u8 **dst = PushArrayNoZero(arena, u8 *, np);
        u32 *want = PushArrayNoZero(arena, u32, np), *had = PushArray(arena, u32, np),
            *which = PushArrayNoZero(arena, u32, np);
        u32 k = 0;
        for (u32 i = 0; i < f.count; i++)
            if (f.ptr[i]) {
                src[k] = f.ptr[i] - 8;
                dst[k] = PushArrayNoZero(arena, u8, 8 + 128 + 8);
                want[k] = 8 + 128; /* its header, and a string's text (oc_line says one read whole) */
                which[k++] = i;
            }
        Proc_ReadMany(p, src, dst, want, had, np);
        for (u32 j = 0; j < np; j++) {
            if (had[j] < 8)
                continue;
            u64 hd = GetLE(dst[j], 8);
            u32 tag = (u32)(hd & 0xff);
            if (!hd || oc_wosize(hd) > (1ull << 32) || (tag > 0 && tag < 244 && tag > 16))
                continue; /* not a block's header: said as it was */
            String8 kind = oc_kind(&c, hd, dst[j] + 8, had[j] - 8);
            String8 what = oc_line(&c, 0, hd, dst[j] + 8, had[j] - 8, kind);
            what = Str8Skip(what, 7); /* "+0000  " */
            ChunkField *it = &f.items[which[j]];
            it->note = Str8F(arena, "%.*s %.*s", Str8Expand(it->note), Str8Expand(what));
        }
    }
    *out = f.items;
    return f.count;
}

internal String8 ocaml_region(u32 cls, Arena *arena, String8 *name) {
    Unused(arena);
    if (cls == OC_MINOR) {
        *name = Str8Lit("OCaml minor heap (young)");
        return Str8Lit("minor");
    }
    *name = Str8Lit("OCaml major heap (pools)");
    return Str8Lit("major");
}

internal String8 ocaml_mapping(Proc *p, Mapping const *m, Arena *arena) {
    Unused(arena);
    u64 lo = oc_read_global(p, "caml_minor_heaps_start", 0), hi = oc_read_global(p, "caml_minor_heaps_end", 0);
    if (hi > lo && m->lo < hi && m->hi > lo)
        return Str8Lit("OCaml minor heaps (where blocks are born)");
    return Str8(0, 0);
}

internal u32 ocaml_lines(Chunk const *c) {
    Unused(c);
    return 1 + 1 + 4 + OC_LIST + 5;
}

/* ---- the table ---- */

Runtime const Runtime_OCaml = {
    .name = "ocaml",
    .language = "OCaml",
    .read_max = OC_POOL,
    .walk = ocaml_walk,
    .describe = ocaml_describe,
    .mapping = ocaml_mapping,
    .region = ocaml_region,
    .also_malloc = b_true,
    .lines_hint = ocaml_lines,
    .fields = ocaml_fields,
};
