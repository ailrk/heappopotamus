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
 * then its slots, some words left over before or after them (OcSizes). A slot's
 * header says that it is free (oc_free); else tag (bits 0-7), colour (8-9), size in words
 * (10 up). A block whose colour is caml_global_heap_state.GARBAGE is dead,
 * not swept yet. The minor heaps (each domain's, where blocks are born) are
 * between caml_minor_heaps_start and caml_minor_heaps_end.
 */

#define OC_POOL_W    4096ull
#define OC_POOL      (OC_POOL_W * 8)
#define OC_POOL_HEAD 4
#define OC_CLASSES   32
#define OC_LIST      12

/* The size classes: how many words a slot of each has, and how many are left empty before a pool's first slot.
 * 5.2 has other sizes than 5.0 and 5.1, so they are read from the program, whose runtime has them in a table.
 * What is left over of a pool (no size divides it) is at its beginning since 5.2, and at its end before */
typedef struct {
    u32 words[OC_CLASSES], empty[OC_CLASSES];
} OcSizes;

/* those of 5.2 to 5.5: for a program without its symbols */
static u32 const oc_words[OC_CLASSES] = { 1,  2,  3,  4,  5,  6,  7,  8,  10, 12, 14, 16, 17, 19,  22,  25,
                                          28, 32, 33, 37, 42, 47, 53, 59, 65, 73, 81, 89, 99, 108, 118, 128 };

internal OcSizes const *oc_sizes(Proc *p) {
    b32 fresh;
    OcSizes *sizes = Rt_Kept(p, "ocaml sizes", sizeof(OcSizes), &fresh);
    if (!fresh)
        return sizes;
    u64 at = Proc_SymbolAddress(p, Str8Lit("wsize_sizeclass"));
    u8 table[OC_CLASSES * 4], *dst = table;
    u32 want = sizeof(table), got = 0;
    if (at)
        Proc_ReadMany(p, &at, &dst, &want, &got, 1);
    /* one that is such a table: from 1 word up to 128, each more than the one before */
    b32 good = got == want && GetLE(table, 4) == 1 && GetLE(table + want - 4, 4) == 128;
    for (u32 k = 1; k < OC_CLASSES && good; k++)
        good = GetLE(table + k * 4, 4) > GetLE(table + k * 4 - 4, 4);
    b32 before_5_2 = good && GetLE(table + 8 * 4, 4) == 9; /* (it has no class of 9 words) */
    for (u32 k = 0; k < OC_CLASSES; k++) {
        sizes->words[k] = good ? (u32)GetLE(table + k * 4, 4) : oc_words[k];
        sizes->empty[k] = before_5_2 ? 0 : (OC_POOL_W - OC_POOL_HEAD) % sizes->words[k];
    }
    return sizes;
}

internal u64 oc_wosize(u64 hd) {
    return hd >> 10;
}

/* a slot's header that says it is free: how many slots are, from it on (0: it is a block's). Up to 5.4 a free
 * slot's is 0; since 5.5 it is that of an abstract block that is not to be marked, its size the free slots after
 * it (whose own headers are what was there before) */
internal u32 oc_free(u64 hd) {
    if (!hd)
        return 1;
    return (hd & 0xff) == 251 && (hd >> 8 & 3) == 3 ? (u32)Min(oc_wosize(hd) + 1, OC_POOL_W) : 0;
}

/* a header that fits a slot of class sz: the smallest class its block fits is sz */
internal b32 oc_fits(OcSizes const *sizes, u64 hd, u32 sz) {
    if (oc_free(hd))
        return b_true;
    u64 whole = oc_wosize(hd) + 1;
    return whole <= sizes->words[sz] && (sz == 0 || whole > sizes->words[sz - 1]);
}

internal u64 oc_read_global(Proc *p, char const *name, u32 word) {
    u64 at = Proc_SymbolAddress(p, Str8C(name));
    b32 ok = b_false;
    return at ? Rt_ReadWord(p, at + word * 8, &ok) : 0;
}

#define OC_MINOR 0x100 /* a chunk's class: a piece of a minor heap, not a pool */

/* is it a domain's state: its young_ptr (+8), young_start and young_end are in order, and in the program's
 * minor heaps */
internal b32 oc_state(Proc *p, u64 state, u64 heaps_lo, u64 heaps_hi, u64 *young, u64 *young_end) {
    u8 buf[32], *dst = buf;
    u32 want = 32, got = 0;
    if (!state || (state & 7))
        return b_false;
    Proc_ReadMany(p, &state, &dst, &want, &got, 1);
    u64 ptr = GetLE(buf + 8, 8), start = GetLE(buf + 16, 8), end = GetLE(buf + 24, 8);
    if (got != 32 || !start || start > ptr || ptr > end || start < heaps_lo || end > heaps_hi)
        return b_false;
    *young = ptr;
    *young_end = end;
    return b_true;
}

/* domain 0's minor heap, what is live in it (from young_ptr up to young_end, where it fills from):
 * all_domains[0].state, its young_ptr (+8), young_start and young_end. all_domains is an array up to 5.2 and a
 * pointer to one since; the state is its second word up to 5.3 and its third since (runtime/domain.c). Which it
 * is, the state says: its three addresses are in order, and in the program's minor heaps. False if none is */
internal b32 oc_young(Proc *p, u64 *lo, u64 *hi) {
    u64 heaps_lo = oc_read_global(p, "caml_minor_heaps_start", 0),
        heaps_hi = oc_read_global(p, "caml_minor_heaps_end", 0);
    u64 bases[2] = { Proc_SymbolAddress(p, Str8Lit("all_domains")), oc_read_global(p, "all_domains", 0) };
    if (!bases[0])
        return b_false;
    for (u32 k = 0; k < 4; k++) {
        b32 ok = b_false;
        u64 base = bases[k / 2], state = base && !(base & 7) ? Rt_ReadWord(p, base + (k % 2 ? 16 : 8), &ok) : 0;
        if (ok && oc_state(p, state, heaps_lo, heaps_hi, lo, hi))
            return b_true;
    }
    return b_false;
}

/* the live part of the minor heap, in pieces: the blocks that start in each window of a pool's size,
 * the windows on fixed addresses (32 KB aligned). Blocks don't move while they are young and new ones
 * come below (the heap fills downward), so a piece keeps its address from one look to the next but
 * the lowest, the one being filled */
internal void oc_minor(Proc *p, u32 allocator, Arena *arena, u64 lo, u64 hi, RtChunks *out) {
    if (hi <= lo)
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
            Rt_ChunkAdd(out, arena, (Chunk){ lo + piece, at - piece, BORN_BEFORE, 0, (u16)allocator, OC_MINOR, 0 });
            piece = ~0ull;
        }
        if (piece == ~0ull) {
            piece = at;
            window = w;
        }
        at += whole;
        if (at + 8 > len || at >= len) {
            Rt_ChunkAdd(out, arena, (Chunk){ lo + piece, at - piece, BORN_BEFORE, 0, (u16)allocator, OC_MINOR, 0 });
            piece = ~0ull;
        }
    }
    if (piece != ~0ull) /* the walk stopped short: what it had */
        Rt_ChunkAdd(out, arena, (Chunk){ lo + piece, at - piece, BORN_BEFORE, 0, (u16)allocator, OC_MINOR, 0 });
}

