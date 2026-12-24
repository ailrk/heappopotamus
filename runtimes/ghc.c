#define _GNU_SOURCE
#include "heap_rt.h"

#include <stdio.h>

/* ================================================================== */
/* GHC                                                                 */
/* ================================================================== */

/*
 * GHC 9.x, x86_64, tables next to code, not profiled. The heap is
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
    if (flags & GHC_BF_NONMOVING)
        return GHC_NONMOVING;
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

internal Chunk *ghc_walk(Proc *p, Mappings maps, u32 allocator, Arena *arena, u32 *count) {
    /* the megablocks: in the program's anonymous writable mappings, on 1 MB boundaries */
    u32 cap = 1024, n = 0;
    Chunk *out = PushArrayNoZero(arena, Chunk, cap);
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
                    if (n == cap) {
                        Chunk *grown = PushArrayNoZero(arena, Chunk, cap * 2);
                        MemCopy(grown, out, n * sizeof(Chunk));
                        out = grown;
                        cap *= 2;
                    }
                    /* how full: a nursery block is filled and emptied in place, its set of blocks the same */
                    u64 used = free > start && free <= start + size ? free - start : 0;
                    out[n++] = (Chunk){ start, size, BORN_BEFORE, 0, (u16)allocator, (u16)ghc_class(gen, flags), used };
                }
                k += Min(blocks, 256 - k);
            }
            base = next;
        }
    }
    ScratchRelease(t);
    *count = n;
    return out;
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
                u64 words = gi ? ghc_size(gi, bytes[i], got[i], at) : 0;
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
    ipes->by_info = Rt_CacheMake(a, 1 << 16);
    /* the nodes: from the list while it has them, else where each module's is */
    b32 ok;
    u32 walked = 0;
    u64 head = Proc_SymbolAddress(p, Str8Lit("ipeBufferList"));
    for (u64 node = head ? Rt_ReadWord(p, head, &ok) : 0; node && walked < 65536; walked++) {
        ghc_ipe_node(p, a, ipes, node);
        node = Rt_ReadWord(p, node, &ok);
    }
    if (!walked) {
        u64 nodes[4096];
        u32 n = Proc_SymbolsEnding(p, Str8Lit("_ipe_buf"), nodes, ArrayCount(nodes));
        for (u32 i = 0; i < n; i++)
            ghc_ipe_node(p, a, ipes, nodes[i]);
    }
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
        return Str8F(arena, "Double %g", d);
    }
    if (ends_with(con, Str8Lit(".C#")))
        return v >= 32 && v < 127 ? Str8F(arena, "Char '%c'", (char)v)
                                  : Str8F(arena, "Char U+%04llx", (unsigned long long)v);
    return Str8(0, 0);
}

/* the closure at `at` (from the chunk's start; bytes from base): its words in [from, to). hdr: its first
 * words (hdr_got bytes of them), for what its header says of the rest */
internal void ghc_closure_fields(GhcCtx *g, RtFields *f, u8 const *bytes, u32 got, u64 base, u64 at, GhcInfo *gi,
                                 u64 words, u64 from, u64 to, u8 const *hdr, u32 hdr_got) {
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

internal u32 ghc_fields(Proc *p, Chunk const *ch, u8 const *bytes, u32 got, u64 base, u64 from, u64 to, Arena *arena,
                        ChunkField **out) {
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
        ghc_closure_fields(&g, &f, bytes, got, base, 0, gi, words, from, to, head, 24);
    } else {
        for (u64 at = 0; at + 8 <= Min((u64)got, used) && at < to;) {
            u64 info = GetLE(bytes + at, 8);
            GhcInfo *gi = ghc_info(&g, info);
            u64 words = gi ? ghc_size(gi, bytes, got, (u32)at) : 0;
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
                ghc_closure_fields(&g, &f, bytes, got, base, at, gi, words, from, to, bytes + at, (u32)(got - at));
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

internal Runtime const Runtime_Ghc = {
    .name = "ghc",
    .language = "Haskell",
    .read_max = GHC_READ,
    .walk = ghc_walk,
    .describe = ghc_describe,
    .region = ghc_region,
    .lines_hint = ghc_lines,
    .fields = ghc_fields,
};

HEAP_RUNTIME_EXPORT(Runtime_Ghc);
