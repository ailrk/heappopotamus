#define _GNU_SOURCE
#include "heap_rt.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* ================================================================== */
/* GHC                                                                 */
/* ================================================================== */

/*
 * GHC 9.x, x86-64 and arm64 (the same there: an offset arm64 keeps in 8
 * bytes is read by its low 4), tables next to code, not profiled. The heap is
 * megablocks of 1 MB, each starting with the descriptors (bdescr, 64 bytes)
 * of its 256 blocks of 4 KB; the first 4 blocks hold the descriptors
 * themselves. A group of blocks is described by its first block's bdescr:
 *
 *   +0 start  +8 free (-1: the group is free)  +40 gen_no (u16)
 *   +46 flags (u16)  +48 blocks (u32)
 *
 * A closure starts with its info pointer; the info table is the 16 bytes
 * before it: ptrs (u32) nptrs (u32) type (u32) srt (u32). A constructor's
 * name is at a 32-bit offset from the info pointer, kept 24 bytes before it.
 */

#define GHC_MBLOCK (1ull << 20)
#ifndef HELD_MOST         /* (tests/run.sh builds it with less) */
#define HELD_MOST MB(512) /* a heap up to this is held whole while it is counted, for what leads to what */
#endif
#define GHC_BLOCK       4096ull
#define GHC_FIRST_BLOCK 4
#define GHC_BDESCR      64
#define GHC_READ        16384 /* bytes of a block group read to walk its closures */
#define GHC_LIST        12    /* closures listed in a block group's text */

enum {
    GHC_BF_EVACUATED = 1, /* what is in it was kept by a collection; taken away while the next one empties it */
    GHC_BF_LARGE = 2,
    GHC_BF_PINNED = 4,
    GHC_BF_COMPACT = 512,
    GHC_BF_NONMOVING = 1024,
};

/* a megablock's descriptors look like GHC's: each block's start where that block is */
internal b32 ghc_mblock(u8 const *table, u64 base) {
    for (u32 k = GHC_FIRST_BLOCK; k < 256; k += 63)
        if (GetLE(table + k * GHC_BDESCR, 8) != base + k * GHC_BLOCK)
            return b_false;
    return GetLE(table + 255 * GHC_BDESCR, 8) == base + 255 * GHC_BLOCK;
}

/* a block group's kind: its generation (gen + 1, so 0 is none), or what it is if not ordinary blocks */
enum {
    GHC_LARGE = 0x100,
    GHC_PINNED = 0x200,
    GHC_COMPACT = 0x300,
    GHC_NONMOVING = 0x400,
};
internal u32 ghc_class(u32 gen, u32 flags) {
    if (flags & GHC_BF_COMPACT)
        return GHC_COMPACT;
    if ((flags & GHC_BF_NONMOVING) && !(flags & GHC_BF_LARGE))
        return GHC_NONMOVING; /* a segment of small ones; a big object of that collector's is one as any */
    if (flags & GHC_BF_PINNED)
        return GHC_PINNED;
    if (flags & GHC_BF_LARGE)
        return GHC_LARGE;
    return Min(gen, 0xfeu) + 1;
}

internal String8 ghc_region(u32 cls, Arena *arena, String8 *name) {
    switch (cls) {
    /* large: a block group each; pinned: what may not move (bytestrings, buffers) */
    case GHC_LARGE:
        *name = Str8Lit("GHC large objects");
        return Str8Lit("large");
    case GHC_PINNED:
        *name = Str8Lit("GHC pinned");
        return Str8Lit("pinned");
    case GHC_COMPACT:
        *name = Str8Lit("GHC compact regions");
        return Str8Lit("compact");
    case GHC_NONMOVING:
        *name = Str8Lit("GHC nonmoving");
        return Str8Lit("nonmoving");
    }
    /* gen 0: the nursery, and what has lived through a collection or two; older: copied there */
    u32 gen = cls - 1;
    *name = gen == 0 ? Str8Lit("GHC gen 0, young (the nursery)") : Str8F(arena, "GHC gen %u, old", gen);
    return Str8F(arena, "gen%u", gen);
}

/* Is there any of the collector that doesn't move (--nonmoving-gc)? What its objects point to is another's now and then (in
 * tests/cells.py one value in seven); why isn't known, it is neither the marks nor the segments being cleared: so it isn't
 * said */
internal b32 has_segments(Chunk const *chunks, u32 n) {
    for (u32 i = 0; i < n; i++)
        if (chunks[i].cls == GHC_NONMOVING)
            return b_true;
    return b_false;
}

/* what the last walk saw of the heap as a whole */
typedef struct {
    u64 mblocks; /* megablocks GHC has: in use or kept */
    /* the collections there had been as it began (ghc_collections_of), and which chunks it gave (chunks_sum) */
    u64 walked, big, sum;
} GhcHeap;

internal u64 ghc_collections_of(Proc *p, u64 *big);

/* these chunks, and no others, whatever their order */
internal u64 chunks_sum(Chunk const *chunks, u32 n) {
    u64 sum = n;
    for (u32 i = 0; i < n; i++)
        sum += (chunks[i].addr ^ chunks[i].addr >> 29) * 0xff51afd7ed558ccdull;
    return sum;
}

internal Chunk *ghc_walk(Proc *p, Mappings maps, u32 allocator, Arena *arena, u32 *count) {
    b32 fresh;
    GhcHeap *heap = Rt_Kept(p, "ghc heap", sizeof(GhcHeap), &fresh);
    heap->mblocks = 0;
    heap->walked = ghc_collections_of(p, &heap->big);
    /* the megablocks: in the program's anonymous writable mappings, on 1 MB boundaries */
    RtChunks out = { 0 };
    ArenaTemp t = ScratchGet(&arena, 1);
    u8 *table = PushArrayNoZero(t.arena, u8, 256 * GHC_BDESCR);
    for (u32 i = 0; i < maps.count; i++) {
        Mapping *m = &maps.maps[i];
        if (m->path.size || !m->readable || !m->writable || m->hi - m->lo < GHC_MBLOCK)
            continue;
        for (u64 base = (m->lo + GHC_MBLOCK - 1) & ~(GHC_MBLOCK - 1); base + GHC_MBLOCK <= m->hi;) {
            u32 len = 256 * GHC_BDESCR, got = 0;
            Proc_ReadMany(p, &base, &table, &len, &got, 1);
            if (got != len || !ghc_mblock(table, base)) {
                base += GHC_MBLOCK;
                continue;
            }
            u64 next = base + GHC_MBLOCK;
            for (u32 k = GHC_FIRST_BLOCK; k < 256;) {
                u8 const *bd = table + k * GHC_BDESCR;
                u64 start = GetLE(bd, 8), free = GetLE(bd + 8, 8);
                u32 blocks = (u32)GetLE(bd + 48, 4);
                if (start != base + k * GHC_BLOCK || !blocks) {
                    k++;
                    continue;
                }
                u64 size = (u64)blocks * GHC_BLOCK;
                if (k + blocks > 256) {
                    /* a group bigger than a megablock (a big object): its megablocks follow, whole */
                    u64 past = size - (256 - k) * GHC_BLOCK;
                    u64 more = (past + GHC_MBLOCK - 1) / GHC_MBLOCK;
                    size = (256 - k) * GHC_BLOCK + more * GHC_MBLOCK;
                    next = base + GHC_MBLOCK * (1 + more);
                }
                if (free != ~0ull) {
                    u32 gen = (u32)GetLE(bd + 40, 2), flags = (u32)GetLE(bd + 46, 2);
                    /* how full: a nursery block is filled and emptied in place, its set of blocks the same */
                    u64 used = free > start && free <= start + size ? free - start : 0;
                    if (ghc_class(gen, flags) == GHC_NONMOVING)
                        used = size; /* (it keeps something else in `free`) */
                    Rt_ChunkAdd(
                        &out, arena,
                        (Chunk){ start, size, BORN_BEFORE, 0, (u16)allocator, (u16)ghc_class(gen, flags), used });
                }
                k += Min(blocks, 256 - k);
            }
            heap->mblocks += (next - base) / GHC_MBLOCK;
            base = next;
        }
    }
    ScratchRelease(t);
    *count = out.count;
    heap->sum = chunks_sum(out.items, out.count);
    return out.items;
}

/* what an info pointer says of its closures: type, payload, name (constructors) */
typedef struct {
    u32 type, ptrs, nptrs;
    String8 name;
} GhcInfo;

typedef struct {
    Proc *p;
    Arena *arena;
    RtCache by_info; /* info pointer -> GhcInfo* (as u64) */
    u64 *text;       /* the program's code, where info tables are: lo, hi of each executable mapping */
    u32 texts;
    Mappings maps;
} GhcCtx;

internal b32 ghc_in_code(GhcCtx *g, u64 a) {
    for (u32 i = 0; i < g->texts; i++)
        if (a >= g->text[2 * i] && a < g->text[2 * i + 1])
            return b_true;
    return b_false;
}

internal GhcInfo *ghc_info(GhcCtx *g, u64 info) {
    if ((info & 7) || !ghc_in_code(g, info))
        return 0;
    b32 found;
    u64 *slot = Rt_CacheSlot(&g->by_info, info, &found);
    if (found)
        return (GhcInfo *)*slot;
    GhcInfo *gi = 0;
    u8 *tbl = Rt_ReadBytes(g->p, g->arena, info - 24, 24);
    if (tbl) {
        u32 type = (u32)GetLE(tbl + 16, 4);
        if (type > 0 && type < 65) {
            gi = PushStruct(g->arena, GhcInfo);
            gi->type = type;
            gi->ptrs = (u32)GetLE(tbl + 8, 4);
            gi->nptrs = (u32)GetLE(tbl + 12, 4);
            /* a closure laid out by its payload has a small one: else this was not an info table */
            b32 by_payload = type <= 22 || type == 50 || type == 51;
            if (by_payload && (gi->ptrs > 4096 || gi->nptrs > 4096))
                gi = 0;
            if (gi && type >= 1 && type <= 7) {
                i32 off = (i32)GetLE(tbl, 4);
                gi->name = Rt_ReadCStr(g->p, g->arena, info + (u64)(i64)off, 160);
            }
        }
    }
    if (slot)
        *slot = (u64)gi;
    return gi;
}

internal char const *ghc_type_name(u32 type) {
    static char const *names[] = {
        "INVALID",
        "CONSTR",
        "CONSTR",
        "CONSTR",
        "CONSTR",
        "CONSTR",
        "CONSTR",
        "CONSTR",
        "FUN",
        "FUN",
        "FUN",
        "FUN",
        "FUN",
        "FUN",
        "FUN_STATIC",
        "THUNK",
        "THUNK",
        "THUNK",
        "THUNK",
        "THUNK",
        "THUNK",
        "THUNK_STATIC",
        "THUNK_SELECTOR",
        "BCO",
        "AP",
        "PAP",
        "AP_STACK",
        "IND",
        "IND_STATIC",
        "RET_BCO",
        "RET_SMALL",
        "RET_BIG",
        "RET_FUN",
        "UPDATE_FRAME",
        "CATCH_FRAME",
        "UNDERFLOW_FRAME",
        "STOP_FRAME",
        "BLOCKING_QUEUE",
        "BLACKHOLE",
        "MVAR",
        "MVAR",
        "TVAR",
        "ARR_WORDS",
        "MUT_ARR_PTRS",
        "MUT_ARR_PTRS",
        "MUT_ARR_PTRS",
        "MUT_ARR_PTRS",
        "MUT_VAR",
        "MUT_VAR",
        "WEAK",
        "PRIM",
        "MUT_PRIM",
        "TSO",
        "STACK",
        "TREC_CHUNK",
        "ATOMICALLY_FRAME",
        "CATCH_RETRY_FRAME",
        "CATCH_STM_FRAME",
        "WHITEHOLE",
        "SMALL_MUT_ARR_PTRS",
        "SMALL_MUT_ARR_PTRS",
        "SMALL_MUT_ARR_PTRS",
        "SMALL_MUT_ARR_PTRS",
        "COMPACT_NFDATA",
        "CONTINUATION",
    };
    return type < ArrayCount(names) ? names[type] : "?";
}

/* the closure at bytes[at]: its size in words (0 if it can't be told, and the walk stops there) */
internal u64 ghc_size(GhcInfo *gi, u8 const *b, u32 got, u32 at) {
    u32 t = gi->type;
    u64 payload = (u64)gi->ptrs + gi->nptrs;
    /* the layout's words include the padding GHC adds to small closures (to two words at least) */
    if (t >= 1 && t <= 13)
        return 1 + payload; /* constructors and functions: a header word */
    if (t >= 15 && t <= 20)
        return 2 + payload; /* thunks: a header of two */
    if (t >= 50 && t <= 51)
        return 1 + payload;
    switch (t) {
    case 22:
        return 3; /* THUNK_SELECTOR */
    case 24:
        return 4 + (Rt_WordAt(b, got, at + 16) >> 32); /* AP: thunk header, arity, n_args, fun */
    case 25:
        return 3 + (Rt_WordAt(b, got, at + 8) >> 32); /* PAP: header, arity, n_args, fun */
    case 26:
        return 4 + Rt_WordAt(b, got, at + 16); /* AP_STACK: thunk header, size, fun */
    case 27:
    case 38:
        return 2; /* IND, BLACKHOLE */
    case 37:
        return 5; /* BLOCKING_QUEUE */
    case 39:
    case 40:
    case 41:
        return 4; /* MVAR, TVAR */
    case 42:
        return 2 + (Rt_WordAt(b, got, at + 8) + 7) / 8; /* ARR_WORDS: header, bytes */
    case 43:
    case 44:
    case 45:
    case 46:
        return 3 + Rt_WordAt(b, got, at + 16); /* MUT_ARR_PTRS: header, ptrs, size */
    case 47:
    case 48:
        return 2; /* MUT_VAR */
    case 49:
        return 6; /* WEAK */
    case 54:
        return 51; /* TREC_CHUNK: header, the one before, an index, 16 entries of 3 */
    case 53:
        return 3 + (Rt_WordAt(b, got, at + 8) & 0xffffffff); /* STACK: header, size, sp, the stack */
    case 59:
    case 60:
    case 61:
    case 62:
        return 2 + Rt_WordAt(b, got, at + 8); /* SMALL_MUT_ARR_PTRS: header, ptrs */
    }
    return 0;
}

/* The same; and for one whose size isn't said (a thread's object, which every GHC has another size of, a continuation)
 * as far as the next info pointer. Without that all that follows in the block was left out. Up to `end`, in bytes */
internal u64 ghc_extent(GhcCtx *g, GhcInfo *gi, u8 const *b, u32 got, u64 at, u64 end) {
    u64 words = ghc_size(gi, b, got, (u32)at);
    if (words)
        return words;
    for (words = 2; at + words * 8 + 8 <= Min(end, (u64)got) && !ghc_info(g, GetLE(b + at + words * 8, 8));)
        words++;
    return Min(words, (end - at) / 8);
}

/* "main:Main.Person" -> "Main.Person"; "ghc-internal:GHC.Internal.Types.:" -> "GHC.Types.:" */
internal String8 ghc_short(Arena *arena, String8 name) {
    usize colon = Str8FindByte(name, ':');
    if (colon != STR8_NOT_FOUND && colon + 1 < name.size)
        name = Str8Skip(name, colon + 1);
    if (Str8HasPrefix(name, Str8Lit("GHC.Internal.")))
        name = Str8F(arena, "GHC.%.*s", Str8Expand(Str8Skip(name, 13)));
    return name;
}

/* info tables are in the program's code: its executable mappings */
internal GhcCtx ghc_ctx(Proc *p, Arena *arena) {
    Mappings maps = Proc_Maps(p, arena);
    GhcCtx g = { p, arena, Rt_CacheMake(arena, 4096), 0, 0, maps };
    g.text = PushArrayNoZero(arena, u64, 2 * maps.count + 2);
    for (u32 i = 0; i < maps.count; i++)
        if (maps.maps[i].executable && maps.maps[i].path.size) {
            g.text[2 * g.texts] = maps.maps[i].lo;
            g.text[2 * g.texts + 1] = maps.maps[i].hi;
            g.texts++;
        }
    return g;
}

