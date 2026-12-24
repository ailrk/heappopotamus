/*
 * Runtimes heappopotamus knows from the inside: what a spec's `describe`
 * names. Each may
 *
 *   walk      list the chunks it keeps itself, as they are now (GHC's block
 *             groups, from the block descriptors at the start of each
 *             megablock): read each look, in place of what events said
 *   describe  say what each chunk shown is (a Python object's type, a GHC
 *             block group's generation and the closures in it)
 *   mapping   name a mapping of its own (Go's heap arenas)
 *
 * All of it is read from the program's memory (process_vm_readv) while it
 * runs: what is read may be half-written, so everything is checked as it
 * goes, and what does not look right is left unsaid.
 */

#define _GNU_SOURCE
#include "heap.h"

#include <stdio.h>

internal u64 word_at(u8 const *bytes, u32 got, u32 off) {
    return off + 8 <= got ? GetLE(bytes + off, 8) : 0;
}

/* n bytes at addr, into the arena; 0 if not all there */
internal u8 *read_bytes(Proc *p, Arena *arena, u64 addr, u32 n) {
    u8 *dst = PushArrayNoZero(arena, u8, n + 8);
    u32 got = 0;
    Proc_ReadMany(p, &addr, &dst, &n, &got, 1);
    return got == n ? dst : 0;
}

internal u64 read_word(Proc *p, u64 addr, b32 *ok) {
    u8 buf[8];
    u8 *dst = buf;
    u32 n = 8, got = 0;
    Proc_ReadMany(p, &addr, &dst, &n, &got, 1);
    *ok = got == 8;
    return got == 8 ? GetLE(buf, 8) : 0;
}

/* a C string at addr, at most max bytes; empty if not readable */
internal String8 read_cstr(Proc *p, Arena *arena, u64 addr, u32 max) {
    u8 *s = PushArray(arena, u8, max + 1);
    u32 got = 0;
    Proc_ReadMany(p, &addr, &s, &max, &got, 1);
    u32 n = 0;
    while (n < got && s[n] && s[n] >= 32 && s[n] < 127)
        n++;
    return n < got && !s[n] ? Str8(s, n) : Str8(0, 0);
}

/* ---- a small cache: u64 -> u64, open addressing (0 is no key) ---- */

typedef struct {
    u64 *keys, *vals;
    u32 cap, count;
} Cache;

internal Cache cache_make(Arena *arena, u32 cap) {
    Cache c = { PushArray(arena, u64, cap), PushArray(arena, u64, cap), cap, 0 };
    return c;
}

internal u64 *cache_slot(Cache *c, u64 key, b32 *found) {
    u32 mask = c->cap - 1;
    for (u32 i = (u32)((key * 0x9e3779b97f4a7c15ull) >> 40) & mask;; i = (i + 1) & mask) {
        if (c->keys[i] == key) {
            *found = b_true;
            return &c->vals[i];
        }
        if (!c->keys[i]) {
            *found = b_false;
            if (c->count * 2 >= c->cap)
                return 0; /* full enough: not kept */
            c->keys[i] = key;
            c->count++;
            return &c->vals[i];
        }
    }
}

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
    Cache by_info; /* info pointer -> GhcInfo* (as u64) */
    u64 *text;     /* the program's code, where info tables are: lo, hi of each executable mapping */
    u32 texts;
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
    u64 *slot = cache_slot(&g->by_info, info, &found);
    if (found)
        return (GhcInfo *)*slot;
    GhcInfo *gi = 0;
    u8 *tbl = read_bytes(g->p, g->arena, info - 24, 24);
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
                gi->name = read_cstr(g->p, g->arena, info + (u64)(i64)off, 160);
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
        return 4 + (word_at(b, got, at + 16) >> 32); /* AP: thunk header, arity, n_args, fun */
    case 25:
        return 3 + (word_at(b, got, at + 8) >> 32); /* PAP: header, arity, n_args, fun */
    case 26:
        return 4 + word_at(b, got, at + 16); /* AP_STACK: thunk header, size, fun */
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
        return 2 + (word_at(b, got, at + 8) + 7) / 8; /* ARR_WORDS: header, bytes */
    case 43:
    case 44:
    case 45:
    case 46:
        return 3 + word_at(b, got, at + 16); /* MUT_ARR_PTRS: header, ptrs, size */
    case 47:
    case 48:
        return 2; /* MUT_VAR */
    case 49:
        return 6; /* WEAK */
    case 53:
        return 3 + (word_at(b, got, at + 8) & 0xffffffff); /* STACK: header, size, sp, the stack */
    case 59:
    case 60:
    case 61:
    case 62:
        return 2 + word_at(b, got, at + 8); /* SMALL_MUT_ARR_PTRS: header, ptrs */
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

