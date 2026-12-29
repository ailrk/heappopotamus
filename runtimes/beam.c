#define _GNU_SOURCE
#include "heap_rt.h"

/* ================================================================== */
/* Erlang, Elixir (the BEAM)                                           */
/* ================================================================== */

/*
 * Every Erlang process has a heap of its own: young ([heap, hend): terms from its start up to htop, its
 * stack from hend down to stop) and, once it has collected, an old one ([old_heap, old_hend), filled to
 * old_htop). Each is a chunk, found each look from the process table (erts_proc, in the runtime's
 * symbols: a slot for each process that may be), its process named by its pid and its registered name.
 *
 * A heap is read term by term from its start, as the collector reads it: a word with the header tag
 * starts a boxed term (a tuple, a binary, a map, a float...), its header saying how many words follow;
 * any other word is the head of a list cell, its tail after it. What a term is the words say, as the
 * runtime's own printer reads them (atoms by name, from the atom table, erts_atom_table).
 *
 * The runtime says nothing of its layouts; they are found by their values, once: in the process table,
 * its slots and their count (a power of two, and less one after it); in a process, its heap's bounds
 * (heap_sz is (hend - heap) in words), its top and its stack's (between them), its old heap's (three
 * words that order so), its registered name (a record holding the process and an atom); in the atom
 * table, its segments (atom i says i).
 */

enum {
    B_PROC_READ = 1024, /* bytes of a process read */
};

#ifndef B_TERMS_MAX        /* (tests/run.sh builds it with less) */
#define B_TERMS_MAX MB(64) /* bytes of a heap read at most, for its terms on a page */
#endif
#ifndef B_COUNT_MAX
#define B_COUNT_MAX MB(4) /* and for how many of each there are */
#endif

/* term tags (64-bit) */
#define B_PRIMARY(t) ((t) & 3)
#define B_HEADER     0
#define B_LIST       1
#define B_BOXED      2
#define B_IMMED      3
#define B_PTR(t)     ((t) & ~(u64)3)

enum { /* a header's kind ((word >> 2) & 15), OTP 27 */
    H_TUPLE = 0x0,
    H_POS_BIG = 0x2,
    H_NEG_BIG = 0x3,
    H_REF = 0x4,
    H_FUN_REF = 0x1, /* 27: what a fun leads to its code by */
    H_FUN = 0x5,
    H_FLOAT = 0x6,
    H_HEAP_BITS = 0x8,
    H_SUB_BITS = 0x9,
    H_BIN_REF = 0xa,
    H_MAP = 0xb,
    H_EXT_PID = 0xc,
    H_EXT_PORT = 0xd,
    H_EXT_REF = 0xe,
};

typedef struct {
    u64 lo, hi;   /* the heap */
    u64 proc, id; /* its process, its pid */
    u64 name;     /* its registered name (an atom), 0 if none */
    b32 old;
} BeamHeap;

typedef struct {
    b32 ok;
    u64 ptab, atoms;
    i32 tab_off;                     /* in the process table: its slots' array (count after it, +16) */
    u32 cl_shift, cl_mask, cli_mask; /* how a pid's number is spread over the slots */
    u32 cli_shift, slot_bits;
    i32 seg_off; /* in the atom table: its segments */
    /* in a process */
    i32 heap, top, old, reg;
    /* atoms' names, by index */
    RtCache atom_at;
    String8 *names;
    u32 name_count, name_cap;
    u32 strange; /* so many looks at which they weren't */
    b32 typed;   /* its processes are laid out as those of the versions that are read by type */
    /* the heaps of the last walk, by where each starts */
    Arena *walk_arena;
    BeamHeap *heaps;
    u32 heap_count;
} Beam;

internal Beam *beam_ctx(Proc *p) {
    b32 fresh;
    Beam *b = Rt_Kept(p, "beam", sizeof(Beam), &fresh);
    if (!fresh)
        return b->ok ? b : 0;
    b->ptab = Proc_SymbolAddress(p, Str8Lit("erts_proc"));
    b->atoms = Proc_SymbolAddress(p, Str8Lit("erts_atom_table"));
    if (!b->ptab)
        return 0;
    Arena *a = Rt_KeptArena(p);
    b->tab_off = b->seg_off = b->heap = b->top = b->old = b->reg = -1;
    b->atom_at = Rt_CacheMake(a, 1 << 16);
    b->name_cap = 1 << 15;
    b->names = PushArray(a, String8, b->name_cap);
    b->walk_arena = ArenaAlloc(GB(1));
    b->ok = b_true;
    return b;
}

/* ---- atoms and pids ---- */

/* an atom's name (index i): IndexSlot (bucket 16, index 4, padded to 24), length (i16) at 24, its name's bytes at 32 */
internal String8 beam_atom(Proc *p, Beam *b, u64 index) {
    b32 found;
    u64 *slot = Rt_CacheSlot(&b->atom_at, index + 1, &found);
    if (found && slot)
        return *slot ? b->names[*slot - 1] : Str8(0, 0);
    if (!b->atoms)
        return Str8(0, 0);
    Arena *a = Rt_KeptArena(p);
    ArenaTemp t = ScratchGet(&a, 1);
    b32 ok;
    if (b->seg_off < 0) {
        /* its segments: the word whose first segment's atoms 1, 2, 3 say they are */
        u8 *tb = Rt_ReadBytes(p, t.arena, b->atoms, 256);
        for (u32 off = 0; tb && off + 8 <= 256 && b->seg_off < 0; off += 8) {
            u64 segs = GetLE(tb + off, 8);
            u64 seg = segs && !(segs & 7) ? Rt_ReadWord(p, segs, &ok) : 0;
            u8 *first = seg && !(seg & 7) ? Rt_ReadBytes(p, t.arena, seg, 32) : 0;
            b32 all = first != 0;
            for (u32 i = 1; i < 4 && all; i++) {
                u64 atom = GetLE(first + i * 8, 8);
                u8 *ab = atom && !(atom & 7) ? Rt_ReadBytes(p, t.arena, atom, 40) : 0;
                all = ab && GetLE(ab + 16, 4) == i;
            }
            if (all)
                b->seg_off = (i32)off;
        }
    }
    String8 name = Str8(0, 0);
    if (b->seg_off >= 0) {
        u64 segs = Rt_ReadWord(p, b->atoms + (u64)b->seg_off, &ok);
        u64 seg = ok ? Rt_ReadWord(p, segs + (index >> 10) * 8, &ok) : 0;
        u64 atom = ok && seg ? Rt_ReadWord(p, seg + (index & 1023) * 8, &ok) : 0;
        u8 *ab = ok && atom ? Rt_ReadBytes(p, t.arena, atom, 40) : 0;
        i64 len = ab && GetLE(ab + 16, 4) == index ? (i16)GetLE(ab + 24, 2) : -1;
        /* its name: its bytes (OTP 27), or a binary term on no process's heap (OTP 28: a header, its
         * length in bits, its bytes). The bytes lie anywhere, so where they are may look like a term by its
         * low bits (one in four does): it is one only if there is a header that says this length */
        u64 at = ab ? GetLE(ab + 32, 8) : 0;
        if (B_PRIMARY(at) == B_BOXED) {
            u8 *hb = Rt_ReadBytes(p, t.arena, B_PTR(at), 32);
            u64 kind = hb ? (GetLE(hb, 8) >> 2) & 15 : 0;
            if (hb && kind == H_HEAP_BITS && GetLE(hb + 8, 8) / 8 == (u64)len)
                at = B_PTR(at) + 16;
            else if (hb && kind == H_SUB_BITS && (GetLE(hb + 24, 8) - GetLE(hb + 16, 8)) / 8 == (u64)len)
                at = B_PTR(GetLE(hb + 8, 8)) + GetLE(hb + 16, 8) / 8; /* one of more than 64 bytes */
        }
        u8 *text = at && len > 0 && len <= 255 ? Rt_ReadBytes(p, t.arena, at, (u32)len) : 0;
        if (text)
            name = Str8Copy(a, Str8(text, (u64)len));
        else if (len == 0)
            name = Str8Lit("''");
    }
    ScratchRelease(t);
    if (slot && name.size && b->name_count < b->name_cap) {
        b->names[b->name_count] = name;
        *slot = ++b->name_count;
    }
    return name;
}

/* a pid's text: <0.N.S>, its number unspread from its slot (pids next to each other are a cache line apart) */
internal String8 beam_pid(Beam *b, Arena *arena, u64 id) {
    u64 data = id >> 4, ix = data & ((1ull << b->slot_bits) - 1);
    u64 n = ((ix >> b->cl_shift) & b->cl_mask) | ((ix & b->cli_mask) << b->cli_shift);
    return Str8F(arena, "<0.%llu.%llu>", (unsigned long long)n, (unsigned long long)(data >> b->slot_bits));
}

/* ---- the walk ---- */

internal int beam_heap_cmp(void const *x, void const *y, void *ctx) {
    Unused(ctx);
    u64 a = ((BeamHeap const *)x)->lo, c = ((BeamHeap const *)y)->lo;
    return a < c ? -1 : a > c;
}

/* where the process table's slots are: the word before last before a power of two and its less one */
internal b32 beam_table(Proc *p, Beam *b, Arena *arena) {
    u8 *pt = Rt_ReadBytes(p, arena, b->ptab, 512);
    for (u32 off = 0; pt && off + 52 <= 512; off += 8) {
        u64 max = GetLE(pt + off + 16, 8);
        if (max < 1024 || max > (1u << 27) || (max & (max - 1)) || GetLE(pt + off + 24, 8) != max - 1)
            continue;
        /* then how a number is spread: its masks, its shifts */
        u32 cl_mask = (u32)GetLE(pt + off + 32, 8), cli_mask = (u32)GetLE(pt + off + 40, 8);
        u32 cl_shift = (u32)GetLE(pt + off + 48, 4);
        if ((u64)(cl_mask + 1) * (cli_mask + 1) != max || cl_shift > 31 || cli_mask != (1u << cl_shift) - 1)
            cl_mask = (u32)max - 1, cli_mask = 0, cl_shift = 0; /* not spread */
        b->tab_off = (i32)off;
        b->slot_bits = (u32)__builtin_ctzll(max);
        b->cli_shift = (u32)__builtin_ctzll((u64)cl_mask + 1);
        b->cl_mask = cl_mask;
        b->cli_mask = cli_mask;
        b->cl_shift = cl_shift;
        return b_true;
    }
    return b_false;
}

/* a process's layout, from what all of them say */
internal void beam_calibrate(Beam *b, u8 *const *ps, u32 n) {
    if (b->heap < 0)
        for (u32 off = 8; off + 32 <= B_PROC_READ && b->heap < 0; off += 8) {
            b32 all = n > 0;
            for (u32 i = 0; i < n && all; i++) {
                u64 heap = GetLE(ps[i] + off, 8), hend = GetLE(ps[i] + off + 8, 8), sz = GetLE(ps[i] + off + 24, 8);
                all = heap && !(heap & 7) && hend > heap && (hend - heap) / 8 == sz;
            }
            if (all)
                b->heap = (i32)off;
        }
    if (b->heap >= 0 && b->top < 0)
        for (u32 off = 8; off + 16 <= (u32)b->heap && b->top < 0; off += 8) {
            b32 all = b_true;
            for (u32 i = 0; i < n && all; i++) {
                u64 heap = GetLE(ps[i] + b->heap, 8), hend = GetLE(ps[i] + b->heap + 8, 8);
                u64 top = GetLE(ps[i] + off, 8), stop = GetLE(ps[i] + off + 8, 8);
                all = heap <= top && top <= stop && stop <= hend;
            }
            if (all)
                b->top = (i32)off;
        }
    /* the old heap's end, top, start: once one has one */
    if (b->heap >= 0 && b->old < 0)
        for (u32 off = (u32)b->heap + 32; off + 24 <= B_PROC_READ && b->old < 0; off += 8) {
            b32 all = b_true, any = b_false;
            for (u32 i = 0; i < n && all; i++) {
                u64 end = GetLE(ps[i] + off, 8), top = GetLE(ps[i] + off + 8, 8), start = GetLE(ps[i] + off + 16, 8);
                u64 heap = GetLE(ps[i] + b->heap, 8);
                if (!end && !top && !start)
                    continue;
                all =
                    start && !(start & 7) && start <= top && top <= end && end - start < (1ull << 34) && start != heap;
                any = b_true;
            }
            if (all && any)
                b->old = (i32)off;
        }
}

/* the processes there are: where each is, and its first bytes; those that say their pid */
internal u32 beam_processes(Proc *p, Beam *b, Arena *arena, u64 **out_procs, u8 ***out_ps) {
    if (b->tab_off < 0 && !beam_table(p, b, arena))
        return 0;
    b32 ok;
    u64 tab = Rt_ReadWord(p, b->ptab + (u64)b->tab_off, &ok);
    u64 max = ok ? Rt_ReadWord(p, b->ptab + (u64)b->tab_off + 16, &ok) : 0;
    max = Min(max, 1ull << 22);
    u8 *slots = ok && tab ? Rt_ReadBytes(p, arena, tab, (u32)(max * 8)) : 0;
    if (!slots)
        return 0;
    u32 np = 0, most = 0;
    for (u64 i = 0; i < max; i++) {
        u64 v = GetLE(slots + i * 8, 8);
        most += v && !(v & 7);
    }
    u64 *procs = PushArrayNoZero(arena, u64, most + 1);
    for (u64 i = 0; i < max; i++) {
        u64 v = GetLE(slots + i * 8, 8);
        if (v && !(v & 7))
            procs[np++] = v;
    }
    u8 **ps = PushArrayNoZero(arena, u8 *, np + 1);
    u32 *want = PushArrayNoZero(arena, u32, np + 1), *got = PushArray(arena, u32, np + 1);
    for (u32 i = 0; i < np; i++) {
        ps[i] = PushArrayNoZero(arena, u8, B_PROC_READ);
        want[i] = B_PROC_READ;
    }
    Proc_ReadMany(p, procs, ps, want, got, np);
    u32 live = 0;
    for (u32 i = 0; i < np; i++) {
        u64 id = GetLE(ps[i], 8);
        if (got[i] == B_PROC_READ && (id & 15) == 3) { /* (a pid's tag, its slot) */
            procs[live] = procs[i];
            ps[live++] = ps[i];
        }
    }
    *out_procs = procs;
    *out_ps = ps;
    return live;
}

internal Chunk *beam_walk(Proc *p, Mappings maps, u32 allocator, Arena *arena, u32 *count) {
    Unused(maps);
    *count = 0;
    Beam *b = beam_ctx(p);
    if (!b)
        return 0;
    ArenaClear(b->walk_arena);
    b->heap_count = 0;
    u64 *procs;
    u8 **ps;
    u32 live = beam_processes(p, b, arena, &procs, &ps);
    if (!live)
        return 0;
    beam_calibrate(b, ps, live);
    if (b->heap < 0 || b->top < 0)
        return 0;
    /* its registered name: the word that points to a record holding the process (at 16) and an atom (32) */
    for (u32 off = 16; b->reg < 0 && off < 96; off += 8)
        for (u32 i = 0; i < live && b->reg < 0; i++) {
            u64 r = GetLE(ps[i] + off, 8);
            u8 *rb = r && !(r & 7) && r != procs[i] ? Rt_ReadBytes(p, arena, r, 40) : 0;
            if (rb && GetLE(rb + 16, 8) == procs[i] && (GetLE(rb + 32, 8) & 0x3f) == 0x0b)
                b->reg = (i32)off;
        }
    Chunk *out = PushArrayNoZero(arena, Chunk, live * 2 + 1);
    BeamHeap *heaps = PushArrayNoZero(b->walk_arena, BeamHeap, live * 2 + 1);
    u32 n = 0;
    for (u32 i = 0; i < live; i++) {
        u8 const *pb = ps[i];
        u64 heap = GetLE(pb + b->heap, 8), hend = GetLE(pb + b->heap + 8, 8);
        u64 top = GetLE(pb + b->top, 8), stop = GetLE(pb + b->top + 8, 8);
        if (!(heap <= top && top <= stop && stop <= hend) || hend - heap > (1ull << 36))
            continue;
        u64 name = 0;
        if (b->reg >= 0) {
            u64 r = GetLE(pb + b->reg, 8);
            u8 *rb = r && !(r & 7) ? Rt_ReadBytes(p, arena, r, 40) : 0;
            if (rb && GetLE(rb + 16, 8) == procs[i])
                name = GetLE(rb + 32, 8);
        }
        heaps[b->heap_count++] = (BeamHeap){ heap, hend, procs[i], GetLE(pb, 8), name, b_false };
        out[n++] = (Chunk){ heap, hend - heap, BORN_BEFORE, 0, (u16)allocator, 1, (top - heap) + (hend - stop) };
        if (b->old >= 0) {
            u64 oend = GetLE(pb + b->old, 8), otop = GetLE(pb + b->old + 8, 8), ostart = GetLE(pb + b->old + 16, 8);
            if (ostart && ostart <= otop && otop <= oend && oend - ostart < (1ull << 36)) {
                heaps[b->heap_count++] = (BeamHeap){ ostart, oend, procs[i], GetLE(pb, 8), name, b_true };
                out[n++] = (Chunk){ ostart, oend - ostart, BORN_BEFORE, 0, (u16)allocator, 2, otop - ostart };
            }
        }
    }
    Sort(heaps, b->heap_count, sizeof(BeamHeap), beam_heap_cmp, 0);
    b->heaps = heaps;
    *count = n;
    return out;
}

internal BeamHeap *beam_heap_at(Beam *b, u64 addr) {
    u32 lo = 0, hi = b->heap_count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (b->heaps[mid].lo < addr)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < b->heap_count && b->heaps[lo].lo == addr ? &b->heaps[lo] : 0;
}

internal String8 beam_region(u32 cls, Arena *arena, String8 *name) {
    Unused(arena);
    if (cls == 2) {
        *name = Str8Lit("Erlang processes: old heaps");
        return Str8Lit("old");
    }
    *name = Str8Lit("Erlang processes: heaps");
    return Str8Lit("young");
}

/* ---- terms ---- */

typedef struct {
    Proc *p;
    Beam *b;
    Arena *arena;
    u64 lo;        /* where buf is from */
    u8 const *buf; /* a heap's words, as read */
    u64 n;
} BeamRead;

internal b32 beam_word(BeamRead *r, u64 at, u64 *v) {
    if (at >= r->lo && r->n >= 8 && at - r->lo <= r->n - 8) {
        *v = GetLE(r->buf + (at - r->lo), 8);
        return b_true;
    }
    b32 ok;
    *v = Rt_ReadWord(r->p, at, &ok);
    return ok;
}