/* is every slot of what may be a pool one of its class's, free or a block, and some a block */
internal b32 oc_slots_fit(Proc *p, OcSizes const *sizes, Arena *arena, u64 base, u32 sz) {
    ArenaTemp t = ScratchGet(&arena, 1);
    u8 *b = Rt_ReadBytes(p, t.arena, base, OC_POOL);
    u32 slot = sizes->words[sz] * 8, blocks = 0;
    b32 fit = b != 0;
    for (u32 at = (OC_POOL_HEAD + sizes->empty[sz]) * 8; fit && at + slot <= OC_POOL; at += slot) {
        u64 hd = GetLE(b + at, 8);
        u32 none = oc_free(hd);
        if (none)
            at += (Min(none, (u32)(OC_POOL - at) / slot) - 1) * slot;
        else if ((fit = oc_fits(sizes, hd, sz)))
            blocks++;
    }
    ScratchRelease(t);
    return fit && blocks;
}

/* pools of the last walk that a domain says are its own, and that don't fit the sizes known: they are there, and
 * not on the map, which has to say so (a 5.0 or 5.1 program without its symbols: OcSizes) */
static u32 oc_unread;
/* the last walk could not find the young blocks (none being there is not that) */
static b32 oc_young_lost;

internal Chunk *ocaml_walk(Proc *p, Mappings maps, u32 allocator, Arena *arena, u32 *count) {
    u64 young_lo = oc_read_global(p, "caml_minor_heaps_start", 0);
    u64 young_hi = oc_read_global(p, "caml_minor_heaps_end", 0);
    RtChunks out = { 0 };
    u64 known = 0; /* a domain's state, seen to be one */
    OcSizes const *sizes = oc_sizes(p);
    oc_unread = 0;
    u64 young, young_end;
    b32 found = oc_young(p, &young, &young_end);
    if (found)
        oc_minor(p, allocator, arena, young, young_end, &out);
    enum {
        BATCH = 512
    };
    u64 src[BATCH];
    u8 heads[BATCH][32];
    u8 *dst[BATCH];
    u32 want[BATCH], got[BATCH];
    /* The memory pools may be in: twice as many pieces as mappings at most, as the minor heaps are cut out of
     * the one they are in. (Not that whole mapping: the system joins what is mapped side by side, and most of
     * a program's pools can be in one with them) */
    for (u32 i = 0; i < maps.count * 2; i++) {
        Mapping *m = &maps.maps[i / 2];
        if (!m->anonymous || !m->readable || !m->writable || m->hi - m->lo > (1ull << 34))
            continue;
        b32 with_young = young_hi > young_lo && m->lo < young_hi && m->hi > young_lo;
        if (!with_young && i % 2)
            continue; /* one piece */
        u64 lo = with_young && i % 2 ? Min(young_hi, m->hi) : m->lo;
        u64 hi = with_young && i % 2 == 0 ? Max(young_lo, m->lo) : m->hi;
        for (u64 page = lo; page + OC_POOL <= hi;) {
            u32 k = 0;
            for (u64 at = page; at + OC_POOL <= hi && k < BATCH; at += 4096, k++) {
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
                /* a sizeclass: its low byte is all of it since 5.5 (what is after it there is left over), and
                 * all that counts of the unsigned int it was */
                u64 sz = heads[j][24];
                /* (no block is of one word; and a pool is a domain's, or was one's that has ended, up to 5.3: then
                 * all its slots are looked at. Without either, other memory was taken for a pool of 1-word blocks) */
                if (!sz || sz >= OC_CLASSES || (nx & 4095))
                    continue;
                u64 owner = GetLE(heads[j] + 16, 8), y0, y1;
                b32 owned = owner && (owner == known || oc_state(p, owner, young_lo, young_hi, &y0, &y1));
                if (owned)
                    known = owner;
                u64 first = base + (OC_POOL_HEAD + sizes->empty[sz]) * 8, slot = sizes->words[sz] * 8ull;
                if (next_obj && (next_obj < first || next_obj >= base + OC_POOL || (next_obj - first) % slot)) {
                    oc_unread += owned;
                    continue;
                }
                /* its first two slots must be of its class (or free) */
                u64 hs[2] = { first, first + slot };
                u8 hb[2][8];
                u8 *hd[2] = { hb[0], hb[1] };
                u32 hw[2] = { 8, 8 }, hg[2] = { 0, 0 };
                Proc_ReadMany(p, hs, hd, hw, hg, 2);
                if (hg[0] != 8 || hg[1] != 8 || !oc_fits(sizes, GetLE(hb[0], 8), (u32)sz) ||
                    (oc_free(GetLE(hb[0], 8)) < 2 && !oc_fits(sizes, GetLE(hb[1], 8), (u32)sz))) {
                    oc_unread += owned;
                    continue;
                }
                if (!GetLE(hb[0], 8) && !GetLE(hb[1], 8) && !next_obj) {
                    /* nothing to tell it from zeroes. If it is a domain's, it is a pool with nothing on its free
                     * list and slots that look free: so its slots are not where they are looked for */
                    oc_unread += owned;
                    continue;
                }
                if (!owned && !oc_slots_fit(p, sizes, arena, base, (u32)sz))
                    continue;
                Rt_ChunkAdd(&out, arena, (Chunk){ base, OC_POOL, BORN_BEFORE, 0, (u16)allocator, (u16)(sz + 1), 0 });
                page = base + OC_POOL;
                if (page > next)
                    next = page;
            }
            page = next;
        }
    }
    /* without the program's symbols nobody says where all_domains is; but a pool says whose it is, by the state */
    if (!found && known && oc_state(p, known, young_lo, young_hi, &young, &young_end)) {
        oc_minor(p, allocator, arena, young, young_end, &out);
        found = b_true;
    }
    oc_young_lost = !found;
    *count = out.count;
    return out.items;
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
        return Str8F(c->arena, "+%04x  Double %.*s", at, Str8Expand(Rt_Real(c->arena, v, 8)));
    }
    return Str8F(c->arena, "+%04x  %.*s", at, Str8Expand(kind));
}

