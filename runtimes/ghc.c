#define _GNU_SOURCE
#include "heap_rt.h"

#include <stdio.h>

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

#define GHC_MBLOCK      (1ull << 20)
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

/* what the last walk saw of the heap as a whole */
typedef struct {
    u64 mblocks; /* megablocks GHC has: in use or kept */
} GhcHeap;

internal Chunk *ghc_walk(Proc *p, Mappings maps, u32 allocator, Arena *arena, u32 *count) {
    b32 fresh;
    GhcHeap *heap = Rt_Kept(p, "ghc heap", sizeof(GhcHeap), &fresh);
    heap->mblocks = 0;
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

/* The types met so far, kept from look to look: what an info pointer is of does not change while the program runs, and
 * its symbols and places are slow to ask. Their counts are of the last look */
typedef struct {
    GhcCtx g; /* its arena is the kept one */
    Arena *arena;
    HeapType *types;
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
        MemCopy(more, c->types, c->count * sizeof(HeapType));
        c->types = more;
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

/* what type the closures of an info pointer are of: its place in the census */
internal u32 census_of(GhcCensus *c, u64 info, GhcInfo const *gi) {
    b32 found;
    u64 *slot = Rt_CacheSlot(&c->by_info, info, &found);
    if (found)
        return (u32)*slot - 1;
    u32 t = gi->type;
    HeapType type;
    if (gi->name.size) {
        /* a constructor: PACKAGE:Module.Name, the name an operator's perhaps (`:|`, `.:`) */
        String8 rest = gi->name, unit = Str8Eat(&rest, ':');
        usize dot = STR8_NOT_FOUND;
        for (usize i = 0; i < rest.size && rest.str[i] >= 'A' && rest.str[i] <= 'Z';) {
            while (i < rest.size && rest.str[i] != '.')
                i++;
            if (i + 1 >= rest.size)
                break;
            dot = i++;
        }
        b32 has = dot != STR8_NOT_FOUND;
        type = (HeapType){ .key = gi->name,
                           .module = has ? Str8Prefix(rest, dot) : Str8(0, 0),
                           .name = has ? Str8Skip(rest, dot + 1) : rest,
                           .kind = Type_Value,
                           .whose = ghc_own(c->g.p, unit) ? Whose_Own : Whose_Library };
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
               : t == 39 || t == 40 ? ghc_plain("MVar", Whose_Library, Type_Other)
               : t == 41            ? ghc_plain("TVar", Whose_Library, Type_Other)
               : t == 42            ? ghc_plain("ByteArray", Whose_Library, Type_Array)
               : t >= 43 && t <= 46 ? ghc_plain("Array", Whose_Library, Type_Array)
               : t == 47 || t == 48 ? ghc_plain("IORef, STRef (MutVar)", Whose_Library, Type_Other)
               : t == 49            ? ghc_plain("weak pointer", Whose_Library, Type_Other)
               : t >= 59 && t <= 62 ? ghc_plain("SmallArray", Whose_Library, Type_Array)
               : t == 52            ? ghc_plain("a Haskell thread", Whose_Runtime, Type_Other)
               : t == 53            ? ghc_plain("a Haskell thread's stack", Whose_Runtime, Type_Other)
                                    : ghc_plain(ghc_type_name(t), Whose_Runtime, Type_Other);
    }
    u32 at = census_type(c, type);
    if (slot)
        *slot = at + 1;
    return at;
}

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

/* one count of these block groups; false: a collection came between */
internal b32 ghc_count(Proc *p, Chunk const *chunks, u32 n, Arena *arena, HeapTypes *out) {
    enum {
        BATCH = 1024,
        LINKS = 1 << 16
    };
    MemZero(out, sizeof(*out));
    b32 fresh;
    GhcHeap *heap = Rt_Kept(p, "ghc heap", sizeof(GhcHeap), &fresh);
    if (!n)
        return b_false;
    u64 total = 0;
    for (u32 i = 0; i < n; i++)
        total += GHC_COUNTED(&chunks[i]);
    u64 lo = chunks[0].addr & ~(GHC_BLOCK - 1), hi = chunks[n - 1].addr + chunks[n - 1].size;
    GhcRead read = { .chunks = chunks, .lo = lo, .blocks = (hi - lo) / GHC_BLOCK + 1 };
    /* held whole while it is counted, for what points to what; a heap past that is counted without its links */
    b32 linked = total <= MB(512) && read.blocks <= (1u << 24);

    ArenaTemp t = ScratchGet(&arena, 1);
    GhcCensus *c = ghc_census(p, arena);
    for (u32 i = 0; i < c->count; i++)
        c->types[i].count = c->types[i].bytes = c->types[i].young_count = c->types[i].young_bytes = 0;
    u32 compact = census_type(c, ghc_plain("a compact region", Whose_Library, Type_Other));
    read.bytes = PushArray(t.arena, u8 *, n);
    read.got = PushArray(t.arena, u32, n);
    u32 *want = PushArray(t.arena, u32, n);
    u64 *src = PushArrayNoZero(t.arena, u64, n);
    u8 *young = PushArray(t.arena, u8, n);
    /* What is new: a block of the nursery, or a big object since the last collection. Both say in their descriptor (gen_no
     * at 40, dest_no at 42) that they are of generation 0 and go to generation 0 next; what a collection has kept goes on
     * to 1, though it be in 0 for one more */
    u8 *before = descriptors(p, t.arena, chunks, n);
    for (u32 i = 0; i < n; i++) {
        src[i] = chunks[i].addr;
        want[i] = (u32)Min(GHC_COUNTED(&chunks[i]), 0xfffffff0ull);
        u8 const *desc = before + (usize)i * GHC_BDESCR;
        young[i] = GetLE(desc, 8) == chunks[i].addr && GetLE(desc + 40, 4) == 0 &&
                   !(GetLE(desc + 46, 2) & GHC_BF_EVACUATED); /* (with one generation all that is old is so, too) */
    }

    u64 room_young = 0, room_old = 0, room_slots = 0, sizes = 0, old = 0, lost = 0;
    Arena *data = ArenaAlloc((linked ? total + (u64)n * 24 : (u64)MB(64)) + GB(5));
    /* (all of it read before any is counted, where it is all held: the less time between, the less moves) */
    for (u32 from = 0; from < n;) {
        u32 to = from;
        for (u64 step = 0; to < n && (linked || !step); step++) {
            u32 first = to;
            u64 batch = 0;
            if (!linked)
                ArenaClear(data);
            while (to < n && to - first < BATCH && (to == first || batch + want[to] <= MB(16))) {
                read.bytes[to] = PushArrayNoZero(data, u8, want[to] + 8);
                batch += want[to++];
            }
            Proc_ReadMany(p, src + first, read.bytes + first, want + first, read.got + first, to - first);
            ArenaTemp now = ArenaTempBegin(data);
            u8 *after = descriptors(p, data, chunks + first, to - first);
            for (u32 i = first; i < to; i++) {
                u8 const *was = before + (usize)i * GHC_BDESCR;
                if (!still_there(&chunks[i], was, was, young[i]) ||
                    !still_there(&chunks[i], was, after + (usize)(i - first) * GHC_BDESCR, young[i])) {
                    read.got[i] = 0; /* collected meanwhile */
                    lost += young[i] ? 0 : chunks[i].used;
                }
                old += young[i] ? 0 : chunks[i].used;
            }
            ArenaTempEnd(now);
        }
        if (linked && lost > old / 50)
            break;
        for (u32 i = from; i < to; i++) {
            Chunk const *b = &chunks[i];
            sizes += b->size;
            *(young[i] ? &room_young : &room_old) += b->size - Min(b->used, b->size);
            if (b->cls == GHC_COMPACT) {
                c->types[compact].count++;
                c->types[compact].bytes += b->used;
                continue;
            }
            GhcWalker w = ghc_walker(&c->g, b, before + (usize)i * GHC_BDESCR, read.bytes[i], read.got[i]);
            u64 counted = 0;
            while (ghc_next(&w)) {
                counted += w.words * 8;
                u32 of = census_of(c, w.info, w.gi); /* (before c->types is looked at: it may move them) */
                HeapType *type = &c->types[of];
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
    if (lost > old / 50) {
        ArenaRelease(data);
        ScratchRelease(t);
        return b_false;
    }

    GhcLinks links = { .cap = LINKS };
    if (linked) {
        links.by_pair = Rt_CacheMake(t.arena, 2 * LINKS);
        links.items = PushArrayNoZero(arena, HeapTypeLink, LINKS);
        read.group = PushArray(t.arena, u32, read.blocks);
        for (u32 i = 0; i < n; i++)
            for (u64 at = 0; at < chunks[i].size; at += GHC_BLOCK)
                read.group[(chunks[i].addr + at - lo) / GHC_BLOCK] = i + 1;
        for (u32 i = 0; i < n; i++) {
            GhcWalker w = ghc_walker(&c->g, &chunks[i], before + (usize)i * GHC_BDESCR, read.bytes[i], read.got[i]);
            while (chunks[i].cls != GHC_COMPACT && ghc_next(&w))
                closure_links(c, &read, &w, census_of(c, w.info, w.gi), &links);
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
    out->told = Str8Lit(GHC_TOLD);
    if (!ghc_ipes(p)->count)
        out->hint = Str8Lit("GHC says where each is made only if the program is built with -finfo-table-map");
    ScratchRelease(t);
    return b_true;
}

internal b32 ghc_types(Proc *p, Chunk const *chunks, u32 n, Arena *arena, HeapTypes *out) {
    enum {
        TIMES = 4
    };
    if (!n)
        return b_false;
    u32 allocator = chunks[0].allocator;
    for (u32 i = 0; i < TIMES; i++) {
        if (ghc_count(p, chunks, n, arena, out))
            return b_true;
        chunks = ghc_walk(p, Proc_Maps(p, arena), allocator, arena, &n);
    }
    return b_false;
}

internal u32 ghc_type_objects(Proc *p, Chunk const *chunks, u32 n, String8 key, u64 skip, u32 max, u64 *addrs,
                              u32 *sizes) {
    ArenaTemp t = ScratchGet(0, 0);
    GhcCensus *c = ghc_census(p, t.arena);
    b32 known;
    u64 *slot = Rt_CacheSlot(&c->by_key, Str8Hash(key), &known);
    u32 wanted = known && slot ? (u32)*slot - 1 : ~0u, found = 0;
    if (slot && !known)
        return ScratchRelease(t), 0;
    usize mark = ArenaPos(t.arena);
    for (u32 i = 0; i < n && found < max && wanted != ~0u; i++) {
        if (chunks[i].cls == GHC_COMPACT)
            continue;
        ArenaPopTo(t.arena, mark);
        u32 want = (u32)Min(GHC_COUNTED(&chunks[i]), 0xfffffff0ull), got = 0;
        u8 *bytes = PushArrayNoZero(t.arena, u8, want + 8);
        u64 src = chunks[i].addr;
        Proc_ReadMany(p, &src, &bytes, &want, &got, 1);
        GhcWalker w = ghc_walker(&c->g, &chunks[i], descriptors(p, t.arena, &chunks[i], 1), bytes, got);
        while (found < max && ghc_next(&w)) {
            if (census_of(c, w.info, w.gi) != wanted)
                continue;
            if (skip) {
                skip--;
                continue;
            }
            addrs[found] = chunks[i].addr + w.at;
            sizes[found++] = (u32)Min(w.words * 8, 0xffffffffull);
        }
    }
    ScratchRelease(t);
    return found;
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
    .type_objects = ghc_type_objects,
};

HEAP_RUNTIME_EXPORT(Runtime_Ghc);