/* how many words a boxed term takes, its header included; 0 if not known */
internal u64 beam_size(BeamRead *r, u64 at, u64 h) {
    u64 kind = (h >> 2) & 15, arity = h >> 6;
    switch (kind) {
    case H_FUN:
        return 2 + ((h >> 16) & 0xff); /* its entry, and what it keeps (before that byte: how many arguments it has) */
    case H_MAP: {
        u64 tag = arity & 3, bitmap = (h >> 16) & 0xffff, size;
        if (tag == 0)
            return beam_word(r, at + 8, &size) && size < (1u << 24) ? 3 + size : 0; /* flat: size, keys, values */
        if (tag == 1)
            return 1 + (u64)__builtin_popcountll(bitmap);
        if (tag == 2)
            return 2 + 16;
        return 2 + (u64)__builtin_popcountll(bitmap);
    }
    }
    return 1 + arity;
}

internal void beam_text(BeamRead *r, Out *o, u64 t, u32 depth, i32 *budget);

/* a binary as Erlang prints it: its text if all of it prints, else how long it is */
internal void beam_bytes_text(BeamRead *r, Out *o, u8 const *s, u64 len, u64 shown) {
    b32 printable = len > 0;
    for (u64 i = 0; i < shown && printable; i++)
        printable = s[i] >= 32 && s[i] < 127;
    if (printable)
        OutF(o, "<<\"%.*s\">>", Str8Expand(Rt_Text(r->arena, s, len, shown)));
    else
        OutF(o, "<<%llu bytes>>", (unsigned long long)len);
}

internal void beam_boxed_text(BeamRead *r, Out *o, u64 at, u32 depth, i32 *budget) {
    u64 h;
    if (!beam_word(r, at, &h) || B_PRIMARY(h) != B_HEADER) {
        OutStr(o, Str8Lit("?"));
        return;
    }
    u64 kind = (h >> 2) & 15, arity = h >> 6, w;
    switch (kind) {
    case H_TUPLE:
        OutStr(o, Str8Lit("{"));
        for (u64 i = 0; i < arity; i++) {
            if (*budget <= 0 || depth > 4) {
                OutStr(o, Str8Lit("..."));
                break;
            }
            if (i)
                OutStr(o, Str8Lit(","));
            if (beam_word(r, at + 8 + i * 8, &w))
                beam_text(r, o, w, depth + 1, budget);
        }
        OutStr(o, Str8Lit("}"));
        return;
    case H_FLOAT: {
        f64 d;
        if (beam_word(r, at + 8, &w)) {
            MemCopy(&d, &w, 8);
            OutStr(o, Rt_Real(r->arena, d, 8));
        }
        return;
    }
    case H_POS_BIG:
    case H_NEG_BIG: {
        OutStr(o, kind == H_NEG_BIG ? Str8Lit("-0x") : Str8Lit("0x"));
        b32 lead = b_true;
        for (u64 i = arity; i-- > 0 && i + 3 > arity;) {
            if (beam_word(r, at + 8 + i * 8, &w))
                OutF(o, lead ? "%llx" : "%016llx", (unsigned long long)w);
            lead = b_false;
        }
        if (arity > 3)
            OutF(o, "... (%llu bits)", (unsigned long long)arity * 64);
        return;
    }
    case H_HEAP_BITS: {
        u64 bits;
        if (!beam_word(r, at + 8, &bits))
            return;
        u64 len = bits / 8, shown = Min(len, 40ull);
        u8 *s = shown ? (at + 16 >= r->lo && at + 16 + shown <= r->lo + r->n
                             ? (u8 *)r->buf + (at + 16 - r->lo)
                             : Rt_ReadBytes(r->p, r->arena, at + 16, (u32)shown))
                      : 0;
        if (s || !shown)
            beam_bytes_text(r, o, s, len, shown);
        return;
    }
    case H_SUB_BITS: {
        u64 data, start, end;
        if (!beam_word(r, at + 8, &data) || !beam_word(r, at + 16, &start) || !beam_word(r, at + 24, &end) ||
            end < start)
            return;
        u64 len = (end - start) / 8, shown = Min(len, 40ull);
        u8 *s = shown && !(start & 7) ? Rt_ReadBytes(r->p, r->arena, data + start / 8, (u32)shown) : 0;
        if (s || !shown)
            beam_bytes_text(r, o, s, len, shown);
        else
            OutF(o, "<<%llu bytes>>", (unsigned long long)len);
        return;
    }
    case H_BIN_REF:
        OutStr(o, Str8Lit("(an off-heap binary)"));
        return;
    case H_MAP: {
        u64 size, keys;
        if ((arity & 3) != 0) {
            OutStr(o, Str8Lit("#{...}"));
            return;
        }
        if (!beam_word(r, at + 8, &size) || !beam_word(r, at + 16, &keys) || B_PRIMARY(keys) != B_BOXED)
            return;
        OutStr(o, Str8Lit("#{"));
        for (u64 i = 0; i < size; i++) {
            if (*budget <= 0 || depth > 4) {
                OutStr(o, Str8Lit("..."));
                break;
            }
            if (i)
                OutStr(o, Str8Lit(","));
            u64 k, v;
            if (beam_word(r, B_PTR(keys) + 8 + i * 8, &k))
                beam_text(r, o, k, depth + 1, budget);
            OutStr(o, Str8Lit(" => "));
            if (beam_word(r, at + 24 + i * 8, &v))
                beam_text(r, o, v, depth + 1, budget);
        }
        OutStr(o, Str8Lit("}"));
        return;
    }
    case H_FUN:
        OutStr(o, Str8Lit("#Fun"));
        return;
    case H_REF:
    case H_EXT_REF:
        OutStr(o, Str8Lit("#Ref"));
        return;
    case H_EXT_PID:
        OutStr(o, Str8Lit("<a pid of another node>"));
        return;
    case H_EXT_PORT:
        OutStr(o, Str8Lit("#Port"));
        return;
    }
    OutF(o, "(boxed, kind %llu)", (unsigned long long)kind);
}

internal void beam_text(BeamRead *r, Out *o, u64 t, u32 depth, i32 *budget) {
    i32 before = (i32)OutString(o).size;
    switch (B_PRIMARY(t)) {
    case B_IMMED:
        switch (t & 15) {
        case 0xf: /* a small integer */
            OutF(o, "%lld", (long long)((i64)t >> 4));
            break;
        case 0x3:
            OutStr(o, beam_pid(r->b, r->arena, t));
            break;
        case 0x7:
            OutF(o, "#Port<0.%llu>", (unsigned long long)(t >> 4));
            break;
        default:
            if ((t & 0x3f) == 0x0b) {
                String8 name = beam_atom(r->p, r->b, t >> 6);
                OutStr(o, name.size ? name : Str8F(r->arena, "atom#%llu", (unsigned long long)(t >> 6)));
            } else if (t == 0x3b) {
                OutStr(o, Str8Lit("[]"));
            } else {
                OutF(o, "(immediate 0x%llx)", (unsigned long long)t);
            }
        }
        break;
    case B_LIST: {
        /* a string (small integers that print), else its elements */
        u64 at = B_PTR(t), hd, tl;
        u8 text[64];
        u32 tn = 0;
        b32 string = b_true;
        for (u64 cell = at; tn < sizeof(text) && string;) {
            if (!beam_word(r, cell, &hd) || !beam_word(r, cell + 8, &tl))
                break;
            i64 c = (hd & 15) == 0xf ? (i64)hd >> 4 : -1;
            string = c >= 32 && c < 127;
            if (string)
                text[tn++] = (u8)c;
            if (B_PRIMARY(tl) != B_LIST)
                break;
            cell = B_PTR(tl);
        }
        if (string && tn) {
            OutStr(o, Str8Lit("\""));
            OutStr(o, Str8(text, tn));
            OutStr(o, B_PRIMARY(tl) == B_LIST || tl != 0x3b ? Str8Lit("...\"") : Str8Lit("\""));
            break;
        }
        OutStr(o, Str8Lit("["));
        for (u32 i = 0; i < 64; i++) {
            if (!beam_word(r, at, &hd) || !beam_word(r, at + 8, &tl))
                break;
            if (*budget <= 0 || depth > 4 || i >= 8) {
                OutStr(o, Str8Lit("..."));
                break;
            }
            if (i)
                OutStr(o, Str8Lit(","));
            beam_text(r, o, hd, depth + 1, budget);
            if (B_PRIMARY(tl) != B_LIST) {
                if (tl != 0x3b) {
                    OutStr(o, Str8Lit("|"));
                    beam_text(r, o, tl, depth + 1, budget);
                }
                break;
            }
            at = B_PTR(tl);
        }
        OutStr(o, Str8Lit("]"));
        break;
    }
    case B_BOXED:
        beam_boxed_text(r, o, B_PTR(t), depth, budget);
        break;
    default:
        OutStr(o, Str8Lit("(a header)"));
    }
    *budget -= (i32)OutString(o).size - before;
}

internal String8 beam_term(BeamRead *r, u64 t) {
    Out o = OutMake();
    i32 budget = 80;
    beam_text(r, &o, t, 0, &budget);
    String8 s = Str8Copy(r->arena, OutString(&o));
    OutRelease(&o);
    return s;
}

/* ---- describe ---- */

internal String8 beam_who(Proc *p, Beam *b, Arena *arena, BeamHeap *h) {
    String8 pid = beam_pid(b, arena, h->id);
    String8 name = h->name ? beam_atom(p, b, h->name >> 6) : Str8(0, 0);
    return name.size ? Str8F(arena, "%.*s %.*s", Str8Expand(name), Str8Expand(pid)) : pid;
}

internal void beam_describe(Proc *p, Chunk const *chunks, u8 *const *bytes, u32 const *got, u32 n, Arena *arena,
                            Described *out) {
    Unused(bytes);
    Unused(got);
    Beam *b = beam_ctx(p);
    if (!b)
        return;
    for (u32 i = 0; i < n; i++) {
        BeamHeap *h = beam_heap_at(b, chunks[i].addr);
        if (!h)
            continue;
        out[i].kind = Str8F(arena, "%.*s%s", Str8Expand(beam_who(p, b, arena, h)), h->old ? ", old heap" : "");
        /* its terms, counted by kind */
        u64 used = h->old ? chunks[i].used : 0;
        if (!h->old) {
            u8 *pb = Rt_ReadBytes(p, arena, h->proc, B_PROC_READ);
            used = pb && GetLE(pb + b->heap, 8) == h->lo ? GetLE(pb + b->top, 8) - h->lo : 0;
        }
        if (used > B_COUNT_MAX)
            out[i].lines = Str8F(arena, "its terms: not counted, as they are more than %.*s\n",
                                 Str8Expand(Rt_SizeText(arena, B_COUNT_MAX)));
        u8 *buf = used && used <= B_COUNT_MAX ? Rt_ReadBytes(p, arena, h->lo, (u32)used) : 0;
        if (!buf)
            continue;
        static char const *const kinds[16] = {
            "tuples",   "match states",  "bignums",           "bignums", "refs", "funs",  "floats", "?",
            "binaries", "binary slices", "off-heap binaries", "maps",    "pids", "ports", "refs",   "?"
        };
        u64 count[17] = { 0 };
        BeamRead r = { p, b, arena, h->lo, buf, used };
        for (u64 at = 0; at + 8 <= used;) {
            u64 w = GetLE(buf + at, 8);
            if (B_PRIMARY(w) == B_HEADER) {
                u64 size = beam_size(&r, h->lo + at, w);
                if (!size)
                    break;
                count[(w >> 2) & 15]++;
                at += size * 8;
            } else {
                count[16]++;
                at += 16;
            }
        }
        Out o = OutMake();
        if (count[16])
            OutF(&o, "%llu list cells\n", (unsigned long long)count[16]);
        for (u32 k = 0; k < 16; k++)
            if (count[k] && !(k == H_NEG_BIG || k == H_EXT_REF))
                OutF(&o, "%llu %s\n",
                     (unsigned long long)(count[k] + (k == H_POS_BIG ? count[H_NEG_BIG] : 0) +
                                          (k == H_REF ? count[H_EXT_REF] : 0)),
                     kinds[k]);
        out[i].lines = Str8Copy(arena, OutString(&o));
        OutRelease(&o);
    }
}

/* ---- fields ---- */

internal u32 beam_fields(Proc *p, Chunk const *c, PageView const *page, Arena *arena, ChunkField **out) {
    u64 from = page->from, to = page->to;
    Beam *b = beam_ctx(p);
    BeamHeap *h = b ? beam_heap_at(b, c->addr) : 0;
    if (!h)
        return 0;
    /* its bounds now: terms to its top, then free, then (a young one's) its stack */
    u64 top = c->used, stop = c->size;
    if (!h->old) {
        u8 *pb = Rt_ReadBytes(p, arena, h->proc, B_PROC_READ);
        if (!pb || GetLE(pb + b->heap, 8) != h->lo)
            return 0;
        top = GetLE(pb + b->top, 8) - h->lo;
        stop = GetLE(pb + b->top + 8, 8) - h->lo;
    }
    if (top > c->size || stop > c->size || top > stop)
        return 0;
    /* the terms read from its start (a term's size is in its header: the heap is read from there) */
    u64 want = Min(Min(top, to), (u64)B_TERMS_MAX);
    u8 *buf = want ? Rt_ReadBytes(p, arena, h->lo, (u32)want) : 0;
    BeamRead r = { p, b, arena, h->lo, buf, buf ? want : 0 };
    RtFields f = { 0 };
    for (u64 at = 0; buf && at + 8 <= want;) {
        u64 w = GetLE(buf + at, 8);
        if (B_PRIMARY(w) != B_HEADER) {
            /* a list cell: its head, its tail */
            if (at + 16 > from && at < to && at + 16 <= want) {
                Rt_FieldAdd(&f, arena, at, 8, Str8F(arena, "list cell: head %.*s", Str8Expand(beam_term(&r, w))), 0);
                u64 tl = GetLE(buf + at + 8, 8);
                Rt_FieldAdd(&f, arena, at + 8, 8,
                            tl == 0x3b ? Str8Lit("list cell: tail [] (the end)")
                                       : Str8F(arena, "list cell: tail %.*s", Str8Expand(beam_term(&r, tl))),
                            0);
            }
            at += 16;
            continue;
        }
        u64 size = beam_size(&r, h->lo + at, w), kind = (w >> 2) & 15, arity = w >> 6;
        if (!size)
            break;
        if (at + size * 8 > from && at < to) {
            String8 whole = beam_term(&r, h->lo + at + B_BOXED);
            Rt_FieldAdd(&f, arena, at, 8, Str8F(arena, "header: %.*s", Str8Expand(whole)), 0);
            for (u64 k = 1; k < size && at + k * 8 + 8 <= want; k++) {
                u64 o = at + k * 8;
                if (o + 8 <= from || o >= to)
                    continue;
                u64 v = GetLE(buf + o, 8);
                String8 note = Str8(0, 0);
                switch (kind) {
                case H_TUPLE:
                    note = Str8F(arena, "element %llu of %llu: %.*s", (unsigned long long)k, (unsigned long long)arity,
                                 Str8Expand(beam_term(&r, v)));
                    break;
                case H_MAP:
                    if ((arity & 3) == 0)
                        note = k == 1   ? Str8F(arena, "map: %llu keys", (unsigned long long)v)
                               : k == 2 ? Str8F(arena, "map: its keys %.*s", Str8Expand(beam_term(&r, v)))
                                        : Str8F(arena, "map: value %llu: %.*s", (unsigned long long)(k - 2),
                                                Str8Expand(beam_term(&r, v)));
                    else
                        note = Str8F(arena, "map node: %.*s", Str8Expand(beam_term(&r, v)));
                    break;
                case H_HEAP_BITS:
                    note = k == 1 ? Str8F(arena, "binary: %llu bytes", (unsigned long long)v / 8)
                                  : Str8Lit("binary: its bytes");
                    break;
                case H_SUB_BITS:
                    note = k == 1   ? Str8Lit("binary slice: its bytes ->")
                           : k == 2 ? Str8F(arena, "binary slice: from bit %llu", (unsigned long long)v)
                           : k == 3 ? Str8F(arena, "binary slice: to bit %llu", (unsigned long long)v)
                                    : Str8F(arena, "binary slice: of %.*s", Str8Expand(beam_term(&r, v)));
                    break;
                case H_BIN_REF:
                    note = k == 1 ? Str8Lit("off-heap binary ->")
                                  : Str8Lit("off-heap binary: next on the process's list ->");
                    break;
                case H_FUN:
                    note = k == 1 ? Str8Lit("fun: its code ->")
                                  : Str8F(arena, "fun: free variable %llu: %.*s", (unsigned long long)(k - 1),
                                          Str8Expand(beam_term(&r, v)));
                    break;
                case H_FLOAT:
                    break; /* said in the header */
                default:
                    note = Str8F(arena, "word %llu", (unsigned long long)k);
                }
                if (note.size)
                    Rt_FieldAdd(&f, arena, o, kind == H_HEAP_BITS && k == 2 ? (u32)Min((size - 2) * 8, want - o) : 8,
                                note, 0);
                if (kind == H_HEAP_BITS && k == 2)
                    break;
            }
        }
        at += size * 8;
    }
    if (want == B_TERMS_MAX && top > want && to > want &&
        top > from) /* (where a term begins is known from the heap's start on alone) */
        Rt_FieldAdd(&f, arena, Max(want, from), (u32)(Min(top, to) - Max(want, from)),
                    Str8F(arena, "terms: not told, only those in the first %.*s of a heap are",
                          Str8Expand(Rt_SizeText(arena, want))),
                    0);
    /* the free words, then the stack */
    if (top < stop && top < to && stop > from)
        Rt_FieldAdd(
            &f, arena, Max(top, from), (u32)(Min(stop, to) - Max(top, from)),
            Str8F(arena, "free: %llu words between the heap's top and the stack", (unsigned long long)(stop - top) / 8),
            0);
    if (!h->old && stop < c->size && to > stop) {
        u64 lo = Max(stop, from), hi = Min(c->size, to);
        u8 *sb = hi > lo ? Rt_ReadBytes(p, arena, h->lo + lo, (u32)(hi - lo)) : 0;
        for (u64 o = lo; sb && o + 8 <= hi; o += 8) {
            u64 v = GetLE(sb + (o - lo), 8);
            Rt_FieldAdd(&f, arena, o, 8,
                        B_PRIMARY(v) == B_HEADER && v ? Str8Lit("stack: a return address ->")
                                                      : Str8F(arena, "stack: %.*s", Str8Expand(beam_term(&r, v))),
                        0);
        }
    }
    *out = f.items;
    return f.count;
}

internal u32 beam_lines(Chunk const *c) {
    Unused(c);
    return 8;
}

/* ---- the memory by type: each process, and what lies in it ---- */