typedef struct {
    String8 name;
    u32 count;
} Tally;

internal void ghc_describe(Proc *p, Chunk const *chunks, u8 *const *bytes, u32 const *got, u32 n, Arena *arena,
                           Described *out) {
    GhcCtx g = { p, arena, cache_make(arena, 4096), 0, 0 };
    /* info tables are in the program's code: its executable mappings */
    {
        Mappings maps = Proc_Maps(p, arena);
        g.text = PushArrayNoZero(arena, u64, 2 * maps.count + 2);
        for (u32 i = 0; i < maps.count; i++)
            if (maps.maps[i].executable && maps.maps[i].path.size) {
                g.text[2 * g.texts] = maps.maps[i].lo;
                g.text[2 * g.texts + 1] = maps.maps[i].hi;
                g.texts++;
            }
    }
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
        Tally *tally = PushArray(arena, Tally, 64);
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
                u32 k = 0;
                while (k < tallies && !Str8Match(tally[k].name, name))
                    k++;
                if (k == tallies && tallies < 64)
                    tally[tallies++] = (Tally){ name, 0 };
                if (k < tallies)
                    tally[k].count++;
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
        for (u32 a = 1; a < tallies; a++)
            for (u32 b = a; b > 0 && tally[b].count > tally[b - 1].count; b--) {
                Tally sw = tally[b];
                tally[b] = tally[b - 1];
                tally[b - 1] = sw;
            }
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

/* ================================================================== */
/* Python                                                              */
/* ================================================================== */

/*
 * CPython 3.x: an object starts with its reference count and its type
 * (ob_refcnt, ob_type); a type is an object too, whose type's type is
 * `type` itself (type(type) is type), and its name is a C string at +24
 * (tp_name, after ob_size). An allocation for an object the collector
 * tracks has a header before the object (16 bytes; 16 more with a managed
 * dict or weak references), so the object is looked for at +0, +16, +32.
 */

typedef struct {
    Proc *p;
    Arena *arena;
    Cache types; /* a type's address -> its name (String8 *), or 1: not a type */
} PyCtx;

internal b32 py_is_type(PyCtx *c, u64 t) {
    /* its type's type's ... is a fixed point within a few steps: `type` */
    u64 x = t;
    for (u32 i = 0; i < 4; i++) {
        b32 ok;
        u64 up = read_word(c->p, x + 8, &ok);
        if (!ok || !up || (up & 7))
            return b_false;
        if (up == x)
            return i > 0 || x == t;
        x = up;
    }
    return b_false;
}

internal String8 py_type_name(PyCtx *c, u64 t) {
    if (!t || (t & 7) || t < 0x10000)
        return Str8(0, 0);
    b32 found;
    u64 *slot = cache_slot(&c->types, t, &found);
    if (found)
        return *slot > 1 ? *(String8 *)*slot : Str8(0, 0);
    String8 name = Str8(0, 0);
    if (py_is_type(c, t)) {
        b32 ok;
        u64 at = read_word(c->p, t + 24, &ok);
        if (ok && at)
            name = read_cstr(c->p, c->arena, at, 96);
    }
    if (slot) {
        if (name.size) {
            String8 *kept = PushStruct(c->arena, String8);
            *kept = name;
            *slot = (u64)kept;
        } else {
            *slot = 1;
        }
    }
    return name;
}

internal void py_describe(Proc *p, Chunk const *chunks, u8 *const *bytes, u32 const *got, u32 n, Arena *arena,
                          Described *out) {
    PyCtx c = { p, arena, cache_make(arena, 8192) };
    for (u32 i = 0; i < n; i++) {
        static u32 const offs[] = { 0, 16, 32 };
        for (u32 k = 0; k < ArrayCount(offs); k++) {
            u32 off = offs[k];
            if (off + 16 > got[i] || off + 16 > chunks[i].size)
                break;
            u64 refs = word_at(bytes[i], got[i], off);
            if (!refs)
                continue;
            String8 name = py_type_name(&c, word_at(bytes[i], got[i], off + 8));
            if (!name.size)
                continue;
            out[i].kind = name;
            out[i].lines = off ? Str8F(arena, "a Python %.*s (the object at +%u, after the collector's header)\n",
                                       Str8Expand(name), off)
                               : Str8F(arena, "a Python %.*s\n", Str8Expand(name));
            break;
        }
    }
}

/* ================================================================== */
/* Go                                                                  */
/* ================================================================== */

/* Go reserves its heap arenas (64 MB each) from 0xc000000000 up, on amd64 and arm64 */
internal String8 go_mapping(Proc *p, Mapping const *m, Arena *arena) {
    Unused(arena);
    Unused(p);
    if (!m->path.size && m->lo >= 0xc000000000ull && m->lo < 0xc000000000ull + (1ull << 40))
        return Str8Lit("Go heap arena");
    return Str8(0, 0);
}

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
    return at ? read_word(p, at + word * 8, &ok) : 0;
}