internal void ghc_describe(Proc *p, Chunk const *chunks, u8 *const *bytes, u32 const *got, u32 n, Arena *arena,
                           Described *out) {
    GhcCtx g = ghc_ctx(p, arena);
    /* each group's descriptor, for what kind of blocks they are */
    u64 *src = PushArrayNoZero(arena, u64, n + 1);
    u8 **dst = PushArrayNoZero(arena, u8 *, n + 1);
    u32 *len = PushArrayNoZero(arena, u32, n + 1);
    u32 *bgot = PushArray(arena, u32, n + 1);
    for (u32 i = 0; i < n; i++) {
        u64 a = chunks[i].addr, base = a & ~(GHC_MBLOCK - 1);
        src[i] = base + ((a - base) / GHC_BLOCK) * GHC_BDESCR;
        dst[i] = PushArrayNoZero(arena, u8, GHC_BDESCR);
        len[i] = GHC_BDESCR;
    }
    Proc_ReadMany(p, src, dst, len, bgot, n);
    for (u32 i = 0; i < n; i++) {
        Chunk const *c = &chunks[i];
        Described *d = &out[i];
        b32 here = bgot[i] == GHC_BDESCR && GetLE(dst[i], 8) == c->addr;
        u64 used;
        u32 gen, flags;
        if (c->cls) {
            /* walked: its kind and how full it was are the walk's, of the moment the chunks are of (a
             * pause's too); only a large object's generation is read now */
            used = c->used;
            flags = c->cls == GHC_LARGE       ? GHC_BF_LARGE
                    : c->cls == GHC_PINNED    ? GHC_BF_PINNED
                    : c->cls == GHC_COMPACT   ? GHC_BF_COMPACT
                    : c->cls == GHC_NONMOVING ? GHC_BF_NONMOVING
                                              : 0;
            gen = c->cls < 0x100 ? c->cls - 1u : here ? (u32)GetLE(dst[i] + 40, 2) : 0;
        } else {
            if (!here)
                continue;
            u64 free = GetLE(dst[i] + 8, 8);
            gen = (u32)GetLE(dst[i] + 40, 2);
            flags = (u32)GetLE(dst[i] + 46, 2);
            used = free > c->addr && free <= c->addr + c->size ? free - c->addr : 0;
        }
        String8 what = flags & GHC_BF_COMPACT     ? Str8Lit("compact region")
                       : flags & GHC_BF_NONMOVING ? Str8Lit("nonmoving segment")
                       : flags & GHC_BF_PINNED    ? Str8Lit("pinned")
                       : flags & GHC_BF_LARGE     ? Str8Lit("large object")
                                                  : Str8Lit("blocks");
        /* its closures, from the start to where it is filled up to (what was read of it) */
        Out lines = OutMake();
        RtTally *tally = PushArray(arena, RtTally, 64);
        u32 tallies = 0, listed = 0, closures = 0, slop = 0;
        b32 whole = b_true;
        u32 end = (u32)Min((u64)got[i], used);
        if (!(flags & (GHC_BF_COMPACT | GHC_BF_NONMOVING))) {
            for (u32 at = 0; at + 8 <= end;) {
                u64 info = GetLE(bytes[i] + at, 8);
                GhcInfo *gi = ghc_info(&g, info);
                u64 words = gi ? ghc_extent(&g, gi, bytes[i], got[i], at, used) : 0;
                if (!gi) {
                    /* slop: what is left of a closure overwritten by a smaller one (a thunk by its
                     * BLACKHOLE or IND), not marked in an optimized runtime. The next closure is the
                     * next word that is an info pointer, a few words on at most */
                    u32 skip = 8;
                    while (skip <= 32 * 8 && at + skip + 8 <= end && !ghc_info(&g, GetLE(bytes[i] + at + skip, 8)))
                        skip += 8;
                    if (skip <= 32 * 8 && at + skip + 8 <= end) {
                        at += skip;
                        slop += skip;
                        continue;
                    }
                }
                if (!words || at + words * 8 > used) {
                    whole = b_false;
                    if (OS_Env("HEAPPOPOTAMUS_DEBUG").size)
                        OutF(&lines, "+%04x  ? info 0x%llx type %u ptrs %u nptrs %u\n", at, (unsigned long long)info,
                             gi ? gi->type : 0, gi ? gi->ptrs : 0, gi ? gi->nptrs : 0);
                    break;
                }
                /* a thunk once evaluated is overwritten with a BLACKHOLE (an IND before GHC 7) pointing to
                 * its value: what most of a busy nursery is, and nothing of the program's own */
                b32 ind = gi->type == 27 || gi->type == 38;
                String8 name = ind             ? Str8Lit("indirection (a thunk, evaluated)")
                               : gi->name.size ? ghc_short(arena, gi->name)
                                               : Str8C(ghc_type_name(gi->type));
                closures++;
                Rt_TallyAdd(tally, &tallies, 64, name);
                if (listed < GHC_LIST) {
                    OutF(&lines, "+%04x  %.*s", at, Str8Expand(name));
                    if (gi->ptrs || gi->nptrs)
                        OutF(&lines, "  %u ptrs %u words", gi->ptrs, gi->nptrs);
                    OutStr(&lines, Str8Lit("\n"));
                    listed++;
                }
                at += (u32)(words * 8);
            }
        }
        /* the most common first */
        Rt_TallySort(tally, tallies);
        Out head = OutMake();
        OutF(&head, "gen %u %.*s, %llu of %llu KB used", gen, Str8Expand(what), (unsigned long long)(used / 1024),
             (unsigned long long)(c->size / 1024));
        if (closures)
            OutF(&head, ", %u closures%s", closures, whole ? (end == used ? "" : " in what was read") : " (then ?)");
        if (slop)
            OutF(&head, ", %u B of slop", slop);
        OutStr(&head, Str8Lit("\n"));
        for (u32 k = 0; k < tallies && k < 4; k++)
            OutF(&head, "  %.*s x%u\n", Str8Expand(tally[k].name), tally[k].count);
        d->lines = Str8Cat2(arena, OutString(&head), OutString(&lines));
        d->no_bytes = closures > 0;
        /* named by its most common closure of the program's own: indirections only if that is all */
        u32 top = 0;
        while (top + 1 < tallies && Str8HasPrefix(tally[top].name, Str8Lit("indirection")))
            top++;
        d->kind = tallies ? Str8F(arena, "gen %u: %.*s x%u", gen, Str8Expand(tally[top].name), tally[top].count)
                          : Str8F(arena, "gen %u %.*s", gen, Str8Expand(what));
        OutRelease(&head);
        OutRelease(&lines);
    }
}

/* lines a described chunk's text has, about, before it is read (a little more rather than less: a
 * box that shrinks a little keeps its place, one that grows moves its neighbours) */
internal u32 ghc_lines(Chunk const *c) {
    /* the most: header, a summary, up to 4 constructors, 12 closures, 4 pointers and "more", full
     * or not (a nursery block fills and empties: its box the same all along) */
    Unused(c);
    return 1 + 1 + 4 + GHC_LIST + 5;
}

/* ---- fields, for a page: each closure's info pointer and payload, said by its info table ---- */

/* what a closure is called: its constructor, else the symbol its info pointer is at, else its type */
/* ---- the info table map (-finfo-table-map): each info table's type, its binding, where in the source ---- */

/*
 * GHC 9.10 on: a node per module (MODULE_ipe_buf), linked from ipeBufferList
 * until the runtime first looks one up (then drained into its own table; the
 * nodes stay where they are): next, compressed, count, tables (the info
 * pointers), entries (24 bytes: table name, closure type, type, label, file,
 * span, each an index in its strings but the closure type), entries' size,
 * strings, strings' size, unit, module. Taken only if those agree with each
 * other; compressed ones (zstd) are left out.
 */

typedef struct {
    String8 ty, label, where; /* its type ("Tree Int"), its binding ("go"), "Toy.hs:12:5-20" */
    String8 unit, module;     /* the package and the module it was compiled in */
    u64 place;                /* HeapPlace.id, once it was asked for (ghc_place_id) */
} GhcIpe;

typedef struct {
    RtCache by_info; /* info pointer -> GhcIpe* (as u64) */
    u32 count;
} GhcIpes;

internal void ghc_ipe_node(Proc *p, Arena *a, GhcIpes *ipes, u64 node) {
    u8 *n = Rt_ReadBytes(p, a, node, 72);
    if (!n)
        return;
    u64 compressed = GetLE(n + 8, 8), count = GetLE(n + 16, 8), tables = GetLE(n + 24, 8), entries = GetLE(n + 32, 8);
    u64 entries_size = GetLE(n + 40, 8), strings = GetLE(n + 48, 8), strings_size = GetLE(n + 56, 8);
    if (compressed || !count || count > (1u << 20) || entries_size != count * 24 || strings_size > (64u << 20))
        return;
    u8 *t = Rt_ReadBytes(p, a, tables, (u32)(count * 8)), *e = Rt_ReadBytes(p, a, entries, (u32)entries_size);
    u8 *str = Rt_ReadBytes(p, a, strings, (u32)strings_size);
    if (!t || !e || !str)
        return;
#define STR(i) ((i) < strings_size ? Str8C((char *)str + (i)) : Str8(0, 0))
    for (u64 i = 0; i < count; i++) {
        u8 *ent = e + i * 24;
        GhcIpe *ipe = PushStruct(a, GhcIpe);
        ipe->ty = STR(GetLE(ent + 8, 4));
        ipe->label = STR(GetLE(ent + 12, 4));
        ipe->unit = STR(GetLE(n + 64, 4));
        ipe->module = STR(GetLE(n + 68, 4));
        String8 file = STR(GetLE(ent + 16, 4)), span = STR(GetLE(ent + 20, 4));
        ipe->where = file.size ? Str8F(a, "%.*s:%.*s", Str8Expand(file), Str8Expand(span)) : Str8(0, 0);
        b32 found;
        u64 *slot = Rt_CacheSlot(&ipes->by_info, GetLE(t + i * 8, 8), &found);
        if (slot)
            *slot = (u64)ipe;
        ipes->count++;
    }
#undef STR
}

internal GhcIpes *ghc_ipes(Proc *p) {
    b32 fresh;
    GhcIpes *ipes = Rt_Kept(p, "ghc-ipe", sizeof(GhcIpes), &fresh);
    if (!fresh)
        return ipes;
    Arena *a = Rt_KeptArena(p);
    /* the nodes: from the list while it has them, else where each module's is */
    enum {
        NODES = 1 << 16
    };
    ArenaTemp t = ScratchGet(&a, 1);
    u64 *nodes = PushArrayNoZero(t.arena, u64, NODES);
    u32 n = 0;
    b32 ok;
    u64 head = Proc_SymbolAddress(p, Str8Lit("ipeBufferList"));
    for (u64 node = head ? Rt_ReadWord(p, head, &ok) : 0; node && n < NODES; node = Rt_ReadWord(p, node, &ok))
        nodes[n++] = node;
    if (!n)
        n = Proc_SymbolsEnding(p, Str8Lit("_ipe_buf"), nodes, NODES);
    u64 places = 0;
    for (u32 i = 0; i < n; i++)
        places += Min(Rt_ReadWord(p, nodes[i] + 16, &ok), 1ull << 20);
    u32 cap = 1024;
    while (cap < 2 * places + 2 && cap < (1u << 23))
        cap *= 2;
    ipes->by_info = Rt_CacheMake(a, cap);
    for (u32 i = 0; i < n; i++)
        ghc_ipe_node(p, a, ipes, nodes[i]);
    ScratchRelease(t);
    return ipes;
}

internal GhcIpe *ghc_ipe(GhcCtx *g, u64 info) {
    GhcIpes *ipes = ghc_ipes(g->p);
    if (!ipes->count)
        return 0;
    b32 found;
    u64 *slot = Rt_CacheSlot(&ipes->by_info, info, &found);
    return found && slot ? (GhcIpe *)*slot : 0;
}

/* a place of GHC's table, "Toy.hs:12:5-20" or "Toy.hs:(12,5)-(14,20)": the file, and the line it begins on (0: none) */
internal u32 ghc_line(String8 where, String8 *file) {
    usize colon = Str8FindByte(where, ':');
    *file = colon == STR8_NOT_FOUND ? where : Str8Prefix(where, colon);
    String8 rest = colon == STR8_NOT_FOUND ? Str8(0, 0) : Str8Skip(where, colon + 1);
    if (rest.size && rest.str[0] == '(')
        rest = Str8Skip(rest, 1);
    u32 line = 0;
    for (usize i = 0; i < rest.size && rest.str[i] >= '0' && rest.str[i] <= '9' && line < 100000000; i++)
        line = line * 10 + (rest.str[i] - '0');
    return line;
}

/* the line of GHC's table that makes closures with this info table: line, file, in, module and id. false: the table says none */
internal b32 ghc_place(GhcCtx *g, Arena *arena, u64 info, HeapPlace *out) {
    GhcIpe *ipe = ghc_ipe(g, info);
    if (!ipe || !ipe->where.size)
        return b_false;
    String8 inner = Str8Lit("GHC.Internal.");
    out->line = ghc_line(ipe->where, &out->file);
    out->in = ipe->label;
    out->module = Str8HasPrefix(ipe->module, inner)
                      ? Str8F(arena, "GHC.%.*s", Str8Expand(Str8Skip(ipe->module, inner.size)))
                      : ipe->module;
    if (!ipe->place && out->line)
        ipe->place = Rt_PlaceId(out->module, out->in, out->file, out->line);
    out->id = ipe->place;
    return b_true;
}

/* its id alone; 0: not known */
internal u64 ghc_place_id(GhcCtx *g, u64 info) {
    GhcIpe const *ipe = ghc_ipe(g, info);
    if (!ipe || !ipe->where.size || ipe->place)
        return ipe ? ipe->place : 0;
    ArenaTemp t = ScratchGet(0, 0);
    HeapPlace place = { 0 };
    (void)ghc_place(g, t.arena, info, &place);
    ScratchRelease(t);
    return place.id;
}

/* what the info table map says of a closure: ", type Tree Int, made in go at Toy.hs:12:5-20"; empty if nothing */
internal String8 ghc_ipe_text(GhcCtx *g, u64 info) {
    GhcIpe *ipe = ghc_ipe(g, info);
    if (!ipe)
        return Str8(0, 0);
    String8 out = Str8(0, 0);
    if (ipe->ty.size)
        out = Str8F(g->arena, ", type %.*s", Str8Expand(ipe->ty));
    if (ipe->label.size)
        out = Str8F(g->arena, "%.*s, made in %.*s", Str8Expand(out), Str8Expand(ipe->label));
    if (ipe->where.size)
        out = Str8F(g->arena, "%.*s at %.*s", Str8Expand(out), Str8Expand(ipe->where));
    return out;
}

internal String8 ghc_called(GhcCtx *g, GhcInfo *gi, u64 info) {
    if (gi->type == 27 || gi->type == 38)
        return Str8Lit("indirection (a thunk, evaluated)");
    if (gi->name.size)
        return ghc_short(g->arena, gi->name);
    Symbol sym = Proc_Symbol(g->p, g->maps, info + 1, g->arena);
    if (sym.name.size)
        return Str8F(g->arena, "%.*s (%s)", Str8Expand(Sym_Readable(g->arena, sym.name)), ghc_type_name(gi->type));
    return Str8C(ghc_type_name(gi->type));
}

internal b32 ends_with(String8 s, String8 end) {
    return s.size >= end.size && Str8Match(Str8Suffix(s, end.size), end);
}

/* a boxed primitive's payload, as its value: I# 37, D# 2.5, C# 'x' (0: not one of those) */
internal String8 ghc_boxed(Arena *arena, String8 con, u64 v) {
    if (ends_with(con, Str8Lit(".I#")))
        return Str8F(arena, "Int %lld", (long long)(i64)v);
    if (ends_with(con, Str8Lit(".W#")))
        return Str8F(arena, "Word %llu", (unsigned long long)v);
    if (ends_with(con, Str8Lit(".D#"))) {
        f64 d;
        MemCopy(&d, &v, 8);
        return Str8F(arena, "Double %.*s", Str8Expand(Rt_Real(arena, d, 8)));
    }
    if (ends_with(con, Str8Lit(".C#")))
        return v >= 32 && v < 127 ? Str8F(arena, "Char '%c'", (char)v)
                                  : Str8F(arena, "Char U+%04llx", (unsigned long long)v);
    return Str8(0, 0);
}

/* the closure at `at` (from the chunk's start; bytes from base): its words in [from, to). hdr: its first
 * words (hdr_got bytes of them), for what its header says of the rest */
internal void ghc_closure_fields(GhcCtx *g, RtFields *f, PageView const *page, u64 at, GhcInfo *gi, u64 words,
                                 u8 const *hdr, u32 hdr_got) {
    u8 const *bytes = page->bytes;
    u32 got = page->got;
    u64 base = page->base, from = page->from, to = page->to;
    Arena *arena = g->arena;
    u64 info = Rt_WordAt(hdr, hdr_got, 0);
    String8 name = ghc_called(g, gi, info);
    u32 t = gi->type;
    u32 head = t >= 15 && t <= 22 ? 2 : 1; /* a thunk's header has a word more */
    for (u64 w = 0; w < words; w++) {
        u64 off = at + w * 8;
        if (off + 8 <= from || off >= to || off < base || off + 8 > base + got)
            continue;
        u64 v = GetLE(bytes + (off - base), 8), ptr = 0;
        String8 note;
        if (w == 0) {
            note = gi->ptrs || gi->nptrs
                       ? Str8F(arena, "info: %.*s, %u pointer%s %u word%s", Str8Expand(name), gi->ptrs,
                               gi->ptrs == 1 ? "" : "s", gi->nptrs, gi->nptrs == 1 ? "" : "s")
                       : Str8F(arena, "info: %.*s", Str8Expand(name));
            note = Str8Cat2(arena, note, ghc_ipe_text(g, info)); /* its type, binding, source: if built so */
        } else if (w < head) {
            note = Str8Lit("thunk: a word kept for when it is evaluated");
        } else if (t == 27 || t == 38 || t == 47 || t == 48) {
            note = Str8F(arena, "%s -> 0x%llx", t >= 47 ? "IORef / MutVar: its value" : "evaluated to",
                         (unsigned long long)v);
            ptr = v;
        } else if (t == 42) {
            note = w == 1 ? Str8F(arena, "ByteArray: %llu bytes", (unsigned long long)v)
                          : Str8F(arena, "ByteArray, bytes %llu..%llu", (unsigned long long)((w - 2) * 8),
                                  (unsigned long long)((w - 2) * 8 + 7));
        } else if (t >= 43 && t <= 46) {
            u64 n = Rt_WordAt(hdr, hdr_got, 8);
            if (w == 1)
                note = Str8F(arena, "Array: %llu elements", (unsigned long long)v);
            else if (w == 2)
                note = Str8Lit("Array: its size with the card table");
            else if (w - 3 < n) {
                note =
                    Str8F(arena, "Array, element %llu -> 0x%llx", (unsigned long long)(w - 3), (unsigned long long)v);
                ptr = v;
            } else
                note = Str8Lit("Array: card table");
        } else if (t >= 59 && t <= 62) {
            note = w == 1 ? Str8F(arena, "SmallArray: %llu elements", (unsigned long long)v)
                          : Str8F(arena, "SmallArray, element %llu -> 0x%llx", (unsigned long long)(w - 2),
                                  (unsigned long long)v);
            ptr = w == 1 ? 0 : v;
        } else if (t == 25 && w == 1) {
            note = Str8F(arena, "partial application: arity %u, %u argument%s given", (u32)v, (u32)(v >> 32),
                         (u32)(v >> 32) == 1 ? "" : "s");
        } else if (t == 25 && w == 2) {
            note = Str8F(arena, "partial application of -> 0x%llx", (unsigned long long)v);
            ptr = v;
        } else if (w - head < gi->ptrs && (t <= 22 || t == 50 || t == 51)) {
            note = Str8F(arena, "%.*s, pointer %llu -> 0x%llx", Str8Expand(name), (unsigned long long)(w - head),
                         (unsigned long long)v);
            ptr = v;
        } else if (t <= 22 || t == 50 || t == 51) {
            String8 boxed = ghc_boxed(arena, name, v);
            note = boxed.size
                       ? Str8F(arena, "%.*s: %.*s", Str8Expand(name), Str8Expand(boxed))
                       : Str8F(arena, "%.*s, word %llu = %lld (0x%llx)", Str8Expand(name),
                               (unsigned long long)(w - head - gi->ptrs), (long long)(i64)v, (unsigned long long)v);
        } else {
            note = Str8F(arena, "%.*s, word %llu", Str8Expand(name), (unsigned long long)w);
        }
        Rt_FieldAdd(f, arena, off, 8, note, ptr);
    }
}