/*
 * What stands for a module here is a process: by the name it is registered under, else by the function it was started
 * with, all of one start together. In it are its terms by type; beside the processes the ETS tables and the large
 * binaries, which lie outside of every heap and are only pointed to.
 *
 * What is in use is found as the collector finds it: from a process's stack, its dictionary, its registers and its
 * messages, from term to term by their tags. A process points only into its own heaps, so each is read by itself. What
 * is not reached is garbage, there until that process collects next.
 *
 * A process may run while it is read (beam_one): what can't be read in one piece is read once more. One that collects
 * faster than it can be read keeps what was found of it last.
 *
 * Where the fields are is the same in OTP 27 and 28 (struct process, erl_process.h): `heap` is found by its values, the
 * others lie at fixed distances from it. That each process has two atoms and an arity where its first function must be
 * says that it is so; in a version where it isn't, nothing is said by type.
 */

#define NONE_ (~0u)
internal u64 Hash64(u64 x) {
    x = (x ^ (x >> 31)) * 0x7fb5d329728ea185ull;
    x = (x ^ (x >> 27)) * 0x81dadef4bc2dd44dull;
    return x ^ (x >> 33);
}
enum { /* from `heap` in a process */
    P_FVALUE = -80,
    P_ARITY = -59, /* a byte */
    P_ARG_REG = -56,
    P_COUNTER = 56, /* where in the code it is */
    P_REDS = 80,
    P_LEADER = 88,
    P_FTRACE = 96,
    P_MSGS = 120,     /* first, last, save, length */
    P_MSGS_MID = 152, /* first, last */
    P_DICT = 216,
    P_TOKEN = 240,
    P_INITIAL = 248, /* module, function, arity */
    P_GCS = 292,     /* two bytes */
    P_OLD_END = 304,
    P_OLD_TOP = 312,
    P_OLD = 320,
    P_OFFHEAP = 328,
    P_FRAGS = 352,
    P_MSG_FRAGS = 368,
    P_PSD = 384,
    P_STATE = 432,
    P_MSGS_IN = 448,
    P_READ = 472, /* so far they go */

    PROCESS_BYTES = 760, /* its record, as process_info(memory) has it */

    STATE_FREE = 1 << 10, /* (six bits of priorities come first) */
    STATE_EXITING = 1 << 11,
    STATE_RUNNING = 1 << 15,
    STATE_GC = 1 << 17,

    ATOM_BITS = 0x0b, /* an atom's low six bits */
    NIL = 0x3b,
    PSD_TABLES = 6, /* where in the process's rare data its ETS tables are */

    MSGS_MOST = 100000, /* messages of one process looked at */
    LOOKED_AT = 1000,   /* and where a single one is looked for */
};
#define IS_ATOM(t) (((t) & 0x3f) == ATOM_BITS)

/* so many of one type in one process: what a look at it found */
typedef struct {
    u32 type;
    u32 count;
    u64 bytes;
} BeamSeen;
/* a large binary, held from a process: how much of it the terms there reach (0: only garbage points to it) */
typedef struct {
    u64 addr, reach;
} BeamHold;
typedef struct {
    u64 id, reds, heap, top, old; /* the same: nothing of it has changed */
    u32 module;                   /* what it is called, in BeamCensus.modules */
    BeamSeen *seen;
    HeapTypeLink *links;
    BeamHold *holds;
    u32 nseen, nlinks, nholds;
    u64 dead, room, unread;
} BeamOne;

typedef struct {
    String8 name;
    u64 of; /* the module it is judged by (an atom); a table's: its owner's */
    u8 whose;
    u32 process; /* the type that stands for the processes themselves */
} BeamModule;

typedef struct {
    Arena *arena; /* kept */
    HeapType *types;
    u32 *module_of; /* each type's */
    u32 count, cap;
    RtCache by_key;
    BeamModule *modules;
    u32 nmodules, modules_cap;
    RtCache module_by;
    RtCache shapes; /* a shape's hash -> its name */
    String8 *shape_names;
    u32 nshapes, shapes_cap;
    /* the processes at the last look, in the order of their pids */
    Arena *ones_in[2];
    u32 cur;
    BeamOne *ones;
    u32 nones;
    /* the applications: a module's (an atom) -> 1 + its application; an application's own -> whose it is */
    RtCache app_of, names_of; /* names_of: a pid -> 1 + the module it was first called by */
    u8 *app_whose;
    u32 napps;
    u64 *code_at, *code_end; /* where each module's code is, by address */
    u64 *code_of;            /* and its name, an atom */
    u32 ncode, code_room;
    u32 code_modules, code_loaded; /* those in the table at the last count, and those of them that are loaded */
    u64 code_bytes;
    u64 apps_read; /* how many rows their table had when it was read */
} BeamCensus;

/* ---- names ---- */

/* an atom as its writer wrote it: Elixir's modules are atoms that begin with `Elixir.` */
internal String8 beam_called(Proc *p, Beam *b, u64 atom) {
    String8 s = beam_atom(p, b, atom >> 6), elixir = Str8Lit("Elixir.");
    return Str8HasPrefix(s, elixir) ? Str8Skip(s, elixir.size) : s;
}

internal u32 beam_module(BeamCensus *c, String8 name, u64 of, u8 whose) {
    b32 found;
    u64 *slot = Rt_CacheSlot(&c->module_by, Str8Hash(name) | 1, &found);
    if (found)
        return (u32)*slot - 1;
    if (!slot || c->nmodules == c->modules_cap)
        return 0;
    c->modules[c->nmodules] = (BeamModule){ Str8Copy(c->arena, name), of, whose, NONE_ };
    *slot = ++c->nmodules;
    return c->nmodules - 1;
}

internal u32 beam_type(BeamCensus *c, u32 module, String8 name, u8 kind) {
    BeamModule *m = &c->modules[module];
    ArenaTemp t = ScratchGet(&c->arena, 1);
    String8 key = Str8F(t.arena, "%.*s|%.*s", Str8Expand(m->name), Str8Expand(name));
    b32 found;
    u64 *slot = Rt_CacheSlot(&c->by_key, Str8Hash(key) | 1, &found);
    u32 at = found ? (u32)*slot - 1 : 0;
    if (!found && slot && c->count < c->cap) {
        c->types[c->count] = (HeapType){ .key = Str8Copy(c->arena, key),
                                         .module = m->name,
                                         .name = Str8Copy(c->arena, name),
                                         .whose = m->whose,
                                         .kind = kind };
        c->module_of[c->count] = module;
        at = c->count++;
        *slot = at + 1;
    }
    ScratchRelease(t);
    return at;
}

/* a kind of term by a number, whose name is made once; name: 0 if it is there already */
internal u64 *beam_shape(BeamCensus *c, u64 hash, String8 *name) {
    b32 found;
    u64 *slot = Rt_CacheSlot(&c->shapes, hash | 1, &found);
    *name = found && *slot ? c->shape_names[*slot - 1] : Str8(0, 0);
    return slot;
}
internal String8 beam_shape_put(BeamCensus *c, u64 *slot, String8 name) {
    name = Str8Copy(c->arena, name);
    if (slot && c->nshapes < c->shapes_cap) {
        c->shape_names[c->nshapes] = name;
        *slot = ++c->nshapes;
    }
    return name;
}

/* ---- one process ---- */

typedef struct {
    u64 lo, n; /* bytes */
    u8 *buf;
    u64 *marks; /* a bit a word: a term that begins there was met */
} BeamArea;

typedef struct {
    u64 term;
    u32 from;  /* the type it was found in; NONE_: a root */
    b32 inner; /* it is part of that one, and no term of its own */
} BeamVisit;

typedef struct BeamWalk {
    Proc *p;
    Beam *b;
    BeamCensus *c;
    Arena *arena; /* for this process */
    u32 module;
    BeamArea *areas; /* young, old, fragments; of messages one at a time, unless single terms are looked for */
    u32 nareas, areas_cap;
    BeamVisit *stack;
    usize depth, stack_cap;
    /* what is found, by type: a small table, in the order they came */
    RtCache at;
    BeamSeen *seen;
    u32 nseen, seen_cap;
    RtCache link_at;
    HeapTypeLink *links;
    u32 nlinks, links_cap;
    BeamHold *holds;
    u32 nholds, holds_cap;
    RtCache row; /* a shape in this module -> its type */
    u64 live;    /* bytes met in the heaps */
    /* set to look for single terms: those of the type wanted (NONE_: all) are kept, with their tags */
    b32 looks;
    u32 want;
    u64 *objs;
    u32 nobjs, objs_cap;
    u64 *msgs, *msgs_at; /* the messages waiting, and where each stands in the queue */
    u32 nmsgs;
    u64 when;     /* which collection of this process it was read after; of a table's row, which doesn't move: 0 */
    u32 rows;     /* of a table: so many were found */
    u64 row_term; /* of a table's row: where it is */
    b32 (*see)(void *ctx, struct BeamWalk *w, u64 proc, u8 const *ps);
    void *see_ctx;
    b32 enough;
} BeamWalk;

internal void beam_push(BeamWalk *w, u64 term, u32 from, b32 inner) {
    u64 tag = B_PRIMARY(term);
    if (tag != B_LIST && tag != B_BOXED && (term & 15) != 3)
        return; /* an atom, a number: nothing lies behind it */
    if (w->depth == w->stack_cap) {
        usize cap = w->stack_cap * 2;
        BeamVisit *more = PushArrayNoZero(w->arena, BeamVisit, cap);
        MemCopy(more, w->stack, w->depth * sizeof(BeamVisit));
        w->stack = more;
        w->stack_cap = cap;
    }
    w->stack[w->depth++] = (BeamVisit){ term, from, inner };
}

internal BeamArea *beam_area(BeamWalk *w, u64 at, u64 bytes) {
    for (u32 i = 0; i < w->nareas; i++)
        if (at >= w->areas[i].lo && w->areas[i].n >= bytes && at - w->areas[i].lo <= w->areas[i].n - bytes)
            return &w->areas[i];
    return 0;
}
internal u64 beam_in(BeamArea const *a, u64 at) {
    return GetLE(a->buf + (at - a->lo), 8);
}
/* true the first time */
internal b32 beam_mark(BeamArea *a, u64 at) {
    u64 i = (at - a->lo) / 8, bit = 1ull << (i & 63);
    b32 first = !(a->marks[i >> 6] & bit);
    a->marks[i >> 6] |= bit;
    return first;
}

internal void beam_count(BeamWalk *w, u32 type, u32 count, u64 bytes) {
    b32 found;
    u64 *slot = Rt_CacheSlot(&w->at, type + 1, &found);
    if (!found) {
        if (!slot || w->nseen == w->seen_cap)
            return;
        w->seen[w->nseen++] = (BeamSeen){ type, 0, 0 };
        *slot = w->nseen;
    }
    BeamSeen *s = &w->seen[*slot - 1];
    s->count += count;
    s->bytes += bytes;
}

internal void beam_link(BeamWalk *w, u32 from, u32 to) {
    if (from == NONE_)
        return;
    b32 found;
    u64 *slot = Rt_CacheSlot(&w->link_at, ((u64)from << 32 | to) + 1, &found);
    if (!found) {
        if (!slot || w->nlinks == w->links_cap)
            return;
        w->links[w->nlinks++] = (HeapTypeLink){ from, to, 0 };
        *slot = w->nlinks;
    }
    w->links[*slot - 1].count++;
}

/* a shape's type in this process's box */
internal u32 beam_row(BeamWalk *w, u64 shape, String8 name, u8 kind) {
    b32 found;
    u64 *slot = Rt_CacheSlot(&w->row, shape | 1, &found);
    if (found)
        return (u32)*slot;
    u32 type = beam_type(w->c, w->module, name, kind);
    if (slot)
        *slot = type;
    return type;
}
internal u32 beam_plain(BeamWalk *w, char const *name) {
    String8 s = Str8C(name);
    return beam_row(w, Str8Hash(s), s, Type_Value);
}

/* a word of a term, on a heap that was read or among the constants of the code */
internal b32 beam_get(BeamWalk *w, u64 at, u64 *v) {
    BeamArea *a = beam_area(w, at, 8);
    if (a) {
        *v = beam_in(a, at);
        return b_true;
    }
    b32 ok;
    *v = Rt_ReadWord(w->p, at, &ok);
    return ok;
}

/* {person,_,_,_}: a tuple by its size and, if it begins with an atom, that one. Of an Erlang record and of Gleam's types that
 * is the name; a tuple that only happens to begin so looks the same. Of pairs only the size is said: the first of
 * one is as often a key as a tag */
internal u32 beam_tuple_type(BeamWalk *w, u64 arity, u64 first) {
    b32 tagged = arity > 2 && IS_ATOM(first);
    u64 hash = Hash64(arity << 40 | (tagged ? first : 0) | 1ull << 63);
    String8 name;
    u64 *slot = beam_shape(w->c, hash, &name);
    if (!name.size) {
        Out o = OutMake();
        if (tagged) {
            OutF(&o, "{%.*s", Str8Expand(beam_called(w->p, w->b, first)));
            for (u64 i = 1; i < arity && arity <= 6; i++)
                OutStr(&o, Str8Lit(",_"));
            OutF(&o, arity > 6 ? ", and %llu more}" : "}", (unsigned long long)arity - 1);
        } else if (arity == 2) {
            OutStr(&o, Str8Lit("pairs"));
        } else {
            OutF(&o, "tuples of %llu", (unsigned long long)arity);
        }
        name = beam_shape_put(w->c, slot, OutString(&o));
        OutRelease(&o);
    }
    return beam_row(w, hash, name, Type_Value);
}

/* %User{}: a map with a key `__struct__` is one of Elixir's structs. Else by its keys, if they are atoms: #{id, tags} */
internal u32 beam_map_type(BeamWalk *w, u64 at, u64 size, u64 keys) {
    u64 ks[32], n = Min(size, 32ull), hash = Hash64(size + (1ull << 62)), name_of = 0;
    b32 atoms = size > 0;
    for (u64 i = 0; i < n; i++) {
        if (!beam_get(w, B_PTR(keys) + 8 + i * 8, &ks[i]))
            return beam_plain(w, "maps");
        atoms = atoms && IS_ATOM(ks[i]);
    }
    for (u64 i = 0; i < n && atoms; i++) {
        hash = Hash64(hash ^ ks[i]);
        if (Str8Match(beam_atom(w->p, w->b, ks[i] >> 6), Str8Lit("__struct__"))) {
            beam_get(w, at + 24 + i * 8, &name_of);
            break;
        }
    }
    if (!atoms)
        return beam_plain(w, size ? "maps" : "empty maps");
    if (IS_ATOM(name_of))
        hash = Hash64(name_of ^ 0x5354ull);
    String8 name;
    u64 *slot = beam_shape(w->c, hash, &name);
    if (!name.size) {
        Out o = OutMake();
        if (IS_ATOM(name_of)) {
            OutF(&o, "%%%.*s{}", Str8Expand(beam_called(w->p, w->b, name_of)));
        } else {
            OutStr(&o, Str8Lit("#{"));
            for (u64 i = 0; i < n && i < 4; i++)
                OutF(&o, "%s%.*s", i ? ", " : "", Str8Expand(beam_called(w->p, w->b, ks[i])));
            if (size > 4) /* (two with the same first keys are told apart by a number of their own) */
                OutF(&o, ", and %llu more, %04llx", (unsigned long long)size - 4, (unsigned long long)(hash >> 48));
            OutStr(&o, Str8Lit("}"));
        }
        name = beam_shape_put(w->c, slot, OutString(&o));
        OutRelease(&o);
    }
    return beam_row(w, hash, name, Type_Value);
}

/* a fun by the module it was written in: its entry says it, after the addresses of its code */
internal u32 beam_fun_type(BeamWalk *w, u64 entry) {
    u64 hash = Hash64(entry ^ 0x66756eull);
    String8 name;
    u64 *slot = beam_shape(w->c, hash, &name);
    if (!name.size) {
        u8 *e = Rt_ReadBytes(w->p, w->arena, entry, 64);
        u64 module = 0;
        for (u32 off = 24; e && off + 8 <= 64 && !IS_ATOM(module); off += 8)
            module = GetLE(e + off, 8);
        name = IS_ATOM(module) ? Str8F(w->arena, "funs of %.*s", Str8Expand(beam_called(w->p, w->b, module)))
                               : Str8Lit("funs");
        name = beam_shape_put(w->c, slot, name);
    }
    return beam_row(w, hash, name, Type_Function);
}

internal void beam_met(BeamWalk *w, u64 term, u32 type) {
    if (!w->looks || (w->want != NONE_ && w->want != type))
        return;
    if (w->nobjs == w->objs_cap) {
        u32 cap = Max(w->objs_cap * 2, 256u);
        u64 *more = PushArrayNoZero(w->arena, u64, cap);
        if (w->nobjs)
            MemCopy(more, w->objs, w->nobjs * sizeof(u64));
        w->objs = more;
        w->objs_cap = cap;
    }
    w->objs[w->nobjs++] = term;
}

internal void beam_hold(BeamWalk *w, u64 binary, u64 reach) {
    if (w->nholds == w->holds_cap) {
        u32 cap = w->holds_cap * 2;
        BeamHold *more = PushArrayNoZero(w->arena, BeamHold, cap);
        MemCopy(more, w->holds, w->nholds * sizeof(BeamHold));
        w->holds = more;
        w->holds_cap = cap;
    }
    w->holds[w->nholds++] = (BeamHold){ binary, reach };
}

/* as Erlang's own shell has it: a letter of Latin-1 */
internal b32 beam_letter(u64 t) {
    i64 c = (t & 15) == 15 ? (i64)t >> 4 : -1;
    return (c >= 32 && c < 127) || (c >= 160 && c < 256) || (c >= 8 && c <= 13) || c == 27;
}

/* Erlang's strings are lists of numbers: one that begins with letters is taken for text, and [72, 101] is told from "He" by
 * nobody */
internal u32 beam_list_type(BeamWalk *w, u64 at) {
    b32 text = b_true;
    u64 head, tail = NIL;
    for (u32 i = 0; i < 4 && text; i++) {
        if (!beam_get(w, at, &head) || !beam_get(w, at + 8, &tail))
            break;
        text = beam_letter(head) && (tail == NIL || B_PRIMARY(tail) == B_LIST);
        if (B_PRIMARY(tail) != B_LIST)
            break;
        at = B_PTR(tail);
    }
    return beam_plain(w, text ? "lists of letters" : "lists");
}