internal void ocaml_describe(Proc *p, Chunk const *chunks, u8 *const *bytes, u32 const *got, u32 n, Arena *arena,
                             Described *out) {
    OcSizes const *sizes = oc_sizes(p);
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
            u32 slot = sizes->words[sz] * 8, first = (OC_POOL_HEAD + sizes->empty[sz]) * 8;
            RtTally tally[64];
            u32 tallies = 0, live = 0, free = 0, dead = 0, listed = 0;
            Out lines = OutMake();
            for (u32 at = first; at + slot <= OC_POOL; at += slot) {
                u64 hd = GetLE(b + at, 8);
                u32 none = oc_free(hd);
                if (none) {
                    none = Min(none, (u32)(OC_POOL - at) / slot);
                    free += none;
                    at += (none - 1) * slot;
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
            OutF(&head, "a pool of %u-word blocks: %u live, %u free", sizes->words[sz], live, free);
            if (dead)
                OutF(&head, ", %u dead (not swept yet)", dead);
            OutStr(&head, Str8Lit("\n"));
            for (u32 k = 0; k < tallies && k < 4; k++)
                OutF(&head, "  %.*s x%u\n", Str8Expand(tally[k].name), tally[k].count);
            out[i].lines = Str8Cat2(arena, OutString(&head), OutString(&lines));
            out[i].no_bytes = live > 0;
            out[i].kind = tallies ? Str8F(arena, "%.*s x%u", Str8Expand(tally[0].name), tally[0].count)
                                  : Str8F(arena, "a pool of %u-word blocks, empty", sizes->words[sz]);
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
internal void oc_block_fields(OcCtx *c, RtFields *f, PageView const *page, u64 at, u64 hd) {
    u8 const *bytes = page->bytes;
    u32 got = page->got;
    u64 base = page->base, from = page->from, to = page->to;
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
        Rt_FieldAdd(f, arena, at, 8,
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
    /* (the page's words alone: what is no block may say any size, and counting to it never ended) */
    for (u64 i = from > fields_at ? (from - fields_at) / 8 : 0; i < wo && fields_at + i * 8 < to; i++) {
        u64 off = fields_at + i * 8;
        if (off + 8 <= from)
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
            note = tag == 253 ? Str8F(arena, "Double %.*s", Str8Expand(Rt_Real(arena, d, 8)))
                              : Str8F(arena, "Float array, float %llu of %llu: %.*s", (unsigned long long)i,
                                      (unsigned long long)wo, Str8Expand(Rt_Real(arena, d, 8)));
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
        Rt_FieldAdd(f, arena, off, 8, note, ptr);
    }
}

internal u32 ocaml_fields(Proc *p, Chunk const *ch, PageView const *page, Arena *arena, ChunkField **out) {
    u8 const *bytes = page->bytes;
    u32 got = page->got;
    u64 base = page->base, from = page->from, to = page->to;
    OcSizes const *sizes = oc_sizes(p);
    OcCtx c = { p, arena, Proc_Maps(p, arena), Rt_CacheMake(arena, 1024),
                oc_read_global(p, "caml_global_heap_state", 2) };
    RtFields f = { 0 };
    if (ch->allocator && ch->cls == OC_MINOR) {
        /* a piece of the minor heap: blocks one after another, from its start */
        if (base)
            return 0;
        for (u64 at = 0; at + 8 <= got && at < to;) {
            u64 hd = GetLE(bytes + at, 8), whole = (oc_wosize(hd) + 1) * 8;
            if (!hd || at + whole > ch->size)
                break;
            if (at + whole > from)
                oc_block_fields(&c, &f, page, at, hd);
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
                Rt_FieldAdd(&f, arena, w * 8, 8,
                            w == 3 ? Str8F(arena, "pool: size class %u (%u-word slots)", sz, sizes->words[sz])
                                   : Str8C(head[w]),
                            0);
        u32 slot = sizes->words[sz] * 8, first = (OC_POOL_HEAD + sizes->empty[sz]) * 8;
        if (first > OC_POOL_HEAD * 8 && first > from && OC_POOL_HEAD * 8 < to)
            Rt_FieldAdd(&f, arena, OC_POOL_HEAD * 8, first - OC_POOL_HEAD * 8,
                        Str8Lit("pool: unused (its slots' slack)"), 0);
        for (u64 at = first; at + slot <= OC_POOL && at < to; at += slot) {
            if (at + 8 > got)
                continue;
            u64 hd = GetLE(bytes + at, 8);
            u32 none = oc_free(hd);
            if (none) { /* (each told: a slot is what is there next) */
                for (u32 k = 0; k < none && at + slot <= OC_POOL; k++, at += slot)
                    if (at + slot > from && at < to)
                        Rt_FieldAdd(&f, arena, at, slot, Str8F(arena, "a free slot (%u words)", sizes->words[sz]), 0);
                at -= slot;
                continue;
            }
            if (at + slot <= from)
                continue;
            oc_block_fields(&c, &f, page, at, hd);
            u64 used = (oc_wosize(hd) + 1) * 8;
            if (used < slot && at + slot > from)
                Rt_FieldAdd(&f, arena, at + used, (u32)(slot - used), Str8Lit("the slot's slack, after its block"), 0);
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
            Rt_FieldAdd(&f, arena, 0, 16, Str8Lit("big block: its owner and the next (OCaml's list of big blocks)"), 0);
        oc_block_fields(&c, &f, page, 16, hd);
    }
    /* what each pointer points to: a block's header before it, read all at once */
    u32 np = 0;
    for (u32 i = 0; i < f.count; i++)
        np += f.ref[i] != 0;
    if (np) {
        u64 *src = PushArrayNoZero(arena, u64, np);
        u8 **dst = PushArrayNoZero(arena, u8 *, np);
        u32 *want = PushArrayNoZero(arena, u32, np), *had = PushArray(arena, u32, np),
            *which = PushArrayNoZero(arena, u32, np);
        u32 k = 0;
        for (u32 i = 0; i < f.count; i++)
            if (f.ref[i]) {
                src[k] = f.ref[i] - 8;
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
    if (cls == OC_MINOR) {
        *name = Str8Lit("OCaml minor heap (young)");
        return Str8Lit("minor");
    }
    char const *lost = oc_young_lost ? "; the young blocks could not be found, and are not on the map" : "";
    *name = !oc_unread ? Str8F(arena, "OCaml major heap (pools%s)", lost)
                       : Str8F(arena, "OCaml major heap (part of it: %u pools could not be read%s)", oc_unread, lost);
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

internal Runtime const Runtime_OCaml = {
    .name = "ocaml",
    .language = "OCaml",
    .moves = b_true,
    .read_max = OC_POOL,
    .walk = ocaml_walk,
    .describe = ocaml_describe,
    .mapping = ocaml_mapping,
    .region = ocaml_region,
    .also_malloc = b_true,
    .lines_hint = ocaml_lines,
    .fields = ocaml_fields,
};

HEAP_RUNTIME_EXPORT(Runtime_OCaml);