internal u32 ghc_fields(Proc *p, Chunk const *ch, PageView const *page, Arena *arena, ChunkField **out) {
    u8 const *bytes = page->bytes;
    u32 got = page->got;
    u64 base = page->base, from = page->from, to = page->to;
    if (!ch->allocator)
        return 0;
    GhcCtx g = ghc_ctx(p, arena);
    RtFields f = { 0 };
    u64 used = ch->used ? ch->used : ch->size;
    if (base) {
        /* past what is read to walk: one closure only, a large object's, from its start */
        if (ch->cls != GHC_LARGE)
            return 0;
        u8 *head = Rt_ReadBytes(p, arena, ch->addr, 24);
        GhcInfo *gi = head ? ghc_info(&g, GetLE(head, 8)) : 0;
        u64 words = gi ? ghc_size(gi, head, 24, 0) : 0;
        if (!words)
            return 0;
        ghc_closure_fields(&g, &f, page, 0, gi, words, head, 24);
    } else {
        for (u64 at = 0; at + 8 <= Min((u64)got, used) && at < to;) {
            u64 info = GetLE(bytes + at, 8);
            GhcInfo *gi = ghc_info(&g, info);
            u64 words = gi ? ghc_extent(&g, gi, bytes, got, at, used) : 0;
            if (!gi) {
                /* slop: the rest of a closure overwritten by a smaller one; the next is the next info pointer */
                u64 skip = 8;
                while (skip <= 32 * 8 && at + skip + 8 <= got && !ghc_info(&g, GetLE(bytes + at + skip, 8)))
                    skip += 8;
                if (skip > 32 * 8 || at + skip + 8 > got)
                    break;
                if (at + skip > from)
                    Rt_FieldAdd(&f, arena, at, (u32)skip,
                                Str8Lit("slop: the rest of a closure overwritten by a smaller one"), 0);
                at += skip;
                continue;
            }
            if (!words || at + words * 8 > used)
                break;
            if (at + words * 8 > from)
                ghc_closure_fields(&g, &f, page, at, gi, words, bytes + at, (u32)(got - at));
            at += words * 8;
        }
        if (used < ch->size && used < to && used + 8 > from)
            Rt_FieldAdd(&f, arena, used, (u32)Min(ch->size - used, to - used), Str8Lit("free: not filled yet"), 0);
    }
    /* what each pointer points to: its info pointer (the tag bits off), and a word of payload for a box */
    u32 np = 0;
    for (u32 i = 0; i < f.count; i++)
        np += f.ref[i] != 0;
    if (np) {
        u64 *src = PushArrayNoZero(arena, u64, np);
        u8 **dst = PushArrayNoZero(arena, u8 *, np);
        u32 *want = PushArrayNoZero(arena, u32, np), *had = PushArray(arena, u32, np);
        u32 *which = PushArrayNoZero(arena, u32, np), k = 0;
        for (u32 i = 0; i < f.count; i++)
            if (f.ref[i]) {
                src[k] = f.ref[i] & ~7ull;
                dst[k] = PushArrayNoZero(arena, u8, 24);
                want[k] = 16;
                which[k++] = i;
            }
        Proc_ReadMany(p, src, dst, want, had, np);
        for (u32 j = 0; j < np; j++) {
            if (had[j] < 8)
                continue;
            u64 info = GetLE(dst[j], 8);
            GhcInfo *gi = ghc_info(&g, info);
            if (!gi)
                continue;
            String8 called = ghc_called(&g, gi, info);
            GhcIpe *ipe = gi->name.size ? 0 : ghc_ipe(&g, info);
            if (ipe && ipe->label.size)
                called = Str8F(arena, "%.*s (made in %.*s)", Str8Expand(called), Str8Expand(ipe->label));
            String8 boxed = had[j] >= 16 ? ghc_boxed(arena, called, GetLE(dst[j] + 8, 8)) : Str8(0, 0);
            u32 tag = (u32)(f.ref[which[j]] & 7);
            ChunkField *it = &f.items[which[j]];
            it->note = Str8F(arena, "%.*s %.*s%s", Str8Expand(it->note), Str8Expand(boxed.size ? boxed : called),
                             tag ? " (evaluated)" : "");
        }
    }
    *out = f.items;
    return f.count;
}

/* ---- the heap by type ---- */

/* one closure after another in what was read of a block group (bytes: its first `got`, filled up to `used`) */
typedef struct {
    GhcCtx *g;
    u8 const *bytes;
    u64 got, used;
    u64 at, next; /* the closure's place, and where the one after it begins */
    u64 info, words;
    GhcInfo *gi;
    u64 passed; /* bytes passed over that were no closure */
    /* a segment of the collector that doesn't move (--nonmoving-gc): slots of one size, each with a mark; 0: a block */
    u32 slot, slots, at_slot;
    u64 slots_from;
} GhcWalker;

/* is a slot of a segment in use: marked by the last collection, or before the next free one, and so given out since */
internal b32 slot_used(GhcWalker const *w, u32 i) {
    return i < GetLE(w->bytes + 16, 2) || w->bytes[18 + i];
}

internal b32 ghc_next_slot(GhcWalker *w) {
    for (; w->at_slot < w->slots; w->at_slot++) {
        u64 at = w->slots_from + (u64)w->at_slot * w->slot;
        if (!slot_used(w, w->at_slot) || at + w->slot > w->got)
            continue;
        w->info = GetLE(w->bytes + at, 8);
        w->gi = ghc_info(w->g, w->info);
        w->words = w->gi ? ghc_extent(w->g, w->gi, w->bytes, (u32)w->got, at, at + w->slot) : 0;
        if (!w->words || w->words * 8 > w->slot) {
            w->passed += w->slot;
            continue;
        }
        w->at = at;
        w->at_slot++;
        return b_true;
    }
    return b_false;
}

internal b32 ghc_next(GhcWalker *w) {
    if (w->slot)
        return ghc_next_slot(w);
    u64 end = Min(w->got, w->used);
    for (u64 at = w->next; at + 8 <= end; at += 8) {
        w->info = GetLE(w->bytes + at, 8);
        w->gi = ghc_info(w->g, w->info);
        if (!w->gi) {
            /* the rest of a closure overwritten by a smaller one; in the nursery also what was begun and not made */
            w->passed += 8;
            continue;
        }
        w->at = at;
        w->words = ghc_extent(w->g, w->gi, w->bytes, (u32)Min(w->got, 0xfffffff0ull), at, w->used);
        if (!w->words || at + w->words * 8 > w->used) {
            w->passed += 8; /* (it only looked like one) */
            continue;
        }
        w->next = at + w->words * 8;
        return b_true;
    }
    w->at = w->next = end;
    return b_false;
}

/* A walker over what was read of a block group; desc: its descriptor. Of a segment that says how big its slots are, by
 * a number that means one thing since GHC 9.8 (the 16 smallest sizes a word apart, then doubled ones) and the size's
 * logarithm before: taken is the one by which more of its slots hold a closure that fits them */
internal GhcWalker ghc_walker(GhcCtx *g, Chunk const *c, u8 const *desc, u8 const *bytes, u64 got) {
    enum {
        HEAD = 24,
        DENSE = 16
    };
    GhcWalker w = { .g = g, .bytes = bytes, .got = got, .used = c->used };
    if (c->cls != GHC_NONMOVING || got < c->size)
        return w;
    u32 number = (u32)GetLE(desc + 8, 2), best = 0;
    u32 sizes[2] = { number < DENSE       ? 8 * (number + 1)
                     : number < DENSE + 7 ? 256u << (number - DENSE)
                                          : 0,
                     (number & 0xff) >= 3 && (number & 0xff) < 13 ? 1u << (number & 0xff) : 0 };
    GhcWalker found = w;
    found.got = 0; /* (neither: nothing of it is read) */
    if (GetLE(desc + 8, 8) == c->addr || GetLE(desc + 8, 8) == c->addr + c->size)
        found.slot = 8; /* a segment kept for later: it has no size yet, and nothing in it (`slots` is 0) */
    for (u32 k = 0; k < 2; k++) {
        if (!sizes[k])
            continue;
        GhcWalker try = w;
        try.slot = sizes[k];
        try.slots = (u32)((c->size - HEAD) / (sizes[k] + 1));
        try.slots_from = (HEAD + try.slots + 7) & ~7ull;
        GhcWalker count = try;
        u32 hits = 0, used = 0;
        while (used < try.slots && !slot_used(&try, used))
            used++;
        if (used == try.slots && !best)
            found = try; /* nothing in it yet: any size says so */
        while (ghc_next_slot(&count))
            hits++;
        if (hits > best) {
            best = hits;
            found = try;
        }
    }
    return found;
}

/* a letter by its number, as UTF-8 */
internal u32 letter(u8 *out, u32 c) {
    if (c < 0x80)
        return out[0] = (u8)c, 1;
    if (c < 0x800)
        return out[0] = (u8)(0xc0 | c >> 6), out[1] = (u8)(0x80 | (c & 0x3f)), 2;
    if (c < 0x10000)
        return out[0] = (u8)(0xe0 | c >> 12), out[1] = (u8)(0x80 | (c >> 6 & 0x3f)), out[2] = (u8)(0x80 | (c & 0x3f)),
               3;
    out[0] = (u8)(0xf0 | (c >> 18 & 7)), out[1] = (u8)(0x80 | (c >> 12 & 0x3f));
    return out[2] = (u8)(0x80 | (c >> 6 & 0x3f)), out[3] = (u8)(0x80 | (c & 0x3f)), 4;
}

/* GHC's names in a program's symbols: `Main_zdwinsert_info` is $winsert of Main */
internal String8 ghc_zdecode(Arena *arena, String8 z) {
    static struct {
        char code[3];
        char const *is;
    } const codes[] = { { "zz", "z" }, { "zi", "." }, { "zd", "$" }, { "zu", "_" },  { "zq", "'" },
                        { "zm", "-" }, { "zp", "+" }, { "zt", "*" }, { "zs", "/" },  { "zv", "%" },
                        { "zc", "^" }, { "ze", "=" }, { "zg", ">" }, { "zl", "<" },  { "zn", "!" },
                        { "zh", "#" }, { "za", "&" }, { "zb", "|" }, { "zr", "\\" }, { "ZZ", "Z" },
                        { "ZC", ":" }, { "ZL", "(" }, { "ZR", ")" }, { "ZM", "[" },  { "ZN", "]" } };
    u8 *out = PushArrayNoZero(arena, u8, z.size + 1);
    usize n = 0;
    for (usize i = 0; i < z.size; i++) {
        char const *is = 0;
        for (u32 c = 0; c < ArrayCount(codes) && i + 1 < z.size && (z.str[i] == 'z' || z.str[i] == 'Z') && !is; c++)
            if (z.str[i] == (u8)codes[c].code[0] && z.str[i + 1] == (u8)codes[c].code[1])
                is = codes[c].is;
        if (!is && z.str[i] == 'z' && i + 1 < z.size && z.str[i + 1] >= '0' && z.str[i + 1] <= '9') {
            /* any other letter by its number, in hex: `z0e4U`, `zf6U` with a 0 before what isn't a digit */
            u32 number = 0;
            usize k = i + 1;
            for (; k < z.size && k < i + 8; k++) {
                u8 d = z.str[k];
                if (d >= '0' && d <= '9')
                    number = number * 16 + d - '0';
                else if (d >= 'a' && d <= 'f')
                    number = number * 16 + d - 'a' + 10;
                else
                    break;
            }
            if (k < z.size && z.str[k] == 'U' && number < 0x110000) {
                n += letter(out + n, number);
                i = k;
                continue;
            }
        }
        out[n++] = is ? (u8)*is : z.str[i];
        i += is != 0;
    }
    return Str8(out, n);
}

/* a package as it is called: "containers" of "containers-0.7" and of "aeson-2.2.3.0-9JqX..." */
internal String8 ghc_package(String8 unit) {
    for (usize i = 0; i + 1 < unit.size; i++)
        if (unit.str[i] == '-' && unit.str[i + 1] >= '0' && unit.str[i + 1] <= '9')
            return Str8Prefix(unit, i);
    return unit;
}

#define GHC_TOLD                                                                                                       \
    "The program's own: what is of the package `main`, of one built in place (cabal, stack), or of one called as the " \
    "program is"

/* is a package the program's own (GHC_TOLD)? */
internal b32 ghc_own(Proc *p, String8 unit) {
    String8 program = Proc_Program(p), package = ghc_package(unit);
    usize slash = Str8FindByteRev(program, '/');
    if (slash != STR8_NOT_FOUND)
        program = Str8Skip(program, slash + 1);
    return Str8Match(unit, Str8Lit("main")) || Str8FindSubstr(unit, Str8Lit("-inplace")) != STR8_NOT_FOUND ||
           Str8Match(package, program);
}

/* What the words are that a type's objects keep in themselves (a strict Int, a Double): GHC doesn't say. So of each of the
 * first places it is counted what the values there look like, those of 0 left out, which look like anything. One value says
 * little (of many random words one looks like a Double), and one garbled object must not decide for all */
#define GHC_PLACES 16
typedef struct {
    u32 seen[GHC_PLACES], real[GHC_PLACES], single[GHC_PLACES]; /* of so many, those like a Double, and like a Float */
} WordsSeen;

typedef enum {
    Word_Whole,
    Word_Real,   /* a Double */
    Word_Single, /* a Float */
} WordKind;

internal b32 like_real(u64 v) {
    i64 whole = (i64)v;
    f64 real;
    MemCopy(&real, &v, 8);
    f64 much = real < 0 ? -real : real;
    return (whole > (1ll << 53) || whole < -(1ll << 53)) && much >= 1e-9 && much <= 1e15;
}

/* by its lower half: in the upper one stands what was there before, as GHC writes the half alone */
internal b32 like_single(u64 v) {
    f32 single;
    u32 low = (u32)v;
    MemCopy(&single, &low, 4);
    f64 much = single < 0 ? -(f64)single : (f64)single;
    return much >= 1e-3 && much <= 1e7;
}

internal void words_see(WordsSeen *seen, u32 place, u64 v) {
    if (place >= GHC_PLACES || !v || seen->seen[place] == 0xffffffff)
        return;
    seen->seen[place]++;
    seen->real[place] += like_real(v) != 0;
    seen->single[place] += like_single(v) != 0;
}

/* what a place holds: what nearly all values there look like; else a whole number, which any of them is */
internal WordKind place_holds(WordsSeen const *seen, u32 place) {
    if (place >= GHC_PLACES)
        return Word_Whole;
    u64 nearly = (u64)seen->seen[place] * 19;
    return (u64)seen->real[place] * 20 > nearly     ? Word_Real
           : (u64)seen->single[place] * 20 > nearly ? Word_Single
                                                    : Word_Whole;
}

/* The types met so far, kept from look to look: what an info pointer is of does not change while the program runs, and
 * its symbols and places are slow to ask. Their counts are of the last look */
typedef struct {
    GhcCtx g; /* its arena is the kept one */
    Arena *arena;
    HeapType *types;
    WordsSeen *words; /* by type */
    u32 count, cap;
    RtCache by_key;  /* a key's hash -> its place in `types` + 1 */
    RtCache by_info; /* an info pointer -> the same */
} GhcCensus;

internal u32 census_type(GhcCensus *c, HeapType type) {
    b32 found;
    u64 *slot = Rt_CacheSlot(&c->by_key, Str8Hash(type.key), &found);
    if (found)
        return (u32)*slot - 1;
    if (!slot)
        return 0; /* more types than are kept: the first has them (`other`) */
    if (c->count == c->cap) {
        u32 cap = c->cap * 2;
        HeapType *more = PushArrayNoZero(c->arena, HeapType, cap);
        WordsSeen *words = PushArray(c->arena, WordsSeen, cap);
        MemCopy(more, c->types, c->count * sizeof(HeapType));
        MemCopy(words, c->words, c->count * sizeof(WordsSeen));
        c->types = more;
        c->words = words;
        c->cap = cap;
    }
    c->types[c->count++] = type;
    *slot = c->count;
    return c->count - 1;
}

internal HeapType ghc_plain(char const *name, TypeWhose whose, TypeKind kind) {
    return (HeapType){ .key = Str8C(name), .name = Str8C(name), .whose = (u8)whose, .kind = (u8)kind };
}

/* a thunk's or a function's: named by the table of places if the program has one, else by its symbol */
internal HeapType ghc_code_type(GhcCensus *c, u64 info, TypeKind kind) {
    Arena *arena = c->arena;
    char const *what = kind == Type_Thunk ? "thunk" : "function";
    HeapType type = { .kind = (u8)kind, .whose = Whose_Library };
    GhcIpe *ipe = ghc_ipe(&c->g, info);
    if (ipe && ipe->module.size) {
        type.module = ipe->module;
        type.whose = ghc_own(c->g.p, ipe->unit) ? Whose_Own : Whose_Library;
        type.name = ipe->label.size ? ipe->label : Str8F(arena, "a %s without a name", what);
        type.made =
            ipe->where.size ? Str8F(arena, "%.*s, %.*s", Str8Expand(type.name), Str8Expand(ipe->where)) : Str8(0, 0);
        type.key = Str8F(arena, "%s %.*s:%.*s %.*s", what, Str8Expand(type.module), Str8Expand(type.name),
                         Str8Expand(ipe->where));
        return type;
    }
    /* The first symbol from here on: this one's, if it has any; else (it is local, or inside another function) that of
     * what comes after it, which is of the same module, GHC laying a module's code in one piece, and tells no more.
     * [PACKAGE_]Module_name_info, each written so that it has no `_` of its own; the package `main` is left out */
    Symbol sym = Proc_SymbolAfter(c->g.p, c->g.maps, info, arena);
    String8 end = Str8Lit("_info"), rest = sym.written, part[4];
    if (ends_with(rest, end))
        rest = Str8Prefix(rest, rest.size - end.size);
    u32 parts = 0;
    while (rest.size && parts < ArrayCount(part))
        part[parts++] = ghc_zdecode(arena, Str8Eat(&rest, '_'));
    b32 itself = sym.written.size && Proc_SymbolAddress(c->g.p, sym.written) == info;
    b32 packaged = parts >= 3 && part[0].size && !(part[0].str[0] >= 'A' && part[0].str[0] <= 'Z');
    b32 own = parts >= 2 && !packaged && part[0].size && part[0].str[0] >= 'A' && part[0].str[0] <= 'Z';
    if (Str8HasPrefix(sym.written, Str8Lit("stg_")) || (!packaged && !own)) {
        type.whose = Whose_Runtime;
        type.name = itself ? sym.written : Str8F(arena, "a %s without a name", what);
    } else {
        type.module = part[packaged ? 1 : 0];
        type.whose = own || ghc_own(c->g.p, part[0]) ? Whose_Own : Whose_Library;
        type.name = itself ? part[packaged ? 2 : 1] : Str8F(arena, "a %s without a name", what);
    }
    if (Str8HasPrefix(type.module, Str8Lit("GHC.Internal.")))
        type.module = Str8F(arena, "GHC.%.*s", Str8Expand(Str8Skip(type.module, 13)));
    type.key = Str8F(arena, "%s %.*s:%.*s", what, Str8Expand(type.module), Str8Expand(type.name));
    return type;
}

/* what is built into the language, and in no module's source; a program has it from this one */
#define GHC_PRIMITIVE "GHC.Exts"
internal HeapType ghc_primitive(char const *name, TypeKind kind) {
    HeapType type = ghc_plain(name, Whose_Library, kind);
    type.module = Str8Lit(GHC_PRIMITIVE);
    return type;
}

/* a constructor's name as its table has it, PACKAGE:Module.Name, in its parts; the name an operator's perhaps (`:|`, `.:`) */
typedef struct {
    String8 unit, module, name;
} GhcCon;

internal GhcCon ghc_con(String8 whole) {
    GhcCon con = { .name = whole };
    con.unit = Str8Eat(&con.name, ':');
    usize dot = STR8_NOT_FOUND;
    for (usize i = 0; i < con.name.size && con.name.str[i] >= 'A' && con.name.str[i] <= 'Z';) {
        while (i < con.name.size && con.name.str[i] != '.')
            i++;
        if (i + 1 >= con.name.size)
            break;
        dot = i++;
    }
    if (dot != STR8_NOT_FOUND) {
        con.module = Str8Prefix(con.name, dot);
        con.name = Str8Skip(con.name, dot + 1);
    }
    return con;
}