internal u32 beam_boxed_type(BeamWalk *w, u64 at, u64 h, u64 kind, u64 arity) {
    u64 a = 0, b = 0;
    Unused(h);
    switch (kind) {
    case H_TUPLE:
        return beam_tuple_type(w, arity, arity && beam_get(w, at + 8, &a) ? a : 0);
    case H_MAP:
        if ((arity & 3) != 0)
            return beam_plain(w, "large maps");
        return beam_get(w, at + 8, &a) && beam_get(w, at + 16, &b) ? beam_map_type(w, at, a, b) : beam_plain(w, "maps");
    case H_FUN:
        return beam_fun_type(w, beam_get(w, at + 8, &a) ? a : 0);
    case H_SUB_BITS:
    case H_HEAP_BITS:
        return beam_plain(w, "binaries");
    case H_FLOAT:
        return beam_plain(w, "floats");
    case H_POS_BIG:
    case H_NEG_BIG:
        return beam_plain(w, "big numbers");
    }
    return beam_plain(w, "references and pids of other nodes");
}

/* a list, or a leaf of a large map ([Key|Value], a part of the map) */
internal void beam_list(BeamWalk *w, BeamVisit v) {
    u64 at = B_PTR(v.term);
    BeamArea *a = beam_area(w, at, 16);
    if (!a)
        return; /* a constant of the code's */
    if (v.inner) {
        if (beam_mark(a, at)) {
            beam_count(w, v.from, 0, 16);
            w->live += 16;
            beam_push(w, beam_in(a, at), v.from, b_false);
            beam_push(w, beam_in(a, at + 8), v.from, b_false);
        }
        return;
    }
    u64 tail;
    u32 type = beam_list_type(w, at);
    beam_link(w, v.from, type);
    b32 first = b_true;
    while (a && beam_mark(a, at)) {
        beam_count(w, type, first, 16);
        if (first)
            beam_met(w, v.term, type);
        w->live += 16;
        first = b_false;
        beam_push(w, beam_in(a, at), type, b_false);
        tail = beam_in(a, at + 8);
        if (B_PRIMARY(tail) != B_LIST) {
            beam_push(w, tail, type, b_false);
            break;
        }
        at = B_PTR(tail);
        a = beam_area(w, at, 16);
    }
}

internal void beam_boxed(BeamWalk *w, BeamVisit v) {
    u64 at = B_PTR(v.term), h;
    BeamArea *a = beam_area(w, at, 8);
    if (!a || B_PRIMARY(h = beam_in(a, at)) != B_HEADER)
        return;
    BeamRead r = { w->p, w->b, w->arena, a->lo, a->buf, a->n };
    u64 words = beam_size(&r, at, h), kind = (h >> 2) & 15, arity = h >> 6;
    if (!words || at + words * 8 > a->lo + a->n)
        return;
    u32 type = v.from;
    b32 first = beam_mark(a, at);
    u64 child = 1, children = 0; /* the words that are terms */
    b32 parts = b_false;         /* and are parts of it */
    if (kind == H_MAP && (arity & 3) != 0) {
        child = (arity & 3) == 1 ? 1 : 2; /* its nodes; the root has its size before them */
        children = words - child;
        parts = b_true;
        type = v.inner ? type : beam_plain(w, "large maps");
    } else if (v.inner && kind == H_TUPLE) {
        children = arity; /* a large map's leaves whose keys fall together, or a small one's keys */
        parts = b_true;
    } else if (!v.inner) {
        child = kind == H_TUPLE ? 1 : kind == H_MAP ? 3 : 2;
        children = kind == H_TUPLE ? arity : kind == H_MAP || kind == H_FUN ? words - child : 0;
        type = beam_boxed_type(w, at, h, kind, arity);
    }
    if (!v.inner)
        beam_link(w, v.from, type);
    if (!first || type == NONE_)
        return;
    beam_count(w, type, !v.inner, words * 8);
    if (!v.inner)
        beam_met(w, v.term, type);
    w->live += words * 8;
    if (kind == H_MAP && !parts && child == 3) { /* its keys: a tuple many share, a part of the one that is met first */
        u64 keys = beam_in(a, at + 16);
        if (B_PRIMARY(keys) == B_BOXED)
            beam_push(w, keys, type, b_true);
    }
    if (kind == H_SUB_BITS) { /* a piece of a binary: the bytes lie in another term, or outside of every heap */
        u64 from = beam_in(a, at + 16), to = beam_in(a, at + 24), whole = beam_in(a, at + 32) & ~3ull;
        BeamArea *in = beam_area(w, whole, 8);
        u64 is = in ? beam_in(in, whole) : 0;
        if (in && B_PRIMARY(is) == B_HEADER && ((is >> 2) & 15) == H_BIN_REF) {
            beam_hold(w, beam_in(in, whole + 8), to > from ? (to - from + 7) / 8 : 1);
            if (beam_mark(in, whole)) {
                beam_count(w, type, 0, 24);
                w->live += 24;
            }
        } else if (in) {
            beam_push(w, whole | B_BOXED, type, b_false);
        }
    }
    for (u64 i = 0; i < children; i++) {
        u64 t = beam_in(a, at + (child + i) * 8);
        /* what a part leads to is a part where it is a node or a leaf; a key or a value is a term by itself */
        beam_push(w, t, type, parts && kind == H_MAP);
    }
}

internal void beam_run(BeamWalk *w) {
    while (w->depth) {
        BeamVisit v = w->stack[--w->depth];
        if (B_PRIMARY(v.term) == B_LIST) {
            beam_list(w, v);
        } else if (B_PRIMARY(v.term) == B_BOXED) {
            beam_boxed(w, v);
        } else {
            b32 found; /* a pid: that process, if it is one that is there */
            u64 *slot = Rt_CacheSlot(&w->c->names_of, v.term, &found);
            if (found && *slot && w->c->modules[*slot - 1].process != NONE_)
                beam_link(w, v.from, w->c->modules[*slot - 1].process);
        }
    }
}

internal b32 beam_area_read(BeamWalk *w, u64 lo, u64 n) {
    BeamArea *a = &w->areas[w->nareas];
    if (!n)
        return b_true;
    if (n >= (1ull << 32) || w->nareas == w->areas_cap)
        return b_false;
    *a = (BeamArea){ lo, n, Rt_ReadBytes(w->p, w->arena, lo, (u32)n), PushArray(w->arena, u64, n / 512 + 1) };
    w->nareas += a->buf != 0;
    return a->buf != 0;
}

/* a fragment: terms outside of the heaps, till the next collection takes them in. next, its large binaries, their
 * size, its words, those used, then they */
internal b32 beam_fragment(BeamWalk *w, u64 frag, u64 *used, u64 *next) {
    u8 *h = Rt_ReadBytes(w->p, w->arena, frag, 40);
    *used = h ? GetLE(h + 32, 8) : 0;
    *next = h ? GetLE(h, 8) : 0;
    return h && *used < (1u << 28) && beam_area_read(w, frag + 40, *used * 8);
}

/* one queue of messages, from `first` on. What of a message lies in a fragment of its own is there for it alone */
internal u32 beam_queue(BeamWalk *w, u64 first, u32 most) {
    u32 n = 0;
    u32 heaps = w->nareas;
    for (u64 at = first; at && n < most;) {
        u8 *m = Rt_ReadBytes(w->p, w->arena, at, 80);
        if (!m)
            break;
        u64 next = GetLE(m, 8), data = GetLE(m + 8, 8), term = GetLE(m + 16, 8);
        b32 signal = B_PRIMARY(term) == B_HEADER; /* no message: an exit, a link, a mark of `receive`'s */
        if (!signal) {
            u64 used = 0, more;
            u64 frag = data & 1 ? at + 40 : data;
            if (!w->looks)
                w->nareas = heaps;
            if (frag && !(frag & 7))
                beam_fragment(w, frag, &used, &more);
            /* a message is called by its type: what is in it is counted there, and it is linked to from here */
            u32 type = beam_plain(w, "messages waiting");
            beam_count(w, type, 1, (data & 1 ? 80 : 40) + (data && !(data & 1) ? 40 : 0));
            u64 live = w->live;
            if (w->looks)
                w->msgs_at[w->nmsgs] = at, w->msgs[w->nmsgs++] = term;
            beam_push(w, term, type, b_false);
            beam_run(w);
            w->live = live; /* (its bytes are in no heap) */
            n++;
        }
        if (next == at)
            break;
        at = next;
    }
    if (!w->looks)
        w->nareas = heaps;
    return n;
}

/* all that says that a process is as it was: what it did, its bounds, its queues */
internal u64 beam_state(Beam *b, u8 const *ps) {
    i32 const at[] = { 0,          P_REDS,      P_OLD,          P_OLD_TOP, P_FRAGS,      P_OFFHEAP,
                       P_MSGS + 8, P_MSGS + 24, P_MSGS_MID + 8, P_MSGS_IN, P_MSGS_IN + 8 };
    u64 hash = GetLE(ps + b->top, 8);
    for (u32 i = 0; i < ArrayCount(at); i++)
        hash = Hash64(hash ^ GetLE(ps + b->heap + at[i], 8));
    return hash;
}

/* Did it do nothing while it was read? Its stack may lead to what it has made since, beyond the end its heap had: growing
 * is as bad as collecting. One that runs has its bounds in registers, and not where they are read */
internal b32 beam_quiet(Beam *b, u8 const *was, u8 const *now) {
    u32 state = (u32)GetLE(now + b->heap + P_STATE, 4);
    return GetLE(was, 8) == GetLE(now, 8) && !(state & (STATE_RUNNING | STATE_GC | STATE_FREE | STATE_EXITING)) &&
           beam_state(b, was) == beam_state(b, now) &&
           GetLE(was + b->heap + P_GCS, 2) == GetLE(now + b->heap + P_GCS, 2);
}

/* Has it not collected since? Then what was below its heap's top is as it was: a term is never changed once it is made */
internal b32 beam_uncollected(Beam *b, u8 const *was, u8 const *now) {
    i32 h = b->heap;
    return GetLE(was, 8) == GetLE(now, 8) && GetLE(was + h, 8) == GetLE(now + h, 8) &&
           GetLE(was + h + P_OLD, 8) == GetLE(now + h + P_OLD, 8) &&
           GetLE(was + h + P_OLD_TOP, 8) == GetLE(now + h + P_OLD_TOP, 8) &&
           GetLE(was + h + P_GCS, 2) == GetLE(now + h + P_GCS, 2) && GetLE(was + b->top, 8) <= GetLE(now + b->top, 8) &&
           !((u32)GetLE(now + h + P_STATE, 4) & (STATE_GC | STATE_FREE | STATE_EXITING));
}

/* A process collects by itself: the number of its collection is made of what each of them changes. (It counts the small ones
 * since the last full one, so the count alone would come again) */
internal u64 beam_when(Beam *b, u8 const *ps) {
    i32 const at[] = { 0, P_OLD, P_OLD_TOP };
    u64 hash = Hash64(GetLE(ps, 8) ^ GetLE(ps + b->heap + P_GCS, 2) << 48);
    for (u32 i = 0; i < ArrayCount(at); i++)
        hash = Hash64(hash ^ GetLE(ps + b->heap + at[i], 8));
    return hash | 1;
}

/* The terms of one process, from its roots. What it stands on (its stack, its registers, its dictionary) is little, and is
 * read in a moment in which it does nothing; its heaps, up to where they went then, may be read while it goes on, if it
 * doesn't collect. false: it did. messages: those waiting are looked into; else only counted, as it takes them too fast */
internal b32 beam_one(BeamWalk *w, u64 proc, u8 const *ps, b32 messages, BeamOne *out, Arena *keep) {
    Proc *p = w->p;
    Beam *b = w->b;
    i32 h = b->heap;
#define FIELD(off) GetLE(ps + h + (off), 8)
    u64 heap = FIELD(0), hend = FIELD(8), top = GetLE(ps + b->top, 8), stop = GetLE(ps + b->top + 8, 8);
    u64 old = FIELD(P_OLD), old_top = FIELD(P_OLD_TOP), old_end = FIELD(P_OLD_END);
    if (!(heap <= top && top <= stop && stop <= hend) || (old && !(old <= old_top && old_top <= old_end)))
        return b_false;
    u64 stack_bytes = hend - stop, args = FIELD(P_ARG_REG), dict = FIELD(P_DICT);
    u32 nargs = ps[h + P_ARITY];
    u8 *stack = stack_bytes && stack_bytes < (1u << 30) ? Rt_ReadBytes(p, w->arena, stop, (u32)stack_bytes) : 0;
    u8 *regs = args && nargs ? Rt_ReadBytes(p, w->arena, args, nargs * 8) : 0;
    u8 *dh = dict ? Rt_ReadBytes(p, w->arena, dict, 24) : 0;
    u32 slots = dh ? (u32)GetLE(dh + 4, 4) : 0;
    u8 *data = slots && slots < (1u << 24) ? Rt_ReadBytes(p, w->arena, dict + 24, slots * 8) : 0;
    u8 *now = Rt_ReadBytes(p, w->arena, proc, B_PROC_READ);
    if (!now || !beam_quiet(b, ps, now))
        return b_false;
    if (!beam_area_read(w, heap, top - heap) || (old && !beam_area_read(w, old, old_top - old)))
        return b_false;
    u64 frags = 0, used, next;
    for (u64 at = FIELD(P_FRAGS); at && w->nareas < 3; at = next) {
        if (!beam_fragment(w, at, &used, &next))
            return b_false;
        frags += used * 8;
    }
    w->when = beam_when(b, ps);
    BeamModule *m = &w->c->modules[w->module];
    if (m->process == NONE_)
        m->process = beam_type(w->c, w->module, Str8Lit("processes"), Type_Other);
    beam_count(w, m->process, 1, PROCESS_BYTES + (hend - stop)); /* its record in the runtime, and its stack */

    now = Rt_ReadBytes(p, w->arena, proc, B_PROC_READ);
    if (!now || !beam_uncollected(b, ps, now))
        return b_false;
    for (u64 i = 0; stack && i + 8 <= stack_bytes; i += 8)
        beam_push(w, GetLE(stack + i, 8), m->process, b_false);
    for (u32 i = 0; regs && i < nargs; i++)
        beam_push(w, GetLE(regs + i * 8, 8), m->process, b_false);
    i32 const words[] = { P_FVALUE, P_LEADER, P_FTRACE, P_TOKEN };
    for (u32 i = 0; i < ArrayCount(words); i++)
        beam_push(w, FIELD(words[i]), m->process, b_false);
    for (u32 i = 0; data && i < slots; i++)
        beam_push(w, GetLE(data + i * 8, 8), m->process, b_false);
    beam_run(w);

    u64 waiting = FIELD(P_MSGS + 24);
    if (messages) {
        u32 left = w->looks ? LOOKED_AT : MSGS_MOST;
        if (w->looks)
            w->msgs = PushArrayNoZero(w->arena, u64, LOOKED_AT);
        w->msgs_at = PushArrayNoZero(w->arena, u64, LOOKED_AT);
        left -= beam_queue(w, FIELD(P_MSGS), left);
        left -= beam_queue(w, FIELD(P_MSGS_MID), left);
        left -= beam_queue(w, FIELD(P_MSGS_IN), left);
        /* one that was taken meanwhile was perhaps read when its place was another's already */
        if (left < (w->looks ? (u32)LOOKED_AT : (u32)MSGS_MOST)) {
            now = Rt_ReadBytes(p, w->arena, proc, B_PROC_READ);
            if (!now || GetLE(now + h + P_MSGS, 8) != FIELD(P_MSGS) ||
                GetLE(now + h + P_MSGS_MID, 8) != FIELD(P_MSGS_MID) ||
                GetLE(now + h + P_MSGS_IN, 8) != FIELD(P_MSGS_IN) || GetLE(now + h + P_MSGS + 24, 8) != waiting)
                return b_false;
        }
    } else if (waiting && waiting < (1ull << 40)) {
        beam_count(w, beam_plain(w, "messages waiting"), (u32)Min(waiting, 0xffffffffull), waiting * 72);
    }

    /* The large binaries it has, by the runtime's own list, which goes through its heaps: one that no term leads to is held
     * by garbage */
    u64 at = FIELD(P_OFFHEAP);
    for (u32 i = 0; at && i < (1u << 22); i++) {
        BeamArea *a = beam_area(w, at, 24);
        if (!a)
            break;
        if (((beam_in(a, at) >> 2) & 15) == H_BIN_REF && beam_mark(a, at))
            beam_hold(w, beam_in(a, at + 8), 0);
        at = beam_in(a, at + 16);
    }

    u64 in_heaps = (top - heap) + (old_top - old) + frags;
    *out = (BeamOne){ .id = GetLE(ps, 8),
                      .reds = FIELD(P_REDS),
                      .heap = heap,
                      .top = top,
                      .old = old_top,
                      .module = w->module,
                      .nseen = w->nseen,
                      .nlinks = w->nlinks,
                      .nholds = w->nholds,
                      .dead = in_heaps - Min(w->live, in_heaps),
                      .room = (stop - top) + (old_end - old_top) };
#undef FIELD
    out->seen = PushArrayNoZero(keep, BeamSeen, w->nseen + 1);
    out->links = PushArrayNoZero(keep, HeapTypeLink, w->nlinks + 1);
    out->holds = PushArrayNoZero(keep, BeamHold, w->nholds + 1);
    MemCopy(out->seen, w->seen, w->nseen * sizeof(BeamSeen));
    MemCopy(out->links, w->links, w->nlinks * sizeof(HeapTypeLink));
    MemCopy(out->holds, w->holds, w->nholds * sizeof(BeamHold));
    return b_true;
}

/* ---- whose a process is ---- */

/* a tuple's words, or none: of a process as it runs, or of a row of a table */
internal u32 beam_tuple(Proc *p, u64 term, u64 *words, u32 most) {
    b32 ok;
    u64 h = B_PRIMARY(term) == B_BOXED ? Rt_ReadWord(p, B_PTR(term), &ok) : 1;
    u64 n = h >> 6;
    if ((h & 0x3f) != 0 || !n || n > most)
        return 0;
    for (u64 i = 0; i < n; i++) {
        words[i] = Rt_ReadWord(p, B_PTR(term) + 8 + i * 8, &ok);
        if (!ok)
            return 0;
    }
    return (u32)n;
}

/* what proc_lib leaves in a process's dictionary: the function it was started for, {Module, Function, Arity} */
internal b32 beam_initial(Proc *p, Beam *b, Arena *arena, u64 dict, u64 mfa[3]) {
    u8 *dh = dict ? Rt_ReadBytes(p, arena, dict, 24) : 0;
    u32 slots = dh ? (u32)GetLE(dh + 4, 4) : 0;
    u8 *data = slots && slots < 4096 ? Rt_ReadBytes(p, arena, dict + 24, slots * 8) : 0;
    for (u32 i = 0; data && i < slots; i++) {
        u64 t = GetLE(data + i * 8, 8), pair[2];
        for (u32 hop = 0; hop < 8; hop++) { /* a slot has one, or a list of them */
            u64 it = t, next = NIL;
            b32 ok = b_true;
            if (B_PRIMARY(t) == B_LIST) {
                it = Rt_ReadWord(p, B_PTR(t), &ok);
                next = ok ? Rt_ReadWord(p, B_PTR(t) + 8, &ok) : NIL;
            }
            if (beam_tuple(p, it, pair, 2) == 2 && IS_ATOM(pair[0]) &&
                Str8Match(beam_atom(p, b, pair[0] >> 6), Str8Lit("$initial_call")))
                return beam_tuple(p, pair[1], mfa, 3) == 3 && IS_ATOM(mfa[0]) && IS_ATOM(mfa[1]);
            if (B_PRIMARY(next) != B_LIST)
                break;
            t = next;
        }
    }
    return b_false;
}

