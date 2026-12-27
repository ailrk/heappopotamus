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
    B_PROC_READ = 1024,     /* bytes of a process read */
    B_TERMS_MAX = 64u << 20 /* bytes of a heap read at most, for its terms */
};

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
            u8 *hb = Rt_ReadBytes(p, t.arena, B_PTR(at), 16);
            if (hb && ((GetLE(hb, 8) >> 2) & 15) == H_HEAP_BITS && GetLE(hb + 8, 8) / 8 == (u64)len)
                at = B_PTR(at) + 16;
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
    for (u32 off = 0; pt && off + 48 <= 512; off += 8) {
        u64 max = GetLE(pt + off + 16, 8);
        if (max < 1024 || max > (1u << 27) || (max & (max - 1)) || GetLE(pt + off + 24, 8) != max - 1)
            continue;
        /* then how a number is spread: its masks, its shifts */
        u32 cl_mask = (u32)GetLE(pt + off + 32, 8), cli_mask = (u32)GetLE(pt + off + 40, 8);
        u32 cl_shift = (u32)GetLE(pt + off + 48, 4);
        if ((u64)(cl_mask + 1) * (cli_mask + 1) != max || cli_mask != (1u << cl_shift) - 1)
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

internal Chunk *beam_walk(Proc *p, Mappings maps, u32 allocator, Arena *arena, u32 *count) {
    Unused(maps);
    *count = 0;
    Beam *b = beam_ctx(p);
    if (!b || (b->tab_off < 0 && !beam_table(p, b, arena)))
        return 0;
    ArenaClear(b->walk_arena);
    b->heap_count = 0;
    b32 ok;
    u64 tab = Rt_ReadWord(p, b->ptab + (u64)b->tab_off, &ok);
    u64 max = ok ? Rt_ReadWord(p, b->ptab + (u64)b->tab_off + 16, &ok) : 0;
    max = Min(max, 1ull << 22);
    u8 *slots = ok && tab ? Rt_ReadBytes(p, arena, tab, (u32)(max * 8)) : 0;
    if (!slots)
        return 0;
    /* the processes, each read */
    u32 np = 0;
    u64 *procs = PushArrayNoZero(arena, u64, 1 << 16);
    for (u64 i = 0; i < max && np < (1u << 16); i++) {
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
    /* those that say their pid (a pid's tag, its slot) */
    u32 live = 0;
    for (u32 i = 0; i < np; i++) {
        u64 id = GetLE(ps[i], 8);
        if (got[i] == B_PROC_READ && (id & 15) == 3) {
            procs[live] = procs[i];
            ps[live++] = ps[i];
        }
    }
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
    if (at >= r->lo && at + 8 <= r->lo + r->n) {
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
        return 2 + (arity & 0xff); /* its entry, its free variables */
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
            OutF(o, "%.17g", d);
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
        u8 *buf = used && used <= (4u << 20) ? Rt_ReadBytes(p, arena, h->lo, (u32)used) : 0;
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
};

HEAP_RUNTIME_EXPORT(Runtime_Beam);