/* a constructor that has nothing but bytes: a Text, a ByteString, long or short */
internal b32 ghc_is_bytes(String8 module, String8 name) {
    b32 text = Str8HasPrefix(module, Str8Lit("Data.Text")), bytes = Str8HasPrefix(module, Str8Lit("Data.ByteString"));
    return (text && Str8Match(name, Str8Lit("Text"))) ||
           (bytes && (Str8Match(name, Str8Lit("BS")) || Str8Match(name, Str8Lit("SBS"))));
}

/* What GHC makes for itself while a program runs, by what its source calls it: a table of its own for each. Another, or a
 * program without symbols: by the kind alone */
internal HeapType ghc_runtime_type(GhcCensus *c, u64 info, GhcInfo const *gi) {
    struct {
        char const *called, *name;
        u8 whose;
    } const known[] = {
        { "TVAR_WATCH_QUEUE", "a wait for a TVar to change", Whose_Runtime },
        { "TREC_HEADER", "an STM transaction", Whose_Runtime },
        { "TREC_CHUNK", "an STM transaction's log", Whose_Runtime },
        { "MVAR_TSO_QUEUE", "a wait for an MVar", Whose_Runtime },
        { "BLOCKING_QUEUE", "a wait for a value another thread computes", Whose_Runtime },
        { "MSG_BLACKHOLE", "a wait for a value another thread computes", Whose_Runtime },
        { "MSG_THROWTO", "an exception on its way to another thread", Whose_Runtime },
        { "MSG_TRY_WAKEUP", "a message between GHC's own threads", Whose_Runtime },
        { "MSG_CLONE_STACK", "a message between GHC's own threads", Whose_Runtime },
        { "MSG_NULL", "a message between GHC's own threads", Whose_Runtime },
        { "DEAD_WEAK", "a weak pointer whose object is gone", Whose_Runtime },
        { "C_FINALIZER_LIST", "a C function to call when an object is gone", Whose_Runtime },
        { "BCO", "byte code (GHCi's)", Whose_Runtime },
        { "WHITEHOLE", "an object GHC is changing just now", Whose_Runtime },
        { "CONTINUATION", "a captured continuation", Whose_Runtime },
        { "STABLE_NAME", "StableName", Whose_Library },
        { "PROMPT_TAG", "PromptTag", Whose_Library },
    };
    u32 t = gi->type;
    String8 called = gi->name.size ? gi->name : Str8C(ghc_type_name(t));
    for (u32 i = 0; i < ArrayCount(known); i++)
        /* (PRIM and MUT_PRIM are one kind for many: which it is, its table's symbol says) */
        if (Str8Match(called, Str8C(known[i].called)) ||
            ((t == 50 || t == 51) &&
             Proc_SymbolAddress(c->g.p, Str8F(c->arena, "stg_%s_info", known[i].called)) == info)) {
            HeapType type = ghc_plain(known[i].name, known[i].whose, Type_Other);
            if (type.whose == Whose_Library)
                type.module = Str8Lit(GHC_PRIMITIVE);
            return type;
        }
    if ((t >= 29 && t <= 36) || (t >= 55 && t <= 57))
        return ghc_plain("a frame of a thread's stack", Whose_Runtime, Type_Other);
    HeapType type = ghc_plain("", Whose_Runtime, Type_Other);
    type.key = type.name = Str8F(c->arena, "GHC's own (%.*s)", Str8Expand(called));
    return type;
}

/* what type the closures of an info pointer are of: its place in the census */
internal u32 census_of(GhcCensus *c, u64 info, GhcInfo const *gi) {
    b32 found;
    u64 *slot = Rt_CacheSlot(&c->by_info, info, &found);
    if (found)
        return (u32)*slot - 1;
    u32 t = gi->type;
    HeapType type;
    if (gi->name.size && Str8FindByte(gi->name, ':') != STR8_NOT_FOUND) { /* (without a package: the runtime's own) */
        GhcCon con = ghc_con(gi->name);
        type = (HeapType){ .key = gi->name,
                           .module = con.module,
                           .name = con.name,
                           .kind = ghc_is_bytes(con.module, con.name) ? Type_Bytes : Type_Value,
                           .whose = ghc_own(c->g.p, con.unit) ? Whose_Own : Whose_Library };
        if (Str8HasPrefix(type.module, Str8Lit("GHC.Internal.")))
            type.module = Str8F(c->arena, "GHC.%.*s", Str8Expand(Str8Skip(type.module, 13)));
    } else if (t >= 8 && t <= 14) {
        type = ghc_code_type(c, info, Type_Function);
    } else if (t >= 15 && t <= 21) {
        type = ghc_code_type(c, info, Type_Thunk);
    } else {
        type = t == 22              ? ghc_plain("one field of a value, not taken yet", Whose_Library, Type_Thunk)
               : t == 24            ? ghc_plain("a function applied, not computed yet", Whose_Library, Type_Thunk)
               : t == 25            ? ghc_plain("a function with some of its arguments", Whose_Library, Type_Function)
               : t == 26            ? ghc_plain("a computation that was broken off", Whose_Runtime, Type_Thunk)
               : t == 27 || t == 38 ? ghc_plain("what is left of an evaluated thunk", Whose_Runtime, Type_Other)
               : t == 39 || t == 40 ? ghc_primitive("MVar", Type_Other)
               : t == 41            ? ghc_primitive("TVar", Type_Other)
               : t == 42            ? ghc_primitive("ByteArray", Type_Bytes)
               : t >= 43 && t <= 46 ? ghc_primitive("Array", Type_Array)
               : t == 47 || t == 48 ? ghc_primitive("IORef, STRef (MutVar)", Type_Other)
               : t == 49            ? ghc_primitive("weak pointer", Type_Other)
               : t >= 59 && t <= 62 ? ghc_primitive("SmallArray", Type_Array)
               : t == 52            ? ghc_plain("a Haskell thread", Whose_Runtime, Type_Other)
               : t == 53            ? ghc_plain("a Haskell thread's stack", Whose_Runtime, Type_Other)
                                    : ghc_runtime_type(c, info, gi);
    }
    u32 at = census_type(c, type);
    if (slot)
        *slot = at + 1;
    return at;
}

#include "ghc_records.h"

/* The closure's pointers, for what it holds: where they are from its start, in words. Those of a kind whose layout isn't
 * by its info table (a stack, a thread) are left out */
internal void ghc_pointers(GhcWalker const *w, u64 *first, u64 *count) {
    u32 t = w->gi->type;
    *first = t >= 15 && t <= 22 ? 2 : 1;
    *count = 0;
    if (t <= 22 || t == 50 || t == 51)
        *count = w->gi->ptrs;
    else if (t >= 43 && t <= 46)
        *first = 3, *count = Rt_WordAt(w->bytes, (u32)Min(w->got, 0xfffffff0ull), (u32)w->at + 8);
    else if (t >= 59 && t <= 62)
        *first = 2, *count = Rt_WordAt(w->bytes, (u32)Min(w->got, 0xfffffff0ull), (u32)w->at + 8);
    else if (t == 47 || t == 48 || t == 27 || t == 38)
        *count = 1;
    else if (t >= 39 && t <= 41)
        *count = 3;
    else if (t == 25)
        *first = 2, *count = 1; /* the function; its arguments may be numbers */
    u64 have = w->got > w->at ? (w->got - w->at) / 8 : 0;
    *count = *first >= Min(have, w->words) ? 0 : Min(*count, Min(have, w->words) - *first);
}

/* what is read of a block group to count it: a big object's beginning says what it is, and what it holds */
#define GHC_COUNTED(c) ((c)->cls == GHC_LARGE ? Min((c)->used, (u64)KB(256)) : (c)->used)

internal GhcCensus *ghc_census(Proc *p, Arena *arena) {
    enum {
        INFOS = 1 << 17,
        TYPES = 1 << 15
    };
    b32 fresh;
    GhcCensus *c = Rt_Kept(p, "ghc types", sizeof(GhcCensus), &fresh);
    RtCache infos = c->g.by_info;
    c->g = ghc_ctx(p, arena); /* (its mappings are of now) */
    c->g.arena = c->arena = Rt_KeptArena(p);
    c->g.by_info = infos;
    if (fresh) {
        c->cap = 4; /* (so small that it grows in every program, and in every test) */
        c->g.by_info = Rt_CacheMake(c->arena, INFOS);
        c->by_info = Rt_CacheMake(c->arena, INFOS);
        c->by_key = Rt_CacheMake(c->arena, TYPES);
        c->types = PushArrayNoZero(c->arena, HeapType, c->cap);
        c->words = PushArray(c->arena, WordsSeen, c->cap);
        census_type(c, ghc_plain("other", Whose_Runtime, Type_Other));
    }
    return c;
}

/* links counted: from type and to type -> how many */
typedef struct {
    RtCache by_pair;
    HeapTypeLink *items;
    u32 count, cap;
} GhcLinks;

internal void link_add(GhcLinks *l, u32 from, u32 to) {
    b32 found;
    u64 *slot = Rt_CacheSlot(&l->by_pair, ((u64)from << 32 | to) + 1, &found);
    if (!found) {
        if (!slot || l->count == l->cap)
            return;
        l->items[l->count++] = (HeapTypeLink){ from, to, 0 };
        *slot = l->count;
    }
    l->items[*slot - 1].count++;
}

/* the block groups as they were read, found by an address in them */
typedef struct {
    Chunk const *chunks;
    u8 **bytes;
    u32 *got;
    u64 lo, blocks;
    u32 *group; /* by 4 KB block from lo on: the chunk it is in + 1 */
} GhcRead;

internal u8 const *read_at(GhcRead const *r, u64 addr, u64 len) {
    u64 block = (addr - r->lo) / GHC_BLOCK;
    u32 k = addr >= r->lo && block < r->blocks ? r->group[block] : 0;
    if (!k)
        return 0;
    u64 off = addr - r->chunks[k - 1].addr;
    return off + len <= r->got[k - 1] ? r->bytes[k - 1] + off : 0;
}

/* what a closure's pointers lead to, by type; one to what is left of an evaluated thunk leads on to its value */
internal void closure_links(GhcCensus *c, GhcRead const *r, GhcWalker const *w, u32 from, GhcLinks *links) {
    u64 first, count;
    ghc_pointers(w, &first, &count);
    for (u64 k = 0; k < count; k++) {
        u64 to = GetLE(w->bytes + w->at + (first + k) * 8, 8) & ~7ull;
        for (u32 hop = 0; hop < 2; hop++) {
            u8 const *there = read_at(r, to, 16);
            u64 info = there ? GetLE(there, 8) : 0;
            GhcInfo *gi = there ? ghc_info(&c->g, info) : 0;
            if (!gi)
                break; /* (a constant of the program's, not on the heap) */
            if (!hop && (gi->type == 27 || gi->type == 38)) {
                to = GetLE(there + 8, 8) & ~7ull;
                continue;
            }
            link_add(links, from, census_of(c, info, gi));
            break;
        }
    }
}

/* the block groups' descriptors as they are now, one after another; zeroes for one that can't be read */
internal u8 *descriptors(Proc *p, Arena *arena, Chunk const *chunks, u32 n) {
    u8 *all = PushArray(arena, u8, (usize)n * GHC_BDESCR);
    ArenaTemp t = ScratchGet(&arena, 1);
    u64 *src = PushArrayNoZero(t.arena, u64, n);
    u8 **dst = PushArrayNoZero(t.arena, u8 *, n);
    u32 *len = PushArrayNoZero(t.arena, u32, n), *got = PushArray(t.arena, u32, n);
    for (u32 i = 0; i < n; i++) {
        u64 base = chunks[i].addr & ~(GHC_MBLOCK - 1);
        src[i] = base + (chunks[i].addr - base) / GHC_BLOCK * GHC_BDESCR;
        dst[i] = all + (usize)i * GHC_BDESCR;
        len[i] = GHC_BDESCR;
    }
    Proc_ReadMany(p, src, dst, len, got, n);
    ScratchRelease(t);
    return all;
}

/* Is a block group still what it was (`before`, its descriptor then)? In use, filled as far or farther, of the same
 * generation; and, if it isn't new, not being emptied by a collection that runs. Else what was read of it is another's,
 * or half moved */
internal b32 still_there(Chunk const *c, u8 const *before, u8 const *now, b32 young) {
    u64 free = GetLE(now + 8, 8);
    if (c->cls == GHC_NONMOVING)
        return GetLE(now, 8) == c->addr && GetLE(now + 40, 8) == GetLE(before + 40, 8);
    b32 emptied = !young && !(GetLE(now + 46, 2) & GHC_BF_NONMOVING) && !(GetLE(now + 46, 2) & GHC_BF_EVACUATED);
    return GetLE(now, 8) == c->addr && free != ~0ull && free >= c->addr + c->used &&
           GetLE(now + 40, 4) == GetLE(before + 40, 4) && !emptied;
}

/* how many collections there were, by GHC's own count (rts/Stats.c), and one more; 0: a program without its symbols. big: those of
 * them that were of all generations */
internal u64 ghc_collections_of(Proc *p, u64 *big) {
    u64 stats = Proc_SymbolAddress(p, Str8Lit("stats"));
    b32 ok = b_false;
    u64 both = stats ? Rt_ReadWord(p, stats, &ok) : 0, all = both & 0xffffffff, major = both >> 32;
    *big = major;
    return ok && major <= all ? all + 1 : 0;
}

internal u64 ghc_collections(Proc *p) {
    u64 big;
    return ghc_collections_of(p, &big);
}

/* Is there but one generation (+RTS -G1)? b_false, too, if it isn't known */
internal b32 ghc_one_generation(Proc *p) {
    u64 oldest = Proc_SymbolAddress(p, Str8Lit("oldest_gen"));
    b32 ok = b_false;
    u64 gen = oldest ? Rt_ReadWord(p, oldest, &ok) : 0;
    u64 no = ok && gen ? Rt_ReadWord(p, gen, &ok) : 1;
    return ok && (no & 0xffffffff) == 0;
}

/* A heap being read: its block groups, a batch at a time, each checked to be the one the walk found when its bytes had
 * been read */
typedef struct {
    Proc *p;
    GhcRead read;
    u32 n;
    u8 *before; /* the descriptors */
    u8 *young;
    /* of the old, what isn't in the oldest generation yet and is moved on by a small collection, too: 1, by the very next; 2, by
     * one of its own generation (only with more than two) */
    u8 *passing;
    b32 one; /* there is but one generation: every collection moves everything, and all that is old is passing */
    u32 *want;
    u64 *src;
    u64 when, big; /* the collections there had been as it began (ghc_collections_of) */
    u64 total;     /* bytes to read */
    /* of the old, read so far, and of those collected meanwhile: of what is kept, and of what is passing */
    u64 old, lost, old_passing, lost_passing;
} GhcReading;

internal GhcReading reading_begin(Proc *p, Arena *arena, Chunk const *chunks, u32 n) {
    u64 lo = chunks[0].addr & ~(GHC_BLOCK - 1), hi = chunks[n - 1].addr + chunks[n - 1].size;
    GhcReading r = { .p = p, .n = n };
    r.read = (GhcRead){ .chunks = chunks, .lo = lo, .blocks = (hi - lo) / GHC_BLOCK + 1 };
    r.read.bytes = PushArray(arena, u8 *, n);
    r.read.got = PushArray(arena, u32, n);
    r.want = PushArray(arena, u32, n);
    r.src = PushArrayNoZero(arena, u64, n);
    r.young = PushArray(arena, u8, n);
    r.passing = PushArray(arena, u8, n);
    r.when = ghc_collections_of(p, &r.big);
    /* What is new: a block of the nursery, or a big object since the last collection. Both say in their descriptor (gen_no
     * at 40, dest_no at 42) that they are of generation 0 and go to generation 0 next; what a collection has kept goes on
     * to 1, though it be in 0 for one more. Only with one generation all that is old goes from 0 to 0, too, and is told by
     * its flag; else a flag there says nothing: a block for pinned bytes (a ByteString's) has it from the beginning */
    r.one = ghc_one_generation(p);
    r.before = descriptors(p, arena, chunks, n);
    for (u32 i = 0; i < n; i++) {
        u8 const *desc = r.before + (usize)i * GHC_BDESCR;
        r.src[i] = chunks[i].addr;
        r.want[i] = (u32)Min(GHC_COUNTED(&chunks[i]), 0xfffffff0ull);
        r.total += r.want[i];
        r.young[i] = GetLE(desc, 8) == chunks[i].addr && GetLE(desc + 40, 4) == 0 &&
                     !(r.one && (GetLE(desc + 46, 2) & GHC_BF_EVACUATED));
        r.passing[i] = r.young[i]                                   ? 0
                       : r.one                                      ? 1
                       : GetLE(desc + 40, 2) == GetLE(desc + 42, 2) ? 0
                       : GetLE(desc + 40, 2) == 0                   ? 1
                                                                    : 2;
    }
    return r;
}

typedef enum {
    Read_Old,
    Read_Passing, /* of the old, those; and the others */
    Read_Kept,
    Read_Young,
    Read_Both,
} GhcWhich;

/* reads those of a kind from `first` on, into data; returns up to which */
internal u32 reading_batch(GhcReading *r, Arena *data, u32 first, GhcWhich which) {
    enum {
        BATCH = 1024
    };
    GhcRead *read = &r->read;
    Chunk groups[BATCH];
    u64 src[BATCH], batch = 0;
    u32 at[BATCH], want[BATCH], got[BATCH] = { 0 }, count = 0, to = first;
    u8 *bytes[BATCH];
    for (; to < r->n && count < BATCH && (!count || batch + r->want[to] <= MB(16)); to++) {
        if (which != Read_Both && r->young[to] != (which == Read_Young))
            continue;
        if ((which == Read_Passing && r->passing[to] != 1) || (which == Read_Kept && r->passing[to] == 1))
            continue;
        at[count] = to;
        groups[count] = read->chunks[to];
        src[count] = r->src[to];
        want[count] = r->want[to];
        bytes[count] = read->bytes[to] = PushArrayNoZero(data, u8, r->want[to] + 8);
        batch += r->want[to];
        count++;
    }
    Proc_ReadMany(r->p, src, bytes, want, got, count);
    ArenaTemp now = ArenaTempBegin(data);
    u8 *after = descriptors(r->p, data, groups, count);
    for (u32 k = 0; k < count; k++) {
        u32 i = at[k];
        Chunk const *c = &groups[k];
        u8 const *was = r->before + (usize)i * GHC_BDESCR;
        read->got[i] = got[k];
        if (!still_there(c, was, was, r->young[i]) ||
            !still_there(c, was, after + (usize)k * GHC_BDESCR, r->young[i])) {
            read->got[i] = 0; /* collected meanwhile */
            *(r->passing[i] == 1 ? &r->lost_passing : &r->lost) += r->young[i] ? 0 : c->used;
        }
        *(r->passing[i] == 1 ? &r->old_passing : &r->old) += r->young[i] ? 0 : c->used;
    }
    ArenaTempEnd(now);
    return to;
}