/* the emulator's own modules, which are of no application it knows of */
internal b32 beam_preloaded(String8 module) {
    static char const *const with_it[] = {
        "erl_init", "erl_prim_loader", "erl_tracer",      "erlang",          "init",
        "atomics",  "counters",        "persistent_term", "socket_registry", "zlib"
    };
    for (u32 i = 0; i < ArrayCount(with_it); i++)
        if (Str8Match(module, Str8C(with_it[i])))
            return b_true;
    return Str8HasPrefix(module, Str8Lit("erts_")) || Str8HasPrefix(module, Str8Lit("prim_"));
}

internal u8 beam_whose(Proc *p, Beam *b, BeamCensus *c, u64 module) {
    b32 found;
    u64 *slot = Rt_CacheSlot(&c->app_of, module, &found);
    if (found && slot && *slot)
        return c->app_whose[*slot - 1];
    return !module || beam_preloaded(beam_atom(p, b, module >> 6))
               ? Whose_Library
               : Whose_Own; /* a module of no application: a script's, a shell's */
}

/* the applications were read anew: whose each box is, by them */
internal void beam_judge(Proc *p, Beam *b, BeamCensus *c) {
    for (u32 i = 1; i < c->nmodules; i++)
        if (c->modules[i].of)
            c->modules[i].whose = beam_whose(p, b, c, c->modules[i].of);
    for (u32 i = 0; i < c->count; i++)
        c->types[i].whose = c->modules[c->module_of[i]].whose;
}

typedef struct {
    u64 at, end, module;
} BeamCode;

internal int beam_code_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = ((BeamCode const *)a)->at, y = ((BeamCode const *)b)->at;
    return x < y ? -1 : x > y;
}

/* The loaded modules' code and the constants in it (a module's literal area). The table of them (module_tables, index.h)
 * has segments of 1024, found as the atoms' are: the first three say that they are the first three. Counted anew when
 * there are others */
internal u64 beam_code(Proc *p, BeamCensus *c, u32 *modules) {
    enum {
        M_NAME = 24,   /* in a module: its name, an atom's number */
        M_CODE = 32,   /* its code's head */
        M_LENGTH = 40, /* and how long it is */
        CODE_LITERALS = 56
    };
    *modules = c->code_modules;
    u64 table = Proc_SymbolAddress(p, Str8Lit("module_tables"));
    ArenaTemp t = ScratchGet(&c->arena, 1);
    u8 *tb = table ? Rt_ReadBytes(p, t.arena, table, 512) : 0;
    b32 ok;
    for (u32 off = 8; tb && off + 8 <= 512; off += 8) {
        u64 segs = GetLE(tb + off, 8), seg = segs && !(segs & 7) ? Rt_ReadWord(p, segs, &ok) : 0;
        u8 *first = seg && !(seg & 7) ? Rt_ReadBytes(p, t.arena, seg, 32) : 0;
        b32 all = first != 0;
        for (u32 i = 1; i < 4 && all; i++) {
            u64 m = GetLE(first + i * 8, 8);
            u8 *mb = m && !(m & 7) ? Rt_ReadBytes(p, t.arena, m, 24) : 0;
            all = mb && GetLE(mb + 16, 4) == i;
        }
        if (!all)
            continue;
        /* how many: a number just before, at most the one before it */
        u32 n = (u32)GetLE(tb + off - 8, 4), high = (u32)GetLE(tb + off - 4, 4);
        n = high && high <= (1u << 20) ? high : n;
        if (n > (1u << 20) || n == c->code_modules)
            break;
        u64 bytes = 0, *src = PushArrayNoZero(t.arena, u64, n);
        u8 **dst = PushArrayNoZero(t.arena, u8 *, n);
        u32 *want = PushArrayNoZero(t.arena, u32, n), *got = PushArray(t.arena, u32, n), k = 0;
        for (u32 s = 0; s * 1024 < n; s++) {
            seg = Rt_ReadWord(p, segs + s * 8, &ok);
            u32 here = Min(n - s * 1024, 1024u);
            u8 *at = ok ? Rt_ReadBytes(p, t.arena, seg, here * 8) : 0;
            for (u32 i = 0; at && i < here; i++)
                if (GetLE(at + i * 8, 8))
                    src[k] = GetLE(at + i * 8, 8), dst[k] = PushArrayNoZero(t.arena, u8, 48), want[k++] = 48;
        }
        Proc_ReadMany(p, src, dst, want, got, k);
        u32 loaded = 0;
        if (k > c->code_room) {
            c->code_room = k * 2;
            c->code_at = PushArrayNoZero(c->arena, u64, c->code_room);
            c->code_end = PushArrayNoZero(c->arena, u64, c->code_room);
            c->code_of = PushArrayNoZero(c->arena, u64, c->code_room);
        }
        BeamCode *in = PushArrayNoZero(t.arena, BeamCode, k);
        for (u32 i = 0; i < k; i++) {
            u64 head = got[i] == 48 ? GetLE(dst[i] + M_CODE, 8) : 0,
                length = got[i] == 48 ? GetLE(dst[i] + M_LENGTH, 4) : 0;
            if (!head)
                continue; /* named, and not loaded */
            in[loaded++] = (BeamCode){ head, head + length, GetLE(dst[i] + M_NAME, 4) << 6 | ATOM_BITS };
            bytes += length;
            u64 area = Rt_ReadWord(p, head + CODE_LITERALS, &ok), last = ok && area ? Rt_ReadWord(p, area + 8, &ok) : 0;
            bytes += last > area && last - area < (1u << 30) ? last - area : 0;
        }
        Sort(in, loaded, sizeof(BeamCode), beam_code_cmp, 0);
        for (u32 i = 0; i < loaded; i++)
            c->code_at[i] = in[i].at, c->code_end[i] = in[i].end, c->code_of[i] = in[i].module;
        c->ncode = loaded;
        c->code_modules = n;
        c->code_loaded = loaded;
        c->code_bytes = bytes;
        break;
    }
    ScratchRelease(t);
    *modules = c->code_loaded;
    return c->code_bytes;
}

/* the module an address of code is in (an atom), 0 if in none */
internal u64 beam_code_module(BeamCensus *c, u64 at) {
    u32 i = Rt_LowerBound(c->code_at, c->ncode, at + 1);
    return i && at < c->code_end[i - 1] ? c->code_of[i - 1] : 0;
}

/* the function an address of code is in, as `module:function/arity`. A module's head ends in a table of its functions, a
 * place each in the order they lie in, after so many words that depend on the version: found as the first word that leads
 * into the module's own code. There, before the code, the function's name stands behind a few words of the emulator's */
internal String8 beam_function(Proc *p, Beam *b, BeamCensus *c, Arena *arena, u64 at) {
    enum {
        HEAD = 256,
        INFO = 64
    };
    u32 i = Rt_LowerBound(c->code_at, c->ncode, at + 1);
    if (!i || at >= c->code_end[i - 1])
        return Str8(0, 0);
    u64 head = c->code_at[i - 1], end = c->code_end[i - 1], module = c->code_of[i - 1], from = 0;
    u8 *hb = Rt_ReadBytes(p, arena, head, HEAD);
    u64 n = hb ? GetLE(hb, 8) : 0;
    for (u32 off = 64; hb && off + 16 <= HEAD && !from; off += 8) {
        u64 one = GetLE(hb + off, 8), two = GetLE(hb + off + 8, 8);
        from = one > head && one < two && two <= end && !(one & 3) ? off : 0;
    }
    if (!from || !n || n > (1u << 20))
        return beam_called(p, b, module);
    u8 *table = Rt_ReadBytes(p, arena, head + from, (u32)n * 8);
    u64 *places = PushArrayNoZero(arena, u64, n);
    for (u64 k = 0; table && k < n; k++)
        places[k] = GetLE(table + k * 8, 8);
    u32 k = table ? Rt_LowerBound(places, (u32)n, at + 1) : 0;
    u8 *info = k ? Rt_ReadBytes(p, arena, places[k - 1], INFO) : 0;
    for (u32 off = 0; info && off + 24 <= INFO; off += 8)
        if (GetLE(info + off, 8) == module && IS_ATOM(GetLE(info + off + 8, 8)) && GetLE(info + off + 16, 8) < 256)
            return Str8F(arena, "%.*s:%.*s/%llu", Str8Expand(beam_called(p, b, module)),
                         Str8Expand(beam_called(p, b, GetLE(info + off + 8, 8))),
                         (unsigned long long)GetLE(info + off + 16, 8));
    return beam_called(p, b, module);
}

/* Of a process that was started with a fun, or by the emulator's own init, its first function says nothing. Which module
 * of the program's is it in: now, or in a call further down its stack? */
internal u64 beam_works_for(Proc *p, Beam *b, BeamCensus *c, Arena *arena, u8 const *ps) {
    u8 const *f = ps + b->heap;
    u64 now = beam_code_module(c, GetLE(f + P_COUNTER, 8));
    if (now && beam_whose(p, b, c, now) == Whose_Own)
        return now;
    u64 stop = GetLE(ps + b->top + 8, 8), hend = GetLE(f + 8, 8), n = hend > stop ? Min(hend - stop, (u64)KB(64)) : 0;
    u8 *stack = n ? Rt_ReadBytes(p, arena, hend - n, (u32)n) : 0;
    for (u64 i = n / 8; stack && i-- > 0;) {
        u64 v = GetLE(stack + i * 8, 8), module = B_PRIMARY(v) == B_HEADER ? beam_code_module(c, v) : 0;
        if (module && beam_whose(p, b, c, module) == Whose_Own)
            return module;
    }
    return 0;
}

/* What a process is called, and whose it is. By the name it is registered under, which it may get later; else by the function
 * it was started with, kept by its pid, as where it is now is another function each time */
internal u32 beam_name(Proc *p, Beam *b, BeamCensus *c, Arena *arena, u8 const *ps, u64 proc) {
    u64 id = GetLE(ps, 8), reg = 0;
    if (b->reg >= 0) {
        u64 r = GetLE(ps + b->reg, 8);
        u8 *rb = r && !(r & 7) ? Rt_ReadBytes(p, arena, r, 40) : 0;
        reg = rb && GetLE(rb + 16, 8) == proc && IS_ATOM(GetLE(rb + 32, 8)) ? GetLE(rb + 32, 8) : 0;
    }
    b32 found;
    u64 *slot = Rt_CacheSlot(&c->names_of, id, &found);
    String8 name = reg ? beam_called(p, b, reg) : Str8(0, 0);
    if (found && slot && *slot && (!reg || Str8Match(c->modules[*slot - 1].name, name)))
        return (u32)*slot - 1;
    u8 const *f = ps + b->heap;
    u64 mfa[3] = { GetLE(f + P_INITIAL, 8), GetLE(f + P_INITIAL + 8, 8), GetLE(f + P_INITIAL + 16, 8) };
    b32 lib = beam_initial(p, b, arena, GetLE(f + P_DICT, 8), mfa), says = b_true, works = b_false;
    String8 first = beam_atom(p, b, mfa[0] >> 6);
    if (!lib && (Str8Match(first, Str8Lit("erlang")) || Str8Match(first, Str8Lit("init")))) {
        u64 own = beam_works_for(p, b, c, arena, ps);
        works = own != 0;
        says = works; /* else it is asked again at the next look: it may have only just begun */
        mfa[0] = own ? own : mfa[0];
    }
    /* a supervisor's own function is named after the module that says what it watches */
    String8 module = beam_atom(p, b, mfa[0] >> 6);
    u64 of = Str8Match(module, Str8Lit("supervisor")) ? mfa[1] : mfa[0];
    if (!name.size) {
        String8 fn = beam_atom(p, b, mfa[1] >> 6);
        /* (the arity: a number as it is in a function's head, a term in the dictionary) */
        u64 arity = lib ? mfa[2] >> 4 : mfa[2];
        name = works ? Str8F(arena, "%.*s, started with a fun", Str8Expand(beam_called(p, b, of)))
               : lib && Str8Match(fn, Str8Lit("init")) ? beam_called(p, b, mfa[0])
               : of == mfa[1] ? Str8F(arena, "supervisor %.*s", Str8Expand(beam_called(p, b, of)))
                              : Str8F(arena, "%.*s:%.*s/%llu", Str8Expand(beam_called(p, b, mfa[0])), Str8Expand(fn),
                                      (unsigned long long)(arity & 255));
    }
    u32 at = beam_module(c, name, of, beam_whose(p, b, c, of));
    if (slot && (says || reg))
        *slot = at + 1;
    return at;
}

/* ---- ETS ---- */

/* from a table's owner (its pid) in a table, erl_db_util.h: of 27 and 28 */
enum {
    T_TYPE = -4, /* a set, a bag, a tree... */
    T_NAME = 32,
    T_COUNT = 64,
    T_BYTES = 72,
    T_SPREAD = 60, /* its counters are spread over the processors: then their place is there, not they */
    T_COMPRESSED = 112,
    T_SLOTS = 144, /* a hash table's: how many are used, its segments */
    T_SEGMENTS = 160,
    T_ROOT = 128, /* a tree's */
    T_READ = 512,
    TABLE_ORDERED = 1 << 7,
    TABLE_FOREST = 1 << 8, /* and many may write to it at once */
    ROWS_MOST = 200000     /* of one table looked at */
};

typedef struct {
    u64 *items;
    u32 count, cap;
} BeamRows;

internal void beam_row_add(BeamRows *rows, u64 at) {
    if (at && !(at & 7) && rows->count < rows->cap)
        rows->items[rows->count++] = at;
}

/* what the rows from `from` on lead to by the first `words` words of each (the next in a slot; a tree's left and right), and
 * those again: a step for all of them at once */
internal void beam_rows_follow(Proc *p, Arena *arena, BeamRows *rows, u32 from, u32 words) {
    while (from < rows->count && rows->count < rows->cap) {
        u32 to = rows->count, n = to - from;
        u64 *lead = PushArray(arena, u64, (usize)n * words);
        u8 **dst = PushArrayNoZero(arena, u8 *, n);
        u32 *want = PushArrayNoZero(arena, u32, n), *got = PushArray(arena, u32, n);
        for (u32 i = 0; i < n; i++)
            dst[i] = (u8 *)&lead[(usize)i * words], want[i] = words * 8;
        Proc_ReadMany(p, rows->items + from, dst, want, got, n);
        for (u32 i = 0; i < n; i++)
            for (u32 k = 0; k < words && got[i] == words * 8; k++)
                beam_row_add(rows, lead[(usize)i * words + k]);
        from = to;
    }
}

/* is there a row of a tree at `at`: a left and a right, a balance of -1 to 1, then its terms, a tuple first? */
internal b32 beam_is_tree_row(Proc *p, Arena *arena, u64 at) {
    u8 *row = at && !(at & 7) ? Rt_ReadBytes(p, arena, at, 48) : 0;
    i32 balance = row ? (i32)GetLE(row + 16, 4) : 9;
    return row && balance >= -1 && balance <= 1 && !(GetLE(row, 8) & 7) && !(GetLE(row + 8, 8) & 7) &&
           (GetLE(row + 40, 8) & 0x3f) == 0 && GetLE(row + 40, 8) >> 6 &&
           GetLE(row + 32, 8) > GetLE(row + 40, 8) >> 6 && GetLE(row + 32, 8) < (1u << 28);
}

/* An ordered table many may write to at once (erl_db_catree.h) is a tree of trees: a node of it says whether it is one of
 * the trees, with its root, or leads to two more nodes. Before these there are locks, whose size depends on how the
 * emulator was built: so they are found behind the word that says that the node is valid */
internal void beam_rows_forest(Proc *p, Arena *arena, u64 root, BeamRows *rows) {
    enum {
        NODE = 512,
        NODES = 1 << 16
    };
    u64 *nodes = PushArrayNoZero(arena, u64, NODES);
    u32 n = 0;
    if (root && !(root & 7))
        nodes[n++] = root;
    for (u32 i = 0; i < n; i++) {
        u8 *node = Rt_ReadBytes(p, arena, nodes[i], NODE);
        if (!node)
            node = Rt_ReadBytes(p, arena, nodes[i], NODE / 2); /* (the last one before memory that isn't there) */
        u32 end = node ? NODE / 2 : 0;
        b32 tree = node && node[0], found = b_false;
        for (u32 off = 24; off + 16 <= end && !found; off += 8) {
            if ((GetLE(node + off - 8, 4) & 0xff) != 1)
                continue;
            u64 a = GetLE(node + off, 8), b = GetLE(node + off + 8, 8);
            if (tree && beam_is_tree_row(p, arena, a)) {
                beam_row_add(rows, a);
                found = b_true;
            } else if (!tree && a && b && !((a | b) & 7) && a != b && n + 2 <= NODES) {
                u8 *one = Rt_ReadBytes(p, arena, a, 8), *two = Rt_ReadBytes(p, arena, b, 8);
                found = one && two && one[0] <= 1 && two[0] <= 1;
                if (found)
                    nodes[n++] = a, nodes[n++] = b;
            }
        }
    }
}

/* where the rows of a table are, and how many bytes of its own stand before the terms of each */
internal BeamRows beam_rows(Proc *p, Arena *arena, u8 const *t, u32 *head) {
    BeamRows rows = { .cap = ROWS_MOST };
    rows.items = PushArrayNoZero(arena, u64, rows.cap);
    u32 type = (u32)GetLE(t + T_TYPE, 4);
    *head = type & (TABLE_ORDERED | TABLE_FOREST) ? 40 : 32;
    if (type & TABLE_FOREST) {
        beam_rows_forest(p, arena, GetLE(t + T_ROOT, 8), &rows);
        beam_rows_follow(p, arena, &rows, 0, 2);
        return rows;
    }
    if (type & TABLE_ORDERED) {
        beam_row_add(&rows, GetLE(t + T_ROOT, 8));
        beam_rows_follow(p, arena, &rows, 0, 2);
        return rows;
    }
    /* A hash table: its first segment has 256 slots, each other one 2048. They are counted on through all of them, and a slot's
     * place in its segment is its number's rest by 2048: the second segment begins at its 256th and goes round */
    u64 slots = GetLE(t + T_SLOTS, 8), segs = GetLE(t + T_SEGMENTS, 8);
    if (slots > (1ull << 32) || !segs || (segs & 7))
        return rows;
    for (u64 from = 0; from < slots && rows.count < rows.cap;) {
        u32 n = from ? 2048 : 256;
        b32 ok;
        u64 at = Rt_ReadWord(p, segs + ((from + 2048 - 256) >> 11) * 8, &ok);
        u8 *heads = ok && at ? Rt_ReadBytes(p, arena, at, n * 8) : 0;
        for (u64 slot = from; heads && slot < from + n && slot < slots; slot++)
            beam_row_add(&rows, GetLE(heads + (slot & 2047) * 8, 8));
        from += n;
    }
    beam_rows_follow(p, arena, &rows, 0, 1);
    return rows;
}