#define OC_MINOR 0x100 /* a chunk's class: a piece of a minor heap, not a pool */

/* domain 0's minor heap, what is live in it (from young_ptr up to young_end, where it fills from):
 * all_domains[0].state, its young_ptr (+8) and young_end (+24). 0 if not found */
internal b32 oc_young(Proc *p, u64 *lo, u64 *hi) {
    u64 table = oc_read_global(p, "all_domains", 0);
    b32 ok = b_false;
    u64 state = table ? read_word(p, table + 8, &ok) : 0;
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
    u8 *b = read_bytes(p, arena, lo, len);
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
    Cache names; /* a closure's code or a custom block's ops -> its name (String8 *) */
    u64 garbage; /* the colour of the dead, not swept yet */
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
        u64 *slot = cache_slot(&c->names, key, &found);
        String8 name = Str8(0, 0);
        if (found && *slot)
            name = *(String8 *)*slot;
        else if (!found) {
            if (tag == 247) {
                Symbol sym = Proc_Symbol(c->p, c->maps, key + 1, c->arena);
                name = sym.name;
            } else {
                b32 ok;
                u64 ident = read_word(c->p, key, &ok);
                if (ok && ident)
                    name = read_cstr(c->p, c->arena, ident, 64);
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
    OcCtx c = { p, arena, Proc_Maps(p, arena), cache_make(arena, 4096),
                oc_read_global(p, "caml_global_heap_state", 2) };
    for (u32 i = 0; i < n; i++) {
        Chunk const *ch = &chunks[i];
        u8 const *b = bytes[i];
        if (ch->cls == OC_MINOR) {
            /* a piece of the minor heap: its blocks one after another */
            Tally tally[64];
            u32 tallies = 0, blocks = 0, listed = 0;
            Out lines = OutMake();
            for (u32 at = 0; at + 8 <= got[i];) {
                u64 hd = GetLE(b + at, 8), whole = (oc_wosize(hd) + 1) * 8;
                if (!hd || at + whole > ch->size)
                    break;
                u32 have = (u32)Min(whole - 8, (u64)(got[i] > at + 8 ? got[i] - at - 8 : 0));
                String8 kind = oc_kind(&c, hd, b + at + 8, have);
                blocks++;
                u32 k = 0;
                while (k < tallies && !Str8Match(tally[k].name, kind))
                    k++;
                if (k == tallies && tallies < 64)
                    tally[tallies++] = (Tally){ kind, 0 };
                if (k < tallies)
                    tally[k].count++;
                if (listed < OC_LIST) {
                    OutStr(&lines, oc_line(&c, at, hd, b + at + 8, have, kind));
                    OutStr(&lines, Str8Lit("\n"));
                    listed++;
                }
                at += (u32)whole;
            }
            for (u32 a = 1; a < tallies; a++)
                for (u32 k = a; k > 0 && tally[k].count > tally[k - 1].count; k--) {
                    Tally sw = tally[k];
                    tally[k] = tally[k - 1];
                    tally[k - 1] = sw;
                }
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
            Tally tally[64];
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
                u32 k = 0;
                while (k < tallies && !Str8Match(tally[k].name, kind))
                    k++;
                if (k == tallies && tallies < 64)
                    tally[tallies++] = (Tally){ kind, 0 };
                if (k < tallies)
                    tally[k].count++;
                if (listed < OC_LIST) {
                    OutStr(&lines, oc_line(&c, at, hd, b + at + 8, slot - 8, kind));
                    OutStr(&lines, Str8Lit("\n"));
                    listed++;
                }
            }
            for (u32 a = 1; a < tallies; a++)
                for (u32 k = a; k > 0 && tally[k].count > tally[k - 1].count; k--) {
                    Tally sw = tally[k];
                    tally[k] = tally[k - 1];
                    tally[k - 1] = sw;
                }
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

/* lines a described chunk's text has, about, before it is read (a little more rather than less: a
 * box that shrinks a little keeps its place, one that grows moves its neighbours) */
internal u32 ghc_lines(Chunk const *c) {
    /* the most: header, a summary, up to 4 constructors, 12 closures, 4 pointers and "more", full
     * or not (a nursery block fills and empties: its box the same all along) */
    Unused(c);
    return 1 + 1 + 4 + GHC_LIST + 5;
}

internal u32 ocaml_lines(Chunk const *c) {
    Unused(c);
    return 1 + 1 + 4 + OC_LIST + 5;
}

/* ---- the table ---- */

global Runtime const g_runtimes[] = {
    { "ghc", GHC_READ, ghc_walk, ghc_describe, 0, ghc_region, b_false, ghc_lines },
    { "python", 1024, 0, py_describe, 0, 0, b_true, 0 },
    { "go", 1024, 0, 0, go_mapping, 0, b_false, 0 },
    { "ocaml", OC_POOL, ocaml_walk, ocaml_describe, ocaml_mapping, ocaml_region, b_true, ocaml_lines },
};

Runtime const *Runtime_Named(String8 name) {
    for (u32 i = 0; i < ArrayCount(g_runtimes); i++)
        if (Str8Match(Str8C(g_runtimes[i].name), name))
            return &g_runtimes[i];
    return 0;
}

/* ================================================================== */
/* helpers: programs of the user's (a spec's `helper`)                 */
/* ================================================================== */

/*
 * Run on a thread of their own, every few seconds, the pid their last
 * argument; what they printed last is kept, and read by the map at each
 * build (so one slow or stuck makes the map no slower). Started by exec,
 * they have none of heappopotamus's privileges: file capabilities are not
 * passed on.
 */

#include <pthread.h>
#include <time.h>
#include <unistd.h>

#define HELPER_EVERY_MS 3000

struct Helper {
    Arena *arena; /* its own: the arguments */
    String8 *argv;
    u32 argc;
    pthread_t thread;
    pthread_mutex_t lock;
    b32 stop;
    Arena *out_arena[2]; /* what it printed last, in one of two arenas, the other being refilled */
    String8 out;
    u32 cur;
    u64 runs;
};

internal void *helper_main(void *arg) {
    Helper *h = (Helper *)arg;
    while (!__atomic_load_n(&h->stop, __ATOMIC_ACQUIRE)) {
        u32 next = h->cur ^ 1;
        ArenaClear(h->out_arena[next]);
        i32 code = 0;
        String8 out = OS_RunCapture(h->out_arena[next], h->argv, h->argc, &code);
        pthread_mutex_lock(&h->lock);
        h->out = out;
        h->cur = next;
        h->runs++;
        pthread_mutex_unlock(&h->lock);
        for (u32 i = 0; i < HELPER_EVERY_MS / 50 && !__atomic_load_n(&h->stop, __ATOMIC_ACQUIRE); i++) {
            struct timespec ts = { 0, 50 * 1000000 };
            nanosleep(&ts, 0);
        }
    }
    return 0;
}

Helper *Helper_Start(Allocator const *a, i32 pid) {
    if (!a->helper_argc)
        return 0;
    Arena *arena = ArenaAlloc(MB(1));
    Helper *h = PushStruct(arena, Helper);
    h->arena = arena;
    h->argv = PushArrayNoZero(arena, String8, a->helper_argc + 1);
    for (u32 i = 0; i < a->helper_argc; i++)
        h->argv[i] = Str8Copy(arena, a->helper[i]);
    /* a name without a path: one of heappopotamus's own helpers, beside it (helpers/ in the source,
     * libexec/heappopotamus/ installed); else as the shell finds it */
    if (Str8FindByte(h->argv[0], '/') == STR8_NOT_FOUND) {
        char self[4096];
        ssize_t got = readlink("/proc/self/exe", self, sizeof(self) - 1);
        String8 dir = Str8PathDir(Str8Copy(arena, Str8(self, got > 0 ? (usize)got : 0)));
        String8 tries[3] = {
            Str8F(arena, "%.*s/../helpers/%.*s", Str8Expand(dir), Str8Expand(h->argv[0])),
            Str8F(arena, "%.*s/helpers/%.*s", Str8Expand(dir), Str8Expand(h->argv[0])),
            Str8F(arena, "%.*s/../libexec/heappopotamus/%.*s", Str8Expand(dir), Str8Expand(h->argv[0])),
        };
        for (u32 i = 0; i < ArrayCount(tries); i++)
            if (OS_StatPath(tries[i]).kind == OS_Kind_File) {
                h->argv[0] = tries[i];
                break;
            }
    }
    h->argv[a->helper_argc] = Str8F(arena, "%d", pid);
    h->argc = a->helper_argc + 1;
    h->out_arena[0] = ArenaAlloc(GB(1));
    h->out_arena[1] = ArenaAlloc(GB(1));
    pthread_mutex_init(&h->lock, 0);
    pthread_create(&h->thread, 0, helper_main, h);
    return h;
}

void Helper_WaitFirst(Helper *h, u64 ms) {
    for (u64 waited = 0; h && waited < ms; waited += 10) {
        pthread_mutex_lock(&h->lock);
        u64 runs = h->runs;
        pthread_mutex_unlock(&h->lock);
        if (runs)
            return;
        struct timespec ts = { 0, 10 * 1000000 };
        nanosleep(&ts, 0);
    }
}

void Helper_Stop(Helper *h) {
    if (!h)
        return;
    __atomic_store_n(&h->stop, b_true, __ATOMIC_RELEASE);
    pthread_join(h->thread, 0);
    pthread_mutex_destroy(&h->lock);
    ArenaRelease(h->out_arena[0]);
    ArenaRelease(h->out_arena[1]);
    ArenaRelease(h->arena);
}

/* an address: hex, with or without 0x */
internal u64 hex_of(String8 s) {
    return Str8ToU64(Str8HasPrefix(s, Str8Lit("0x")) ? Str8Skip(s, 2) : s, 16);
}

HelperSays Helper_Says(Helper *h, Arena *arena) {
    HelperSays says = { 0 };
    if (!h)
        return says;
    pthread_mutex_lock(&h->lock);
    String8 out = Str8Copy(arena, h->out);
    pthread_mutex_unlock(&h->lock);
    u32 lines = 0;
    for (usize i = 0; i < out.size; i++)
        lines += out.str[i] == '\n';
    says.regions = PushArrayNoZero(arena, HelperRegion, lines + 1);
    says.chunks = PushArrayNoZero(arena, HelperChunk, lines + 1);
    says.stats = PushArrayNoZero(arena, String8, lines + 1);
    while (out.size) {
        String8 raw = Str8Eat(&out, '\n');
        if (Str8HasPrefix(raw, Str8Lit("stat\t"))) {
            says.stats[says.stat_count++] = raw; /* a row for lopan's stats panel, as it is */
            continue;
        }
        String8 line = Str8Trim(raw);
        String8 kind = Str8Eat(&line, ' ');
        String8 a = Str8Eat(&line, ' '), b = Str8Eat(&line, ' ');
        String8 name = Str8Trim(line);
        if (!a.size || !b.size)
            continue;
        if (Str8Match(kind, Str8Lit("region")))
            says.regions[says.region_count++] = (HelperRegion){ hex_of(a), hex_of(b), name };
        else if (Str8Match(kind, Str8Lit("chunk")))
            says.chunks[says.chunk_count++] = (HelperChunk){ hex_of(a), Str8ToU64(b, 10), name };
    }
    return says;
}