/* What was read of the old, is it to be shown? Not where much of what is kept is gone from where it was. What is passing goes with
 * every collection, thousands a second in a program that makes ByteStrings: strict wants that, too; else it may be missing, and is
 * said as not read. That can be much more than what is kept */
internal b32 reading_holds(GhcReading const *r, b32 strict) {
    if (strict)
        return r->lost + r->lost_passing <= (r->old + r->old_passing) / 50;
    return r->old && r->lost <= r->old / 50;
}

/* what is read of these is not to be said: those marked, up to `most` */
internal void reading_drop(GhcReading *r, u8 const *those, u8 most) {
    for (u32 i = 0; i < r->n; i++)
        r->read.got[i] = those[i] && those[i] <= most ? 0 : r->read.got[i];
}

/* The old first: a collection moves that, and there is often little of it beside what is new, which may be 64 MB and more for
 * each processor (+RTS -A). What is passing before all else, and only what was read of it before the next collection came */
internal void reading_old(GhcReading *r, Arena *data) {
    for (u32 to = 0; to < r->n;)
        to = reading_batch(r, data, to, Read_Passing);
    if (ghc_collections(r->p) != r->when) {
        reading_drop(r, r->passing, 1);
        r->lost_passing = r->old_passing;
    }
    for (u32 to = 0; to < r->n;)
        to = reading_batch(r, data, to, Read_Kept);
}

internal void reading_young(GhcReading *r, Arena *data) {
    for (u32 to = 0; to < r->n;)
        to = reading_batch(r, data, to, Read_Young);
}

/* so that read_at finds a block group by an address in it */
internal void reading_index(GhcReading *r, Arena *arena) {
    r->read.group = PushArray(arena, u32, r->read.blocks);
    for (u32 i = 0; i < r->n; i++)
        for (u64 at = 0; at < r->read.chunks[i].size; at += GHC_BLOCK)
            r->read.group[(r->read.chunks[i].addr + at - r->read.lo) / GHC_BLOCK] = i + 1;
}

/* the walk that gave these chunks; 0: it was another than the last one */
internal GhcHeap const *walk_of(Proc *p, Chunk const *chunks, u32 n) {
    b32 fresh;
    GhcHeap const *heap = Rt_Kept(p, "ghc heap", sizeof(GhcHeap), &fresh);
    return heap->sum == chunks_sum(chunks, n) ? heap : 0;
}

/* Were these chunks listed since the last collection of all (strict: since the last one)? Else its objects are in other blocks by
 * now, and those that are on the list still would look like all of it: none at all, if a collection came while it was listed */
internal b32 reading_listed(GhcReading const *r, b32 strict) {
    GhcHeap const *walk = walk_of(r->p, r->read.chunks, r->n);
    return !r->when || (walk && (strict ? walk->walked == r->when : walk->big == r->big));
}

/* Was there no collection of all since it began? One puts what is kept elsewhere, too. And what each block is was read a little
 * after it began: a block may be in use again by then, and what was kept in it would stand as passing, which may be missing */
internal b32 reading_stayed(GhcReading const *r) {
    u64 big, now = ghc_collections_of(r->p, &big);
    return !r->when || (now && big == r->big);
}

/* one count of these block groups; false: a collection came between (strict: reading_holds). walked: how many there had been before
 * they were walked (ghc_collections), 0 if that isn't known */
internal b32 ghc_count(Proc *p, Chunk const *chunks, u32 n, b32 strict, u64 walked, Arena *arena, HeapTypes *out) {
    enum {
        LINKS = HEAP_LINKS_MOST
    };
    MemZero(out, sizeof(*out));
    b32 fresh;
    GhcHeap *heap = Rt_Kept(p, "ghc heap", sizeof(GhcHeap), &fresh);
    if (!n)
        return b_false;
    ArenaTemp t = ScratchGet(&arena, 1);
    GhcCensus *c = ghc_census(p, arena);
    for (u32 i = 0; i < c->count; i++)
        c->types[i].count = c->types[i].bytes = c->types[i].young_count = c->types[i].young_bytes = 0;
    u32 compact = census_type(c, ghc_plain("a compact region", Whose_Library, Type_Other));
    GhcReading reading = reading_begin(p, t.arena, chunks, n);
    GhcRead *read = &reading.read;
    u8 const *young = reading.young, *before = reading.before;
    if (!reading_listed(&reading, strict) || (reading.one && walked != reading.when)) {
        ScratchRelease(t);
        return b_false;
    }
    /* held whole while it is counted, for what points to what; a heap past that is counted without its links */
    b32 linked = reading.total <= HELD_MOST && read->blocks <= (1u << 24);

    u64 room_young = 0, room_old = 0, room_slots = 0, sizes = 0;
    Arena *data = ArenaAlloc((linked ? reading.total + (u64)n * 24 : (u64)MB(64)) + GB(5));
    /* (all of it read before any is counted, where it is all held: the less time between, the less moves) */
    if (linked)
        reading_old(&reading, data);
    b32 read_all = !linked || (reading_stayed(&reading) && reading_holds(&reading, strict));
    if (linked && read_all)
        reading_young(&reading, data);
    for (u32 from = 0; read_all && from < n;) {
        u32 to = n;
        if (!linked) {
            ArenaClear(data);
            to = reading_batch(&reading, data, from, Read_Both);
        }
        for (u32 i = from; i < to; i++) {
            Chunk const *b = &chunks[i];
            sizes += b->size;
            *(young[i] ? &room_young : &room_old) += b->size - Min(b->used, b->size);
            if (b->cls == GHC_COMPACT) {
                c->types[compact].count++;
                c->types[compact].bytes += b->used;
                continue;
            }
            GhcWalker w = ghc_walker(&c->g, b, before + (usize)i * GHC_BDESCR, read->bytes[i], read->got[i]);
            u64 counted = 0;
            while (ghc_next(&w)) {
                counted += w.words * 8;
                u32 of = census_of(c, w.info, w.gi); /* (before c->types is looked at: it may move them) */
                HeapType *type = &c->types[of];
                /* (what is new is garbage for the most part, and may be half written) */
                for (u32 k = 0; !young[i] && w.gi->name.size && k < w.gi->nptrs && k < GHC_PLACES; k++)
                    words_see(&c->words[of], k, Rt_WordAt(w.bytes, (u32)w.got, (u32)w.at + (1 + w.gi->ptrs + k) * 8));
                *(young[i] ? &type->young_count : &type->count) += 1;
                *(young[i] ? &type->young_bytes : &type->bytes) += w.words * 8;
            }
            /* (the nursery is garbage for the most part, and what could not be read of it is nothing missed) */
            if (b->cls == GHC_NONMOVING && w.slot) {
                room_slots += b->size - counted - w.passed;
                out->unread += w.passed;
            } else if (!young[i]) {
                out->unread += w.passed + (b->used > w.next ? b->used - w.next : 0);
            }
        }
        from = to;
    }

    /* Read across a collection of the old, most of it is gone from where it was: no count at all is better than one of
     * what was left. (One of the young moves little) */
    if (!read_all || !reading_holds(&reading, strict) || (!linked && !reading_stayed(&reading))) {
        ArenaRelease(data);
        ScratchRelease(t);
        return b_false;
    }

    GhcLinks links = { .cap = LINKS };
    if (linked) {
        links.by_pair = Rt_CacheMake(t.arena, 2 * LINKS);
        links.items = PushArrayNoZero(arena, HeapTypeLink, LINKS);
        reading_index(&reading, t.arena);
        for (u32 i = 0; i < n; i++) {
            GhcWalker w = ghc_walker(&c->g, &chunks[i], before + (usize)i * GHC_BDESCR, read->bytes[i], read->got[i]);
            while (chunks[i].cls != GHC_COMPACT && ghc_next(&w))
                closure_links(c, read, &w, census_of(c, w.info, w.gi), &links);
        }
    }
    ArenaRelease(data);

    u64 all = heap->mblocks * GHC_MBLOCK;
    u64 tables = all / GHC_MBLOCK * GHC_FIRST_BLOCK * GHC_BLOCK;
    out->rooms = PushArray(arena, HeapRoom, 5);
    out->rooms[out->room_count++] = (HeapRoom){ Str8Lit("the nursery, not filled yet"),
                                                Str8Lit("where new objects go until the next collection"), room_young };
    out->rooms[out->room_count++] =
        (HeapRoom){ Str8Lit("the ends of blocks"), Str8Lit("in blocks of 4 KB that are not full"), room_old };
    if (room_slots)
        out->rooms[out->room_count++] =
            (HeapRoom){ Str8Lit("free slots"), Str8Lit("in the segments of the collector that doesn't move objects"),
                        room_slots };
    if (all > sizes + tables)
        out->rooms[out->room_count++] =
            (HeapRoom){ Str8Lit("free blocks GHC keeps"),
                        Str8Lit("for the copies of the next collection (+RTS -F, --disable-delayed-os-memory-return)"),
                        all - sizes - tables };
    out->rooms[out->room_count++] = (HeapRoom){ Str8Lit("GHC's lists of its blocks"), Str8(0, 0), tables };
    out->types = PushArrayNoZero(arena, HeapType, c->count + 1);
    MemCopy(out->types, c->types, c->count * sizeof(HeapType));
    out->count = c->count;
    out->links = links.items;
    out->link_count = links.count;
    out->told = linked ? Str8Lit(GHC_TOLD)
                       : Str8F(arena, "%s. What leads to what isn't told: this heap has more than %.*s", GHC_TOLD,
                               Str8Expand(Rt_SizeText(arena, HELD_MOST)));
    out->values_told = Str8Lit(
        "GHC doesn't keep what a number is that an object has in itself (a strict field), and here not every one is "
        "told by "
        "the program's selectors. It is then taken for a Double or "
        "a Float where nearly all in that place look like one, else shown as an Int: a Word, too, and a Char as its "
        "number. One smaller than a word (Int8, Word16) stands with what was left beside it, and looks bigger.");
    if (has_segments(chunks, n))
        out->values_told = Str8Lit(
            "`?`: not said. This program runs with --nonmoving-gc, and what a field points to can't be told for "
            "sure with that collector. A strict number can, but it may be shown as another kind than it is (a "
            "Word or a Char as an Int).");
    if (!ghc_ipes(p)->count)
        out->hint = Str8Lit("GHC says where each is made only if the program is built with -finfo-table-map");
    ScratchRelease(t);
    return b_true;
}

/* what is old with one generation, by its blocks: so many, and filled so far */
internal u64 one_old(Proc *p, Chunk const *chunks, u32 n, u64 *used) {
    ArenaTemp t = ScratchGet(0, 0);
    u8 *now = descriptors(p, t.arena, chunks, n);
    u64 count = 0;
    *used = 0;
    for (u32 i = 0; i < n; i++)
        if (GetLE(now + (usize)i * GHC_BDESCR + 46, 2) & GHC_BF_EVACUATED) {
            count++;
            *used += GetLE(now + (usize)i * GHC_BDESCR + 8, 8) - chunks[i].addr;
        }
    ScratchRelease(t);
    return count;
}

/* With one generation (+RTS -G1) all that is old looks new while a collection runs, and one is only counted once it has ended. While
 * it runs it fills ever more blocks: so it is asked twice */
internal b32 one_at_rest(Proc *p, Chunk const *chunks, u32 n, u32 allocator, u64 walked, Arena *arena) {
    enum {
        BETWEEN_US = 2000
    };
    u64 was_used, used;
    u64 was = one_old(p, chunks, n, &was_used);
    usleep(BETWEEN_US);
    u32 now_n = 0;
    Chunk const *now = ghc_walk(p, Proc_Maps(p, arena), allocator, arena, &now_n);
    return now_n && one_old(p, now, now_n, &used) == was && used == was_used && ghc_collections(p) == walked;
}

internal b32 ghc_types(Proc *p, Chunk const *chunks, u32 n, Arena *arena, HeapTypes *out) {
    enum {
        TIMES = 8,
        STRICT = 4
    };
    if (!n)
        return b_false;
    u32 allocator = chunks[0].allocator;
    u64 walked = 0;
    for (u32 i = 0; i < TIMES; i++) {
        if (ghc_count(p, chunks, n, i < STRICT, walked, arena, out) &&
            (!ghc_one_generation(p) || one_at_rest(p, chunks, n, allocator, walked, arena)))
            return b_true;
        walked = ghc_collections(p);
        chunks = ghc_walk(p, Proc_Maps(p, arena), allocator, arena, &n);
    }
    return b_false;
}

/* ---- single objects ---- */

/* The heap as it was at one moment, held whole for as long as a question about single objects takes; and the constants of
 * the program, read as they are asked for (they don't move, and lie in its files). What is in neither is not said: the program
 * has gone on, and at an address of its heap another object may stand by now */
typedef struct {
    Proc *p;
    Arena *arena; /* what is said */
    Arena *data;
    ArenaTemp t;
    GhcCensus *c;
    GhcReading reading;
    RtCache constants; /* a constant's address -> its bytes, once read */
    Mappings maps;     /* as they are now, if one was asked for that the census didn't know */
    u64 when;
} GhcMoment;

#define GHC_CONSTANT 256 /* bytes of a constant of the program read */

internal void moment_end(GhcMoment *m) {
    if (m->data)
        ArenaRelease(m->data);
    ScratchRelease(m->t);
}

/* The heap at one moment: no collection came while it was read. If they come too often for that, only what is kept: that stays where
 * it is till a big one, so what it says of others that are kept is so; all that moves at every collection is then not
 * known. false: it is too big to be held, or collected all the time */
internal b32 moment_begin(GhcMoment *m, Proc *p, Chunk const *chunks, u32 n, Arena *arena) {
    /* (a busy program collects many times a second: tried for as long as one hardly notices) */
    enum {
        TIMES = 200,
        MS = 250,
        STRICT_MS = 100
    };
    u64 begun = OS_NowMs();
    *m = (GhcMoment){ .p = p, .arena = arena };
    if (!n)
        return b_false;
    /* (the first time it reads the symbols of all the program's libraries, a quarter of a second: not in the moment itself) */
    ArenaTemp before = ScratchGet(&arena, 1);
    ghc_records(&ghc_census(p, before.arena)->g);
    ScratchRelease(before);
    u32 allocator = chunks[0].allocator;
    for (u32 time = 0; time < TIMES && n && (time < 4 || OS_NowMs() - begun < MS); time++) {
        m->t = ScratchGet(&arena, 1);
        if (time)
            chunks = ghc_walk(p, Proc_Maps(p, m->t.arena), allocator, m->t.arena, &n);
        if (n) {
            m->c = ghc_census(p, m->t.arena);
            m->constants = Rt_CacheMake(m->t.arena, 1 << 13);
            m->reading = reading_begin(p, m->t.arena, chunks, n);
            m->when = m->reading.when;
            b32 listed = reading_listed(&m->reading, b_true), kept = reading_listed(&m->reading, b_false);
            if (kept && m->reading.total <= HELD_MOST && m->reading.read.blocks <= (1u << 24)) {
                m->data = ArenaAlloc(m->reading.total + (u64)n * 24 + GB(1));
                reading_old(&m->reading, m->data);
                u64 big, now = ghc_collections_of(p, &big);
                /* (a collection that just begins takes the marks off its blocks one by one, and is counted when it ends: a few of
                 * them lost, and a few hundred objects would be missing without a word. Only if it won't do otherwise) */
                u64 took = OS_NowMs() - begun;
                b32 kept_all = !m->reading.lost || took >= 2 * STRICT_MS;
                b32 whole = listed && reading_holds(&m->reading, b_true) && now == m->when &&
                            ((!m->reading.lost && !m->reading.lost_passing) || took >= STRICT_MS);
                if (!whole && took >= STRICT_MS && kept_all && now && m->when && big == m->reading.big &&
                    reading_holds(&m->reading, b_false) && !has_segments(chunks, n)) {
                    reading_drop(&m->reading, m->reading.passing, 2);
                    reading_index(&m->reading, m->t.arena);
                    return b_true; /* (of what is new nothing was read: got is 0) */
                }
                if (whole) {
                    /* (what is new after them; if a collection comes now, other objects may be in its place: none of it then) */
                    reading_young(&m->reading, m->data);
                    if (ghc_collections(p) != m->when)
                        reading_drop(&m->reading, m->reading.young, 1);
                    reading_index(&m->reading, m->t.arena);
                    return b_true;
                }
            }
        }
        moment_end(m);
        m->data = 0;
    }
    return b_false;
}

/* a closure where it is: past what is left of evaluated thunks */
typedef struct {
    u64 addr, info;
    GhcInfo *gi; /* 0: there is none that can be read */
    u8 const *bytes;
    u32 got;
    u64 words;
} GhcAt;

/* Is it in a file of the program's, where its constants are? Zeroed data (.bss) is, too, an anonymous mapping right behind the
 * file's last, which Linux 6.6 may call [heap]: GHC 9.12 has the small numbers there, filled in at the start */
internal b32 in_files_of(Mappings maps, u64 addr) {
    Mapping const *in = Maps_Find(maps, addr);
    while (in && (!in->path.size || Str8Match(in->path, Str8Lit("[heap]"))) && in > maps.maps && in[-1].hi == in->lo &&
           in[-1].path.size)
        in--;
    return in && !in->anonymous && in->path.size && in->path.str[0] == '/';
}

internal b32 in_files(GhcMoment *m, u64 addr) {
    if (!m->maps.count && !Maps_Find(m->c->g.maps, addr))
        m->maps = Proc_Maps(m->p, m->t.arena); /* (a library loaded since) */
    return in_files_of(m->c->g.maps, addr) || (m->maps.count && in_files_of(m->maps, addr));
}

/* the bytes from an address on: of the heap as it was then, of a constant as it is; 0: they aren't known */
internal u8 const *bytes_at(GhcMoment *m, u64 addr, u32 *got, b32 *constant) {
    GhcRead const *r = &m->reading.read;
    u64 block = (addr - r->lo) / GHC_BLOCK;
    u32 k = addr >= r->lo && block < r->blocks ? r->group[block] : 0;
    *constant = !k;
    *got = 0;
    if (k) {
        u64 off = addr - r->chunks[k - 1].addr;
        if (off + 16 > r->got[k - 1])
            return 0;
        *got = (u32)Min(r->got[k - 1] - off, 0xfffffff0ull);
        return r->bytes[k - 1] + off;
    }
    b32 found = b_false;
    u64 *slot = addr ? Rt_CacheSlot(&m->constants, addr, &found) : 0;
    u8 const *bytes = found                       ? (u8 const *)*slot
                      : addr && in_files(m, addr) ? Rt_ReadBytes(m->p, m->t.arena, addr, GHC_CONSTANT)
                                                  : 0;
    if (slot && !found)
        *slot = (u64)bytes;
    *got = bytes ? GHC_CONSTANT : 0;
    return bytes;
}