/* How many rows a table says it has, and how many bytes; ~0: not known. The counters of one that many may write to at once are
 * spread: a pair for some of the processors each, a cache line apart. How many pairs a variable of the emulator's says, of
 * whose name there are two; where they begin depends on how it was built: right is what adds up to the rows that were found */
internal void beam_table_count(Proc *p, Arena *arena, u8 const *t, u64 found, u64 *rows, u64 *bytes) {
    *rows = GetLE(t + T_COUNT, 8);
    *bytes = GetLE(t + T_BYTES, 8);
    if (!t[T_SPREAD])
        return;
    u64 at = *rows, places[4];
    *rows = *bytes = ~0ull;
    u32 n =
        at && !(at & 7) ? Proc_SymbolsEnding(p, Str8Lit("reader_groups_array_size"), places, ArrayCount(places)) : 0;
    for (u32 k = 0; k < n * 2; k++) {
        b32 ok;
        u64 many = Rt_ReadWord(p, places[k / 2], &ok) & 0xffffffff, from = k & 1 ? 64 : 16;
        u8 *all = ok && many && many <= 4096 ? Rt_ReadBytes(p, arena, at + from, (u32)many * 64) : 0;
        i64 sum = 0, size = 0;
        for (u64 i = 0; all && i < many; i++)
            sum += (i64)GetLE(all + i * 64, 8), size += (i64)GetLE(all + i * 64 + 8, 8);
        if (all && (u64)sum == found && size > 0 && size < (1ll << 40)) {
            *rows = (u64)sum;
            *bytes = (u64)size;
            return;
        }
    }
}

/* each row by itself: its terms lie one after another behind its head. `see` 0: they are given to `row` */
typedef void BeamRowFn(void *ctx, BeamArea const *row, u64 term);
internal void beam_each_row(BeamWalk *w, u8 const *t, BeamRowFn *fn, void *ctx) {
    enum {
        BATCH = 512,
        GUESS = 512
    };
    b32 own = !fn;
    u32 head;
    BeamRows rows = beam_rows(w->p, w->arena, t, &head);
    w->rows = rows.count;
    Arena *data = ArenaAlloc(GB(1));
    for (u32 from = 0; from < rows.count && !w->enough; from += BATCH) {
        u32 n = Min(rows.count - from, (u32)BATCH);
        ArenaClear(data);
        u8 **buf = PushArrayNoZero(data, u8 *, n);
        u32 *want = PushArrayNoZero(data, u32, n), *got = PushArray(data, u32, n);
        for (u32 i = 0; i < n; i++)
            buf[i] = PushArrayNoZero(data, u8, GUESS), want[i] = GUESS;
        Proc_ReadMany(w->p, rows.items + from, buf, want, got, n);
        for (u32 i = 0; i < n; i++) {
            u64 at = rows.items[from + i], words = got[i] >= head ? GetLE(buf[i] + head - 8, 8) : 0;
            if (!words || words > (1u << 24))
                continue;
            u8 *whole = buf[i];
            if (head + words * 8 > got[i])
                whole = Rt_ReadBytes(w->p, data, at, (u32)(head + words * 8));
            if (!whole)
                continue;
            BeamArea a = { at + head, words * 8, whole + head, PushArray(data, u64, words / 64 + 1) };
            if (!own) {
                fn(ctx, &a, (at + head) | B_BOXED);
                continue;
            }
            w->areas[0] = a;
            w->nareas = 1;
            beam_push(w, (at + head) | B_BOXED, NONE_, b_false);
            beam_run(w);
            if (w->see) {
                w->row_term = at + head;
                w->enough = w->see(w->see_ctx, w, 0, 0);
                w->nobjs = 0;
                if (w->enough)
                    break;
                continue;
            }
            u64 h = beam_in(&a, a.lo);
            if ((h & 0x3f) == 0) /* its head is the row's */
                beam_count(w, beam_tuple_type(w, h >> 6, h >> 6 ? beam_in(&a, a.lo + 8) : 0), 0, head);
        }
    }
    ArenaRelease(data);
}

/* ---- the applications ---- */

typedef struct {
    Proc *p;
    Beam *b;
    BeamCensus *c;
    Arena *arena;
    struct BeamApp {
        u64 name, mods, apps;
        BeamArea row; /* a copy */
        b32 language, needed;
    } *apps;
    u32 count, cap;
} BeamApps;

/* {{loaded, Name}, {appl, Name, {appl_data, Name, Regs, Phases, Mod, Mods, ...}, Descr, Id, Vsn, Inc, Opt, Apps}} */
internal void beam_app_row(void *ctx, BeamArea const *row, u64 term) {
    BeamApps *x = ctx;
#define AT(t, i)                                                                                                       \
    (B_PTR(t) + 8 * (u64)((i) + 1) + 8 <= row->lo + row->n && B_PTR(t) >= row->lo                                      \
         ? beam_in(row, B_PTR(t) + 8 * (u64)((i) + 1))                                                                 \
         : 0)
#define ARITY(t)                                                                                                       \
    (B_PRIMARY(t) == B_BOXED && B_PTR(t) >= row->lo && B_PTR(t) + 8 <= row->lo + row->n ? beam_in(row, B_PTR(t)) >> 6  \
                                                                                        : 0)
    u64 key = AT(term, 0), value = AT(term, 1);
    if (ARITY(key) != 2 || !Str8Match(beam_atom(x->p, x->b, AT(key, 0) >> 6), Str8Lit("loaded")) || ARITY(value) < 9 ||
        x->count == x->cap)
        return;
    struct BeamApp *app = &x->apps[x->count++];
    *app = (struct BeamApp){ .name = AT(key, 1), .mods = AT(AT(value, 2), 5), .apps = AT(value, 8), .row = *row };
    app->row.buf = PushArrayNoZero(x->arena, u8, row->n);
    MemCopy(app->row.buf, row->buf, row->n);
    /* OTP's applications have Ericsson's product number for a description: "ERTS  CXC 138 10" */
    u8 text[64];
    u32 n = 0;
    for (u64 l = AT(value, 3);
         B_PRIMARY(l) == B_LIST && n < sizeof(text) && B_PTR(l) >= row->lo && B_PTR(l) + 16 <= row->lo + row->n;
         l = beam_in(row, B_PTR(l) + 8))
        text[n++] = (u8)(beam_in(row, B_PTR(l)) >> 4);
    app->language = Str8FindSubstr(Str8(text, n), Str8Lit("CXC 138")) != STR8_NOT_FOUND;
    static char const *const with_elixir[] = {
        "elixir", "logger", "eex", "ex_unit", "iex", "mix", "hex", "gleam_stdlib"
    };
    String8 name = beam_atom(x->p, x->b, app->name >> 6);
    for (u32 i = 0; i < ArrayCount(with_elixir); i++)
        app->language = app->language || Str8Match(name, Str8C(with_elixir[i]));
#undef AT
#undef ARITY
}

#define BEAM_TOLD                                                                                                      \
    "The program's own: processes and tables whose module is of an application that no other application asks for, "   \
    "or of "                                                                                                           \
    "none; the libraries' are those another asks for, and OTP's and Elixir's. A tuple is called by its first atom, "   \
    "as a "                                                                                                            \
    "record is; that it is one can't be told for certain. Read are OTP 27 and 28"

internal void beam_apps(BeamWalk *w, u8 const *table) {
    BeamCensus *c = w->c;
    BeamApps x = { .p = w->p, .b = w->b, .c = c, .arena = w->arena, .cap = 4096 };
    x.apps = PushArray(w->arena, struct BeamApp, x.cap);
    beam_each_row(w, table, beam_app_row, &x);
    /* asked for by another that isn't the language's own */
    for (u32 i = 0; i < x.count; i++) {
        BeamArea const *row = &x.apps[i].row;
        for (u64 l = x.apps[i].apps; B_PRIMARY(l) == B_LIST && B_PTR(l) >= row->lo && B_PTR(l) + 16 <= row->lo + row->n;
             l = beam_in(row, B_PTR(l) + 8))
            for (u32 k = 0; k < x.count; k++)
                x.apps[k].needed = x.apps[k].needed || (k != i && x.apps[k].name == beam_in(row, B_PTR(l)));
    }
    c->app_whose = PushArray(c->arena, u8, x.count + 1);
    c->napps = x.count;
    MemZero(c->app_of.keys, c->app_of.cap * sizeof(u64));
    MemZero(c->app_of.vals, c->app_of.cap * sizeof(u64));
    c->app_of.count = 0;
    for (u32 i = 0; i < x.count; i++) {
        BeamArea const *row = &x.apps[i].row;
        c->app_whose[i] = x.apps[i].language || x.apps[i].needed ? Whose_Library : Whose_Own;
        for (u64 l = x.apps[i].mods; B_PRIMARY(l) == B_LIST && B_PTR(l) >= row->lo && B_PTR(l) + 16 <= row->lo + row->n;
             l = beam_in(row, B_PTR(l) + 8)) {
            b32 found;
            u64 module = beam_in(row, B_PTR(l)), *slot = IS_ATOM(module) ? Rt_CacheSlot(&c->app_of, module, &found) : 0;
            if (slot)
                *slot = i + 1;
        }
    }
}

/* ---- all of it ---- */

internal BeamCensus *beam_census(Proc *p) {
    b32 fresh;
    BeamCensus *c = Rt_Kept(p, "beam types", sizeof(BeamCensus), &fresh);
    if (!fresh)
        return c;
    Arena *a = c->arena = Rt_KeptArena(p);
    c->cap = 1 << 16;
    c->types = PushArrayNoZero(a, HeapType, c->cap);
    c->module_of = PushArrayNoZero(a, u32, c->cap);
    c->by_key = Rt_CacheMake(a, 1 << 18);
    c->modules_cap = 1 << 14;
    c->modules = PushArrayNoZero(a, BeamModule, c->modules_cap);
    c->module_by = Rt_CacheMake(a, 1 << 16);
    c->shapes_cap = 1 << 15;
    c->shape_names = PushArrayNoZero(a, String8, c->shapes_cap);
    c->shapes = Rt_CacheMake(a, 1 << 17);
    c->app_of = Rt_CacheMake(a, 1 << 16);
    c->names_of = Rt_CacheMake(a, 1 << 20);
    c->ones_in[0] = ArenaAlloc(GB(4));
    c->ones_in[1] = ArenaAlloc(GB(4));
    beam_module(c, Str8Lit("other"), 0, Whose_Runtime); /* more modules than are kept: the first has them */
    beam_type(c, 0, Str8Lit("other"), Type_Other);
    return c;
}

/* ready for one process, or one table; words: about as many as it has, for how big its own tables are to be */
internal BeamWalk beam_walker(Proc *p, Beam *b, BeamCensus *c, Arena *arena, u32 module, u64 words) {
    u32 cap = 128;
    while (cap < words / 8 && cap < (1u << 15))
        cap *= 2;
    BeamWalk w = { .p = p, .b = b, .c = c, .arena = arena, .module = module };
    w.areas_cap = 2 + 2 + LOOKED_AT;
    w.areas = PushArrayNoZero(arena, BeamArea, w.areas_cap);
    w.stack_cap = 256;
    w.stack = PushArrayNoZero(arena, BeamVisit, w.stack_cap);
    w.at = Rt_CacheMake(arena, cap);
    w.row = Rt_CacheMake(arena, cap);
    w.link_at = Rt_CacheMake(arena, cap * 2);
    w.seen_cap = cap;
    w.links_cap = cap * 2;
    w.seen = PushArrayNoZero(arena, BeamSeen, w.seen_cap);
    w.links = PushArrayNoZero(arena, HeapTypeLink, w.links_cap);
    w.holds_cap = 64;
    w.holds = PushArrayNoZero(arena, BeamHold, w.holds_cap);
    return w;
}

typedef struct {
    u64 at, owner;
    u8 *t; /* from the owner's word on */
} BeamTable;

/* the tables, by their owners: a process's rare data has the first, and each the next */
internal BeamTable *beam_tables(Proc *p, Beam *b, Arena *arena, u8 *const *ps, u32 live, u32 *count) {
    enum {
        MOST = 1 << 14
    };
    BeamTable *tables = PushArrayNoZero(arena, BeamTable, MOST);
    u32 n = 0;
    b32 ok;
    for (u32 i = 0; i < live; i++) {
        u64 psd = GetLE(ps[i] + b->heap + P_PSD, 8), id = GetLE(ps[i], 8);
        u64 first = psd && !(psd & 7) ? Rt_ReadWord(p, psd + PSD_TABLES * 8, &ok) : 0;
        for (u64 at = first; at && !(at & 7) && n < MOST;) {
            u8 *raw = Rt_ReadBytes(p, arena, at, T_READ);
            i32 own = -1;
            for (u32 off = 48; raw && off < 256 && own < 0; off += 8)
                if (GetLE(raw + off, 8) == id && IS_ATOM(GetLE(raw + off + T_NAME, 8)))
                    own = (i32)off;
            if (own < 0)
                break;
            tables[n++] = (BeamTable){ at, id, raw + own };
            at = GetLE(raw + 32, 8); /* refc, fix_count, all {next, prev}, owned {next, prev} */
            if (at == first)
                break;
        }
    }
    *count = n;
    return tables;
}

/* a table's box; whose it is: its owner's, whose own box is known by then */
internal u32 beam_table_module(Proc *p, Beam *b, BeamCensus *c, Arena *arena, BeamTable const *t) {
    b32 found;
    u64 *slot = Rt_CacheSlot(&c->names_of, t->owner, &found);
    BeamModule const *owner = found && slot && *slot ? &c->modules[*slot - 1] : 0;
    return beam_module(c, Str8F(arena, "table %.*s", Str8Expand(beam_called(p, b, GetLE(t->t + T_NAME, 8)))),
                       owner ? owner->of : 0, owner ? owner->whose : Whose_Library);
}

/* are the fields of a process where they are thought to be? Found by a count by type (beam_types) */
internal b32 beam_layout_known(Beam const *b) {
    return b->typed;
}

/* a large binary: who holds it, how much of it they reach */
typedef struct {
    u64 addr, reach;
    u32 module; /* the first that has it */
    u64 owner;  /* the process of it, by its number; 0: a table */
    b32 shared; /* others have it, too */
    b32 used;   /* a term leads to it, somewhere */
} BeamBinary;

typedef struct {
    BeamBinary *items;
    u32 count, cap;
    RtCache at;
} BeamBinaries;

enum {
    BINARIES = 1 << 20
};
#define BINARIES_AMONG Str8Lit("binaries of several processes")

internal void beam_binaries_add(BeamBinaries *all, BeamHold const *holds, u32 n, u32 module, u64 owner) {
    for (u32 i = 0; i < n; i++) {
        b32 found;
        u64 *slot = Rt_CacheSlot(&all->at, holds[i].addr | 1, &found);
        if (!found) {
            if (!slot || all->count == all->cap)
                return;
            all->items[all->count++] = (BeamBinary){ .addr = holds[i].addr, .module = module, .owner = owner };
            *slot = all->count;
        }
        BeamBinary *x = &all->items[*slot - 1];
        x->shared = x->shared || x->module != module;
        x->used = x->used || holds[i].reach;
        x->reach += holds[i].reach;
    }
}

internal char const *beam_binary_kind(b32 used, u64 reach, u64 size) {
    return !used                              ? "large binaries, held by garbage alone"
           : size >= 1024 && reach < size / 4 ? "large binaries, a small part of them used"
                                              : "large binaries";
}

/* the large binaries: with whoever has them alone, and those of several in a box of their own. One of which little is
 * reached is kept whole all the same: that is what makes a program of the BEAM grow without a leak in its own data */
internal void beam_binaries_said(Proc *p, BeamCensus *c, Arena *arena, BeamBinaries const *all, HeapTypeLink *links,
                                 u32 *nlinks, u32 most) {
    if (!all->count)
        return;
    u32 n = all->count, among = beam_module(c, BINARIES_AMONG, 0, Whose_Library);
    u64 *src = PushArrayNoZero(arena, u64, n);
    u8 **dst = PushArrayNoZero(arena, u8 *, n);
    u32 *want = PushArrayNoZero(arena, u32, n), *got = PushArray(arena, u32, n);
    for (u32 i = 0; i < n; i++)
        src[i] = all->items[i].addr, dst[i] = PushArrayNoZero(arena, u8, 32), want[i] = 32;
    Proc_ReadMany(p, src, dst, want, got, n);
    u32 first = *nlinks;
    for (u32 i = 0; i < n; i++) {
        BeamBinary const *x = &all->items[i];
        u64 size = got[i] == 32 ? GetLE(dst[i] + 24, 8) : 0, refs = got[i] == 32 ? GetLE(dst[i] + 16, 8) : 0;
        if (!refs || refs > (1u << 30) || size > (1ull << 36))
            continue; /* gone meanwhile */
        char const *name = beam_binary_kind(x->used, x->reach, size);
        u32 is = beam_type(c, x->shared ? among : x->module, Str8C(name), Type_Bytes);
        HeapType *t = &c->types[is];
        if (x->used) { /* a piece of it, in the process that has it, leads there (of one's own they come one after another) */
            u32 from = beam_type(c, x->module, Str8Lit("binaries"), Type_Value), k = first;
            while (k < *nlinks && (links[k].from != from || links[k].to != is))
                k++;
            if (k == *nlinks && k < most)
                links[(*nlinks)++] = (HeapTypeLink){ from, is, 0 };
            if (k < *nlinks)
                links[k].count++;
            t = &c->types[is];
        }
        t->count++;
        t->bytes += size + 32;
    }
}

internal b32 beam_types(Proc *p, Chunk const *chunks, u32 n, Arena *arena, HeapTypes *out) {
    enum {
        LINKS = 1 << 17,
        TRIES = 64,
        ATOM_BYTES = 56 /* its record, and its place in the tables */
    };
    Unused(chunks);
    MemZero(out, sizeof(*out));
    Beam *b = beam_ctx(p);
    if (!n || !b || b->heap < 0 || b->top < 0)
        return b_false;
    ArenaTemp t = ScratchGet(&arena, 1);
    u64 *procs;
    u8 **ps;
    u32 live = beam_processes(p, b, t.arena, &procs, &ps);
    /* is it one of those whose fields are where they are thought to be? */
    u32 right = 0;
    for (u32 i = 0; i < live; i++) {
        u8 const *f = ps[i] + b->heap + P_INITIAL;
        right += IS_ATOM(GetLE(f, 8)) && IS_ATOM(GetLE(f + 8, 8)) && GetLE(f + 16, 8) < 256;
    }
    if (!live || right < live - live / 8 || (b->old >= 0 && b->old != b->heap + P_OLD_END) ||
        b->heap + P_READ > B_PROC_READ) {
        /* (a few looks long: when it begins, there may be hardly a process yet) */
        if (live > 8 && ++b->strange > 3)
            out->never =
                Str8Lit("of the BEAM, OTP 27 and 28 are read by type, and this one's processes are laid out otherwise");
        ScratchRelease(t);
        return b_false;
    }
    b->typed = b_true;
    BeamCensus *c = beam_census(p);
    Arena *work = ArenaAlloc(GB(8));

    u32 ntables;
    BeamTable *tables = beam_tables(p, b, t.arena, ps, live, &ntables);
    b32 ok;
    for (u32 i = 0; i < ntables; i++)
        if (Str8Match(beam_atom(p, b, GetLE(tables[i].t + T_NAME, 8) >> 6), Str8Lit("ac_tab")) &&
            c->apps_read != GetLE(tables[i].t + T_COUNT, 8)) {
            BeamWalk w = beam_walker(p, b, c, work, 0, 4096);
            beam_apps(&w, tables[i].t);
            c->apps_read = GetLE(tables[i].t + T_COUNT, 8);
            beam_judge(p, b, c);
        }

    u32 loaded;
    u64 code = beam_code(p, c, &loaded);
    for (u32 i = 0; i < c->count; i++)
        c->types[i].count = c->types[i].bytes = 0;
    HeapTypeLink *links = PushArrayNoZero(arena, HeapTypeLink, LINKS);
    u32 nlinks = 0;
    RtCache pairs = Rt_CacheMake(t.arena, 2 * LINKS);
    BeamBinaries binaries = { .cap = BINARIES };
    binaries.items = PushArrayNoZero(t.arena, BeamBinary, BINARIES);
    binaries.at = Rt_CacheMake(t.arena, 2 * BINARIES);
    u64 dead = 0, room = 0;
#define ADD(seen_, nseen_, links_, nlinks_)                                                                            \
    do {                                                                                                               \
        for (u32 k_ = 0; k_ < (nseen_); k_++)                                                                          \
            c->types[(seen_)[k_].type].count += (seen_)[k_].count,                                                     \
                c->types[(seen_)[k_].type].bytes += (seen_)[k_].bytes;                                                 \
        for (u32 k_ = 0; k_ < (nlinks_); k_++) {                                                                       \
            HeapTypeLink l_ = (links_)[k_];                                                                            \
            b32 had_;                                                                                                  \
            u64 *at_ = Rt_CacheSlot(&pairs, ((u64)l_.from << 32 | l_.to) + 1, &had_);                                  \
            if (!had_ && at_ && nlinks < LINKS)                                                                        \
                links[nlinks++] = (HeapTypeLink){ l_.from, l_.to, 0 }, *at_ = nlinks;                                  \
            if (at_ && *at_)                                                                                           \
                links[*at_ - 1].count += l_.count;                                                                     \
        }                                                                                                              \
    } while (0)

    /* the names first: a pid met in one process leads to another's box */
    u32 *module = PushArrayNoZero(t.arena, u32, live + 1);
    for (u32 i = 0; i < live; i++) {
        module[i] = beam_name(p, b, c, work, ps[i], procs[i]);
        BeamModule *m = &c->modules[module[i]];
        if (m->process == NONE_)
            m->process = beam_type(c, module[i], Str8Lit("processes"), Type_Other);
    }
    Arena *keep = c->ones_in[!c->cur];
    ArenaClear(keep);
    BeamOne *ones = PushArray(keep, BeamOne, live + 1), *was = c->ones;
    u32 nones = 0;
    RtCache before = Rt_CacheMake(t.arena, 4 * (u32)Max(64ull, 1ull << (64 - __builtin_clzll((u64)c->nones + 1))));
    for (u32 i = 0; i < c->nones; i++) {
        u64 *slot = Rt_CacheSlot(&before, was[i].id, &ok);
        if (slot)
            *slot = i + 1;
    }
    for (u32 i = 0; i < live; i++) {
        BeamOne *one = &ones[nones];
        u64 *slot = Rt_CacheSlot(&before, GetLE(ps[i], 8), &ok);
        BeamOne const *had = ok && slot && *slot ? &was[*slot - 1] : 0;
        u64 state = beam_state(b, ps[i]);
        b32 known = had && had->reds == state;
        for (u32 k = 0; k < TRIES && !known; k++) {
            ArenaClear(work);
            u8 *now = Rt_ReadBytes(p, work, procs[i], B_PROC_READ);
            if (!now || GetLE(now, 8) != GetLE(ps[i], 8) ||
                (GetLE(now + b->heap + P_STATE, 4) & (STATE_FREE | STATE_EXITING)))
                break;
            BeamWalk w = beam_walker(p, b, c, work, module[i],
                                     (GetLE(now + b->top, 8) - GetLE(now + b->heap, 8) +
                                      GetLE(now + b->heap + P_OLD_TOP, 8) - GetLE(now + b->heap + P_OLD, 8)) /
                                         8);
            if (beam_one(&w, procs[i], now, k < TRIES / 2, one, keep)) {
                one->reds = beam_state(b, now);
                known = b_true;
                had = 0;
            }
        }
        if (had) { /* as it was, or it would not hold still: what was found last */
            *one = *had;
            one->seen = PushArrayNoZero(keep, BeamSeen, had->nseen + 1);
            one->links = PushArrayNoZero(keep, HeapTypeLink, had->nlinks + 1);
            one->holds = PushArrayNoZero(keep, BeamHold, had->nholds + 1);
            MemCopy(one->seen, had->seen, had->nseen * sizeof(BeamSeen));
            MemCopy(one->links, had->links, had->nlinks * sizeof(HeapTypeLink));
            MemCopy(one->holds, had->holds, had->nholds * sizeof(BeamHold));
        } else if (!known) {
            /* it runs whenever it is looked at: it is there, and of what it has only how much is known */
            u64 has = GetLE(ps[i] + b->top, 8) - GetLE(ps[i] + b->heap, 8) + GetLE(ps[i] + b->heap + P_OLD_TOP, 8) -
                      GetLE(ps[i] + b->heap + P_OLD, 8);
            u32 is = beam_type(c, module[i], Str8Lit("not looked into: at work all the time"), Type_Other);
            u32 self = c->modules[module[i]].process;
            c->types[self].count++;
            c->types[self].bytes += PROCESS_BYTES;
            c->types[is].count++;
            c->types[is].bytes += has;
            continue;
        }
        nones++;
        ADD(one->seen, one->nseen, one->links, one->nlinks);
        beam_binaries_add(&binaries, one->holds, one->nholds, one->module, 0);
        dead += one->dead;
        room += one->room;
    }
    c->cur = !c->cur;
    c->ones = ones;
    c->nones = nones;

    for (u32 i = 0; i < ntables; i++) {
        ArenaClear(work);
        u8 const *tb = tables[i].t;
        u32 m = beam_table_module(p, b, c, work, &tables[i]);
        u64 rows, bytes;
        beam_table_count(p, work, tb, 0, &rows, &bytes);
        if (tb[T_COMPRESSED]) {
            HeapType *type = &c->types[beam_type(c, m, Str8Lit("rows, compressed"), Type_Other)];
            type->count += rows != ~0ull ? rows : 0, type->bytes += bytes != ~0ull ? bytes : 0;
            continue;
        }
        BeamWalk w = beam_walker(p, b, c, work, m, 1 << 16);
        beam_each_row(&w, tb, 0, 0);
        if (tb[T_SPREAD])
            beam_table_count(p, work, tb, w.rows, &rows, &bytes);
        ADD(w.seen, w.nseen, w.links, w.nlinks);
        beam_binaries_add(&binaries, w.holds, w.nholds, m, 0);
        u64 told = 0;
        for (u32 k = 0; k < w.nseen; k++)
            told += w.seen[k].bytes;
        if (w.rows < ROWS_MOST ? rows != ~0ull && rows > w.rows + w.rows / 50 + 16 : b_true) {
            /* more than are looked at, or some that weren't found: it is said, and not left out */
            HeapType *type = &c->types[beam_type(c, m, Str8Lit("rows not looked at"), Type_Other)];
            type->count += rows != ~0ull && rows > w.rows ? rows - w.rows : 1;
            type->bytes += bytes != ~0ull && bytes > told ? bytes - told : 0;
        } else {
            HeapType *type = &c->types[beam_type(c, m, Str8Lit("the table itself"), Type_Other)];
            type->count++, type->bytes += bytes != ~0ull && bytes > told ? bytes - told : 0;
        }
    }
#undef ADD
    beam_binaries_said(p, c, t.arena, &binaries, links, &nlinks, LINKS);

    out->rooms = PushArray(arena, HeapRoom, 5);
    out->rooms[out->room_count++] =
        (HeapRoom){ Str8Lit("garbage"),
                    Str8Lit("in the processes' heaps: nothing leads to it, and it goes when each collects next"),
                    dead };
    out->rooms[out->room_count++] =
        (HeapRoom){ Str8Lit("room in the processes' heaps"),
                    Str8Lit("not filled yet: each has a heap of its own, with room to grow"), room };
    /* the atoms: in the table of them, how many, just before its segments; a record each, and their letters */
    u8 *tb = b->seg_off >= 8 ? Rt_ReadBytes(p, t.arena, b->atoms + (u64)b->seg_off - 8, 8) : 0;
    u32 low = tb ? (u32)GetLE(tb, 4) : 0, high = tb ? (u32)GetLE(tb + 4, 4) : 0;
    u32 atoms = high && high <= (1u << 26) ? high : low;
    u64 letters = Proc_SymbolAddress(p, Str8Lit("atom_space"));
    letters = letters ? Rt_ReadWord(p, letters, &ok) : 0;
    if (atoms && atoms <= (1u << 26))
        out->rooms[out->room_count++] =
            (HeapRoom){ Str8Lit("atoms"), Str8F(arena, "%u names; each stays as long as the program runs", atoms),
                        atoms * ATOM_BYTES + Min(letters, (u64)GB(1)) };
    if (code)
        out->rooms[out->room_count++] =
            (HeapRoom){ Str8Lit("code"), Str8F(arena, "%u modules, and the constants in them", loaded), code };
    out->types = PushArrayNoZero(arena, HeapType, c->count + 1);
    MemCopy(out->types, c->types, c->count * sizeof(HeapType));
    out->count = c->count;
    out->links = links;
    out->link_count = nlinks;
    out->told = Str8Lit(BEAM_TOLD);
    out->values_told =
        Str8Lit("A tuple's elements go by their number. A list of numbers that are letters, too, is shown as text, as "
                "Erlang's shell does");
    out->counted = b_true; /* what nothing leads to is not among them: it is the garbage told apart */
    ArenaRelease(work);
    ScratchRelease(t);
    return b_true;
}

/* ---- single terms: some of a type, one of them again, what holds it ---- */

/* what is looked for as a process or a row of a table is gone through: `see` is called after each, with the terms of
 * the type wanted (w->want; NONE_: of all) that it has. true: enough */
typedef b32 BeamSee(void *ctx, BeamWalk *w, u64 proc, u8 const *ps);

/* at most so many bytes of it, a whole letter at the end, and `...` if there is more */
internal String8 beam_short(Arena *arena, String8 s, u64 most) {
    if (s.size <= most)
        return s;
    u64 n = most - 3;
    while (n && (s.str[n] & 0xc0) == 0x80)
        n--;
    return Str8F(arena, "%.*s...", Str8Expand(Str8Prefix(s, n)));
}

internal String8 beam_says(BeamWalk *w, u64 term, i32 budget) {
    BeamArea *a = beam_area(w, B_PTR(term), 8);
    BeamRead r = { w->p, w->b, w->arena, a ? a->lo : 0, a ? a->buf : 0, a ? a->n : 0 };
    Out o = OutMake();
    beam_text(&r, &o, term, 0, &budget);
    String8 s = Str8Copy(w->arena, OutString(&o));
    OutRelease(&o);
    return s;
}

/* the type a term has in this process's box; NONE_: it is a number, an atom, a constant of the code's */
internal u32 beam_type_of(BeamWalk *w, u64 t) {
    u64 at = B_PTR(t);
    BeamArea *a = B_PRIMARY(t) == B_LIST || B_PRIMARY(t) == B_BOXED ? beam_area(w, at, 8) : 0;
    if (!a)
        return NONE_;
    if (B_PRIMARY(t) == B_LIST)
        return beam_list_type(w, at);
    u64 h = beam_in(a, at), arity = h >> 6;
    return B_PRIMARY(h) == B_HEADER ? beam_boxed_type(w, at, h, (h >> 2) & 15, arity) : NONE_;
}

/* two that say the same have the same: by all that is said of it, at length, and of a binary by its bytes */
internal u64 beam_mark_of(BeamWalk *w, u64 term) {
    u64 hash = Str8Hash(beam_says(w, term, 600)), at = B_PTR(term), h, from = 0, to = 0, data = 0;
    if (B_PRIMARY(term) == B_BOXED && beam_get(w, at, &h)) {
        if (((h >> 2) & 15) == H_HEAP_BITS && beam_get(w, at + 8, &to))
            data = at + 16;
        else if (((h >> 2) & 15) == H_SUB_BITS && beam_get(w, at + 8, &data) && beam_get(w, at + 16, &from) &&
                 beam_get(w, at + 24, &to))
            data = B_PTR(data);
    }
    u64 n = to > from ? Min((to - from) / 8, (u64)KB(4)) : 0;
    u8 *bytes = data && n ? Rt_ReadBytes(w->p, w->arena, data + from / 8, (u32)n) : 0;
    return (bytes ? Hash64(hash ^ Str8Hash(Str8(bytes, n))) : hash) | 1;
}

internal void beam_field(BeamWalk *w, Arena *arena, HeapObject *o, u32 cap, String8 name, u64 at, u64 term) {
    if (o->field_count == cap)
        return;
    u32 type = beam_type_of(w, term);
    ObjectField f = { .name = Str8Copy(arena, name), .off = (u32)(at - o->addr), .len = 8 };
    f.says = Str8Copy(arena, beam_short(w->arena, beam_says(w, term, 80), 80));
    if (type != NONE_) {
        f.kind = w->c->types[type].kind;
        f.to = B_PTR(term);
        f.to_mark = beam_mark_of(w, term);
        f.to_key = w->c->types[type].key;
    }
    o->fields[o->field_count++] = f;
}

/* a term as a row: a tuple's elements by their number, a map's by their keys, a list's first ones */
internal HeapObject beam_object(BeamWalk *w, Arena *arena, u64 term, u32 type, b32 fields) {
    enum {
        FIELDS = 40
    };
    u64 at = B_PTR(term), h = 0;
    BeamArea *a = beam_area(w, at, 8);
    HeapObject o = { .addr = at, .key = w->c->types[type].key, .when = w->when };
    o.says = Str8Copy(arena, beam_short(w->arena, beam_says(w, term, 80), 80));
    o.mark = beam_mark_of(w, term);
    o.fields = PushArray(arena, ObjectField, fields ? FIELDS : 1);
    if (!a)
        return o;
    if (B_PRIMARY(term) == B_LIST) {
        for (u32 i = 0; a && o.size < (1u << 30); i++) {
            u64 tail = beam_in(a, at + 8);
            if (fields && i < FIELDS)
                beam_field(w, arena, &o, FIELDS, Str8F(w->arena, "%u", i + 1), at, beam_in(a, at));
            o.size += 16;
            if (B_PRIMARY(tail) != B_LIST)
                break;
            at = B_PTR(tail);
            a = beam_area(w, at, 16);
        }
        return o;
    }
    h = beam_in(a, at);
    BeamRead r = { w->p, w->b, w->arena, a->lo, a->buf, a->n };
    u64 words = beam_size(&r, at, h), kind = (h >> 2) & 15, arity = h >> 6;
    o.size = (u32)Min(words * 8, 1ull << 31);
    if (at + words * 8 > a->lo + a->n)
        return o;
    if (kind == H_HEAP_BITS) {
        o.data = at + 16, o.data_len = beam_in(a, at + 8) / 8;
    } else if (kind == H_SUB_BITS && !(beam_in(a, at + 16) & 7)) {
        u64 from = beam_in(a, at + 16), to = beam_in(a, at + 24);
        o.data = B_PTR(beam_in(a, at + 8)) + from / 8, o.data_len = to > from ? (to - from) / 8 : 0;
    }
    if (!fields)
        return o;
    if (kind == H_TUPLE) {
        for (u64 i = 0; i < arity; i++)
            beam_field(w, arena, &o, FIELDS, Str8F(w->arena, "%llu", (unsigned long long)i + 1), at + 8 + i * 8,
                       beam_in(a, at + 8 + i * 8));
    } else if (kind == H_MAP && (arity & 3) == 0) {
        u64 keys = beam_in(a, at + 16), key;
        for (u64 i = 0; i + 3 < words; i++)
            if (beam_get(w, B_PTR(keys) + 8 + i * 8, &key)) {
                String8 name = IS_ATOM(key) ? beam_called(w->p, w->b, key) : beam_says(w, key, 40);
                if (!Str8Match(name, Str8Lit("__struct__"))) /* (that is its type) */
                    beam_field(w, arena, &o, FIELDS, name, at + 24 + i * 8, beam_in(a, at + 24 + i * 8));
            }
    } else if (kind == H_FUN) {
        for (u64 i = 2, ref; i < words; i++)
            /* (OTP 27 has a reference to the fun's code behind what it keeps) */
            if (i + 1 < words || !beam_get(w, B_PTR(beam_in(a, at + i * 8)), &ref) ||
                B_PRIMARY(beam_in(a, at + i * 8)) != B_BOXED || (ref & 63) != (H_FUN_REF << 2 | B_HEADER))
                beam_field(w, arena, &o, FIELDS, Str8F(w->arena, "keeps %llu", (unsigned long long)i - 1), at + i * 8,
                           beam_in(a, at + i * 8));
    } else if (kind != H_MAP) { /* a number, a text: itself */
        o.fields[o.field_count++] = (ObjectField){
            .name = Str8Lit("value"), .says = o.says, .off = 8, .len = (u32)words * 8 - 8, .full = o.data_len
        };
    }
    return o;
}