internal GhcAt closure_at(GhcMoment *m, u64 pointer) {
    enum {
        HOPS = 8
    };
    GhcAt at = { 0 };
    for (u32 hop = 0; hop < HOPS; hop++) {
        at = (GhcAt){ .addr = pointer & ~7ull };
        b32 constant = b_false;
        at.bytes = bytes_at(m, at.addr, &at.got, &constant);
        if (!at.bytes)
            return at;
        at.info = GetLE(at.bytes, 8);
        at.gi = ghc_info(&m->c->g, at.info);
        if (!at.gi)
            return at;
        u32 t = at.gi->type;
        if (t != 27 && t != 28 && t != 38) {
            at.words = ghc_extent(&m->c->g, at.gi, at.bytes, at.got, 0, at.got);
            return at;
        }
        u64 to = GetLE(at.bytes + 8, 8);
        if (constant && ghc_collections(m->p) != m->when)
            break; /* (a name of the program's leads to where its value is now, not to where it was) */
        u32 behind = 0;
        u8 const *there = bytes_at(m, to & ~7ull, &behind, &constant);
        GhcInfo *of = there ? ghc_info(&m->c->g, GetLE(there, 8)) : 0;
        if (of && (of->type == 52 || of->type == 37))
            return at; /* a thunk somebody computes just now: a thread stands there */
        pointer = to;
    }
    at.gi = 0;
    return at;
}

/* bytes that no closure says are its own (a ByteString's): of the heap as it was, else where they are now, if no collection came
 * that may have given their place to others; those of a file stay (one of malloc's isn't told from them here) */
internal u8 const *data_at(GhcMoment *m, u64 addr, u32 len) {
    u8 const *held = read_at(&m->reading.read, addr, len);
    u8 const *now = held ? 0 : Rt_ReadBytes(m->p, m->t.arena, addr, len);
    return held ? held : now && (in_files(m, addr) || ghc_collections(m->p) == m->when) ? now : 0;
}

/* a constructor's own name: "Session" of "noodleos-0.1:NoodleOS.Session.Types.Session" */
internal String8 constructor(GhcMoment *m, GhcAt const *at) {
    return at->gi->name.size ? m->c->types[census_of(m->c, at->info, at->gi)].name : Str8(0, 0);
}
internal String8 in_module(GhcMoment *m, GhcAt const *at) {
    return at->gi->name.size ? m->c->types[census_of(m->c, at->info, at->gi)].module : Str8(0, 0);
}
internal u64 word_of(GhcAt const *at, u32 w) {
    return Rt_WordAt(at->bytes, at->got, w * 8);
}

#define SAYS_MOST 80

/* how many bytes the UTF-8 letter at the front has; 0: it is none */
internal u32 letter_size(u8 const *b, u64 n) {
    u32 size = b[0] < 0x80                   ? 1
               : b[0] >= 0xc2 && b[0] < 0xe0 ? 2
               : (b[0] & 0xf0) == 0xe0       ? 3
               : b[0] >= 0xf0 && b[0] < 0xf5 ? 4
                                             : 0;
    if (!size || size > n || (b[0] == 0xe0 && b[1] < 0xa0) || (b[0] == 0xed && b[1] >= 0xa0) ||
        (b[0] == 0xf0 && b[1] < 0x90) || (b[0] == 0xf4 && b[1] >= 0x90))
        return 0;
    for (u32 k = 1; k < size; k++)
        if ((b[k] & 0xc0) != 0x80)
            return 0;
    return size;
}

/* bytes as text: UTF-8 as it is, a line's end and the like as Haskell writes them, what is no letter as a dot; whole: they
 * are all there is of it */
internal void say_text(GhcMoment *m, Out *o, u8 const *bytes, u64 n, u64 whole) {
    Unused(m);
    OutStr(o, Str8Lit("\""));
    for (u64 i = 0; i < n;) {
        u32 size = letter_size(bytes + i, n - i);
        u8 c = bytes[i];
        if (c == '"' || c == '\\')
            OutF(o, "\\%c", c);
        else if (c == '\n' || c == '\t' || c == '\r')
            OutStr(o, c == '\n' ? Str8Lit("\\n") : c == '\t' ? Str8Lit("\\t") : Str8Lit("\\r"));
        else if (!size && n < whole && i + 4 > n)
            break; /* (a letter cut through at the end of what is shown) */
        else if (!size || c < 32 || c == 127 || (c == 0xc2 && bytes[i + 1] < 0xa0))
            OutStr(o, Str8Lit("."));
        else
            OutStr(o, Str8((u8 *)bytes + i, size));
        i += Max(size, 1u);
    }
    OutStr(o, n < whole ? Str8Lit("\"...") : Str8Lit("\""));
}

internal void say(GhcMoment *m, Out *o, u64 pointer, u32 deep);

internal b32 is_tuple(String8 name) {
    return name.size >= 3 && name.str[0] == '(' && name.str[1] == ',';
}

/* how many fields a constructor's closure has. One without, as `Nothing`, is a constant of the program, with a word that
 * GHC needs for itself and that its table counts: an address in the program's file, not always in the part the constant is
 * in */
internal u32 fields_of(GhcMoment *m, GhcAt const *at) {
    b32 one = at->gi->ptrs == 0 && at->gi->nptrs == 1;
    Mapping const *own = one ? Maps_Find(m->c->g.maps, at->addr) : 0;
    Mapping const *there = own ? Maps_Find(m->c->g.maps, word_of(at, 1)) : 0;
    return there && own->path.size && Str8Match(there->path, own->path) ? 0 : at->gi->ptrs + at->gi->nptrs;
}

/* a number by the constructor it is in, or would be in: `I#` 37, `C#` 'x'; false: it is none of those */
internal b32 say_boxed(GhcMoment *m, Out *o, String8 box, u64 v) {
    char const *signed_ones[] = { "I#", "I64#", "I32#", "I16#", "I8#", "IS" };
    char const *plain_ones[] = { "W#", "W64#", "W32#", "W16#", "W8#", "NS" };
    for (u32 i = 0; i < ArrayCount(signed_ones); i++) {
        /* (a small one has only its own bits said to be right) */
        u32 bits = i == 2 ? 32 : i == 3 ? 16 : i == 4 ? 8 : 64;
        if (Str8Match(box, Str8C(signed_ones[i]))) {
            OutF(o, "%lld", (long long)((i64)(v << (64 - bits)) >> (64 - bits)));
            return b_true;
        }
        if (Str8Match(box, Str8C(plain_ones[i]))) {
            OutF(o, "%llu", (unsigned long long)(v << (64 - bits) >> (64 - bits)));
            return b_true;
        }
    }
    if (Str8Match(box, Str8Lit("D#"))) {
        f64 d;
        MemCopy(&d, &v, 8);
        OutStr(o, Rt_Real(m->arena, d, 8));
        return b_true;
    }
    if (Str8Match(box, Str8Lit("F#"))) {
        f32 f;
        MemCopy(&f, &v, 4);
        OutStr(o, Rt_Real(m->arena, f, 4));
        return b_true;
    }
    if (Str8Match(box, Str8Lit("C#"))) {
        u8 c[4];
        OutF(o, "'%.*s'", (int)letter(c, (u32)v), c);
        return b_true;
    }
    return b_false;
}

/* a word an object keeps in itself, the `place`th of those, by what was seen there in all objects of its type. A big whole
 * number may be a small one with what was left beside it (an Int8): its bytes are said, too */
internal void say_word(GhcMoment *m, Out *o, u32 type, u32 place, u64 v) {
    WordKind kind = place_holds(&m->c->words[type], place);
    i64 whole = (i64)v;
    if (kind == Word_Real) {
        f64 real;
        MemCopy(&real, &v, 8);
        OutStr(o, Rt_Real(m->arena, real, 8));
    } else if (kind == Word_Single) {
        f32 real;
        u32 low = (u32)v;
        MemCopy(&real, &low, 4);
        OutStr(o, Rt_Real(m->arena, real, 4));
    } else {
        OutF(o, "%lld", (long long)whole);
        if (whole > 0xffffffffll || whole < -0x100000000ll)
            OutF(o, " (0x%llx)", (unsigned long long)v);
    }
}

/* A field an object keeps in itself, of a word or less: by what it is, if its selector says so (true) */
internal b32 say_field(GhcMoment *m, Out *o, GhcAt const *at, u32 type, GhcField const *f) {
    u32 word = f->off / 8;
    u64 v = word_of(at, word) >> (f->off % 8) * 8;
    if (f->len < 8)
        v &= (1ull << f->len * 8) - 1;
    b32 certain = say_boxed(m, o, f->box, v);
    if (!certain)
        say_word(m, o, type, word - 1 - at->gi->ptrs, v);
    return certain;
}

/* the bytes that a closure is, or keeps elsewhere: a Text's, a ByteString's, a ByteArray's */
typedef struct {
    u64 at, n;
    u8 const *read; /* the first `got` of them; 0: not read */
    u64 got;
} GhcBytes;

/* false: it is no such thing. most: so many are read */
internal b32 bytes_of(GhcMoment *m, GhcAt const *at, u64 most, GhcBytes *out) {
    *out = (GhcBytes){ 0 };
    GhcAt array = *at;
    u64 from = 0;
    if (at->gi->type != 42) {
        u32 ptrs = at->gi->ptrs, nptrs = at->gi->nptrs;
        String8 name = constructor(m, at), module = in_module(m, at);
        b32 chunk =
            Str8Match(name, Str8Lit("Chunk")) && ptrs == 2 && nptrs == 2; /* of a lazy one: its rest beside it */
        b32 text = Str8HasPrefix(module, Str8Lit("Data.Text"));
        if (!chunk && !ghc_is_bytes(module, name))
            return b_false;
        if (!text && nptrs == 2) { /* what keeps the bytes; where they are, how many */
            out->at = word_of(at, 1 + ptrs);
            out->n = word_of(at, 2 + ptrs);
        } else {
            array = closure_at(m, word_of(at, 1));
            if (!array.gi || array.gi->type != 42)
                return b_false;
            /* (a Text: from where in the array, and how many) */
            from = nptrs == 2 ? word_of(at, 1 + ptrs) : 0;
            out->n = nptrs == 2 ? word_of(at, 2 + ptrs) : word_of(&array, 1);
        }
    } else {
        out->n = word_of(at, 1);
    }
    if (!out->at) {
        u64 room = word_of(&array, 1);
        if (from > room || out->n > room - from)
            return b_false;
        out->at = array.addr + 16 + from;
        if (16 + from + Min(out->n, most) <= array.got)
            out->read = array.bytes + 16 + from;
    }
    out->got = Min(out->n, most);
    if (!out->read && out->got)
        out->read = data_at(m, out->at, (u32)Min(out->got, 0x7fffffffull));
    if (!out->read)
        out->got = 0;
    return b_true;
}

/* the next closure of a list, or of a lazy text's or ByteString's chunks; gi 0: that was the last. *open: what comes then
 * isn't computed yet, or can't be read */
internal GhcAt list_next(GhcMoment *m, GhcAt const *at, b32 *open) {
    String8 own = constructor(m, at);
    GhcAt next = closure_at(m, word_of(at, 2));
    *open = !next.gi || !next.gi->name.size;
    if (!*open && !Str8Match(constructor(m, &next), own))
        next.gi = 0;
    if (*open)
        next.gi = 0;
    return next;
}

internal b32 is_list(GhcMoment *m, GhcAt const *at) {
    return at->gi->ptrs == 2 && Str8Match(constructor(m, at), Str8Lit(":"));
}
internal b32 is_letter(GhcMoment *m, GhcAt const *at) {
    return at->gi && Str8Match(constructor(m, at), Str8Lit("C#"));
}
/* a Map's node, or a Set's: its size, then left and right the last two of its pointers */
internal b32 is_map(GhcMoment *m, GhcAt const *at) {
    String8 module = in_module(m, at);
    u32 ptrs = at->gi->ptrs;
    return at->gi->nptrs == 1 && Str8Match(constructor(m, at), Str8Lit("Bin")) &&
           ((ptrs == 4 && Str8HasPrefix(module, Str8Lit("Data.Map"))) ||
            (ptrs == 3 && Str8HasPrefix(module, Str8Lit("Data.Set"))));
}

internal u64 letters_in(u8 const *bytes, u64 n) {
    u64 letters = 0;
    for (u64 i = 0; i < n; i++)
        letters += (bytes[i] & 0xc0) != 0x80;
    return letters;
}

/* a list: a String its text, another its first ones and how many there are */
internal void say_list(GhcMoment *m, Out *o, GhcAt at, u32 deep) {
    enum {
        FIRST = 3,
        COUNTED = 1000
    };
    GhcAt head = closure_at(m, word_of(&at, 1));
    b32 letters = head.gi && Str8Match(constructor(m, &head), Str8Lit("C#")), ends = b_false;
    u8 text[SAYS_MOST + 4];
    u32 n = 0, len = 0;
    if (!letters)
        OutStr(o, Str8Lit("["));
    for (;; n++) {
        if (letters) {
            GhcAt c = closure_at(m, word_of(&at, 1));
            if (!c.gi || !Str8Match(constructor(m, &c), Str8Lit("C#")) || len >= SAYS_MOST - 4)
                break;
            len += letter(text + len, (u32)word_of(&c, 1));
        } else if (n < FIRST && deep) {
            if (n)
                OutStr(o, Str8Lit(", "));
            say(m, o, word_of(&at, 1), deep - 1);
        }
        if (n >= COUNTED)
            break;
        at = closure_at(m, word_of(&at, 2));
        if (!at.gi || !Str8Match(constructor(m, &at), Str8Lit(":"))) {
            ends = at.gi && Str8Match(constructor(m, &at), Str8Lit("[]"));
            n++;
            break;
        }
    }
    if (letters) {
        say_text(m, o, text, len, ends ? len : len + 1);
        return;
    }
    if (n > FIRST || !deep || !ends)
        OutF(o, "%s%u%s", deep ? ", ... " : "", n, n > COUNTED || !ends ? " or more" : "");
    OutStr(o, Str8Lit("]"));
}

/* what a pointer leads to, in a few words; deep: how many steps on. A thunk is `_`, as GHCi has it */
internal void say(GhcMoment *m, Out *o, u64 pointer, u32 deep) {
    if (OutString(o).size > SAYS_MOST)
        return;
    GhcAt at = closure_at(m, pointer);
    if (!at.gi) {
        OutStr(o, Str8Lit("?"));
        return;
    }
    u32 t = at.gi->type;
    String8 name = constructor(m, &at);
    if (!name.size) {
        if ((t >= 15 && t <= 22) || t == 24 || t == 26 || t == 27 || t == 28 || t == 38)
            OutStr(o, Str8Lit("_"));
        else if (t == 42)
            OutF(o, "%llu bytes", (unsigned long long)word_of(&at, 1));
        else if ((t >= 43 && t <= 46) || (t >= 59 && t <= 62))
            OutF(o, "%llu of them", (unsigned long long)word_of(&at, 1));
        else if ((t >= 8 && t <= 14) || t == 25)
            OutStr(o, Str8Lit("a function"));
        else
            OutStr(o, m->c->types[census_of(m->c, at.info, at.gi)].name);
        return;
    }
    u64 v = word_of(&at, 1 + at.gi->ptrs);
    b32 one = at.gi->ptrs == 0 && at.gi->nptrs == 1;
    if (one && say_boxed(m, o, name, v))
        return;
    String8 module = in_module(m, &at);
    if (Str8Match(name, Str8Lit(":")) && at.gi->ptrs == 2) {
        say_list(m, o, at, deep);
        return;
    }
    GhcBytes b;
    if (bytes_of(m, &at, SAYS_MOST, &b)) {
        b32 chunk = Str8Match(name, Str8Lit("Chunk")), more = b_false;
        if (chunk && b.n <= SAYS_MOST) /* (of a lazy one: is there another after it?) */
            more = list_next(m, &at, &more).gi || more;
        if (b.got || !b.n)
            say_text(m, o, b.read, b.got, more ? b.n + 1 : b.n);
        else
            OutF(o, "%s of %llu bytes", Str8HasPrefix(module, Str8Lit("Data.Text")) ? "a Text" : "a ByteString",
                 (unsigned long long)b.n);
        return;
    }
    b32 tuple = is_tuple(name);
    u32 fields = fields_of(m, &at);
    if (!tuple)
        OutStr(o, name);
    if (!fields)
        return;
    if (!deep) {
        OutStr(o, tuple ? name : Str8Lit(" ..."));
        return;
    }
    if (tuple)
        OutStr(o, Str8Lit("("));
    GhcNames const *names = ghc_names(&m->c->g, at.info, GHC_DEEP);
    for (u32 i = 0; i < fields && OutString(o).size <= SAYS_MOST; i++) {
        OutStr(o, tuple ? (i ? Str8Lit(", ") : Str8(0, 0)) : Str8Lit(" "));
        if (i < at.gi->ptrs) {
            say(m, o, word_of(&at, 1 + i), deep - 1);
            continue;
        }
        u32 type = census_of(m->c, at.info, at.gi), end = (2 + i) * 8;
        GhcField const *f = ghc_field_in(names, end - 8, end);
        if (!f)
            say_word(m, o, type, i - at.gi->ptrs, word_of(&at, 1 + i));
        for (; f; f = ghc_field_in(names, f->off + 1, end)) {
            if (f->off % 8)
                OutStr(o, Str8Lit(" "));
            say_field(m, o, &at, type, f);
        }
    }
    if (tuple)
        OutStr(o, Str8Lit(")"));
}

internal String8 said_of(GhcMoment *m, u64 pointer, u32 deep) {
    Out o = OutMake();
    say(m, &o, pointer, deep);
    String8 text = OutString(&o);
    /* (cut between two letters) */
    usize n = Min(text.size, (usize)SAYS_MOST);
    while (n < text.size && n && (text.str[n] & 0xc0) == 0x80)
        n--;
    String8 said = n < text.size ? Str8F(m->arena, "%.*s...", (int)n, text.str) : Str8Copy(m->arena, text);
    OutRelease(&o);
    return said;
}

/* how long the value is that a pointer leads to, if what is said of it in a few words is only its beginning; else 0. A list
 * is counted up to a thousand */
internal u64 full_of(GhcMoment *m, u64 pointer) {
    enum {
        COUNTED = 1000
    };
    GhcAt at = closure_at(m, pointer);
    GhcBytes b;
    if (!at.gi)
        return 0;
    if (is_map(m, &at))
        return word_of(&at, 1 + at.gi->ptrs);
    if (is_list(m, &at)) {
        GhcAt head = closure_at(m, word_of(&at, 1));
        u64 n = 0, shown = is_letter(m, &head) ? SAYS_MOST / 4 - 1 : 3; /* (a letter has four bytes at most) */
        b32 open = b_false;
        for (; at.gi && n <= COUNTED; n++)
            at = list_next(m, &at, &open);
        return n > COUNTED || open || n <= shown ? 0 : n;
    }
    if (at.gi->type == 42 || !bytes_of(m, &at, MB(1), &b) || b.n <= SAYS_MOST ||
        Str8Match(constructor(m, &at), Str8Lit("Chunk")))
        return 0;
    b32 text = Str8HasPrefix(in_module(m, &at), Str8Lit("Data.Text"));
    return !text ? b.n : b.got == b.n ? letters_in(b.read, b.n) : 0;
}