/* a message that waits, as a row. Where it stands in the queue doesn't move */
internal HeapObject beam_message_object(BeamWalk *w, Arena *arena, u32 type, u32 i) {
    HeapObject o = { .addr = w->msgs_at[i], .size = 40, .key = w->c->types[type].key };
    o.says = Str8Copy(arena, beam_short(w->arena, beam_says(w, w->msgs[i], 80), 80));
    o.mark = beam_mark_of(w, w->msgs[i]);
    o.fields = PushArray(arena, ObjectField, 1);
    beam_field(w, arena, &o, 1, Str8Lit("message"), o.addr + 16, w->msgs[i]);
    return o;
}

/* a process as a row */
internal HeapObject beam_process_object(BeamWalk *w, Arena *arena, u32 type, u64 proc, u8 const *ps) {
    Beam *b = w->b;
    u8 const *f = ps + b->heap;
    u64 id = GetLE(ps, 8), heap = GetLE(f, 8), hend = GetLE(f + 8, 8);
    HeapObject o = { .addr = proc, .size = PROCESS_BYTES, .key = w->c->types[type].key, .mark = Hash64(id) | 1 };
    o.says = beam_pid(b, arena, id);
    o.fields = PushArray(arena, ObjectField, 8);
    String8 is = beam_function(w->p, b, w->c, arena, GetLE(f + P_COUNTER, 8));
    struct {
        char const *name;
        String8 says;
    } const all[] = {
        { "is in", is },
        { "messages waiting", Str8F(arena, "%lld", (long long)GetLE(f + P_MSGS + 24, 8)) },
        { "heap", Rt_SizeText(arena, hend - heap + GetLE(f + P_OLD_END, 8) - GetLE(f + P_OLD, 8)) },
        { "reductions", Str8F(arena, "%llu", (unsigned long long)GetLE(f + P_REDS, 8)) },
    };
    for (u32 i = 0; i < ArrayCount(all); i++)
        if (all[i].says.size)
            o.fields[o.field_count++] = (ObjectField){ .name = Str8C(all[i].name), .says = all[i].says };
    return o;
}

/* goes through the processes and the tables of a box, or of all (module NONE_). answer: where `see` puts what it finds, which
 * may be a scratch arena of who asks */
internal void beam_through(Proc *p, Beam *b, BeamCensus *c, Arena *work, Arena *answer, u32 module, u32 want,
                           BeamSee *see, void *ctx) {
    Arena *taken[] = { work, answer };
    ArenaTemp t = ScratchGet(taken, 2);
    u64 *procs;
    u8 **ps;
    u32 live = beam_processes(p, b, t.arena, &procs, &ps);
    Arena *keep = ArenaAlloc(GB(1));
    b32 enough = b_false;
    for (u32 i = 0; i < live && !enough; i++) {
        ArenaClear(work);
        ArenaClear(keep);
        u32 m = beam_name(p, b, c, work, ps[i], procs[i]);
        if (module != NONE_ && m != module)
            continue;
        for (u32 k = 0; k < 24; k++) {
            u8 *now = Rt_ReadBytes(p, work, procs[i], B_PROC_READ);
            if (!now || GetLE(now, 8) != GetLE(ps[i], 8))
                break;
            BeamWalk w = beam_walker(p, b, c, work, m, 1024);
            w.want = want;
            w.looks = b_true;
            BeamOne one;
            if (beam_one(&w, procs[i], now, k < 12, &one, keep)) {
                enough = see(ctx, &w, procs[i], now);
                break;
            }
            ArenaClear(work);
        }
    }
    u32 ntables;
    BeamTable *tables = beam_tables(p, b, t.arena, ps, live, &ntables);
    for (u32 i = 0; i < ntables && !enough; i++) {
        ArenaClear(work);
        u32 m = beam_table_module(p, b, c, work, &tables[i]);
        if ((module != NONE_ && m != module) || tables[i].t[T_COMPRESSED])
            continue;
        BeamWalk w = beam_walker(p, b, c, work, m, 1 << 12);
        w.want = want;
        w.looks = b_true;
        w.see = see;
        w.see_ctx = ctx;
        w.when = 0;
        beam_each_row(&w, tables[i].t, 0, 0);
        enough = w.enough;
    }
    ArenaRelease(keep);
    ScratchRelease(t);
}

internal u32 beam_key(BeamCensus *c, String8 key) {
    b32 found;
    u64 *slot = Rt_CacheSlot(&c->by_key, Str8Hash(key) | 1, &found);
    return found && slot && *slot ? (u32)*slot - 1 : NONE_;
}

typedef struct {
    Arena *arena;
    u32 type;
    String8 key;
    b32 processes; /* it is the processes themselves */
    b32 messages;  /* or the messages waiting */
    b32 binaries;  /* or the large binaries of one box: who has them is known when all were gone through */
    u32 module;
    BeamBinaries held;
    u64 skip;
    u32 most, count;
    HeapObject *out;
    b32 one;              /* a single one is looked for: */
    u64 addr, mark, when; /* where it was, what it says, and after which collection */
    u32 alike;            /* so many say the same */
    b32 exact;            /* it is where it was */
} BeamPick;

internal int beam_place_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = B_PTR(*(u64 const *)a), y = B_PTR(*(u64 const *)b);
    return x < y ? -1 : x > y;
}

/* the large binaries of a box, as they are counted (beam_binaries_said): those one has alone, or those of several */
internal void beam_pick_binaries(BeamPick *x, Proc *p, Beam *b, BeamCensus *c, Arena *work) {
    String8 name = c->types[x->type].name;
    b32 among = Str8Match(c->modules[x->module].name, BINARIES_AMONG);
    for (u32 i = 0; i < x->held.count && x->count < x->most; i++) {
        BeamBinary const *it = &x->held.items[i];
        if (it->shared != among || (!among && it->module != x->module) || (x->one && x->addr != it->addr))
            continue;
        u8 *h = Rt_ReadBytes(p, work, it->addr, 32);
        u64 size = h ? GetLE(h + 24, 8) : 0, refs = h ? GetLE(h + 16, 8) : 0;
        if (!refs || refs > (1u << 30) || size > (1ull << 36) ||
            !Str8Match(name, Str8C(beam_binary_kind(it->used, it->reach, size))))
            continue;
        if (x->skip) {
            x->skip--;
            continue;
        }
        u8 *head = size ? Rt_ReadBytes(p, work, it->addr + 32, (u32)Min(size, 40ull)) : 0;
        HeapObject o = { .addr = it->addr,
                         .size = (u32)Min(size + 32, 1ull << 31),
                         .key = c->types[x->type].key,
                         .mark = Hash64(it->addr) | 1 };
        o.data = it->addr + 32, o.data_len = size;
        o.says = head ? Str8F(x->arena, "\"%.*s\"", Str8Expand(Rt_Text(work, head, size, 40))) : Str8(0, 0);
        o.fields = PushArray(x->arena, ObjectField, 4);
        String8 const names[] = { Str8Lit("bytes"), Str8Lit("of them used"), Str8Lit("held by"),
                                  Str8Lit("handles to it, everywhere") };
        String8 const who = it->owner ? beam_pid(b, x->arena, it->owner) : c->modules[it->module].name;
        String8 const says[] = { Rt_SizeText(x->arena, size), Rt_SizeText(x->arena, Min(it->reach, size)),
                                 among ? Str8F(x->arena, "%.*s and others", Str8Expand(who)) : who,
                                 Str8F(x->arena, "%llu", (unsigned long long)refs) };
        for (u32 k = 0; k < 4; k++)
            o.fields[o.field_count++] = (ObjectField){ .name = names[k], .says = says[k] };
        x->out[x->count++] = o;
    }
}

internal b32 beam_pick(void *ctx, BeamWalk *w, u64 proc, u8 const *ps) {
    BeamPick *x = ctx;
    if (x->binaries) {
        beam_binaries_add(&x->held, w->holds, w->nholds, w->module, ps ? GetLE(ps, 8) : 0);
        return b_false;
    }
    if (x->processes) {
        if (x->skip) {
            x->skip--;
            return b_false;
        }
        HeapObject o = beam_process_object(w, x->arena, x->type, proc, ps);
        if (!x->one || (proc == x->addr && o.mark == x->mark))
            x->out[x->count++] = o;
        return x->count == x->most;
    }
    if (x->messages) {
        for (u32 i = 0; i < w->nmsgs && x->count < x->most; i++) {
            if (x->skip) {
                x->skip--;
                continue;
            }
            if (x->one && x->addr != w->msgs_at[i])
                continue;
            HeapObject o = beam_message_object(w, x->arena, x->type, i);
            if (!x->one || o.mark == x->mark)
                x->out[x->count++] = o;
        }
        return x->count == x->most;
    }
    if (x->skip >= w->nobjs) {
        x->skip -= w->nobjs;
        return b_false;
    }
    Sort(w->objs, w->nobjs, sizeof(u64), beam_place_cmp, 0);
    for (u32 i = (u32)x->skip; i < w->nobjs && !x->exact; i++) {
        u64 term = w->objs[i];
        if (x->one) {
            /* where it was, if nothing has moved since; else the one that says the same, if there is but one */
            b32 here = B_PTR(term) == x->addr && w->when == x->when;
            if (!(here && !x->mark) && beam_mark_of(w, term) != x->mark)
                continue;
            if (!here && x->alike++)
                continue;
            x->out[0] = beam_object(w, x->arena, term, x->type, b_true);
            x->count = 1;
            x->exact = here;
        } else {
            x->out[x->count++] = beam_object(w, x->arena, term, x->type, b_true);
            if (x->count == x->most)
                break;
        }
    }
    x->skip = 0;
    return x->exact || (x->count == x->most && !x->one);
}

internal u32 beam_picked(Proc *p, BeamPick *x, String8 key) {
    Beam *b = beam_ctx(p);
    if (!b || !beam_layout_known(b))
        return 0;
    BeamCensus *c = beam_census(p);
    x->type = beam_key(c, key);
    if (x->type == NONE_ || !x->most)
        return 0;
    u32 module = c->module_of[x->type];
    x->processes = c->modules[module].process == x->type;
    x->key = key;
    x->binaries = Str8HasPrefix(c->types[x->type].name, Str8Lit("large binaries"));
    x->messages = Str8Match(c->types[x->type].name, Str8Lit("messages waiting"));
    x->module = module;
    Arena *work = ArenaAlloc(GB(8));
    if (x->binaries) {
        Arena *held = ArenaAlloc(GB(1));
        x->held.cap = BINARIES;
        x->held.items = PushArrayNoZero(held, BeamBinary, BINARIES);
        x->held.at = Rt_CacheMake(held, 2 * BINARIES);
        beam_through(p, b, c, work, x->arena, NONE_, x->type, beam_pick, x);
        beam_pick_binaries(x, p, b, c, work);
        ArenaRelease(held);
    } else {
        beam_through(p, b, c, work, x->arena, module, x->type, beam_pick, x);
    }
    ArenaRelease(work);
    return x->count;
}

internal u32 beam_values(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, u64 skip, u32 max,
                         HeapObject *out) {
    Unused(chunks), Unused(n);
    BeamPick x = { .arena = arena, .skip = skip, .most = max, .out = out };
    return beam_picked(p, &x, key);
}

internal b32 beam_value_at(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, u64 addr, u64 mark, u64 when,
                           HeapObject *out) {
    Unused(chunks), Unused(n);
    BeamPick x = { .arena = arena, .most = 1, .out = out, .one = b_true, .addr = addr, .mark = mark, .when = when };
    return beam_picked(p, &x, key) && (x.exact || x.alike <= 1);
}

typedef struct {
    Arena *arena;
    u64 addr;
    u32 most, count;
    HeapObject *out;
    ObjectField *field_of;
} BeamHolders;

internal void beam_holder(BeamHolders *x, HeapObject o, ObjectField f) {
    if (x->count < x->most)
        x->out[x->count] = o, x->field_of[x->count] = f;
    x->count++;
}

internal b32 beam_is(u64 term, u64 addr) {
    return (B_PRIMARY(term) == B_LIST || B_PRIMARY(term) == B_BOXED) && B_PTR(term) == addr;
}

/* does a term have the one at addr directly in it, and by what: an element's number, a key? */
internal b32 beam_leads(BeamWalk *w, Arena *arena, u64 term, u64 addr, String8 *by) {
    u64 at = B_PTR(term), n = 1;
    BeamArea *a = beam_area(w, at, 8);
    if (B_PRIMARY(term) == B_LIST) {
        for (; (a = beam_area(w, at, 16)); n++) {
            u64 tail = beam_in(a, at + 8);
            if (beam_is(beam_in(a, at), addr)) {
                *by = Str8F(arena, "%llu", (unsigned long long)n);
                return b_true;
            }
            if (B_PRIMARY(tail) != B_LIST)
                return b_false;
            at = B_PTR(tail);
        }
        return b_false;
    }
    if (!a)
        return b_false;
    u64 h = beam_in(a, at), kind = (h >> 2) & 15, arity = h >> 6, key;
    BeamRead r = { w->p, w->b, w->arena, a->lo, a->buf, a->n };
    u64 words = beam_size(&r, at, h);
    if (at + words * 8 > a->lo + a->n || (kind != H_TUPLE && kind != H_MAP && kind != H_FUN && kind != H_SUB_BITS))
        return b_false;
    if (kind == H_MAP && (arity & 3) != 0) { /* a large map: its leaves, node by node */
        u64 stack[64];
        u32 depth = 0;
        stack[depth++] = term;
        while (depth) {
            u64 node = stack[--depth], np = B_PTR(node);
            BeamArea *na = beam_area(w, np, 8);
            if (!na)
                continue;
            if (B_PRIMARY(node) == B_LIST) {
                if (beam_is(beam_in(na, np + 8), addr) || beam_is(beam_in(na, np), addr)) {
                    *by = Str8Copy(arena, beam_says(w, beam_in(na, np), 40));
                    return b_true;
                }
                continue;
            }
            u64 nh = beam_in(na, np), nk = (nh >> 2) & 15, from = nk == H_MAP && ((nh >> 6) & 3) != 1 ? 2 : 1;
            u64 nw = beam_size(&r, np, nh);
            for (u64 i = from; i < nw && depth < ArrayCount(stack); i++)
                stack[depth++] = beam_in(na, np + i * 8);
        }
        return b_false;
    }
    for (u64 i = 1; i < words; i++) {
        if (!beam_is(kind == H_SUB_BITS ? (beam_in(a, at + i * 8) & ~3ull) | B_BOXED : beam_in(a, at + i * 8), addr) ||
            (kind == H_SUB_BITS && i != 4) || (kind == H_FUN && i < 2) || (kind == H_MAP && i < 3))
            continue;
        if (kind == H_MAP && beam_get(w, B_PTR(beam_in(a, at + 16)) + 8 + (i - 3) * 8, &key))
            *by = Str8Copy(arena, IS_ATOM(key) ? beam_called(w->p, w->b, key) : beam_says(w, key, 40));
        else
            *by = Str8F(arena, "%llu", (unsigned long long)(kind == H_FUN ? i - 1 : i));
        return b_true;
    }
    return b_false;
}

/* A term is held by others of its own process alone, or by what that process stands on */
internal b32 beam_holders_see(void *ctx, BeamWalk *w, u64 proc, u8 const *ps) {
    BeamHolders *x = ctx;
    if (!beam_area(w, x->addr, 8))
        return b_false;
    for (u32 i = 0; i < w->nobjs; i++) {
        u64 term = w->objs[i];
        String8 by = { 0 };
        if (!beam_leads(w, x->arena, term, x->addr, &by))
            continue;
        HeapObject o = beam_object(w, x->arena, term, beam_type_of(w, term), b_false);
        beam_holder(x, o, (ObjectField){ .name = by, .to = x->addr });
    }
    /* its stack and its registers; its dictionary; its messages */
    Beam *b = w->b;
    if (ps) {
        String8 pid = beam_pid(b, x->arena, GetLE(ps, 8));
        u8 const *f = ps + b->heap;
        u64 stop = GetLE(ps + b->top + 8, 8), hend = GetLE(f + 8, 8), dict = GetLE(f + P_DICT, 8),
            args = GetLE(f + P_ARG_REG, 8);
        u8 *dh = dict ? Rt_ReadBytes(w->p, w->arena, dict, 24) : 0;
        struct {
            char const *what;
            u64 at, words;
        } const places[] = { { "the stack of", stop, (hend - stop) / 8 },
                             { "an argument of", args, args ? f[P_ARITY] : 0 },
                             { "the dictionary of", dict + 24, dh ? Min(GetLE(dh + 4, 4), 1ull << 20) : 0 } };
        for (u32 k = 0; k < ArrayCount(places); k++) {
            u8 *words = places[k].words && places[k].words < (1u << 27)
                            ? Rt_ReadBytes(w->p, w->arena, places[k].at, (u32)places[k].words * 8)
                            : 0;
            for (u64 i = 0; words && i < places[k].words; i++) {
                u64 v = GetLE(words + i * 8, 8);
                if (beam_is(v, x->addr)) {
                    beam_holder(x,
                                (HeapObject){ .addr = proc,
                                              .says = Str8F(x->arena, "%s %.*s", places[k].what, Str8Expand(pid)) },
                                (ObjectField){ 0 });
                    break;
                }
            }
        }
        for (u32 i = 0; i < w->nmsgs; i++)
            if (beam_is(w->msgs[i], x->addr))
                beam_holder(x,
                            (HeapObject){ .addr = proc,
                                          .says = Str8F(x->arena, "a message waiting for %.*s", Str8Expand(pid)) },
                            (ObjectField){ 0 });
    } else if (w->row_term == x->addr) {
        beam_holder(x, (HeapObject){ .addr = x->addr, .says = Str8Copy(x->arena, w->c->modules[w->module].name) },
                    (ObjectField){ 0 });
    }
    return b_true;
}

internal u32 beam_held_by(Proc *p, Chunk const *chunks, u32 n, Arena *arena, u64 addr, u32 max, HeapObject *out,
                          ObjectField *field_of) {
    Unused(chunks), Unused(n);
    Beam *b = beam_ctx(p);
    if (!b || !beam_layout_known(b) || !addr)
        return 0;
    BeamHolders x = { arena, addr, max, 0, out, field_of };
    Arena *work = ArenaAlloc(GB(8));
    beam_through(p, b, beam_census(p), work, arena, NONE_, NONE_, beam_holders_see, &x);
    ArenaRelease(work);
    return x.count;
}

internal Runtime const Runtime_Beam = {
    .name = "beam",
    .language = "Erlang",
    .moves = b_true,
    .read_max = 64,
    .walk = beam_walk,
    .describe = beam_describe,
    .region = beam_region,
    .lines_hint = beam_lines,
    .fields = beam_fields,
    .types = beam_types,
    .values = beam_values,
    .value_at = beam_value_at,
    .held_by = beam_held_by,
    .part = "the heaps of its processes; its tables and large binaries are told by type (g)",
};

HEAP_RUNTIME_EXPORT(Runtime_Beam);