/* bytes as the text they are, at most *most letters, taken off it; false: they are none (text: they are said to be) */
internal b32 whole_text(Out *o, GhcBytes const *b, b32 text, u64 *most) {
    u64 i = 0;
    while (i < b->got && *most) {
        u32 size = letter_size(b->read + i, b->got - i);
        u8 c = b->read[i];
        if (!size && b->got < b->n && i + 4 > b->got)
            break; /* (cut through at the end of what was read) */
        b32 good = size && (c >= 32 || c == '\n' || c == '\t' || c == '\r') && c != 127;
        if (!good && !text)
            return b_false;
        OutStr(o, good ? Str8((u8 *)b->read + i, size) : Str8Lit("."));
        i += Max(size, 1u);
        --*most;
    }
    return b_true;
}

/* What type a value is of, as one would write it: `Shape`, `String`, `[Int]`; empty: it isn't known. What a type is given
 * isn't said (`Maybe`), nor what a list is of whose first item isn't computed yet, or is such a one: `[..]` */
internal String8 type_said(GhcMoment *m, GhcAt const *at) {
    if (!at->gi->name.size)
        return Str8(0, 0);
    if (Str8Match(constructor(m, at), Str8Lit("[]")))
        return Str8Lit("[..]");
    if (!is_list(m, at))
        return Str8Copy(m->arena, ghc_type_name_of(&m->c->g, at->info).name);
    GhcAt head = closure_at(m, word_of(at, 1));
    if (is_letter(m, &head))
        return Str8Lit("String");
    if (head.gi && is_list(m, &head)) {
        GhcAt first = closure_at(m, word_of(&head, 1));
        return is_letter(m, &first) ? Str8Lit("[String]") : Str8Lit("[[..]]");
    }
    GhcTypeName of = { 0 };
    if (head.gi && head.gi->name.size)
        of = ghc_type_name_of(&m->c->g, head.info);
    return of.alone ? Str8F(m->arena, "[%.*s]", Str8Expand(of.name)) : Str8Lit("[..]");
}

/* What a pointer leads to, with only what tells something by itself: texts, numbers, and what has such in it. No `Nothing`,
 * no constructor alone, no `_`: of a record with many fields that was most of it. Empty: nothing in it tells anything */
internal String8 telling(GhcMoment *m, u64 pointer, u32 deep, b32 inside) {
    enum {
        FIELDS = 32
    };
    String8 none = Str8(0, 0);
    Arena *arena = m->t.arena;
    GhcAt at = closure_at(m, pointer);
    GhcBytes b;
    if (!at.gi)
        return none;
    u32 t = at.gi->type;
    String8 name = constructor(m, &at);
    b32 plain = (t >= 43 && t <= 46) || (t >= 59 && t <= 62);
    b32 bytes = bytes_of(m, &at, SAYS_MOST, &b);
    if (is_map(m, &at))
        return Str8F(arena, "a %s of %llu", at.gi->ptrs == 4 ? "Map" : "Set",
                     (unsigned long long)word_of(&at, 1 + at.gi->ptrs));
    if (bytes && !Str8HasPrefix(in_module(m, &at), Str8Lit("Data.Text"))) { /* a picture, a key: dots say nothing */
        Out as = OutMake();
        u64 most = SAYS_MOST;
        b32 text = name.size && whole_text(&as, &b, b_false, &most);
        OutRelease(&as);
        if (b.n && !text)
            return Str8F(arena, "%llu bytes", (unsigned long long)b.n);
    }
    if (bytes && !b.n)
        return none;
    if (!name.size && !plain && !bytes)
        return none;
    Out o = OutMake();
    b32 tells = plain || bytes || is_list(m, &at);
    if (!tells && at.gi->ptrs == 0 && at.gi->nptrs == 1)
        tells = say_boxed(m, &o, name, word_of(&at, 1));
    else if (tells)
        say(m, &o, pointer, deep);
    u32 fields = tells ? 0 : fields_of(m, &at);
    b32 tuple = is_tuple(name);
    if (fields && deep) {
        GhcNames const *names = ghc_names(&m->c->g, at.info, GHC_DEEP);
        u32 type = census_of(m->c, at.info, at.gi);
        OutStr(&o, tuple ? Str8Lit("(") : inside ? Str8Lit("(") : none);
        OutStr(&o, tuple ? none : name);
        for (u32 i = 0; i < Min(fields, (u32)FIELDS) && OutString(&o).size <= SAYS_MOST; i++) {
            String8 gap = tuple ? (i ? Str8Lit(", ") : none) : Str8Lit(" ");
            if (i < at.gi->ptrs) {
                String8 one = telling(m, word_of(&at, 1 + i), deep - 1, !tuple);
                tells = tells || one.size;
                if (one.size || tuple) { /* (a tuple keeps its places) */
                    OutStr(&o, gap);
                    OutStr(&o, one.size ? one : Str8Lit("_"));
                }
                continue;
            }
            u32 end = (2 + i) * 8;
            GhcField const *f = ghc_field_in(names, end - 8, end);
            tells = b_true;
            OutStr(&o, gap);
            if (!f)
                say_word(m, &o, type, i - at.gi->ptrs, word_of(&at, 1 + i));
            for (; f; f = ghc_field_in(names, f->off + 1, end)) {
                if (f->off % 8)
                    OutStr(&o, Str8Lit(" "));
                say_field(m, &o, &at, type, f);
            }
        }
        OutStr(&o, tuple || inside ? Str8Lit(")") : none);
    }
    String8 text = tells ? Str8Copy(arena, OutString(&o)) : none;
    OutRelease(&o);
    return text;
}

/* the same, no longer than a cell. field: something is said in any case, `Nothing` if that is what it is */
internal String8 told_of(GhcMoment *m, u64 pointer, u32 deep, b32 field) {
    String8 text = telling(m, pointer, deep, b_false);
    if (!text.size)
        return field ? said_of(m, pointer, deep) : text;
    usize n = Min(text.size, (usize)SAYS_MOST);
    while (n < text.size && n && (text.str[n] & 0xc0) == 0x80)
        n--;
    return n < text.size ? Str8F(m->arena, "%.*s...", (int)n, text.str) : Str8Copy(m->arena, text);
}

/* an item of a list or a map */
internal void whole_item(GhcMoment *m, Out *o, u64 pointer) {
    OutStr(o, told_of(m, pointer, 2, b_true));
}

/* A value whole: a String, a Text, a ByteString that is text; the first items of a list, a Map, a Set. *all: how many
 * letters a text has; of the others the text itself says how many there are */
internal String8 whole_of(GhcMoment *m, u64 pointer, u64 most, u64 *all) {
    enum {
        ITEMS = 300,
        COUNTED = 1000000,
        DEEP = 64
    };
    *all = 0;
    GhcAt at = closure_at(m, pointer);
    if (!at.gi || !at.gi->name.size)
        return Str8(0, 0);
    Out o = OutMake();
    b32 good = b_false, open = b_false;
    u64 n = 0, left = most;
    GhcAt head = is_list(m, &at) ? closure_at(m, word_of(&at, 1)) : (GhcAt){ 0 };
    if (is_letter(m, &head)) {
        for (; at.gi && n < COUNTED; n++, at = list_next(m, &at, &open)) {
            GhcAt c = closure_at(m, word_of(&at, 1));
            u8 one[4];
            if (!is_letter(m, &c)) {
                open = b_true;
                break;
            }
            if (n < most)
                OutStr(&o, Str8(one, letter(one, (u32)word_of(&c, 1))));
        }
        *all = open || n >= COUNTED ? 0 : n;
        good = b_true;
    } else if (is_list(m, &at)) {
        u64 shown = 0;
        for (; at.gi && n < COUNTED; n++, at = list_next(m, &at, &open)) {
            if (n >= ITEMS || OutString(&o).size > most)
                continue;
            OutStr(&o, n ? Str8Lit(",\n ") : Str8Lit("["));
            whole_item(m, &o, word_of(&at, 1));
            shown++;
        }
        if (n > shown || open)
            OutF(&o, ",\n ... %llu%s", (unsigned long long)n,
                 open    ? ", and more not computed yet"
                 : at.gi ? " or more"
                         : " in all");
        OutStr(&o, Str8Lit("]"));
        good = b_true;
    } else if (is_map(m, &at)) {
        /* (in the order of its keys: down the left side, what is still to come kept) */
        GhcAt up[DEEP];
        u32 deep = 0;
        u64 size = word_of(&at, 1 + at.gi->ptrs);
        for (b32 down = b_true; (down || deep) && n < ITEMS && OutString(&o).size <= most;) {
            if (down) {
                if (deep == DEEP)
                    break;
                up[deep++] = at;
                at = closure_at(m, word_of(&at, at.gi->ptrs - 1));
                down = at.gi && is_map(m, &at);
                continue;
            }
            GhcAt node = up[--deep];
            OutStr(&o, n++ ? Str8Lit("\n") : Str8(0, 0));
            whole_item(m, &o, word_of(&node, 1));
            if (node.gi->ptrs == 4) {
                OutStr(&o, Str8Lit(" -> "));
                whole_item(m, &o, word_of(&node, 2));
            }
            at = closure_at(m, word_of(&node, node.gi->ptrs));
            down = at.gi && is_map(m, &at);
        }
        if (n < size)
            OutF(&o, "\n... %llu in all", (unsigned long long)size);
        good = b_true;
    } else {
        GhcBytes b;
        b32 text = Str8HasPrefix(in_module(m, &at), Str8Lit("Data.Text"));
        b32 chunks = Str8Match(constructor(m, &at), Str8Lit("Chunk"));
        good = bytes_of(m, &at, MB(16), &b);
        for (u32 k = 0; good && at.gi && k < COUNTED; k++) {
            if (!bytes_of(m, &at, MB(16), &b) || b.got < b.n) {
                open = b_true; /* (not all of it was read) */
                if (!b.got)
                    break;
            }
            good = whole_text(&o, &b, text, &left);
            n += letters_in(b.read, b.got);
            if (!chunks)
                break;
            at = list_next(m, &at, &open);
        }
        *all = open ? 0 : n;
    }
    String8 whole = good ? Str8Copy(m->arena, OutString(&o)) : Str8(0, 0);
    OutRelease(&o);
    return whole;
}

/* does what is there change while the program runs (an IORef, an MVar)? */
internal b32 is_mutable(u32 t) {
    return (t >= 39 && t <= 41) || t == 43 || t == 44 || t == 47 || t == 48 || t == 49 || (t >= 51 && t <= 54) ||
           t == 59 || t == 60;
}

/* the closure's fields: where they are, in words */
internal void field_places(GhcAt const *at, u64 *first, u64 *pointers, u64 *all) {
    GhcWalker w = { .bytes = at->bytes, .got = at->got, .gi = at->gi, .words = at->words };
    ghc_pointers(&w, first, pointers);
    u32 t = at->gi->type;
    b32 by_table = t <= 21 || t == 50 || t == 51;
    *all = by_table ? Min((u64)at->gi->ptrs + at->gi->nptrs, at->words > *first ? at->words - *first : 0) : *pointers;
}

/* the part of a mark that needs no other object: of the words the closure has in itself */
internal u64 mark_own(GhcAt const *at) {
    u64 first, pointers, all, h = 0x9e3779b97f4a7c15ull;
    field_places(at, &first, &pointers, &all);
    for (u64 i = pointers; i < all; i++)
        h = (h ^ word_of(at, (u32)(first + i))) * 0x100000001b3ull, h ^= h >> 29;
    return h;
}

/* What an object is known again by: what it says and holds, by value; its first 16 bits are mark_own's alone, by which most
 * of many are told from it at once. 0: nothing in it does */
internal u64 mark_of(GhcMoment *m, GhcAt const *at) {
    enum {
        FIELDS = 64
    };
    if (is_mutable(at->gi->type) || at->gi->type == 42)
        return 0;
    u64 first, pointers, all;
    field_places(at, &first, &pointers, &all);
    b32 told = all > pointers;
    Out o = OutMake();
    OutStr(&o, m->c->types[census_of(m->c, at->info, at->gi)].key);
    for (u64 i = 0; i < pointers && i < FIELDS; i++) {
        u64 v = word_of(at, (u32)(first + i));
        OutStr(&o, Str8Lit("\n"));
        GhcAt of = closure_at(m, v);
        if (!of.gi || is_mutable(of.gi->type) || !of.gi->name.size)
            continue;
        String8 says = said_of(m, v, 1);
        OutStr(&o, says);
        told = told || says.size;
    }
    u64 hash = told ? (mark_own(at) & ~(~0ull >> 16)) | (Str8Hash(OutString(&o)) ^ mark_own(at) * 31) >> 16 : 0;
    OutRelease(&o);
    return told && !hash ? 1 : hash;
}

/* the records a field was unpacked from, if each part of its name but the last is one (an operator has dots of its own) */
internal String8 within_of(GhcMoment *m, GhcField const *f) {
    u32 parts = f->within.size != 0, dots = 0;
    for (usize i = 0; i < f->within.size; i++)
        parts += f->within.str[i] == '.';
    for (usize i = 0; i < f->name.size; i++)
        dots += f->name.str[i] == '.';
    return parts == dots ? Str8Copy(m->arena, f->within) : Str8(0, 0);
}

/* How big it is. Of what doesn't say it (a thread) closure_at goes on to the next closure: in a segment no further than its
 * slot */
internal u64 size_of(GhcMoment *m, GhcAt const *at) {
    GhcRead const *r = &m->reading.read;
    u64 block = (at->addr - r->lo) / GHC_BLOCK, size = at->words * 8;
    u32 k = at->addr >= r->lo && block < r->blocks ? r->group[block] : 0;
    if (!k || r->chunks[k - 1].cls != GHC_NONMOVING || ghc_size(at->gi, at->bytes, at->got, 0))
        return size;
    GhcWalker w = ghc_walker(&m->c->g, &r->chunks[k - 1], m->reading.before + (usize)(k - 1) * GHC_BDESCR,
                             r->bytes[k - 1], r->got[k - 1]);
    u64 off = at->addr - r->chunks[k - 1].addr;
    return w.slot && off >= w.slots_from ? Min(size, w.slot - (off - w.slots_from) % w.slot) : size;
}

internal b32 object_make(GhcMoment *m, u64 addr, b32 with_fields, HeapObject *out) {
    enum {
        FIELDS = 100
    };
    GhcAt at = closure_at(m, addr);
    if (!at.gi || at.addr != addr)
        return b_false;
    u32 type = census_of(m->c, at.info, at.gi);
    b32 doubt = has_segments(m->reading.read.chunks, m->reading.n);
    *out = (HeapObject){ .addr = addr,
                         .when = m->when,
                         .mark = mark_of(m, &at),
                         .size = (u32)Min(size_of(m, &at), 0xffffffffull),
                         .key = Str8Copy(m->arena, m->c->types[type].key),
                         .says = told_of(m, addr, 2, b_false),
                         .full = full_of(m, addr) };
    GhcBytes b;
    if (bytes_of(m, &at, 0, &b) && m->c->types[type].kind == Type_Bytes)
        out->data = b.at, out->data_len = b.n;
    if (m->c->types[type].kind == Type_Thunk)
        out->says = Str8(0, 0);
    if (doubt) { /* (only what it has in itself is its own for sure) */
        out->mark = 0;
        if (at.gi->type != 42) {
            out->says = Str8(0, 0);
            out->full = out->data = out->data_len = 0;
        }
    }
    HeapPlace by;
    if (ghc_place(&m->c->g, m->arena, at.info, &by)) {
        usize cut = Str8FindByteRev(by.file, '/');
        out->made = Str8F(m->arena, "%.*s%s%.*s:%u", Str8Expand(by.in), by.in.size ? ", " : "",
                          Str8Expand(cut == STR8_NOT_FOUND ? by.file : Str8Skip(by.file, cut + 1)), by.line);
        out->place = by.id;
    }
    if (!with_fields)
        return b_true;
    u64 first, pointers, all;
    field_places(&at, &first, &pointers, &all);
    all = Min(all, (u64)FIELDS);
    GhcNames const *names = ghc_names(&m->c->g, at.info, GHC_DEEP);
    out->fields = PushArray(m->arena, ObjectField, all + names->count + 2);
    if (first == 2 && at.gi->type >= 15 && at.gi->type <= 22)
        out->fields[out->field_count++] = (ObjectField){
            .name = Str8Lit("(free)"), .off = 8, .len = 8, .says = Str8Lit("kept for its value"), .kind = Type_Other
        };
    for (u64 i = 0; i < all; i++) {
        u32 off = (u32)(first + i) * 8;
        GhcField const *named = ghc_field_in(names, off, off + 8);
        if (i >= pointers && named) {
            for (; named; named = ghc_field_in(names, named->off + 1, off + 8)) { /* (small ones: several in a word) */
                Out o = OutMake();
                b32 certain = say_field(m, &o, &at, type, named);
                out->fields[out->field_count++] = (ObjectField){ .name = Str8Copy(m->arena, named->name),
                                                                 .off = named->off,
                                                                 .len = named->len,
                                                                 .says = Str8Copy(m->arena, OutString(&o)),
                                                                 .kind = Type_Value,
                                                                 .certain = (u8)certain,
                                                                 .within = within_of(m, named) };
                OutRelease(&o);
            }
            continue;
        }
        ObjectField *f = &out->fields[out->field_count++];
        u64 v = word_of(&at, (u32)(first + i));
        *f = (ObjectField){ .off = off, .len = 8, .kind = Type_Value, .certain = i < pointers };
        if (named)
            f->name = Str8Copy(m->arena, named->name), f->within = within_of(m, named);
        if (i >= pointers) {
            Out o = OutMake();
            say_word(m, &o, type, (u32)(i - pointers), v);
            f->says = Str8Copy(m->arena, OutString(&o));
            OutRelease(&o);
            continue;
        }
        GhcAt to = closure_at(m, v);
        if (!to.gi || (doubt && !in_files(m, to.addr))) {
            f->says = Str8Lit("?");
            f->certain = to.gi == 0;
            continue;
        }
        HeapType const *is = &m->c->types[census_of(m->c, to.info, to.gi)];
        f->kind = is->kind;
        f->made = is->made;
        f->to_key = Str8Copy(m->arena, is->key);
        b32 put_off = is->kind == Type_Thunk || to.gi->type == 27 || to.gi->type == 38;
        if (put_off)
            f->kind = Type_Thunk;
        else
            f->says = told_of(m, v, 1, b_true), f->full = full_of(m, v), f->type = type_said(m, &to);
        /* (a constant of the program is in no block of the heap) */
        if (read_at(&m->reading.read, to.addr, 8)) {
            f->to = to.addr;
            f->to_mark = mark_of(m, &to);
            f->to_place = ghc_place_id(&m->c->g, to.info);
        }
    }
    return b_true;
}

/* the objects of a type (by_place: only those made at `place`), one after another: what outlived a collection first, then
 * what is new */
typedef struct {
    GhcMoment *m;
    u32 type;
    b32 by_place;
    u64 place;
    u32 chunk;
    b32 young, open;
    GhcWalker w;
} GhcOf;

internal b32 of_next(GhcOf *it, u64 *addr) {
    GhcReading const *r = &it->m->reading;
    for (;;) {
        while (it->open && ghc_next(&it->w))
            if (census_of(it->m->c, it->w.info, it->w.gi) == it->type &&
                (!it->by_place || ghc_place_id(&it->m->c->g, it->w.info) == it->place)) {
                *addr = r->read.chunks[it->chunk].addr + it->w.at;
                return b_true;
            }
        if (it->open)
            it->chunk++;
        it->open = b_false;
        while (it->chunk < r->n &&
               ((r->young[it->chunk] != 0) != it->young || r->read.chunks[it->chunk].cls == GHC_COMPACT))
            it->chunk++;
        if (it->chunk == r->n) {
            if (it->young)
                return b_false;
            it->young = b_true;
            it->chunk = 0;
            continue;
        }
        it->w = ghc_walker(&it->m->c->g, &r->read.chunks[it->chunk], r->before + (usize)it->chunk * GHC_BDESCR,
                           r->read.bytes[it->chunk], r->read.got[it->chunk]);
        it->open = b_true;
    }
}

/* a type's place in the census by its key; ~0: it isn't known */
internal u32 type_by_key(GhcCensus const *c, String8 key) {
    for (u32 i = 0; i < c->count; i++)
        if (Str8Match(c->types[i].key, key))
            return i;
    return ~0u;
}

internal u32 values_of(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, b32 by_place, u64 place,
                       u64 skip, u32 max, HeapObject *out) {
    GhcMoment m;
    if (!moment_begin(&m, p, chunks, n, arena))
        return 0;
    GhcOf of = { .m = &m, .type = type_by_key(m.c, key), .by_place = by_place, .place = place };
    u32 count = 0;
    u64 addr;
    while (of.type != ~0u && count < max && of_next(&of, &addr)) {
        if (skip)
            skip--;
        else
            count += object_make(&m, addr, b_true, &out[count]) != 0;
    }
    moment_end(&m);
    return count;
}

internal u32 ghc_values(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, u64 skip, u32 max,
                        HeapObject *out) {
    return values_of(p, chunks, n, arena, key, b_false, 0, skip, max, out);
}

internal u32 ghc_values_made(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, u64 place, u64 skip,
                             u32 max, HeapObject *out) {
    return values_of(p, chunks, n, arena, key, b_true, place, skip, max, out);
}

/* an object again: where it is now; 0: it isn't there any more, or can't be told from others */
internal u64 object_again(GhcMoment *m, String8 key, u64 addr, u64 mark, u64 when) {
    u32 type = type_by_key(m->c, key);
    if (type == ~0u)
        return 0;
    if (when && when == m->when) {
        /* nothing has moved. (Its mark may be another, though, as what it holds was computed) */
        GhcAt at = closure_at(m, addr);
        b32 there =
            at.gi && at.addr == addr && census_of(m->c, at.info, at.gi) == type && read_at(&m->reading.read, addr, 8);
        return there ? addr : 0;
    }
    if (!mark)
        return 0;
    GhcOf of = { .m = m, .type = type };
    u64 there, one = 0;
    u32 same = 0;
    while (same < 2 && of_next(&of, &there)) {
        GhcAt at = closure_at(m, there);
        if (at.gi && at.addr == there && mark_own(&at) >> 48 == mark >> 48 && mark_of(m, &at) == mark)
            one = there, same++;
    }
    return same == 1 ? one : 0;
}

internal b32 ghc_value_at(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, u64 addr, u64 mark, u64 when,
                          HeapObject *out) {
    GhcMoment m;
    if (!moment_begin(&m, p, chunks, n, arena))
        return b_false;
    u64 at = object_again(&m, key, addr, mark, when);
    b32 found = at && object_make(&m, at, b_true, out);
    moment_end(&m);
    return found;
}

/* Whose the addresses are: each block group they are in is walked once. A name that leads to a computed value is no object
 * here, as in the table of its type */
internal b32 ghc_objects_at(Proc *p, Chunk const *chunks, u32 n, Arena *arena, u64 const *addrs, u32 count, Object *out,
                            Field *field_of, ObjectLife *life) {
    Unused(life); /* (only a marking of the whole heap would tell) */
    GhcMoment m;
    if (!moment_begin(&m, p, chunks, n, arena))
        return b_false;
    GhcRead const *r = &m.reading.read;
    u32 *in = PushArray(m.t.arena, u32, count + 1); /* the group each is in, its place + 1 */
    for (u32 i = 0; i < count; i++) {
        u64 block = (addrs[i] - r->lo) / GHC_BLOCK;
        u32 k = addrs[i] >= r->lo && block < r->blocks ? r->group[block] : 0;
        b32 known = k && r->chunks[k - 1].cls != GHC_COMPACT && addrs[i] - r->chunks[k - 1].addr < r->got[k - 1];
        in[i] = known ? k : 0;
    }
    for (u32 i = 0; i < count; i++) {
        u32 k = in[i], left = 0;
        if (!k)
            continue;
        for (u32 j = i; j < count; j++)
            left += in[j] == k;
        u64 base = r->chunks[k - 1].addr;
        GhcWalker w = ghc_walker(&m.c->g, &r->chunks[k - 1], m.reading.before + (usize)(k - 1) * GHC_BDESCR,
                                 r->bytes[k - 1], r->got[k - 1]);
        while (left && ghc_next(&w)) {
            u64 lo = base + w.at, hi = lo + w.words * 8;
            Object of = { 0 };
            for (u32 j = i; j < count; j++) {
                if (in[j] != k || addrs[j] < lo || addrs[j] >= hi)
                    continue;
                in[j] = 0;
                left--;
                if (!of.addr && !object_make(&m, lo, b_true, &of))
                    of = (Object){ .addr = lo }; /* (no key: it is none) */
                if (!of.key.size)
                    continue;
                Rt_ObjectOf(&of, addrs[j], &out[j], &field_of[j]);
            }
        }
        for (u32 j = i; j < count; j++)
            in[j] = in[j] == k ? 0 : in[j];
    }
    moment_end(&m);
    return b_true;
}

/* a text, a list or a map whole: the object itself, or what a field of it leads to */
internal String8 ghc_value_whole(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, u64 addr, u64 mark,
                                 u64 when, u32 field, u64 most, u64 *all) {
    String8 whole = Str8(0, 0);
    *all = 0;
    GhcMoment m;
    if (!moment_begin(&m, p, chunks, n, arena))
        return whole;
    HeapObject x;
    u64 at = object_again(&m, key, addr, mark, when), to = at;
    if (at && field != ~0u) {
        GhcAt of = closure_at(&m, at);
        /* (a field that leads somewhere has the type there) */
        to = object_make(&m, at, b_true, &x) && field < x.field_count && x.fields[field].to_key.size
                 ? word_of(&of, x.fields[field].off / 8)
                 : 0;
    } else if (at && has_segments(m.reading.read.chunks, m.reading.n) && closure_at(&m, at).gi->type != 42) {
        to = 0; /* (what it points to isn't said there) */
    }
    if (to)
        whole = whole_of(&m, to, most, all);
    moment_end(&m);
    return whole;
}

/* does the closure (in the block group that begins at `base`) hold a pointer to addr; by which word. 0: it doesn't */
internal u64 holds_at(GhcMoment *m, GhcWalker const *w, u64 base, u64 addr) {
    u32 t = w->gi->type;
    u64 first, count;
    ghc_pointers(w, &first, &count);
    b32 any =
        t == 24 || t == 25 || t == 26 || t == 49 || (t >= 52 && t <= 54); /* its table doesn't say which words are */
    if (any) {
        first = 1;
        count = w->words - 1;
        if (t == 53) {
            /* a stack: from its pointer on, what is under that is left over */
            u64 here = base + w->at, sp = GetLE(w->bytes + w->at + 16, 8);
            if (sp < here + 24 || sp > here + w->words * 8)
                return 0;
            first = (sp - here) / 8;
            count = w->words - first;
        }
    }
    for (u64 k = 0; k < count && w->at + (first + k) * 8 + 8 <= w->got; k++) {
        u64 v = GetLE(w->bytes + w->at + (first + k) * 8, 8) & ~7ull;
        if (v == addr)
            return first + k;
        /* by way of what is left of an evaluated thunk */
        u8 const *there = any ? 0 : read_at(&m->reading.read, v, 16);
        GhcInfo *gi = there ? ghc_info(&m->c->g, GetLE(there, 8)) : 0;
        if (gi && (gi->type == 27 || gi->type == 38) && (GetLE(there + 8, 8) & ~7ull) == addr)
            return first + k;
    }
    return 0;
}

internal u32 ghc_held_by(Proc *p, Chunk const *chunks, u32 n, Arena *arena, u64 addr, u32 max, HeapObject *out,
                         ObjectField *field_of) {
    enum {
        PIECE = 1 << 20
    };
    GhcMoment m;
    if (!moment_begin(&m, p, chunks, n, arena))
        return 0;
    GhcReading const *r = &m.reading;
    GhcAt held = closure_at(&m, addr);
    u64 place = held.gi && held.addr == addr ? ghc_place_id(&m.c->g, held.info) : 0;
    u32 count = 0;
    for (u32 way = 0; way < 2; way++) /* (what outlived a collection first) */
        for (u32 i = 0; i < r->n; i++) {
            if ((r->young[i] != 0) != (way == 1) || r->read.chunks[i].cls == GHC_COMPACT)
                continue;
            GhcWalker w = ghc_walker(&m.c->g, &r->read.chunks[i], r->before + (usize)i * GHC_BDESCR, r->read.bytes[i],
                                     r->read.got[i]);
            while (ghc_next(&w)) {
                u64 word = w.gi->type == 27 || w.gi->type == 38 ? 0 : holds_at(&m, &w, r->read.chunks[i].addr, addr);
                if (!word)
                    continue;
                if (count < max) {
                    HeapObject *by = &out[count];
                    field_of[count] = (ObjectField){
                        .off = (u32)Min(word * 8, 0xffffffffull), .len = 8, .to = addr, .to_place = place
                    };
                    if (w.gi->type == 53)
                        *by = (HeapObject){ .says = Str8Lit("a Haskell thread's stack") };
                    else if (!object_make(&m, r->read.chunks[i].addr + w.at, b_false, by))
                        continue;
                    GhcField const *f = w.gi->name.size ? ghc_field_in(ghc_names(&m.c->g, w.info, GHC_DEEP),
                                                                       (u32)word * 8, (u32)word * 8 + 8)
                                                        : 0;
                    if (f)
                        field_of[count].name = Str8Copy(arena, f->name);
                }
                count++;
            }
        }
    /* the program's constants: what its top-level names were computed to */
    Mappings maps = Proc_Maps(p, m.t.arena);
    usize mark = ArenaPos(m.data);
    for (u32 i = 0; i < maps.count; i++) {
        Mapping const *in = &maps.maps[i];
        if (!in->writable || !in->path.size || in->path.str[0] != '/')
            continue;
        b32 here = b_false;
        for (u64 at = in->lo; at < in->hi && !here; at += PIECE) {
            ArenaPopTo(m.data, mark);
            u32 want = (u32)Min((u64)PIECE, in->hi - at);
            u8 *bytes = Rt_ReadBytes(p, m.data, at, want);
            for (u32 k = 0; bytes && k + 8 <= want && !here; k += 8)
                here = (GetLE(bytes + k, 8) & ~7ull) == addr;
        }
        if (here) {
            if (count < max) {
                out[count] = (HeapObject){ .says = Str8Lit("a constant of the program") };
                field_of[count] = (ObjectField){ .to = addr, .to_place = place };
            }
            count++;
        }
    }
    moment_end(&m);
    return count;
}

/* ---- who made them ---- */

/* what was made by one piece of code: GHC gives each place its own info table, a constructor's only if it is told to */
typedef struct {
    u64 info, count, bytes;
    u32 type;
} GhcMade;

typedef struct {
    RtCache by_info; /* info pointer -> its place + 1 */
    GhcMade *items;
    u32 count, cap;
} GhcMades;

internal void made_add(GhcMades *m, Arena *arena, u64 info, u32 type, u64 bytes) {
    b32 found;
    u64 *slot = Rt_CacheSlot(&m->by_info, info, &found);
    if (!slot)
        return;
    if (!found) {
        if (m->count == m->cap) {
            m->cap = Max(m->cap * 2, 1024u);
            GhcMade *more = PushArrayNoZero(arena, GhcMade, m->cap);
            if (m->count)
                MemCopy(more, m->items, m->count * sizeof(GhcMade));
            m->items = more;
        }
        m->items[m->count] = (GhcMade){ .info = info, .type = type };
        *slot = ++m->count;
    }
    m->items[*slot - 1].count++;
    m->items[*slot - 1].bytes += bytes;
}

internal int place_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    HeapPlace const *x = a, *y = b;
    if (x->bytes != y->bytes)
        return x->bytes > y->bytes ? -1 : 1;
    int order = Str8Cmp(x->key, y->key);
    order = order ? order : Str8Cmp(x->file, y->file);
    return order ? order : x->line < y->line ? -1 : x->line > y->line;
}

/* two places that are one to the reader: a line may have several pieces of code that make the same */
internal b32 place_same(HeapPlace const *x, HeapPlace const *y) {
    return x->line == y->line && Str8Match(x->key, y->key) && Str8Match(x->file, y->file) && Str8Match(x->in, y->in) &&
           Str8Match(x->module, y->module);
}

internal int place_order(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    HeapPlace const *x = a, *y = b;
    int order = Str8Cmp(x->key, y->key);
    order = order ? order : Str8Cmp(x->module, y->module);
    order = order ? order : Str8Cmp(x->file, y->file);
    order = order ? order : Str8Cmp(x->in, y->in);
    return order ? order : x->line < y->line ? -1 : x->line > y->line;
}

/* one reading, counted by what made each (of what outlived a collection, as the types are); false: a collection came
 * between */
internal b32 ghc_made_count(Proc *p, Chunk const *chunks, u32 n, b32 strict, Arena *arena, GhcCensus *c,
                            GhcMades *made) {
    GhcReading reading = reading_begin(p, arena, chunks, n);
    GhcRead *read = &reading.read;
    Arena *data = ArenaAlloc(GB(5));
    made->by_info = Rt_CacheMake(arena, 1 << 18);
    for (u32 from = 0; from < n;) {
        ArenaClear(data);
        u32 to = reading_batch(&reading, data, from, Read_Old);
        for (u32 i = from; i < to; i++) {
            if (reading.young[i] || chunks[i].cls == GHC_COMPACT)
                continue; /* (what is new wasn't read) */
            GhcWalker w =
                ghc_walker(&c->g, &chunks[i], reading.before + (usize)i * GHC_BDESCR, read->bytes[i], read->got[i]);
            while (ghc_next(&w))
                made_add(made, arena, w.info, census_of(c, w.info, w.gi), w.words * 8);
        }
        from = to;
    }
    ArenaRelease(data);
    return reading_holds(&reading, strict);
}

internal u32 ghc_places(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, u32 max, HeapPlace *out,
                        String8 *told) {
    enum {
        TIMES = 8,
        STRICT = 4
    };
    *told = Str8(0, 0);
    if (!n)
        return 0;
    ArenaTemp t = ScratchGet(&arena, 1);
    GhcCensus *c = ghc_census(p, arena);
    GhcMades made = { 0 };
    u32 allocator = chunks[0].allocator;
    b32 whole = b_false;
    for (u32 i = 0; i < TIMES && n && !whole; i++) {
        if (i)
            chunks = ghc_walk(p, Proc_Maps(p, t.arena), allocator, t.arena, &n);
        made = (GhcMades){ 0 };
        whole = n && ghc_made_count(p, chunks, n, i < STRICT, t.arena, c, &made);
    }
    if (!whole) {
        ScratchRelease(t);
        *told = Str8Lit("the heap was collected each time it was read");
        return 0;
    }
    b32 table = ghc_ipes(p)->count != 0, constructors = b_false, lacking = b_false;
    HeapPlace *all = PushArray(t.arena, HeapPlace, made.count + 1);
    u32 count = 0;
    for (u32 i = 0; i < made.count; i++) {
        GhcMade const *m = &made.items[i];
        HeapType const *type = &c->types[m->type];
        GhcIpe const *ipe = ghc_ipe(&c->g, m->info);
        b32 placed = ipe && ipe->where.size;
        constructors = constructors || (placed && type->kind == Type_Value && type->module.size);
        if (key.size && !Str8Match(type->key, key))
            continue;
        lacking = lacking || !placed;
        /* (without a place, what is known: the module the type is of) */
        HeapPlace place = {
            .key = type->key, .module = type->module, .whose = type->whose, .count = m->count, .bytes = m->bytes
        };
        if (placed) {
            (void)ghc_place(&c->g, t.arena, m->info, &place);
            place.whose = ghc_own(p, ipe->unit) ? Whose_Own : Whose_Library;
        }
        all[count++] = place;
    }
    /* those of one line together */
    Sort(all, count, sizeof(HeapPlace), place_order, 0);
    u32 kept = 0;
    for (u32 i = 0; i < count; i++) {
        if (kept && place_same(&all[kept - 1], &all[i])) {
            all[kept - 1].count += all[i].count;
            all[kept - 1].bytes += all[i].bytes;
        } else {
            all[kept++] = all[i];
        }
    }
    Sort(all, kept, sizeof(HeapPlace), place_cmp, 0);
    for (u32 i = 0; i < kept && i < max; i++) {
        out[i] = all[i];
        out[i].key = Str8Copy(arena, all[i].key);
        out[i].module = Str8Copy(arena, all[i].module);
        out[i].in = Str8Copy(arena, all[i].in);
        out[i].file = Str8Copy(arena, all[i].file);
    }
    *told =
        !table
            ? Str8Lit("The program doesn't say which line made a value: built with -finfo-table-map it says so of what "
                      "is not computed yet and of functions, with -fdistinct-constructor-tables of all values")
        : !constructors ? Str8Lit("Said by GHC's table, of what is not computed yet and of functions; with "
                                  "-fdistinct-constructor-tables it says it of all values. The line that made it, not "
                                  "the calls that led there")
        : lacking && key.size
            ? Str8Lit("Said by GHC's table, which has no line for some of them. The line that made it, "
                      "not the calls that led there")
            : Str8Lit("Said by GHC's table: the line that made it, not the calls that led there");
    ScratchRelease(t);
    return kept;
}

internal Runtime const Runtime_Ghc = {
    .name = "ghc",
    .language = "Haskell",
    .moves = b_true,
    .read_max = GHC_READ,
    .walk = ghc_walk,
    .describe = ghc_describe,
    .region = ghc_region,
    .lines_hint = ghc_lines,
    .fields = ghc_fields,
    .types = ghc_types,
    .values = ghc_values,
    .value_at = ghc_value_at,
    .objects_at = ghc_objects_at,
    .held_by = ghc_held_by,
    .places = ghc_places,
    .values_made = ghc_values_made,
    .value_whole = ghc_value_whole,
};

HEAP_RUNTIME_EXPORT(Runtime_Ghc);
