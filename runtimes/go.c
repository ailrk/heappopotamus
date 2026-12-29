#define _GNU_SOURCE
#include "arch.h"
#include "heap_rt.h"
#include "read_threads.h"

#include <stdio.h>
#include <time.h>

/* ================================================================== */
/* Go                                                                  */
/* ================================================================== */

/*
 * Go maps its heap itself and frees by collecting: nothing to tap. Its heap is walked each look instead,
 * by its spans (runtime.mheap_.allspans): each span in use is a run of pages cut into objects of one size
 * (its size class), each object in use if its bit in the span's allocBits is set or it is before the
 * span's freeindex (handed out since the last sweep). Every object is a chunk.
 *
 * What an object is, Go says itself for most: an object past 512 bytes that holds pointers starts with
 * its type (a "malloc header", Go 1.22 on), a big one (a span of its own) has its type in its span
 * (largeType), and a type (internal/abi.Type) has its name, its kind, and a struct's fields by name, offset
 * and type, all in the program (runtime.types). Smaller objects carry no type: those are typed from the
 * program's debug info, by the pointers to them from its globals (heap_dwarf.c), when it has one.
 *
 * The layouts of the runtime's own structs (mspan, mheap) are from the program's debug info (compressed,
 * as Go writes it) when it has one; else Go 1.27's, each read checked.
 */

/* Go reserves its heap arenas (64 MB each) from one address up, which is another on each machine */
internal String8 go_mapping(Proc *p, Mapping const *m, Arena *arena) {
    Unused(arena);
    Unused(p);
    static struct {
        char const *machine;
        u64 from;
    } const begins[] = { { "x86-64", 0xc000000000 }, { "arm64", 0x4000000000 } }; /* (its src/runtime/malloc.go) */
    u64 from = 0;                                                                 /* (another machine: not known) */
    for (u32 i = 0; i < ArrayCount(begins); i++)
        if (Str8Match(Str8C(begins[i].machine), Str8C(Arch_Here()->name)))
            from = begins[i].from;
    if (from && !m->path.size && m->lo >= from && m->lo < from + (1ull << 40))
        return Str8Lit("Go heap arena");
    return Str8(0, 0);
}

/* ---- the runtime's layouts ---- */

enum {
    S_START,
    S_NPAGES,
    S_FREEINDEX,
    S_NELEMS,
    S_ALLOCBITS,
    S_ELEMSIZE,
    S_SPANCLASS,
    S_STATE,
    S_LARGETYPE,
    S_SWEEPGEN,
    S_MARKBITS,
    S_COUNT
};

enum {
    GO_PAGE = 8192,
    GO_MARKS = 64,
    GO_HEADER_MIN = 512, /* objects bigger than this, with pointers, start with their type */
    GO_SPAN_INUSE = 1,
    GO_SPAN_MANUAL = 2, /* a stack's, most of them */
    GO_TYPES_MAX = 1 << 16,
};

/* what a chunk is (Chunk.cls) */
enum {
    GO_SMALL = 1, /* small, no pointers */
    GO_SMALLP,    /* small, pointers: no type of its own */
    GO_HEADER,    /* starts with its type */
    GO_MEDIUM,    /* past 512 bytes, no pointers */
    GO_LARGE,     /* a span of its own, its type in it */
    GO_LARGE_NOSCAN,
};

/* a type, as internal/abi.Type says it (with its kind's own: a struct's fields, a pointer's element) */
typedef struct GoType GoType;
typedef struct {
    String8 name;
    u64 type; /* its abi.Type's address */
    u64 off;
} GoField;
/* a pointer in a type, wherever in it, and how to go on from it */
typedef enum {
    SLOT_POINTER,
    SLOT_SLICE,
    SLOT_STRING,
    SLOT_ANY,     /* an interface without methods: its value's type, then the value */
    SLOT_METHODS, /* one with some: its table, which has the type */
    SLOT_MAP,
    SLOT_CHAN,
    SLOT_FUNC,
    SLOT_UNSAFE, /* to what, nobody says */
} GoSlotKind;
typedef struct {
    u64 off;      /* of the word the collector follows: an interface's second */
    GoType *type; /* what a pointer or a slice leads to; a map's own */
    u8 kind;
} GoSlot;
struct GoType {
    u64 addr, size, ptrbytes;
    u8 kind, tflag;
    String8 name;
    u64 elem;        /* a pointer's, a slice's, an array's, a channel's element type; a map's value */
    u64 key, group;  /* a map's: its key, and the 8 entries its memory is made of (Go 1.24 on) */
    u64 len;         /* an array's; an interface's methods */
    b32 direct;      /* in an interface it is the pointer itself, and not a pointer to it */
    String8 package; /* its whole path; empty: it has no name of its own ([]int), or is Go's */
    GoSlot *slots;
    u32 slot_count;
    b32 flat;                   /* slots are made */
    b32 cut;                    /* and are not all: it has too many */
    u32 counted[8], counted_in; /* by GoWhat: its place among what is counted, in the count of that number */
    GoField *fields;
    u32 field_count;
};

typedef struct GoCount GoCount;
typedef struct GoKnown GoKnown;
typedef struct {
    b32 ok;
    GoCount *going; /* a count that isn't whole yet */
    GoKnown *known; /* what the last one found: single objects are looked up in it */
    i64 stack_lo, stack_hi, stack_at, status, syscall_at, goid; /* in runtime.g */
    String8 program;
    u64 mheap;
    i64 allspans, sweepgen; /* in mheap */
    u32 walk_gen;           /* the collections there had been when it was walked (counted by two), or GO_NO_GEN */
    u32 span_size;
    i64 off[S_COUNT];
    u32 width[S_COUNT];
    u64 types, etypes; /* where type names are (runtime.types .. runtime.etypes) */
    /* the types read: by address */
    RtCache type_at; /* address -> index + 1 in types_read */
    GoType *types_read;
    u32 type_count;
    /* the big objects of the last walk, with their spans' types: sorted by address */
    Arena *walk_arena;
    u64 *large_addr, *large_type;
    u32 large_count;
    u64 slots_free, stacks; /* of the last walk: bytes of spans no object is in, and of spans that are stacks */
    u16 class_size[68];     /* the sizes objects come in; [0] is 0 */
    String8 own;            /* the program's module */
    DwGlobals vars;         /* its variables and their types, by its debug info */
    u32 vars_known;         /* so many of the types are among ours */
    b32 vars_asked;
    u32 sync_branch, sync_entry; /* a sync.Map's nodes, among our types, and 1 */
    u32 counts;                  /* how often it was counted by type */
    u8 greentea;                 /* its collector has marks at the end of a span of small objects (1.26 on) */
} Go;

internal char const *const go_span_members[S_COUNT] = { "startAddr", "npages",   "freeindex", "nelems",
                                                        "allocBits", "elemsize", "spanclass", "state.s",
                                                        "largeType", "sweepgen", "gcmarkBits" };

/* what is known of the program's runtime, read the first time (maps: its mappings, if at hand) */
internal Go *go_ctx(Proc *p, Mappings const *have, Arena *arena) {
    b32 fresh;
    Go *g = Rt_Kept(p, "go", sizeof(Go), &fresh);
    if (!fresh)
        return g->ok ? g : 0;
    Mappings maps = have ? *have : Proc_Maps(p, arena);
    Arena *a = Rt_KeptArena(p);
    g->mheap = Proc_SymbolAddress(p, Str8Lit("runtime.mheap_"));
    g->types = Proc_SymbolAddress(p, Str8Lit("runtime.types"));
    g->etypes = Proc_SymbolAddress(p, Str8Lit("runtime.etypes"));
    u64 vaddr = 0;
    if (!g->mheap || !Proc_FileAddress(p, maps, g->mheap, &g->program, &vaddr))
        return 0;
    g->program = Str8Copy(a, g->program);
    /* Go 1.27's, unless its debug info says otherwise */
    static i64 const def_off[S_COUNT] = { 24, 32, 48, 50, 64, 104, 98, 99, 152, 88, 72 };
    static u32 const def_width[S_COUNT] = { 8, 8, 2, 2, 8, 8, 1, 1, 8, 4, 8 };
    g->span_size = 160;
    g->allspans = 65864;
    g->sweepgen = 65856;
    MemCopy(g->off, def_off, sizeof(def_off));
    MemCopy(g->width, def_width, sizeof(def_width));
    i64 off[S_COUNT];
    u32 width[S_COUNT];
    u64 size = Dwarf_Layout(p, g->program, Str8Lit("runtime.mspan"), go_span_members, S_COUNT, off, width);
    b32 all = size > 0;
    for (u32 i = 0; i < S_COUNT && all; i++)
        all = off[i] >= 0 && width[i] >= 1 && width[i] <= 8;
    if (!all) /* largeType came in 1.22: before it, no big objects' types */
        all = size > 0 && off[S_LARGETYPE] < 0 && (off[S_LARGETYPE] = 0, width[S_LARGETYPE] = 0, b_true);
    if (all) {
        g->span_size = (u32)size;
        MemCopy(g->off, off, sizeof(off));
        MemCopy(g->width, width, sizeof(width));
        char const *heap_members[2] = { "allspans", "sweepgen" };
        i64 hoff[2];
        u32 hw[2];
        if (Dwarf_Layout(p, g->program, Str8Lit("runtime.mheap"), heap_members, 2, hoff, hw) && hoff[0] >= 0) {
            g->allspans = hoff[0];
            g->sweepgen = hoff[1];
        }
    }
    g->type_at = Rt_CacheMake(a, GO_TYPES_MAX * 2);
    g->types_read = PushArray(a, GoType, GO_TYPES_MAX);
    g->walk_arena = ArenaAlloc(GB(1));
    g->ok = b_true;
    return g;
}

internal u64 go_field(Go *g, u8 const *span, u32 which) {
    return g->width[which] ? GetLE(span + g->off[which], g->width[which]) : 0;
}

/* ---- types (internal/abi.Type: Size_ 0, PtrBytes 8, Hash 16, TFlag 20, Kind_ 23, Str 40) ---- */

enum {
    K_BOOL = 1,
    K_INT,
    K_INT8,
    K_INT16,
    K_INT32,
    K_INT64,
    K_UINT,
    K_UINT8,
    K_UINT16,
    K_UINT32,
    K_UINT64,
    K_UINTPTR,
    K_FLOAT32,
    K_FLOAT64,
    K_COMPLEX64,
    K_COMPLEX128,
    K_ARRAY,
    K_CHAN,
    K_FUNC,
    K_INTERFACE,
    K_MAP,
    K_POINTER,
    K_SLICE,
    K_STRING,
    K_STRUCT,
    K_UNSAFEPTR,
};

/* a name as Go writes them (a byte of flags, its length in varint, its bytes) */
internal String8 go_name(Proc *p, Arena *arena, u64 at) {
    u8 *h = at ? Rt_ReadBytes(p, arena, at, 4) : 0;
    if (!h)
        return Str8(0, 0);
    u64 len = 0;
    u32 i = 1;
    for (u32 shift = 0; i < 4; i++, shift += 7) {
        len |= (u64)(h[i] & 0x7f) << shift;
        if (!(h[i] & 0x80))
            break;
    }
    if (i == 4 || len > 512)
        return Str8(0, 0);
    u8 *s = len ? Rt_ReadBytes(p, arena, at + i + 1, (u32)len) : 0;
    return s ? Str8(s, len) : Str8(0, 0);
}

internal GoType *go_type(Proc *p, Go *g, u64 addr) {
    if (!addr || (addr & 7))
        return 0;
    b32 found;
    u64 *slot = Rt_CacheSlot(&g->type_at, addr, &found);
    if (found && slot)
        return *slot ? &g->types_read[*slot - 1] : 0;
    if (!slot || g->type_count >= GO_TYPES_MAX)
        return 0;
    *slot = 0;
    Arena *a = Rt_KeptArena(p);
    ArenaTemp t = ScratchGet(&a, 1);
    u8 *b = Rt_ReadBytes(p, t.arena, addr, 80);
    GoType ty = { 0 };
    if (b) {
        ty.addr = addr;
        ty.size = GetLE(b, 8);
        ty.ptrbytes = GetLE(b + 8, 8);
        ty.tflag = b[20];
        ty.kind = b[23] & 0x1f;
        ty.direct = (b[20] & (1 << 5)) || (b[23] & (1 << 5)); /* (before 1.26 in the one, since then in the other) */
        i32 str = (i32)GetLE(b + 40, 4);
        if (g->types && str > 0 && g->types + (u64)str < g->etypes) {
            String8 name = go_name(p, t.arena, g->types + (u64)str);
            if (name.size && (ty.tflag & 2)) /* TFlagExtraStar: the name is of its pointer, "*T" */
                name = Str8Skip(name, 1);
            ty.name = Str8Copy(a, name);
        }
        switch (ty.kind) {
        case K_POINTER:
        case K_SLICE:
        case K_CHAN:
            ty.elem = GetLE(b + 48, 8);
            break;
        case K_MAP:
            ty.key = GetLE(b + 48, 8);
            ty.elem = GetLE(b + 56, 8);
            ty.group = GetLE(b + 64, 8);
            break;
        case K_INTERFACE:
            ty.len = GetLE(b + 64, 8);
            break;
        case K_ARRAY:
            ty.elem = GetLE(b + 48, 8);
            ty.len = GetLE(b + 64, 8);
            break;
        case K_STRUCT: {
            u64 fa = GetLE(b + 56, 8), fn = GetLE(b + 64, 8);
            u8 *fb = fn && fn < 4096 ? Rt_ReadBytes(p, t.arena, fa, (u32)(fn * 24)) : 0;
            if (fb) {
                ty.fields = PushArray(a, GoField, fn);
                for (u64 k = 0; k < fn; k++) {
                    GoField *f = &ty.fields[ty.field_count++];
                    f->name = Str8Copy(a, go_name(p, t.arena, GetLE(fb + k * 24, 8)));
                    f->type = GetLE(fb + k * 24 + 8, 8);
                    f->off = GetLE(fb + k * 24 + 16, 8);
                }
            }
            break;
        }
        }
        if (ty.tflag & 1) { /* TFlagUncommon: behind what its kind has, its package first */
            u32 const own[] = { [K_ARRAY] = 72,   [K_CHAN] = 64,  [K_FUNC] = 56,   [K_INTERFACE] = 80, [K_MAP] = 104,
                                [K_POINTER] = 56, [K_SLICE] = 56, [K_STRUCT] = 80, [K_UNSAFEPTR] = 48 };
            u32 at = ty.kind < ArrayCount(own) && own[ty.kind] ? own[ty.kind] : 48;
            u8 *u = Rt_ReadBytes(p, t.arena, addr + at, 4);
            i32 off = u ? (i32)GetLE(u, 4) : 0;
            if (off > 0 && g->types + (u64)off < g->etypes)
                ty.package = Str8Copy(a, go_name(p, t.arena, g->types + (u64)off));
        }
    }
    ScratchRelease(t);
    /* a type has a kind, a name, and is no bigger than an object can be */
    if (!ty.kind || !ty.name.size || ty.size > (1ull << 40) || ty.ptrbytes > ty.size)
        return 0;
    g->types_read[g->type_count] = ty;
    *slot = ++g->type_count;
    return &g->types_read[*slot - 1];
}

/* ---- the walk ---- */

typedef struct {
    u64 start, npages, elemsize, nelems, freeindex, bits, large;
    u64 at;   /* where it was read */
    u8 *used; /* by object, a bit: is it in use? */
    b32 unswept;
    u8 spanclass;
} GoSpan;

internal int go_span_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = ((GoSpan const *)a)->start, y = ((GoSpan const *)b)->start;
    return x < y ? -1 : x > y;
}

/* is what was read of it now still the span it was? */
internal b32 go_is_span(Go *g, u8 const *s, GoSpan const *was) {
    return go_field(g, s, S_STATE) == GO_SPAN_INUSE && go_field(g, s, S_START) == was->start &&
           go_field(g, s, S_NPAGES) == was->npages && go_field(g, s, S_ELEMSIZE) == was->elemsize &&
           (u8)go_field(g, s, S_SPANCLASS) == was->spanclass;
}

#define GO_NO_GEN 0xffffffffu /* not known */

/* how many collections there were, counted by two */
internal u32 go_gen(Proc *p, Go const *g) {
    b32 ok = b_false;
    u32 gen = g->sweepgen >= 0 ? (u32)Rt_ReadWord(p, g->mheap + (u64)g->sweepgen, &ok) : 0;
    return ok ? gen : GO_NO_GEN;
}

enum {
    GO_BATCH = 4096
};

/* many small pieces, of which most lie close to one another: read by what they lie in, as each piece by itself takes the
 * system as long as a page. A program that collects hundreds of times a second leaves no time for that */
typedef struct {
    u64 src;
    u32 which;
} GoPiece;

internal int go_piece_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = ((GoPiece const *)a)->src, y = ((GoPiece const *)b)->src;
    return x < y ? -1 : x > y;
}

internal void go_read_near(Proc *p, u64 const *src, u8 *const *dst, u32 const *want, u32 *got, u32 n) {
    enum {
        GAP = 1024,
        RUN = KB(64)
    };
    ArenaTemp t = ScratchGet(0, 0);
    GoPiece *by = PushArrayNoZero(t.arena, GoPiece, n + 1);
    u64 *from = PushArrayNoZero(t.arena, u64, n + 1);
    u8 **to = PushArrayNoZero(t.arena, u8 *, n + 1);
    u32 *len = PushArrayNoZero(t.arena, u32, n + 1), *came = PushArray(t.arena, u32, n + 1),
        *in = PushArrayNoZero(t.arena, u32, n + 1), count = 0, runs = 0;
    for (u32 i = 0; i < n; i++) {
        got[i] = 0;
        if (want[i])
            by[count++] = (GoPiece){ src[i], i };
    }
    Sort(by, count, sizeof(GoPiece), go_piece_cmp, 0);
    for (u32 i = 0; i < count; i++) {
        u64 at = by[i].src, end = at + want[by[i].which];
        if (runs && at <= from[runs - 1] + len[runs - 1] + GAP && end - from[runs - 1] <= RUN) {
            len[runs - 1] = (u32)Max((u64)len[runs - 1], end - from[runs - 1]);
        } else {
            from[runs] = at;
            len[runs++] = (u32)(end - at);
        }
        in[i] = runs - 1;
    }
    for (u32 i = 0; i < runs; i++)
        to[i] = PushArrayNoZero(t.arena, u8, len[i]);
    read_threads(p, from, to, len, came, runs);
    for (u32 i = 0; i < count; i++) {
        u32 w = by[i].which, off = (u32)(by[i].src - from[in[i]]);
        got[w] = off < came[in[i]] ? Min(want[w], came[in[i]] - off) : 0;
        MemCopy(dst[w], to[in[i]] + off, got[w]);
    }
    ScratchRelease(t);
}

/* the spans at so many addresses (GO_BATCH at most), into buf one after another; ok: 0 of one that can't be read. One that
 * is being swept just now is of two halves: it is read again */
internal void go_spans_at(Proc *p, Go *g, u64 const *at, u32 n, u32 gen, u8 *buf, b32 *ok) {
    enum {
        AGAIN = 20
    };
    ArenaTemp t = ScratchGet(0, 0);
    u64 *src = PushArrayNoZero(t.arena, u64, n + 1);
    u8 **dst = PushArrayNoZero(t.arena, u8 *, n + 1);
    u32 *want = PushArrayNoZero(t.arena, u32, n + 1), *got = PushArrayNoZero(t.arena, u32, n + 1),
        *which = PushArrayNoZero(t.arena, u32, n + 1), left = 0;
    for (u32 i = 0; i < n; i++) {
        ok[i] = b_false;
        if (at[i])
            which[left++] = i;
    }
    for (u32 turn = 0; turn < AGAIN && left; turn++) {
        for (u32 i = 0; i < left; i++) {
            src[i] = at[which[i]];
            dst[i] = buf + (u64)which[i] * g->span_size;
            want[i] = g->span_size;
            got[i] = 0;
        }
        go_read_near(p, src, dst, want, got, left);
        u32 again = 0;
        for (u32 i = 0; i < left; i++) {
            ok[which[i]] = got[i] == want[i];
            if (ok[which[i]] && gen != GO_NO_GEN && go_field(g, dst[i], S_STATE) == GO_SPAN_INUSE &&
                gen - (u32)go_field(g, dst[i], S_SWEEPGEN) == 1)
                which[again++] = which[i];
        }
        left = again;
    }
    ScratchRelease(t);
}

/* What each of these spans (GO_BATCH at most) says is in use, by their `bits`: of one that isn't swept yet what the
 * collection marked. Go 1.26's collector marks small objects at the end of their page, and a sweep moves that to the other
 * marks: so these are read first */
internal void go_bits_read(Proc *p, GoSpan const *spans, u32 n, u8 *const *out) {
    ArenaTemp t = ScratchGet(0, 0);
    u8 *marks = PushArray(t.arena, u8, (u64)n * GO_MARKS);
    u64 *src = PushArrayNoZero(t.arena, u64, n + 1);
    u8 **dst = PushArrayNoZero(t.arena, u8 *, n + 1);
    u32 *want = PushArrayNoZero(t.arena, u32, n + 1), *got = PushArrayNoZero(t.arena, u32, n + 1);
    for (u32 j = 0; j < n; j++) {
        GoSpan const *sp = &spans[j];
        src[j] = sp->start + GO_PAGE - GO_MARKS;
        dst[j] = marks + (u64)j * GO_MARKS;
        want[j] = sp->unswept && sp->npages == 1 && sp->elemsize >= 16 && sp->elemsize <= GO_HEADER_MIN ? GO_MARKS : 0;
        got[j] = 0;
    }
    read_threads(p, src, dst, want, got, n);
    for (u32 j = 0; j < n; j++) /* (its last byte is the span's class, where there are such) */
        if (got[j] != GO_MARKS || marks[(u64)j * GO_MARKS + GO_MARKS - 1] != spans[j].spanclass)
            MemZero(marks + (u64)j * GO_MARKS, GO_MARKS);
    for (u32 j = 0; j < n; j++) {
        src[j] = spans[j].bits;
        dst[j] = out[j];
        want[j] = (u32)((spans[j].nelems + 7) / 8);
        got[j] = 0;
    }
    go_read_near(p, src, dst, want, got, n);
    for (u32 j = 0; j < n; j++) {
        if (got[j] < want[j])
            MemZero(out[j] + got[j], want[j] - got[j]);
        for (u32 k = 0; k < Min(want[j], (u32)GO_MARKS - 1); k++)
            out[j][k] |= marks[(u64)j * GO_MARKS + k];
    }
    ScratchRelease(t);
}

/* A collection is over, and this span isn't swept yet: its bits are still those of before, and much of what they say is in
 * use is dead, with what it points to given out again elsewhere. What lives the collection has marked */
internal b32 go_is_unswept(Go *g, u8 const *s, u32 gen) {
    u32 behind = gen - (u32)go_field(g, s, S_SWEEPGEN);
    return gen != GO_NO_GEN && (behind == 2 || behind == 1 || behind == ~0u);
}

/* the spans in use, by address, and what in each is */
internal GoSpan *go_spans(Proc *p, Go *g, Arena *arena, u32 *count) {
    *count = 0;
    g->stacks = 0;
    b32 ok;
    u64 list = Rt_ReadWord(p, g->mheap + (u64)g->allspans, &ok);
    u64 nspans = ok ? Rt_ReadWord(p, g->mheap + (u64)g->allspans + 8, &ok) : 0;
    u32 gen = go_gen(p, g);
    if (!ok || !list || nspans > (1u << 22) || (gen == GO_NO_GEN && g->sweepgen >= 0))
        return 0;
    g->walk_gen = gen;
    u8 *ptrs = Rt_ReadBytes(p, arena, list, (u32)(nspans * 8));
    if (!ptrs)
        return 0;
    /* read a batch at a time */
    GoSpan *spans = PushArrayNoZero(arena, GoSpan, nspans + 1);
    u32 nuse = 0;
    u8 *buf = PushArrayNoZero(arena, u8, (u64)GO_BATCH * g->span_size);
    u64 *src = PushArrayNoZero(arena, u64, GO_BATCH);
    b32 *there = PushArrayNoZero(arena, b32, GO_BATCH);
    for (u64 at = 0; at < nspans; at += GO_BATCH) {
        u32 k = (u32)Min((u64)GO_BATCH, nspans - at);
        for (u32 j = 0; j < k; j++)
            src[j] = GetLE(ptrs + (at + j) * 8, 8);
        go_spans_at(p, g, src, k, gen, buf, there);
        for (u32 j = 0; j < k; j++) {
            u8 const *s = buf + (u64)j * g->span_size;
            u64 state = there[j] ? go_field(g, s, S_STATE) : 0;
            if (state == GO_SPAN_MANUAL)
                g->stacks += go_field(g, s, S_NPAGES) * GO_PAGE;
            if (state != GO_SPAN_INUSE)
                continue;
            GoSpan sp = { .start = go_field(g, s, S_START),
                          .npages = go_field(g, s, S_NPAGES),
                          .elemsize = go_field(g, s, S_ELEMSIZE),
                          .nelems = go_field(g, s, S_NELEMS),
                          .freeindex = go_field(g, s, S_FREEINDEX),
                          .bits = go_field(g, s, S_ALLOCBITS),
                          .large = go_field(g, s, S_LARGETYPE),
                          .at = src[j],
                          .unswept = go_is_unswept(g, s, gen),
                          .spanclass = (u8)go_field(g, s, S_SPANCLASS) };
            if (sp.unswept) {
                sp.bits = go_field(g, s, S_MARKBITS);
                sp.freeindex = 0;
            }
            /* checked: a span's objects fit in its pages, its pages are where they are said to be */
            if (!sp.start || (sp.start & (GO_PAGE - 1)) || !sp.npages || sp.npages > (1u << 20) || !sp.elemsize ||
                !sp.nelems || sp.nelems * sp.elemsize > sp.npages * GO_PAGE || sp.freeindex > sp.nelems || !sp.bits ||
                sp.nelems > GO_PAGE)
                continue;
            spans[nuse++] = sp;
        }
    }
    /* what in them is in use: soon after, as a collection frees and marks anew */
    for (u32 at = 0; at < nuse; at += GO_BATCH) {
        u32 k = Min((u32)GO_BATCH, nuse - at);
        u8 **out = PushArrayNoZero(arena, u8 *, k);
        for (u32 j = 0; j < k; j++)
            out[j] = spans[at + j].used = PushArrayNoZero(arena, u8, (spans[at + j].nelems + 7) / 8);
        go_bits_read(p, spans + at, k, out);
        for (u32 j = 0; j < k; j++)
            for (u64 i = 0; i < spans[at + j].freeindex; i++)
                out[j][i / 8] |= (u8)(1u << (i % 8));
    }
    /* by address, so their objects are too (the map wants them so) */
    Sort(spans, nuse, sizeof(GoSpan), go_span_cmp, 0);
    /* they are read while the program takes them back and hands them out anew, so two may lie over each other, of which one
     * is no more. Those are read once more: the one that is still in use there stays */
    u64 end = 0;
    u32 *over = PushArrayNoZero(arena, u32, nuse + 1), overs = 0;
    for (u32 i = 0; i < nuse; i++) {
        u64 to = spans[i].start + spans[i].npages * GO_PAGE;
        if (spans[i].start < end || (i + 1 < nuse && spans[i + 1].start < to))
            over[overs++] = i;
        end = Max(end, to);
    }
    for (u32 at = 0; at < overs; at += GO_BATCH) {
        u32 k = Min((u32)GO_BATCH, overs - at);
        for (u32 j = 0; j < k; j++)
            src[j] = spans[over[at + j]].at;
        go_spans_at(p, g, src, k, gen, buf, there);
        for (u32 j = 0; j < k; j++)
            if (!there[j] || !go_is_span(g, buf + (u64)j * g->span_size, &spans[over[at + j]]))
                spans[over[at + j]].npages = 0;
    }
    u32 apart = 0;
    end = 0;
    for (u32 i = 0; i < nuse; i++) {
        if (!spans[i].npages || spans[i].start < end) /* (both still are: it is another moment by now) */
            continue;
        end = spans[i].start + spans[i].npages * GO_PAGE;
        spans[apart++] = spans[i];
    }
    *count = apart;
    return spans;
}

internal u16 go_class(GoSpan const *sp) {
    b32 noscan = sp->spanclass & 1, large = (sp->spanclass >> 1) == 0;
    return large                          ? (noscan ? GO_LARGE_NOSCAN : GO_LARGE)
           : sp->elemsize > GO_HEADER_MIN ? (noscan ? GO_MEDIUM : GO_HEADER)
                                          : (noscan ? GO_SMALL : GO_SMALLP);
}

/* their objects in use, by address */
internal Chunk *go_objects(Go *g, GoSpan const *spans, u32 nuse, u32 allocator, Arena *arena, u32 *count) {
    ArenaClear(g->walk_arena);
    g->large_count = 0;
    g->slots_free = 0;
    RtChunks out = { 0 };
    u64 *large_addr = PushArrayNoZero(g->walk_arena, u64, nuse + 1),
        *large_type = PushArrayNoZero(g->walk_arena, u64, nuse + 1);
    for (u32 at = 0; at < nuse; at++) {
        GoSpan const *sp = &spans[at];
        u16 cls = go_class(sp);
        if (cls == GO_LARGE && sp->large) {
            large_addr[g->large_count] = sp->start;
            large_type[g->large_count++] = sp->large;
        }
        g->slots_free += sp->npages * GO_PAGE;
        for (u64 i = 0; i < sp->nelems; i++) {
            if (!(sp->used[i / 8] >> (i % 8) & 1))
                continue;
            g->slots_free -= sp->elemsize;
            Rt_ChunkAdd(&out, arena,
                        (Chunk){ sp->start + i * sp->elemsize, sp->elemsize, BORN_BEFORE, 0, (u16)allocator, cls, 0 });
        }
    }
    /* the big objects, by address as their spans are: for their types */
    g->large_addr = large_addr;
    g->large_type = large_type;
    *count = out.count;
    return out.items;
}

internal Chunk *go_walk(Proc *p, Mappings maps, u32 allocator, Arena *arena, u32 *count) {
    *count = 0;
    Go *g = go_ctx(p, &maps, arena);
    u32 n = 0;
    GoSpan *spans = g ? go_spans(p, g, arena, &n) : 0;
    return spans ? go_objects(g, spans, n, allocator, arena, count) : 0;
}

internal String8 go_region(u32 cls, Arena *arena, String8 *name) {
    Unused(arena);
    switch (cls) {
    case GO_SMALL:
    case GO_SMALLP:
        *name = Str8Lit("Go heap: small objects (512 B or less)");
        return Str8Lit("small");
    case GO_HEADER:
    case GO_MEDIUM:
        *name = Str8Lit("Go heap: objects past 512 B");
        return Str8Lit("medium");
    }
    *name = Str8Lit("Go heap: big objects (a span each)");
    return Str8Lit("large");
}

/* the type of an object, and where its data starts; 0 if it carries none */
internal GoType *go_type_of(Proc *p, Go *g, Chunk const *c, u8 const *bytes, u32 got, u64 *data) {
    *data = 0;
    u32 cls = c->cls;
    if (cls == GO_HEADER) {
        *data = 8;
        u64 t = bytes && got >= 8 ? GetLE(bytes, 8) : 0;
        if (!bytes) {
            b32 ok;
            t = Rt_ReadWord(p, c->addr, &ok);
        }
        return go_type(p, g, t);
    }
    if (cls == GO_LARGE) {
        u32 lo = Rt_LowerBound(g->large_addr, g->large_count, c->addr);
        return lo < g->large_count && g->large_addr[lo] == c->addr ? go_type(p, g, g->large_type[lo]) : 0;
    }
    return 0;
}

/* "main.Person", or "[]main.Person (12 places)" for more than one */
internal String8 go_type_text(Arena *arena, GoType *t, u64 room) {
    u64 n = t->size ? room / t->size : 0;
    return n > 1 ? Str8F(arena, "[]%.*s (%llu places)", Str8Expand(t->name), (unsigned long long)n) : t->name;
}

internal void go_describe(Proc *p, Chunk const *chunks, u8 *const *bytes, u32 const *got, u32 n, Arena *arena,
                          Described *out) {
    Go *g = go_ctx(p, 0, arena);
    for (u32 i = 0; i < n; i++) {
        Chunk const *c = &chunks[i];
        u64 data;
        GoType *t = g ? go_type_of(p, g, c, bytes[i], got[i], &data) : 0;
        if (t)
            out[i].kind = go_type_text(arena, t, c->size - data);
        else if (c->cls == GO_SMALL || c->cls == GO_MEDIUM || c->cls == GO_LARGE_NOSCAN)
            out[i].kind = Str8Lit("no pointers");
        else
            out[i].kind = Str8Lit("pointers, no type said");
    }
}

/* ---- fields ---- */

typedef struct {
    Proc *p;
    Go *g;
    Arena *arena;
    RtFields *f;
    PageView const *pg;
} GoEmit;

/* a string's text (its bytes read), as a note says it */
internal String8 go_string_text(GoEmit *e, u64 ptr, u64 len) {
    u32 want = (u32)Min(len, 80ull);
    u8 *s = ptr && want ? Rt_ReadBytes(e->p, e->arena, ptr, want) : 0;
    if (!s)
        return len ? Str8Lit("?") : Str8Lit("");
    return Str8F(e->arena, "%.*s%s", Str8Expand(Rt_Text(e->arena, s, want, want)), len > want ? "..." : "");
}

internal void go_emit(GoEmit *e, GoType *t, u64 off, String8 path, u32 depth) {
    PageView const *pg = e->pg;
    if (!t || depth > 8 || off >= pg->to || (t->size && off + t->size <= pg->from))
        return;
    u8 const *b = Rt_PageHas(pg, off, Max(t->size, 1ull)) ? Rt_PageAt(pg, off) : 0;
    Arena *a = e->arena;
    switch (t->kind) {
    case K_STRUCT:
        for (u32 k = 0; k < t->field_count; k++) {
            GoField *f = &t->fields[k];
            go_emit(e, go_type(e->p, e->g, f->type), off + f->off,
                    Str8F(a, "%.*s.%.*s", Str8Expand(path), Str8Expand(f->name)), depth + 1);
        }
        return;
    case K_ARRAY: {
        GoType *el = go_type(e->p, e->g, t->elem);
        if (!el || !el->size)
            return;
        u64 first = off < pg->from ? (pg->from - off) / el->size : 0;
        for (u64 i = first; i < t->len && off + i * el->size < pg->to && i < first + 4096; i++)
            go_emit(e, el, off + i * el->size, Str8F(a, "%.*s[%llu]", Str8Expand(path), (unsigned long long)i),
                    depth + 1);
        return;
    }
    }
    if (!b)
        return;
    switch (t->kind) {
    case K_STRING: {
        u64 ptr = GetLE(b, 8), len = GetLE(b + 8, 8);
        Rt_FieldAdd(e->f, a, off, 16,
                    Str8F(a, "%.*s = \"%.*s\" (string, %llu bytes)", Str8Expand(path),
                          Str8Expand(go_string_text(e, ptr, len)), (unsigned long long)len),
                    0);
        return;
    }
    case K_SLICE:
        Rt_FieldAdd(e->f, a, off, 8,
                    Str8F(a, "%.*s (%.*s, len %llu, cap %llu) ->", Str8Expand(path), Str8Expand(t->name),
                          (unsigned long long)GetLE(b + 8, 8), (unsigned long long)GetLE(b + 16, 8)),
                    0);
        Rt_FieldAdd(e->f, a, off + 8, 8,
                    Str8F(a, "%.*s: len %llu", Str8Expand(path), (unsigned long long)GetLE(b + 8, 8)), 0);
        Rt_FieldAdd(e->f, a, off + 16, 8,
                    Str8F(a, "%.*s: cap %llu", Str8Expand(path), (unsigned long long)GetLE(b + 16, 8)), 0);
        return;
    case K_INTERFACE: {
        /* its type (an empty interface's) or its itab, then its value */
        GoType *dyn = go_type(e->p, e->g, GetLE(b, 8));
        Rt_FieldAdd(e->f, a, off, 8,
                    dyn ? Str8F(a, "%.*s: holds a %.*s", Str8Expand(path), Str8Expand(dyn->name))
                        : Str8F(a, "%.*s (%.*s): its type's table ->", Str8Expand(path), Str8Expand(t->name)),
                    0);
        Rt_FieldAdd(e->f, a, off + 8, 8, Str8F(a, "%.*s: value ->", Str8Expand(path)), 0);
        return;
    }
    case K_POINTER:
    case K_MAP:
    case K_CHAN:
    case K_FUNC:
    case K_UNSAFEPTR:
        Rt_FieldAdd(e->f, a, off, 8,
                    Str8Match(path, t->name) ? Str8F(a, "%.*s ->", Str8Expand(path))
                                             : Str8F(a, "%.*s (%.*s) ->", Str8Expand(path), Str8Expand(t->name)),
                    0);
        return;
    case K_BOOL:
        Rt_FieldAdd(e->f, a, off, 1, Str8F(a, "%.*s = %s", Str8Expand(path), b[0] ? "true" : "false"), 0);
        return;
    case K_FLOAT32: {
        u32 raw = (u32)GetLE(b, 4);
        f32 v;
        MemCopy(&v, &raw, 4);
        Rt_FieldAdd(e->f, a, off, 4, Str8F(a, "%.*s = %.*s", Str8Expand(path), Str8Expand(Rt_Real(a, v, 4))), 0);
        return;
    }
    case K_FLOAT64: {
        u64 raw = GetLE(b, 8);
        f64 v;
        MemCopy(&v, &raw, 8);
        Rt_FieldAdd(e->f, a, off, 8, Str8F(a, "%.*s = %.*s", Str8Expand(path), Str8Expand(Rt_Real(a, v, 8))), 0);
        return;
    }
    }
    if (t->kind >= K_INT && t->kind <= K_UINTPTR && t->size >= 1 && t->size <= 8) {
        u64 raw = GetLE(b, (u32)t->size);
        b32 is_signed = t->kind <= K_INT64;
        String8 v = is_signed ? Str8F(a, "%lld", (long long)((i64)(raw << (64 - t->size * 8)) >> (64 - t->size * 8)))
                              : Str8F(a, "%llu", (unsigned long long)raw);
        String8 named = Str8Match(t->name, Str8Lit("int")) || Str8Match(t->name, Str8Lit("uint8")) || t->name.size <= 7
                            ? Str8(0, 0)
                            : Str8F(a, " (%.*s)", Str8Expand(t->name));
        Rt_FieldAdd(e->f, a, off, (u32)t->size,
                    Str8F(a, "%.*s = %.*s%.*s", Str8Expand(path), Str8Expand(v), Str8Expand(named)), 0);
    }
}

internal u32 go_fields(Proc *p, Chunk const *c, PageView const *page, Arena *arena, ChunkField **out) {
    Go *g = go_ctx(p, 0, arena);
    if (!g)
        return 0;
    u64 data;
    b32 whole = page->base == 0;
    GoType *t = go_type_of(p, g, c, whole ? page->bytes : 0, whole ? page->got : 0, &data);
    if (!t || !t->size)
        return 0; /* no type of its own: its debug info's, if it has one */
    RtFields f = { 0 };
    if (data && whole && page->from < data)
        Rt_FieldAdd(&f, arena, 0, 8, Str8F(arena, "type header: %.*s", Str8Expand(t->name)), 0);
    GoEmit e = { p, g, arena, &f, page };
    /* as many as fit: one, or a slice's backing array */
    u64 n = (c->size - data) / t->size;
    u64 first = page->from > data ? (page->from - data) / t->size : 0;
    for (u64 i = first; i < n && data + i * t->size < page->to && i < first + 4096; i++)
        go_emit(&e, t, data + i * t->size, n > 1 ? Str8F(arena, "[%llu]", (unsigned long long)i) : t->name, 0);
    *out = f.items;
    return f.count;
}

/* ---- the heap by type ---- */

/*
 * One object in a hundred says its type; the rest is told by what points to it. From an object whose type is known each of
 * its pointers says what it leads to: a pointer and a slice by their type, an interface by the type it has beside the
 * value, a map by the type of its entries, a channel likewise, a closure by its function. So types are carried on, from
 * object to object.
 *
 * None is believed unseen: the object must be of the size the allocator gives such a type, with pointers where the
 * collector has them (a bit for each word, at the end of the span). A pointer into the middle of something says nothing of
 * the whole, but what is there is followed all the same. What is left is `unread`.
 */

enum {
    GO_TINY_BLOCK = 16,
    GO_SLOTS_MOST = 1 << 14, /* pointers of a type that are followed */
    GO_CARRIED = 1 << 21,    /* places in the middle of objects, or outside of the heap, that are followed */
    GO_LINKS = HEAP_LINKS_MOST,
};
#define GO_PER_OBJECT                                                                                                  \
    200                /* bytes that are kept of each while it is counted, the walk and what grows with it included */
#define GO_LOOK_MS 300 /* so long at a look; then it goes on at the next */

internal void go_slots(Proc *p, Go *g, GoType *t);

/* a type's pointers, wherever in it, in order */
internal void go_flatten(Proc *p, Go *g, GoType *into, GoType *t, u64 off, u32 depth) {
    if (!t || !t->ptrbytes || depth > 24)
        return;
    if (into->slot_count == GO_SLOTS_MOST) {
        into->cut = b_true;
        return;
    }
    GoSlot slot = { .off = off };
    switch (t->kind) {
    case K_STRUCT: {
        b32 atomic = Str8HasPrefix(t->name, Str8Lit("atomic.Pointer["));
        GoType *leads = 0;
        for (u32 i = 0; i < t->field_count; i++) {
            GoType *f = go_type(p, g, t->fields[i].type);
            /* an atomic.Pointer[T] has an unsafe one, and a `_ [0]*T` that says to what */
            GoType *of = atomic && f && f->kind == K_ARRAY ? go_type(p, g, f->elem) : 0;
            leads = of && of->kind == K_POINTER ? go_type(p, g, of->elem) : leads;
            if (leads && f && f->kind == K_UNSAFEPTR)
                into->slots[into->slot_count++] =
                    (GoSlot){ .off = off + t->fields[i].off, .type = leads, .kind = SLOT_POINTER };
            else
                go_flatten(p, g, into, f, off + t->fields[i].off, depth + 1);
        }
        return;
    }
    case K_ARRAY: {
        GoType *el = go_type(p, g, t->elem);
        if (el)
            go_slots(p, g, el);
        for (u64 i = 0; el && el->slot_count && i < t->len && !into->cut; i++)
            go_flatten(p, g, into, el, off + i * el->size, depth + 1);
        return;
    }
    case K_POINTER:
        slot.type = go_type(p, g, t->elem);
        slot.kind = slot.type ? SLOT_POINTER : SLOT_UNSAFE;
        break;
    case K_SLICE:
        slot.type = go_type(p, g, t->elem);
        slot.kind = slot.type ? SLOT_SLICE : SLOT_UNSAFE;
        break;
    case K_STRING:
        slot.kind = SLOT_STRING;
        break;
    case K_INTERFACE:
        slot.kind = t->len ? SLOT_METHODS : SLOT_ANY;
        slot.off += 8;
        break;
    case K_MAP:
        slot.kind = SLOT_MAP;
        slot.type = t;
        break;
    case K_CHAN:
        slot.kind = SLOT_CHAN;
        break;
    case K_FUNC:
        slot.kind = SLOT_FUNC;
        break;
    default:
        slot.kind = SLOT_UNSAFE;
    }
    into->slots[into->slot_count++] = slot;
}

internal void go_slots(Proc *p, Go *g, GoType *t) {
    if (t->flat)
        return;
    t->flat = b_true;
    ArenaTemp scratch = ScratchGet(0, 0);
    t->slots = PushArrayNoZero(scratch.arena, GoSlot, GO_SLOTS_MOST + 1);
    go_flatten(p, g, t, t, 0, 0);
    GoSlot *kept = PushArrayNoZero(Rt_KeptArena(p), GoSlot, t->slot_count + 1);
    /* what was taken for a type may be none: the program runs while it is read. No pointer of a type is outside of it */
    u32 sound = 0;
    for (u32 i = 0; i < t->slot_count; i++) {
        u64 end = t->slots[i].off + (t->slots[i].kind == SLOT_SLICE ? 24 : 8);
        b32 before = t->slots[i].kind != SLOT_ANY && t->slots[i].kind != SLOT_METHODS ? 1 : t->slots[i].off >= 8;
        if (before && end >= 8 && end <= t->size)
            kept[sound++] = t->slots[i];
    }
    t->slot_count = sound;
    if (!t->slot_count)
        t->ptrbytes = 0; /* (debug info doesn't say it) */
    t->slots = kept;
    ScratchRelease(scratch);
}

/* a key for a cache, of two or three numbers; never 0 */
internal u64 go_key(u64 a, u64 b, u64 c) {
    u64 h = (a ^ 0x9e3779b97f4a7c15ull) * 0xbf58476d1ce4e5b9ull;
    h = (h ^ (h >> 31) ^ b) * 0x94d049bb133111ebull;
    h = (h ^ (h >> 29) ^ c) * 0xbf58476d1ce4e5b9ull;
    return (h ^ (h >> 32)) | 1;
}

/* ---- the variables, by the debug info ---- */

/*
 * Many of the types that debug info knows have no description in the program, as nothing there asks for one. They are put
 * among those that have, by an address no type has: what else is done with a type is the same for both.
 */
#define GO_DW_TYPE (1ull << 62)

internal u64 go_dw_address(Go const *g, u32 i) {
    if (i >= g->vars.type_count)
        return 0;
    u64 own = g->vars.types[i].described_at;
    return own ? g->types + own : GO_DW_TYPE + (u64)i * 8;
}

/* "github.com/x/y.T" is y.T of the package github.com/x/y; what is composed ([]int, map[..]..) has none */
internal void go_dw_name(Arena *a, GoType *t, String8 name) {
    usize slash = 0, dot = 0;
    b32 plain = name.size && name.str[0] != '[' && name.str[0] != '*';
    for (usize i = 0; i < name.size && name.str[i] != '['; i++) {
        if (name.str[i] == '/')
            slash = i + 1, dot = 0;
        else if (name.str[i] == '.' && !dot)
            dot = i;
        plain = plain && name.str[i] != ' ' && name.str[i] != '(' && name.str[i] != '{';
    }
    t->name = Str8Copy(a, plain && dot ? Str8Skip(name, slash) : name);
    if (plain && dot)
        t->package = Str8Copy(a, Str8Prefix(name, dot));
}

internal void go_dw_type(Proc *p, Go *g, u32 i) {
    DwType const *d = &g->vars.types[i], *bare = d->bare < g->vars.type_count ? &g->vars.types[d->bare] : d;
    b32 found;
    u64 *slot = d->described_at ? 0 : Rt_CacheSlot(&g->type_at, GO_DW_TYPE + (u64)i * 8, &found);
    if (!slot || found || g->type_count >= GO_TYPES_MAX)
        return;
    Arena *a = Rt_KeptArena(p);
    GoType t = { .addr = GO_DW_TYPE + (u64)i * 8, .size = d->size, .kind = K_UINT };
    go_dw_name(a, &t, d->name.size ? d->name : bare->name);
    switch (d->kind) {
    case DwType_Pointer:
        t.kind = d->element == DW_NONE ? K_UNSAFEPTR : K_POINTER;
        t.elem = go_dw_address(g, d->element);
        if (Str8HasPrefix(d->name, Str8Lit("chan ")) || Str8HasPrefix(d->name, Str8Lit("<-chan ")) ||
            Str8HasPrefix(d->name, Str8Lit("chan<- ")))
            t.kind = K_CHAN;
        if (Str8HasPrefix(d->name, Str8Lit("map["))) /* what its entries are, only its description says: it has none */
            t.kind = K_UNSAFEPTR;
        break;
    case DwType_Function:
        t.kind = K_FUNC;
        break;
    case DwType_Array:
        t.kind = K_ARRAY;
        t.elem = go_dw_address(g, d->element);
        t.len = d->count;
        break;
    case DwType_Struct: {
        t.kind = K_STRUCT;
        if (Str8Match(bare->name, Str8Lit("string"))) {
            t.kind = K_STRING;
        } else if (Str8Match(bare->name, Str8Lit("runtime.eface")) || Str8Match(bare->name, Str8Lit("runtime.iface"))) {
            t.kind = K_INTERFACE;
            t.len = Str8Match(bare->name, Str8Lit("runtime.iface"));
        } else if (Str8HasPrefix(bare->name, Str8Lit("[]")) && bare->field_count == 3 &&
                   bare->fields[0].type < g->vars.type_count) {
            t.kind = K_SLICE;
            t.elem = go_dw_address(g, g->vars.types[bare->fields[0].type].element);
        } else {
            t.fields = PushArray(a, GoField, d->field_count + 1);
            for (u32 k = 0; k < d->field_count; k++)
                if (d->fields[k].type != DW_NONE)
                    t.fields[t.field_count++] =
                        (GoField){ d->fields[k].name, go_dw_address(g, d->fields[k].type), d->fields[k].off };
        }
        break;
    }
    }
    t.ptrbytes = d->kind == DwType_Number || d->kind == DwType_Real || d->kind == DwType_Bool ? 0 : t.size;
    g->types_read[g->type_count] = t;
    *slot = ++g->type_count;
}

internal void go_dw_types(Proc *p, Go *g) {
    for (; g->vars_known < g->vars.type_count; g->vars_known++)
        go_dw_type(p, g, g->vars_known);
}

/* what the closure of a function holds, as a struct; 0: nothing, or not known. Kept, by the function */
internal GoType *go_closure_type(Proc *p, Go *g, Mappings maps, u64 pc) {
    b32 found;
    u64 *slot = Rt_CacheSlot(&g->type_at, pc | 1ull << 61, &found);
    if (!slot || found)
        return slot && *slot ? &g->types_read[*slot - 1] : 0;
    *slot = 0;
    Arena *a = Rt_KeptArena(p);
    DwField *held = 0;
    u32 count = g->vars.type_count ? Dwarf_GoClosure(p, maps, pc, a, &g->vars, &held) : 0;
    go_dw_types(p, g);
    if (!count || g->type_count >= GO_TYPES_MAX)
        return 0;
    GoType t = { .addr = pc | 1ull << 61, .kind = K_STRUCT, .name = Str8Lit("closure") };
    t.fields = PushArray(a, GoField, count + 1);
    for (u32 i = 0; i < count; i++) {
        GoType *f = held[i].type == DW_NONE ? 0 : go_type(p, g, go_dw_address(g, held[i].type));
        if (!f)
            continue;
        t.fields[t.field_count++] = (GoField){ held[i].name, f->addr, held[i].off };
        t.size = t.ptrbytes = Max(t.size, held[i].off + f->size);
    }
    g->types_read[g->type_count] = t;
    *slot = ++g->type_count; /* (the cache doesn't move what is in it) */
    return &g->types_read[*slot - 1];
}

/* what is counted as one thing */
typedef enum {
    GO_ONE,
    GO_ARRAY,    /* what a slice has: so many of its type */
    GO_MAP_HEAD, /* a map, by its first part; the others are its entries, and are not counted as maps */
    GO_MAP_PART,
    GO_TEXT,
    GO_CHANNEL,
    GO_CHANNEL_ITEMS,
    GO_CLOSURE,
    GO_BLOCK, /* of several, each less than 16 bytes and without a pointer (GoTiny) */
} GoWhat;

/* The objects of a span are of one size: where one begins there says where all do, and which is which is looked up */
typedef struct {
    u64 start, size; /* of each */
    u32 first, count;
    u16 cls;
} GoRow;

/* an object, as the walk gave it */
typedef struct {
    u64 addr;
    u64 size : 48, cls : 16;
} GoObject;

/* what is done of a count that takes more than one look */
typedef enum {
    GO_REACHES, /* what can be reached, from the variables and the stacks */
    GO_SAID,    /* types carried on from what says its own */
    GO_VARIABLES,
    GO_LINKING,
    GO_DONE,
} GoStep;

/* Go puts what is less than 16 bytes and has no pointer together, in blocks of 16. What is in one is told by what points into
 * it, each by itself */
typedef struct {
    u32 next, of; /* the next in this block, and 1; its type in `types`, and 1 */
    u8 at, len, what;
    GoType *by;
} GoTiny;

/* the slice that uses most of an array, of those that were followed: where it is (0: none), and where what it uses ends */
typedef struct {
    u64 at, end;
} GoSlice;

struct GoCount {
    GoTiny *tiny;
    u32 tinies, tiny_cap;
    u32 *in_block; /* by object: the first in it, and 1 */
    Proc *p;
    Go *g;
    Arena *arena, *own; /* the one of what is made, let go once it is told */
    Arena *heap;        /* and `data`'s: single objects are said from it (go_keep) */
    u32 gen;            /* the collections there had been when it was read, or GO_NO_GEN */
    b32 texts;          /* what has no pointers is in `data`, too */
    u64 copied;         /* so much of it is read */
    GoSpan *spans;      /* as many as `rows` */
    Mappings maps;
    GoStep step;
    u32 at;       /* how far in it, where it goes by the objects */
    u64 until_ms; /* the clock at which this look has had enough */
    GoObject *chunks;
    u8 *reached; /* by object: something in use leads to it */
    u32 in_use;  /* so many are */
    u32 linked;
    struct GoLinks *links;
    struct GoRoot *roots;
    u32 n, room, most; /* so many places the spans have; and for so many chunks there is room */
    RtCache new_at;    /* go_chunk_new's, by address */
    u64 lo, hi;
    u8 *data; /* lo..hi as it was read, where there are objects with pointers (or any: `texts`); untouched elsewhere */
    GoRow *rows; /* the spans */
    u32 row_count;
    u32 *page;       /* by page of 8 KB, from lo: its span, and 1 */
    u32 *at_slot;    /* a span's objects, from its `first` on: their chunks, and 1; 0: none is in use there */
    u32 later;       /* behind the n chunks: those that came since the heap was walked (go_chunk_to) */
    u32 *of;         /* by chunk: its type in `types`, and 1; 0: not known yet */
    u8 *what;        /* GoWhat */
    GoType **by;     /* the type it was given, for one that contains it */
    GoSlice *slices; /* by chunk */
    u32 *queue;      /* chunks whose pointers are to be followed */
    u32 queued, queue_cap;
    struct {
        u64 addr, count;
        GoType *type;
    } *places; /* the same of places that are no whole object */
    u32 placed, place_cap;
    RtCache seen;
    RtCache tables;   /* an interface's table -> the type it is for: few, and never to be left out */
    RtCache types_at; /* what is counted as one -> its place in types, and 1 */
    HeapType *types;
    u32 count, cap;
};

/* the size an object of so many bytes gets */
internal u64 go_size_class(Go const *g, u64 size, b32 pointers) {
    size += pointers && size > GO_HEADER_MIN ? 8 : 0;
    for (u32 lo = 1, hi = 68; lo < 68;) {
        while (lo < hi) {
            u32 mid = lo + (hi - lo) / 2;
            if (g->class_size[mid] < size)
                lo = mid + 1;
            else
                hi = mid;
        }
        if (lo < 68)
            return g->class_size[lo];
    }
    return (size - (pointers ? 8 : 0) + GO_PAGE - 1) & ~(u64)(GO_PAGE - 1); /* a span of its own: no header in it */
}

internal void go_let_go(GoCount *c) {
    if (c->heap)
        ArenaRelease(c->heap);
    ArenaRelease(c->own);
}

internal u32 *go_slot_at(GoCount const *c, u64 addr, GoRow const **row) {
    u32 in = addr < c->lo || addr >= c->hi ? 0 : c->page[(addr - c->lo) / GO_PAGE];
    if (!in)
        return 0;
    *row = &c->rows[in - 1];
    u64 at = (addr - (*row)->start) / (*row)->size;
    return at < (*row)->count ? &c->at_slot[(*row)->first + at] : 0;
}

internal u32 go_chunk_at(GoCount const *c, u64 addr) {
    GoRow const *row;
    u32 const *slot = go_slot_at(c, addr, &row);
    return slot ? *slot - 1 : ~0u; /* (0, none there, becomes ~0) */
}

/* in Go's own memory, or where more of it may have come (it takes 64 MB at a time) */
internal b32 go_in_heap(GoCount const *c, u64 addr) {
    return addr >= (c->lo & ~(u64)(MB(64) - 1)) && addr < ((c->hi + MB(64) - 1) & ~(u64)(MB(64) - 1));
}

/* The same for what something of the program's leads to, by its type. If no object was there when the heap was walked, or not
 * all the time since, then one came meanwhile: it is counted. But what it has in it may have been read before it came, or
 * after it went, and isn't looked at */
internal u32 go_chunk_to(GoCount *c, u64 addr) {
    GoRow const *row;
    u32 *slot = go_slot_at(c, addr, &row);
    if (!slot || *slot || c->gen == GO_NO_GEN)
        return slot ? *slot - 1 : ~0u;
    u32 at = c->n + c->later++;
    c->chunks[at] = (GoObject){ row->start + (u64)(slot - c->at_slot - row->first) * row->size, row->size, row->cls };
    c->reached[at] = 1;
    *slot = at + 1;
    return at;
}

/* the same of one whose span came since, too, or was given to others: how big it is its type says alone */
internal u32 go_chunk_new(GoCount *c, u64 addr, u64 size, b32 pointers) {
    if (c->gen == GO_NO_GEN || !go_in_heap(c, addr) || (addr & 7) || size > KB(32) - 8)
        return ~0u;
    b32 found;
    u64 *slot = Rt_CacheSlot(&c->new_at, addr, &found);
    if (!slot || found)
        return slot ? (u32)*slot - 1 : ~0u;
    if (c->n + c->later >= c->most) {
        *slot = 0;
        return ~0u;
    }
    u64 class = go_size_class(c->g, size, pointers), head = pointers && size > GO_HEADER_MIN ? 8 : 0;
    u32 at = c->n + c->later++;
    c->chunks[at] = (GoObject){ addr - head, class,
                                (u16)(!pointers ? (class > GO_HEADER_MIN ? GO_MEDIUM : GO_SMALL)
                                      : head    ? GO_HEADER
                                                : GO_SMALLP) };
    c->reached[at] = 1;
    *slot = at + 1;
    return at;
}

/* was it there all the time? */
internal b32 go_stayed(GoCount const *c, u32 at) {
    return at < c->n;
}

internal void go_index(GoCount *c, GoSpan const *spans, u32 n) {
    c->rows = PushArrayNoZero(c->own, GoRow, n);
    c->row_count = n;
    c->page = PushArray(c->own, u32, (c->hi - c->lo) / GO_PAGE + 1);
    u32 slots = 0;
    for (u32 i = 0; i < n; i++) {
        GoSpan const *sp = &spans[i];
        c->rows[i] = (GoRow){ sp->start, sp->elemsize, slots, (u32)sp->nelems, go_class(sp) };
        slots += (u32)sp->nelems;
        for (u64 at = 0; at < sp->npages; at++)
            c->page[(sp->start - c->lo) / GO_PAGE + at] = i + 1;
    }
    c->at_slot = PushArray(c->own, u32, slots + 1);
    c->room = slots;
}

/* where each chunk is, by its span */
internal void go_place_all(GoCount *c) {
    GoRow const *row;
    for (u32 i = 0; i < c->n; i++)
        *go_slot_at(c, c->chunks[i].addr, &row) = i + 1;
}

internal b32 go_has_pointers(GoObject const *k) {
    u32 cls = k->cls;
    return cls == GO_SMALLP || cls == GO_HEADER || cls == GO_LARGE;
}

internal u64 go_header(GoObject const *k) {
    return k->cls == GO_HEADER ? 8 : 0;
}

/* does the collector see a pointer in word w of this small object? */
internal u64 go_bits(GoCount const *c, GoObject const *k) {
    u64 page = k->addr & ~(u64)(GO_PAGE - 1);
    u8 const *end = c->data + (page - c->lo) + GO_PAGE;
    if (c->g->greentea && k->size >= 16)
        end -= GO_PAGE / 64;
    u8 const *bits = end - GO_PAGE / 64;
    u64 word = (k->addr - page) / 8, words = k->size / 8, got = 0;
    for (u64 i = 0; i < words; i++)
        got |= (u64)(bits[(word + i) / 8] >> ((word + i) % 8) & 1) << i;
    return got;
}

/* may this be so many of that type? slack: a slice that grew has more room than it says */
internal b32 go_fits(GoCount const *c, u32 at, GoType const *t, u64 count, b32 slack) {
    GoObject const *k = &c->chunks[at];
    b32 pointers = go_has_pointers(k);
    if (!t->size || pointers != (t->ptrbytes != 0) || t->size * count + go_header(k) > k->size)
        return b_false;
    if (!slack && go_size_class(c->g, t->size * count, pointers) != k->size)
        return b_false;
    if (!pointers || k->cls != GO_SMALLP || !go_stayed(c, at))
        return b_true;
    u64 bits = go_bits(c, k), want = 0;
    for (u64 i = 0; i < count; i++)
        for (u32 s = 0; s < t->slot_count; s++)
            want |= 1ull << ((i * t->size + t->slots[s].off) / 8);
    if (!slack || bits == want)
        return bits == want;
    /* behind what is said to be its end it goes on in the same way, or not at all */
    for (u64 i = count; (i + 1) * t->size <= k->size; i++)
        for (u32 s = 0; s < t->slot_count; s++)
            want |= 1ull << ((i * t->size + t->slots[s].off) / 8);
    return bits && !(bits & ~want);
}

/* ---- what each is called, and whose it is ---- */

internal b32 go_within(String8 package, String8 module) {
    return module.size && Str8HasPrefix(package, module) &&
           (package.size == module.size || package.str[module.size] == '/');
}

internal u8 go_whose_package(Go const *g, String8 package) {
    if (Str8Match(package, Str8Lit("main")) || go_within(package, g->own))
        return Whose_Own;
    if (go_within(package, Str8Lit("runtime")) || go_within(package, Str8Lit("internal/runtime")))
        return Whose_Runtime;
    return Whose_Library;
}

/* one without a name of its own ([]*main.Person) is whose what is in it is */
internal u8 go_whose(Proc *p, Go *g, GoType const *t, u32 depth) {
    if (!t || depth > 6)
        return Whose_Library;
    if (t->package.size)
        return go_whose_package(g, t->package);
    if (t->kind == K_STRUCT) {
        for (u32 i = 0; i < t->field_count; i++)
            if (go_whose(p, g, go_type(p, g, t->fields[i].type), depth + 1) == Whose_Own)
                return Whose_Own;
        return Whose_Library;
    }
    u8 elem = t->elem ? go_whose(p, g, go_type(p, g, t->elem), depth + 1) : Whose_Library;
    u8 key = t->key ? go_whose(p, g, go_type(p, g, t->key), depth + 1) : Whose_Library;
    return elem == Whose_Own || key == Whose_Own ? Whose_Own : elem;
}

/* `main` and `Person` of "main.Person"; what has no name of its own stays as it is written */
internal void go_names(HeapType *h, String8 package, String8 name) {
    h->module = Str8(0, 0);
    h->name = name;
    if (!package.size)
        return;
    for (usize i = 0; i < name.size && name.str[i] != '['; i++)
        if (name.str[i] == '.') {
            h->module = package;
            h->name = Str8Skip(name, i + 1);
            return;
        }
}

internal u32 go_type_new(GoCount *c, u64 id, HeapType type) {
    b32 found;
    u64 *slot = Rt_CacheSlot(&c->types_at, id, &found);
    if (found && slot)
        return (u32)*slot;
    if (!slot || c->count == c->cap)
        return 0;
    c->types[c->count++] = type;
    *slot = c->count;
    return c->count;
}

/* the name of a map, by its entries: one type, however the maps with such entries are called ("http.Header") */
internal String8 go_map_name(Arena *arena, GoType const *group) {
    String8 const part = Str8Lit("map.group[");
    return Str8HasPrefix(group->name, part) ? Str8Cat2(arena, Str8Lit("map["), Str8Skip(group->name, part.size))
                                            : group->name;
}

internal u32 go_count_as(GoCount *c, GoType *t, GoWhat what) {
    b32 map = what == GO_MAP_HEAD || what == GO_MAP_PART;
    if (t->counted_in != c->g->counts) {
        MemZero(t->counted, sizeof(t->counted));
        t->counted_in = c->g->counts;
    }
    if (t->counted[what])
        return t->counted[what];
    u64 id = go_key(t->addr, map ? GO_MAP_PART : what, 0);
    b32 found;
    u64 *slot = Rt_CacheSlot(&c->types_at, id, &found);
    if (found && slot)
        return t->counted[what] = (u32)*slot;
    HeapType h = { .kind = what == GO_ARRAY ? Type_Array : Type_Value, .whose = go_whose(c->p, c->g, t, 0) };
    if (map) {
        /* its entries are a struct without a name: whose they are is seen from what is in them */
        h.name = go_map_name(c->arena, t);
        h.kind = Type_Other;
    } else if (what == GO_ARRAY) {
        b32 bytes = t->kind == K_UINT8;
        h.name = Str8Match(t->name, Str8Lit("uint8")) ? Str8Lit("[]byte") : Str8Cat2(c->arena, Str8Lit("[]"), t->name);
        h.kind = bytes ? Type_Bytes : Type_Array;
    } else if (what == GO_CHANNEL || what == GO_CHANNEL_ITEMS) {
        h.name = Str8Cat2(c->arena, Str8Lit("chan "), t->name);
        h.kind = Type_Other;
    } else {
        go_names(&h, t->package, t->name);
        if (t->kind == K_STRING &&
            !h.module.size) /* its two words, kept by themselves (in an `any`); `string` are the texts */
            h.name = Str8Lit("string header");
    }
    /* two of one name are told apart by the package's whole path */
    h.key = Str8F(c->arena, "%.*s:%.*s", Str8Expand(t->package), Str8Expand(what == GO_ONE ? t->name : h.name));
    if (slot) { /* (it was put in when it was looked for) */
        if (c->count == c->cap)
            return 0;
        c->types[c->count++] = h;
        *slot = c->count;
        return t->counted[what] = c->count;
    }
    return 0;
}

/* how many of its type it is */
internal u64 go_items(GoCount const *c, u32 at) {
    if (c->what[at] == GO_ONE || c->what[at] == GO_CLOSURE)
        return 1;
    return (c->chunks[at].size - go_header(&c->chunks[at])) / Max(c->by[at]->size, 1ull);
}

/* ---- carried on ---- */

internal b32 go_begins_with(Proc *p, Go *g, GoType *outer, GoType const *inner) {
    for (u32 depth = 0; outer && depth < 16; depth++) {
        if (outer == inner || (outer->size == inner->size && Str8Match(outer->name, inner->name) &&
                               Str8Match(outer->package, inner->package)))
            return b_true;
        if (outer->kind == K_STRUCT && outer->field_count && !outer->fields[0].off)
            outer = go_type(p, g, outer->fields[0].type);
        else if (outer->kind == K_ARRAY && outer->len)
            outer = go_type(p, g, outer->elem);
        else
            return b_false;
    }
    return b_false;
}

internal void go_give(GoCount *c, u32 at, GoType *t, GoWhat what) {
    if (c->of[at]) {
        /* a thing and its first field have one address: it is the one that contains the other */
        b32 bigger = what == GO_ONE && c->what[at] == GO_ONE && t != c->by[at] && t->size >= c->by[at]->size &&
                     go_begins_with(c->p, c->g, t, c->by[at]);
        if (!bigger)
            return;
    }
    u32 as = go_count_as(c, t, what);
    if (!as)
        return;
    c->of[at] = as;
    c->what[at] = (u8)what;
    c->by[at] = t;
    /* what is dropped is counted, but not followed: what it points to may be freed, and somebody else's by now */
    if (c->reached[at] && go_stayed(c, at) && go_has_pointers(&c->chunks[at]) && c->queued < c->queue_cap)
        c->queue[c->queued++] = at;
}

/* From this address on so many of a type are followed already; 0: none. Slices often begin in the middle of one table, and
 * each has room up to its end: without this every one would walk the rest of it again */
internal u64 *go_followed(GoCount *c, u64 addr, GoType const *t) {
    b32 found;
    u64 *slot = Rt_CacheSlot(&c->seen, go_key(addr, t->addr, 0), &found);
    if (slot && !found)
        *slot = 0;
    return slot;
}

/* one of those in a block of 16: true if it is such a block */
internal b32 go_tiny(GoCount *c, u32 at, u64 addr, u64 len, GoType *t, GoWhat what, u32 as) {
    GoObject const *k = &c->chunks[at];
    if (k->size != GO_TINY_BLOCK || go_has_pointers(k) || len >= GO_TINY_BLOCK ||
        (c->of[at] && c->what[at] != GO_BLOCK))
        return b_false;
    u32 from = (u32)(addr - k->addr);
    if (!len || from + len > GO_TINY_BLOCK || !as)
        return b_true;
    for (u32 i = c->in_block[at]; i; i = c->tiny[i - 1].next) {
        GoTiny *had = &c->tiny[i - 1];
        if (from >= had->at + had->len || from + len <= had->at)
            continue;
        /* two that lie over each other are one: the bigger (a text, and a piece of it) */
        if (len > had->len)
            had->at = (u8)from, had->len = (u8)len, had->of = as, had->what = (u8)what, had->by = t;
        return b_true;
    }
    if (c->tinies == c->tiny_cap)
        return b_true;
    c->tiny[c->tinies] = (GoTiny){ c->in_block[at], as, (u8)from, (u8)len, (u8)what, t };
    c->in_block[at] = ++c->tinies;
    c->of[at] = as;
    c->what[at] = GO_BLOCK;
    return b_true;
}

/* what is there is followed, though it says nothing of a whole object */
internal void go_place(GoCount *c, u64 addr, GoType *t, u64 count) {
    if (!t->slot_count || !count || c->placed == c->place_cap)
        return;
    u64 const *had = go_followed(c, addr, t);
    if (!had || *had >= count)
        return;
    c->places[c->placed].addr = addr;
    c->places[c->placed].type = t;
    c->places[c->placed++].count = count;
}

/* A sync.Map is a tree of nodes, and a pointer to a node (internal/sync.node) says not of which kind it is: the node's first
 * byte does. An entry has the key and the value after it, both of them `any`. (Go 1.24 on) */
internal GoType *go_node(GoCount *c, u64 addr, GoType *t) {
    Go *g = c->g;
    if (!Str8Match(t->name, Str8Lit("sync.node[interface {},interface {}]")) ||
        !Str8Match(t->package, Str8Lit("internal/sync")))
        return t;
    u32 at = go_chunk_at(c, addr);
    if (at == ~0u || !go_stayed(c, at) || !go_has_pointers(&c->chunks[at]))
        return t;
    if (!c->data[addr - c->lo]) {
        for (u32 i = 0; i < g->type_count && !g->sync_branch; i++)
            if (Str8HasPrefix(g->types_read[i].name, Str8Lit("sync.indirect[interface {},interface {}]")))
                g->sync_branch = i + 1;
        return g->sync_branch ? &g->types_read[g->sync_branch - 1] : t;
    }
    if (!g->sync_entry) { /* it is described nowhere: what is in it is known */
        Arena *a = Rt_KeptArena(c->p);
        if (g->type_count + 2 > GO_TYPES_MAX)
            return t;
        u64 any = GO_DW_TYPE + (1ull << 40), entry = any + 8;
        GoType *types = &g->types_read[g->type_count];
        types[0] =
            (GoType){ .addr = any, .size = 16, .ptrbytes = 16, .kind = K_INTERFACE, .name = Str8Lit("interface {}") };
        types[1] = (GoType){ .addr = entry,
                             .size = 48,
                             .ptrbytes = 48,
                             .kind = K_STRUCT,
                             .field_count = 3,
                             .name = Str8Lit("sync.entry[interface {},interface {}]"),
                             .package = Str8Lit("internal/sync") };
        types[1].fields = PushArray(a, GoField, 3);
        b32 found;
        u64 *one = Rt_CacheSlot(&g->type_at, any, &found);
        if (one)
            *one = g->type_count + 1;
        u64 *two = Rt_CacheSlot(&g->type_at, entry, &found);
        if (two)
            *two = g->type_count + 2;
        g->type_count += 2;
        /* (the overflow is another entry, and seldom there: a pointer to itself as a type) */
        GoType pointer = { .addr = entry + 8,
                           .size = 8,
                           .ptrbytes = 8,
                           .kind = K_POINTER,
                           .elem = entry,
                           .name = Str8Lit("*sync.entry[interface {},interface {}]") };
        if (g->type_count < GO_TYPES_MAX) {
            g->types_read[g->type_count] = pointer;
            u64 *three = Rt_CacheSlot(&g->type_at, pointer.addr, &found);
            if (three)
                *three = ++g->type_count;
        }
        types[1].fields[0] = (GoField){ Str8Lit("overflow"), pointer.addr, 8 };
        types[1].fields[1] = (GoField){ Str8Lit("key"), any, 16 };
        types[1].fields[2] = (GoField){ Str8Lit("value"), any, 32 };
        g->sync_entry = (u32)(types - g->types_read) + 2;
    }
    return &g->types_read[g->sync_entry - 1];
}

/* a pointer to one of these, or to the first of `count` that a slice has room for */
internal void go_point(GoCount *c, u64 addr, GoType *t, u64 count, b32 slice, GoWhat what) {
    if (!addr || !t || !t->size || !count || count > GB(1) / t->size)
        return;
    if (!slice)
        t = go_node(c, addr, t);
    go_slots(c->p, c->g, t);
    u32 at = go_chunk_to(c, addr);
    /* (one object is of the size of its type; if that isn't the span's, it was given to others) */
    if (!slice && (at == ~0u || (!go_stayed(c, at) && !c->of[at] &&
                                 c->chunks[at].size != go_size_class(c->g, t->size, t->ptrbytes != 0))))
        at = go_chunk_new(c, addr, t->size, t->ptrbytes != 0);
    if (at == ~0u) {
        if (!go_in_heap(c, addr)) /* (a free place of the heap has nothing to say) */
            go_place(c, addr, t, count);
        return;
    }
    GoObject const *k = &c->chunks[at];
    u64 begin = k->addr + go_header(k);
    if (addr < begin)
        return;
    if (c->of[at] && c->what[at] != GO_BLOCK && (c->by[at] == t || what != GO_ONE || slice))
        return; /* known, and nothing it could be the beginning of */
    u64 off = addr - begin;
    if (!t->ptrbytes && t->size * count < GO_TINY_BLOCK && k->size == GO_TINY_BLOCK && !go_has_pointers(k)) {
        go_tiny(c, at, addr, t->size * count, t, slice ? GO_ARRAY : what, go_count_as(c, t, slice ? GO_ARRAY : what));
        return;
    }
    if (!slice && !off && go_fits(c, at, t, 1, b_false)) {
        go_give(c, at, t, what);
    } else if (slice && off % t->size == 0) {
        /* it may be the end of a bigger one: where its room ends, the object does */
        u64 all = off / t->size + count;
        if (go_fits(c, at, t, all, b_false) || (!off && go_fits(c, at, t, all, b_true)))
            go_give(c, at, t, what == GO_ONE ? GO_ARRAY : what);
    }
    if (!c->of[at] && go_stayed(c, at))
        go_place(c, addr, t, count);
}

internal u8 const *go_root_at(struct GoRoot const *roots, u64 addr, u64 len);
internal struct GoRoot const *go_root_next(struct GoRoot const *r);
internal u64 go_root_addr(struct GoRoot const *r,
                          u8 const *at); /* where in the program that byte of it is; 0: it is none of it */

/* what is at an address: from what was read at once, else read for itself */
internal u8 const *go_at(GoCount *c, Arena *arena, u64 addr, u64 len) {
    u32 at = go_chunk_at(c, addr);
    if (go_in_heap(c, addr) && (at == ~0u || !go_stayed(c, at)))
        return 0;
    if (at != ~0u && go_has_pointers(&c->chunks[at]))
        return addr + len <= c->chunks[at].addr + c->chunks[at].size ? c->data + (addr - c->lo) : 0;
    /* (a variable's was read with the heap: what it leads to now may be another object's place) */
    u8 const *root = go_root_at(c->roots, addr, len);
    return root ? root : len <= MB(64) ? Rt_ReadBytes(c->p, arena, addr, (u32)len) : 0;
}

/* a map (internal/runtime/maps.Map): how it is, its one group or its tables' */
internal void go_follow_map(GoCount *c, u64 addr, GoType *t) {
    GoType *group = go_type(c->p, c->g, t->group);
    if (!addr || !group || !group->size)
        return;
    u32 at = go_chunk_to(c, addr);
    if (at != ~0u) {
        if (c->of[at] || c->chunks[at].addr != addr || c->chunks[at].size != 48)
            return;
        go_give(c, at, group, GO_MAP_HEAD);
        c->queued -= c->queued && c->queue[c->queued - 1] == at; /* what is in it is followed here */
    }
    ArenaTemp t1 = ScratchGet(&c->own, 1);
    u8 const *head = go_at(c, t1.arena, addr, 32);
    u64 dir = head ? GetLE(head + 16, 8) : 0, tables = head ? GetLE(head + 24, 8) : 0;
    if (dir && !tables) {
        go_point(c, dir, group, 1, b_false, GO_MAP_PART);
    } else if (dir && tables <= (1u << 24)) {
        u8 const *list = go_at(c, t1.arena, dir, tables * 8);
        u32 l = go_chunk_at(c, dir);
        if (l != ~0u && !c->of[l]) {
            go_give(c, l, group, GO_MAP_PART);
            c->queued -= c->queued && c->queue[c->queued - 1] == l;
        }
        u64 last = 0;
        for (u64 i = 0; list && i < tables; i++) {
            u64 table = GetLE(list + i * 8, 8);
            u32 of = go_chunk_at(c, table);
            if (table == last || of == ~0u || c->of[of] || c->chunks[of].addr != table)
                continue; /* several places of the list may have one table */
            last = table;
            u8 const *b = go_at(c, t1.arena, table, 32);
            if (!b)
                continue;
            go_give(c, of, group, GO_MAP_PART);
            c->queued -= c->queued && c->queue[c->queued - 1] == of;
            go_point(c, GetLE(b + 16, 8), group, GetLE(b + 24, 8) + 1, b_true, GO_MAP_PART);
        }
    }
    ScratchRelease(t1);
}

/* a channel (runtime.hchan): the type of its items is in it */
internal void go_follow_channel(GoCount *c, u64 addr) {
    u32 at = go_chunk_to(c, addr);
    if (at == ~0u || c->of[at] || c->chunks[at].addr + go_header(&c->chunks[at]) != addr)
        return;
    ArenaTemp t = ScratchGet(&c->own, 1);
    u8 const *b = go_at(c, t.arena, addr, 48);
    GoType *items = b ? go_type(c->p, c->g, GetLE(b + 32, 8)) : 0;
    if (items && GetLE(b + 24, 2) == items->size) {
        u64 room = GetLE(b + 8, 8), buffer = GetLE(b + 16, 8);
        go_give(c, at, items, GO_CHANNEL);
        c->queued -= c->queued && c->queue[c->queued - 1] == at;
        go_point(c, buffer, items, room, b_true, GO_CHANNEL_ITEMS);
    }
    ScratchRelease(t);
}

/* a closure: the function's address, then what it holds */
internal void go_follow_closure(GoCount *c, u64 addr) {
    u32 at = go_chunk_to(c, addr);
    if (at == ~0u || c->of[at] || c->chunks[at].addr + go_header(&c->chunks[at]) != addr)
        return;
    ArenaTemp t = ScratchGet(&c->own, 1);
    u8 const *b = go_at(c, t.arena, addr, 8);
    u64 pc = b ? GetLE(b, 8) : 0;
    u64 id = go_key(pc, GO_CLOSURE, 0);
    b32 found;
    u64 *slot = pc ? Rt_CacheSlot(&c->types_at, id, &found) : 0;
    if (slot && !found && c->count < c->cap) {
        Symbol fn = Proc_Symbol(c->p, c->maps, pc + 1, t.arena); /* (made for return addresses: it looks before) */
        *slot = 0;
        if (fn.written.size || fn.name.size) {
            String8 name = Str8Copy(c->arena, fn.written.size ? fn.written : fn.name), package = name;
            usize slash = 0;
            for (usize i = 0; i < name.size && name.str[i] != '['; i++)
                slash = name.str[i] == '/' ? i : slash;
            for (usize i = slash; i < name.size; i++)
                if (name.str[i] == '.') {
                    package = Str8Prefix(name, i);
                    break;
                }
            HeapType h = { .kind = Type_Function, .whose = go_whose_package(c->g, package), .module = package };
            h.name = package.size < name.size ? Str8Skip(name, package.size + 1) : name;
            h.key = Str8Cat2(c->arena, Str8Lit("func:"), name);
            c->types[c->count++] = h;
            *slot = c->count;
        }
    }
    if (slot && *slot) {
        c->of[at] = (u32)*slot;
        c->what[at] = GO_CLOSURE;
        GoType *held = go_closure_type(c->p, c->g, c->maps, pc);
        if (held && held->size <= c->chunks[at].size - go_header(&c->chunks[at])) {
            go_slots(c->p, c->g, held);
            c->by[at] = held;
            if (held->slot_count && go_stayed(c, at) && go_has_pointers(&c->chunks[at]) && c->queued < c->queue_cap)
                c->queue[c->queued++] = at;
        }
    }
    ScratchRelease(t);
}

internal void go_follow(GoCount *c, u8 const *b, u64 len, GoType *t, u64 count);

/* an interface's value: beside it stands its type */
internal void go_follow_value(GoCount *c, u64 type, u64 value) {
    GoType *t = go_type(c->p, c->g, type);
    if (!t || !value)
        return;
    if (!t->direct) {
        go_point(c, value, t, 1, b_false, GO_ONE);
        return;
    }
    /* it is the pointer itself, be it in a struct of nothing else */
    u8 word[8];
    MemCopy(word, &value, 8);
    if (t->size == 8)
        go_follow(c, word, 8, t, 1);
}

/* a slice (its three words are at `at`, as they were read) uses so much of the array it leads to */
internal void go_uses(GoCount *c, u8 const *at, GoType const *t) {
    u64 end = GetLE(at, 8) + GetLE(at + 8, 8) * t->size, from = 0;
    u32 k = go_chunk_at(c, GetLE(at, 8));
    if (k == ~0u || end <= c->slices[k].end)
        return;
    if (c->data && at >= c->data && at < c->data + (c->hi - c->lo))
        from = c->lo + (u64)(at - c->data);
    for (struct GoRoot const *r = c->roots; r && !from; r = go_root_next(r))
        from = go_root_addr(r, at);
    if (from)
        c->slices[k] = (GoSlice){ from, end };
}

internal void go_follow(GoCount *c, u8 const *b, u64 len, GoType *t, u64 count) {
    go_slots(c->p, c->g, t);
    if (!t->slot_count || !t->size)
        return;
    for (u64 i = 0; i < count && (i + 1) * t->size <= len; i++) {
        for (u32 s = 0; s < t->slot_count; s++) {
            GoSlot const *slot = &t->slots[s];
            u8 const *at = b + i * t->size + slot->off;
            u64 to = GetLE(at, 8);
            if (!to)
                continue;
            switch (slot->kind) {
            case SLOT_POINTER:
                go_point(c, to, slot->type, 1, b_false, GO_ONE);
                break;
            case SLOT_SLICE:
                go_point(c, to, slot->type, GetLE(at + 16, 8), b_true, GO_ONE);
                go_uses(c, at, slot->type);
                break;
            case SLOT_STRING: {
                u32 k = go_chunk_to(c, to);
                /* (one of no length may have any address) */
                u64 length = GetLE(at + 8, 8);
                if (k != ~0u && length && !go_has_pointers(&c->chunks[k]) && (!c->of[k] || c->what[k] == GO_BLOCK)) {
                    u32 text = go_type_new(c, 3,
                                           (HeapType){ .key = Str8Lit("string"),
                                                       .name = Str8Lit("string"),
                                                       .whose = Whose_Library,
                                                       .kind = Type_Bytes });
                    if (!go_tiny(c, k, to, length, 0, GO_TEXT, text) && !c->of[k]) {
                        c->of[k] = text;
                        c->what[k] = GO_TEXT;
                    }
                }
                break;
            }
            case SLOT_ANY:
                go_follow_value(c, GetLE(at - 8, 8), to);
                break;
            case SLOT_METHODS: {
                b32 ok;
                u64 table = GetLE(at - 8, 8), *had, type;
                had = table ? Rt_CacheSlot(&c->tables, table, &ok) : 0;
                if (!had)
                    break;
                if (!ok) {
                    b32 read;
                    type = Rt_ReadWord(c->p, table + 8, &read);
                    *had = read ? type : 0;
                }
                go_follow_value(c, *had, to);
                break;
            }
            case SLOT_MAP:
                go_follow_map(c, to, slot->type);
                break;
            case SLOT_CHAN:
                go_follow_channel(c, to);
                break;
            case SLOT_FUNC:
                go_follow_closure(c, to);
                break;
            }
        }
    }
}

/* has this look had enough of it? Asked once in a while, as the clock is not for nothing */
internal b32 go_enough(GoCount const *c, u32 *turns) {
    return !(++*turns & 4095) && OS_NowMs() >= c->until_ms;
}

/* false: not all of it yet */
internal b32 go_carry_on(GoCount *c) {
    ArenaTemp t = ScratchGet(&c->own, 1);
    for (u32 turns = 0; c->queued || c->placed;) {
        if (go_enough(c, &turns))
            break;
        if (c->queued) {
            u32 at = c->queue[--c->queued];
            GoObject const *k = &c->chunks[at];
            u64 len = k->size - go_header(k);
            go_follow(c, c->data + (k->addr + go_header(k) - c->lo), len, c->by[at], go_items(c, at));
            continue;
        }
        u64 addr = c->places[--c->placed].addr, count = c->places[c->placed].count;
        GoType *type = c->places[c->placed].type;
        for (u64 at = 0; at < count;) {
            /* a run of those that nobody followed before; what was is stepped over */
            u64 fresh = 0, known = 0;
            for (; at + fresh < count; fresh++) {
                u64 *had = go_followed(c, addr + (at + fresh) * type->size, type);
                known = had ? *had : count; /* (no room to remember any more: what is left is left out) */
                if (known)
                    break;
                *had = count - at - fresh;
            }
            ArenaTemp now = ArenaTempBegin(t.arena);
            u8 const *b = fresh ? go_at(c, t.arena, addr + at * type->size, type->size * fresh) : 0;
            if (b)
                go_follow(c, b, type->size * fresh, type, fresh);
            ArenaTempEnd(now);
            at += fresh + Min(known, count);
        }
    }
    ScratchRelease(t);
    return !c->queued && !c->placed;
}

/* ---- what is in use ---- */

/*
 * Go's own marks say what the last collection left, and much of that may be dropped by now. So it is looked at anew, as the
 * collector does: from the variables and the goroutines' stacks by every pointer. On the stacks any word is taken for one
 * that could be. What isn't reached is dropped, and waits for the next collection.
 */
internal void go_reach(GoCount *c, u64 addr) {
    u32 at = go_chunk_at(c, addr);
    if (at == ~0u || c->reached[at])
        return;
    c->reached[at] = 1;
    c->in_use++;
    if (go_has_pointers(&c->chunks[at]))
        c->queue[c->queued++] = at; /* (each once: there is room for all) */
}

internal void go_reach_words(GoCount *c, u8 const *b, u64 len) {
    for (u64 i = 0; i + 8 <= len; i += 8)
        go_reach(c, GetLE(b + i, 8));
}

/* what the program holds on to by itself, as it was read together with the heap */
typedef struct GoRoot {
    struct GoRoot *next;
    u64 from, len;
    u8 *bytes;
} GoRoot;

internal u8 const *go_root_at(GoRoot const *roots, u64 addr, u64 len) {
    for (GoRoot const *r = roots; r; r = r->next)
        if (addr >= r->from && len <= r->len && addr - r->from <= r->len - len)
            return r->bytes + (addr - r->from);
    return 0;
}

internal GoRoot const *go_root_next(GoRoot const *r) {
    return r->next;
}
internal u64 go_root_addr(GoRoot const *r, u8 const *at) {
    return at >= r->bytes && at < r->bytes + r->len ? r->from + (u64)(at - r->bytes) : 0;
}

/* The heap takes longer to be copied than there is time between two collections, in a program that allocates all the time. An
 * object isn't freed but by one, though, and what one leaves it has marked. So the marks of each that comes meanwhile are
 * asked for: what all of them left is what it was all the time, wherever and whenever it was read. The rest is let go: it is
 * dropped, or came since. false: one came that wasn't seen, and nothing is known */
typedef struct {
    Proc *p;
    Go *g;
    GoSpan *spans;
    u32 n, gen;
    b32 lost;
} GoWatch;

internal b32 go_watch(GoWatch *w) {
    u32 now = w->gen == GO_NO_GEN ? w->gen : go_gen(w->p, w->g);
    if (w->lost || now == w->gen)
        return !w->lost;
    if (now != w->gen + 2) {
        w->lost = b_true;
        return b_false;
    }
    Go *g = w->g;
    ArenaTemp t = ScratchGet(0, 0);
    u8 *buf = PushArrayNoZero(t.arena, u8, (u64)GO_BATCH * g->span_size);
    GoSpan *as = PushArrayNoZero(t.arena, GoSpan, GO_BATCH);
    for (u32 at = 0; at < w->n; at += GO_BATCH) {
        ArenaTemp one = ArenaTempBegin(t.arena);
        u32 k = Min((u32)GO_BATCH, w->n - at);
        u64 *src = PushArrayNoZero(t.arena, u64, k);
        b32 *there = PushArrayNoZero(t.arena, b32, k);
        u8 **left = PushArrayNoZero(t.arena, u8 *, k);
        for (u32 j = 0; j < k; j++) {
            src[j] = w->spans[at + j].at;
            left[j] = PushArray(t.arena, u8, (w->spans[at + j].nelems + 7) / 8);
        }
        go_spans_at(w->p, g, src, k, now, buf, there);
        for (u32 j = 0; j < k; j++) {
            GoSpan const *was = &w->spans[at + j];
            u8 const *s = buf + (u64)j * g->span_size;
            as[j] = *was;
            there[j] = there[j] && go_is_span(g, s, was);
            as[j].unswept = there[j] && go_is_unswept(g, s, now);
            as[j].bits = there[j] ? go_field(g, s, as[j].unswept ? S_MARKBITS : S_ALLOCBITS) : 0;
        }
        go_bits_read(w->p, as, k, left);
        for (u32 j = 0; j < k; j++)
            for (u64 i = 0; i < (as[j].nelems + 7) / 8; i++)
                w->spans[at + j].used[i] &= there[j] ? left[j][i] : 0;
        ArenaTempEnd(one);
    }
    ScratchRelease(t);
    w->gen = now;
    w->lost = go_gen(w->p, g) != now;
    return !w->lost;
}

internal void go_root(GoCount *c, GoWatch *w, u64 from, u64 to) {
    from = (from + 7) & ~7ull;
    if (!from || from >= to || w->lost)
        return;
    GoRoot *r = PushStruct(c->heap, GoRoot);
    *r = (GoRoot){ c->roots, from, to - from, PushArray(c->heap, u8, to - from) };
    c->roots = r;
    for (u64 at = 0; at < r->len && !w->lost; at += MB(1)) {
        u64 src = from + at;
        u8 *dst = r->bytes + at;
        u32 len = (u32)Min(r->len - at, (u64)MB(1)), got = 0;
        Proc_ReadMany(c->p, &src, &dst, &len, &got, 1);
        if (at)
            (void)go_watch(w);
    }
}

/* what is in use of a goroutine's stack */
typedef struct {
    u64 lo, hi, id;
    b32 whole; /* it runs, and where it is on its stack isn't said anywhere: so this is all of it, with what is left over */
} GoStack;

/* w: or 0 */
internal u32 go_stacks(Proc *p, Go *g, GoWatch *w, Arena *arena, GoStack **out) {
    enum {
        RUNNING = 2,
        SYSCALL = 3,
        DEAD = 6,
        G_READ = 512
    };
    b32 ok;
    u32 found = 0;
    u64 list = Proc_SymbolAddress(p, Str8Lit("runtime.allgs"));
    u64 all = list ? Rt_ReadWord(p, list, &ok) : 0, count = list ? Rt_ReadWord(p, list + 8, &ok) : 0;
    u8 *gs = all && count < (1u << 24) ? Rt_ReadBytes(p, arena, all, (u32)count * 8) : 0;
    *out = PushArray(arena, GoStack, gs ? count + 1 : 1);
    u8 *b = PushArrayNoZero(arena, u8, G_READ);
    for (u64 i = 0; gs && i < count; i++) {
        if (w && i % 64 == 63 && !go_watch(w))
            return 0;
        u64 src = GetLE(gs + i * 8, 8);
        u32 len = G_READ, got = 0;
        Proc_ReadMany(p, &src, &b, &len, &got, 1);
        u32 status = got == len ? (u32)GetLE(b + g->status, 4) & 0xfff : DEAD;
        if (!status || status == DEAD || status >= 10)
            continue;
        u64 lo = GetLE(b + g->stack_lo, 8), hi = GetLE(b + g->stack_hi, 8), at = GetLE(b + g->stack_at, 8);
        at = status == SYSCALL && GetLE(b + g->syscall_at, 8) ? GetLE(b + g->syscall_at, 8) : at;
        b32 whole = status == RUNNING || at < lo || at > hi;
        if (lo && hi > lo && hi - lo <= MB(1024))
            (*out)[found++] = (GoStack){ whole ? lo : at, hi, GetLE(b + g->goid, 8), whole };
    }
    return found;
}

/* the program's variables, and what the goroutines have on their stacks */
internal void go_roots(GoCount *c, GoWatch *w) {
    Proc *p = c->p;
    Go *g = c->g;
    go_root(c, w, Proc_SymbolAddress(p, Str8Lit("runtime.data")), Proc_SymbolAddress(p, Str8Lit("runtime.edata")));
    go_root(c, w, Proc_SymbolAddress(p, Str8Lit("runtime.bss")), Proc_SymbolAddress(p, Str8Lit("runtime.ebss")));
    ArenaTemp t = ScratchGet(&c->own, 1);
    GoStack *stacks;
    u32 count = go_stacks(p, g, w, t.arena, &stacks);
    for (u32 i = 0; i < count && (i % 16 || go_watch(w)); i++)
        go_root(c, w, stacks[i].lo, stacks[i].hi);
    ScratchRelease(t);
}

/* false: not all of it yet */
internal b32 go_reach_on(GoCount *c) {
    for (u32 turns = 0; c->queued;) {
        if (go_enough(c, &turns))
            return b_false;
        GoObject const *k = &c->chunks[c->queue[--c->queued]];
        u8 const *b = c->data + (k->addr - c->lo);
        if (k->cls == GO_SMALLP) {
            for (u64 bits = go_bits(c, k); bits; bits &= bits - 1)
                go_reach(c, GetLE(b + 8 * (u64)__builtin_ctzll(bits), 8));
            continue;
        }
        GoType *t = c->by[c->queue[c->queued]]; /* (what these say themselves is known by now) */
        u64 len = k->size - go_header(k);
        b += go_header(k);
        if (!t || t->cut) {
            go_reach_words(c, b, len);
            continue;
        }
        for (u64 i = 0; (i + 1) * t->size <= len; i++)
            for (u32 s = 0; s < t->slot_count; s++)
                go_reach(c, GetLE(b + i * t->size + t->slots[s].off, 8));
    }
    return b_true;
}

/* ---- all of it ---- */

/* the sizes objects come in: Go 1.27's, which have been so for years, unless the program says others */
internal void go_size_classes(Proc *p, Go *g) {
    static u16 const known[68] = { 0,     8,     16,    24,    32,    48,    64,    80,    96,    112,   128,   144,
                                   160,   176,   192,   208,   224,   240,   256,   288,   320,   352,   384,   416,
                                   448,   480,   512,   576,   640,   704,   768,   896,   1024,  1152,  1280,  1408,
                                   1536,  1792,  2048,  2304,  2688,  3072,  3200,  3456,  4096,  4864,  5376,  6144,
                                   6528,  6784,  6912,  8192,  9472,  9728,  10240, 10880, 12288, 13568, 14336, 16384,
                                   18432, 19072, 20480, 21760, 24576, 27264, 28672, 32768 };
    MemCopy(g->class_size, known, sizeof(known));
    u64 at = Proc_SymbolAddress(p, Str8Lit("internal/runtime/gc.SizeClassToSize"));
    at = at ? at : Proc_SymbolAddress(p, Str8Lit("runtime.class_to_size"));
    ArenaTemp t = ScratchGet(0, 0);
    u8 *b = at ? Rt_ReadBytes(p, t.arena, at, 68 * 2) : 0;
    b32 rising = b && !GetLE(b, 2) && GetLE(b + 67 * 2, 2) == 32768;
    for (u32 i = 1; i < 68 && rising; i++)
        rising = GetLE(b + i * 2, 2) > GetLE(b + i * 2 - 2, 2);
    for (u32 i = 0; i < 68 && rising; i++)
        g->class_size[i] = (u16)GetLE(b + i * 2, 2);
    ScratchRelease(t);
}

/* the program's module, by what `go build` wrote into it: "mod\tgithub.com/x/y\t..." */
internal void go_module(Proc *p, Go *g) {
    b32 ok;
    u64 at = Proc_SymbolAddress(p, Str8Lit("runtime.modinfo"));
    u64 text = at ? Rt_ReadWord(p, at, &ok) : 0, len = text ? Rt_ReadWord(p, at + 8, &ok) : 0;
    ArenaTemp t = ScratchGet(0, 0);
    u8 *b = text && len < MB(4) ? Rt_ReadBytes(p, t.arena, text, (u32)len) : 0;
    String8 rest = Str8(b, b ? len : 0);
    while (rest.size) {
        String8 line = Str8Eat(&rest, '\n');
        if (!Str8Match(Str8Eat(&line, '\t'), Str8Lit("mod")))
            continue;
        g->own = Str8Copy(Rt_KeptArena(p), Str8Eat(&line, '\t'));
        break;
    }
    ScratchRelease(t);
}

/* Their pages, those with pointers in them or the others, some at a time. false: not all could be read, or be watched */
internal b32 go_read_heap(GoCount *c, GoWatch *w, b32 noscan) {
    enum {
        RUN = MB(2), /* between two looks whether a collection came */
        PIECE = KB(256),
        BATCH = 1024
    };
    u64 src[BATCH], room = 0;
    u8 *dst[BATCH];
    u32 len[BATCH], got[BATCH], n = 0;
    for (u32 i = 0; i <= w->n; i++) {
        b32 last = i == w->n;
        if (!last && (w->spans[i].spanclass & 1) != noscan)
            continue;
        u64 from = last ? 0 : w->spans[i].start, to = last ? 0 : from + w->spans[i].npages * GO_PAGE;
        while (from < to || (last && n)) {
            if (n == BATCH || room >= RUN || last) {
                read_threads(c->p, src, dst, len, got, n);
                for (u32 k = 0; k < n; k++)
                    if (got[k] != len[k])
                        return b_false;
                n = 0;
                room = 0;
                if (!go_watch(w))
                    return b_false;
                if (last)
                    break;
            }
            u32 take = (u32)Min(Min(to - from, (u64)PIECE), (u64)RUN - room);
            if (n && src[n - 1] + len[n - 1] == from && len[n - 1] + take <= PIECE) {
                len[n - 1] += take;
            } else {
                src[n] = from;
                dst[n] = c->data + (from - c->lo);
                len[n++] = take;
            }
            room += take;
            from += take;
        }
    }
    return b_true;
}

/* does the collector keep its marks at the end of a span? The span's class is the last byte there then */
internal b32 go_has_marks(GoCount const *c) {
    u32 yes = 0, no = 0;
    for (u32 i = 0; i < c->n && yes + no < 64; i++) {
        GoObject const *k = &c->chunks[i];
        if (k->cls != GO_SMALLP || k->size < 16)
            continue;
        u8 last = c->data[(k->addr & ~(u64)(GO_PAGE - 1)) - c->lo + GO_PAGE - 1];
        b32 is = !(last & 1) && last >> 1 < 68 && c->g->class_size[last >> 1] == k->size;
        *(is ? &yes : &no) += 1;
    }
    return yes > no;
}

typedef struct GoLinks {
    RtCache at;
    HeapTypeLink *items;
    u32 count;
} GoLinks;

/* from each object to what it points to, by type */
internal b32 go_link_on(GoCount *c) {
    GoLinks *links = c->links;
    for (u32 turns = 0; c->at < c->n; c->at++) {
        if (go_enough(c, &turns))
            return b_false;
        u32 i = c->at;
        GoObject const *k = &c->chunks[i];
        if (!c->reached[i] || !c->by[i] || !go_has_pointers(k) || c->what[i] == GO_MAP_HEAD || c->what[i] == GO_CHANNEL)
            continue;
        GoType const *t = c->by[i];
        u64 len = k->size - go_header(k), count = go_items(c, i);
        /* a map's list of tables and the tables are not made of entries */
        if (c->what[i] == GO_MAP_PART && (len % t->size && len < t->size))
            continue;
        u8 const *b = c->data + (k->addr + go_header(k) - c->lo);
        for (u64 e = 0; e < count; e++)
            for (u32 s = 0; s < t->slot_count && (e + 1) * t->size <= len; s++) {
                u32 to = go_chunk_at(c, GetLE(b + e * t->size + t->slots[s].off, 8));
                if (to == ~0u || !c->of[to] || c->what[to] == GO_MAP_PART)
                    continue;
                b32 found;
                u64 pair = ((u64)c->of[i] << 32 | c->of[to]);
                u64 *slot = Rt_CacheSlot(&links->at, pair, &found);
                if (!slot || (!*slot && links->count == GO_LINKS))
                    continue;
                if (!*slot) {
                    links->items[links->count++] = (HeapTypeLink){ c->of[i] - 1, c->of[to] - 1, 0 };
                    *slot = links->count;
                }
                links->items[*slot - 1].count++;
            }
    }
    return b_true;
}

/* what the machine has left, in bytes; 0: not known */
internal u64 go_memory_left(void) {
    char text[2048];
    FILE *f = fopen("/proc/meminfo", "r");
    usize n = f ? fread(text, 1, sizeof(text), f) : 0;
    if (f)
        fclose(f);
    String8 all = Str8((u8 *)text, n), word = Str8Lit("MemAvailable:");
    usize at = Str8FindSubstr(all, word);
    return at == STR8_NOT_FOUND ? 0 : Str8ToU64(Str8Trim(Str8Prefix(Str8Skip(all, at + word.size), 24)), 10) * KB(1);
}

/* where a goroutine says how it is: Go 1.27's, unless its debug info says otherwise */
internal void go_goroutine_layout(Proc *p, Go *g) {
    char const *const members[] = { "stack.lo", "stack.hi", "sched.sp", "syscallsp", "atomicstatus.value", "goid" };
    i64 *const to[] = { &g->stack_lo, &g->stack_hi, &g->stack_at, &g->syscall_at, &g->status, &g->goid };
    i64 const known[] = { 0, 8, 56, 104, 144, 152 };
    i64 off[6];
    u32 width[6];
    b32 said = Dwarf_Layout(p, g->program, Str8Lit("runtime.g"), members, 6, off, width) != 0;
    for (u32 i = 0; i < 6; i++)
        *to[i] = said && off[i] >= 0 && off[i] < 500 ? off[i] : known[i];
}

/* The heap walked, what is in it, and what the program holds on to: read one after the other while it runs (GoWatch). 0: not
 * now */
internal GoCount *go_read_all(Proc *p, Go *g, u32 allocator, Arena *arena) {
    enum {
        ASIDE = MB(128) /* what has no pointers is copied, too, up to so much: for the texts */
    };
    Mappings maps = Proc_Maps(p, arena);
    GoWatch w = { .p = p, .g = g };
    w.spans = go_spans(p, g, arena, &w.n);
    if (!w.n)
        return 0;
    u32 w_begun = w.gen = g->walk_gen;
    u64 lo = w.spans[0].start, hi = w.spans[w.n - 1].start + w.spans[w.n - 1].npages * GO_PAGE, copied = 0, texts = 0;
    u32 n = 0;
    u64 room = 0;
    for (u32 i = 0; i < w.n; i++) {
        room += w.spans[i].nelems;
        *(w.spans[i].spanclass & 1 ? &texts : &copied) += w.spans[i].npages * GO_PAGE;
        for (u64 k = 0; k < (w.spans[i].nelems + 7) / 8; k++)
            n += (u32)__builtin_popcount(w.spans[i].used[k]);
    }
    if (!n)
        return 0;
    /* the copy lies on the machine of whoever looks: no more than a quarter of what is left */
    u64 left = go_memory_left();
    if (hi - lo > GB(256) || (left && copied + 2 * room * GO_PER_OBJECT > left / 4) || room >> 31)
        return 0;

    Arena *own = ArenaAlloc(GB(4) + 2 * room * GO_PER_OBJECT + (hi - lo) / 1024), *heap = ArenaAlloc(hi - lo + GB(4));
    GoCount *c = PushStruct(own, GoCount);
    *c = (GoCount){ .p = p, .g = g, .arena = own, .own = own, .heap = heap, .lo = lo, .hi = hi, .maps = maps };
    c->data = PushArrayNoZero(heap, u8, hi - lo);
    b32 whole = go_read_heap(c, &w, b_false);
    if (whole)
        go_roots(c, &w);
    whole = whole && go_watch(&w);
    if (whole && w.gen != GO_NO_GEN && texts <= ASIDE && (!left || copied + texts < left / 4)) {
        whole = go_read_heap(c, &w, b_true) && go_watch(&w);
        c->texts = b_true;
    }
    Chunk *chunks = whole ? go_objects(g, w.spans, w.n, allocator, arena, &n) : 0;
    if (!chunks || !n) {
        go_let_go(c);
        return 0;
    }
    c->n = n;
    c->gen = w.gen;
    c->copied = copied + (c->texts ? texts : 0);
    c->spans = PushArrayNoZero(heap, GoSpan, w.n);
    MemCopy(c->spans, w.spans, w.n * sizeof(GoSpan));
    go_index(c, w.spans, w.n);
    c->most = c->room + (c->gen == w_begun ? 0 : c->room);
    u32 new_cap = 1 << 16;
    while (c->most > c->room && new_cap < 2 * c->room && new_cap < 1u << 22)
        new_cap *= 2;
    c->new_at = Rt_CacheMake(own, new_cap);
    c->chunks = PushArrayNoZero(own, GoObject, c->most);
    for (u32 i = 0; i < n; i++)
        c->chunks[i] = (GoObject){ chunks[i].addr, chunks[i].size, chunks[i].cls };
    go_place_all(c);
    /* what says its type itself: a big one's is in its span, and that is of this walk */
    c->by = PushArray(own, GoType *, c->most);
    c->slices = PushArray(own, GoSlice, c->most);
    for (u32 i = 0; i < n; i++) {
        if (chunks[i].cls != GO_HEADER && chunks[i].cls != GO_LARGE)
            continue;
        u64 data;
        GoType *t = go_type_of(p, g, &chunks[i], c->data + (chunks[i].addr - lo), 8, &data);
        if (!t || !t->size)
            continue;
        go_slots(p, g, t);
        c->by[i] = t;
    }
    return c;
}

/* all that is needed to work on it. 0: not now */
internal GoCount *go_begin(Proc *p, Go *g, u32 allocator, Arena *arena) {
    enum {
        TRIES = 3,
        MOST = 12, /* as long as they take no longer than TRY_MS together: of a small heap */
        TRY_MS = 100
    };
    if (!g->class_size[1]) {
        go_size_classes(p, g);
        go_module(p, g);
        go_goroutine_layout(p, g);
    }
    if (!g->vars_asked) { /* (before anything is followed: a closure asks for it, too) */
        g->vars_asked = b_true;
        if (!Dwarf_Globals(p, Proc_Maps(p, arena), g->program, Rt_KeptArena(p), &g->vars))
            MemZero(&g->vars, sizeof(g->vars));
        go_dw_types(p, g);
    }
    GoCount *c = 0;
    u64 since = OS_NowMs();
    for (u32 i = 0; !c && (i < TRIES || (i < MOST && OS_NowMs() - since < TRY_MS)); i++) {
        ArenaTemp t = ArenaTempBegin(arena);
        c = go_read_all(p, g, allocator, arena);
        ArenaTempEnd(t);
    }
    if (!c)
        return 0;
    Arena *own = c->own;
    u32 n = c->n;
    c->reached = PushArray(own, u8, c->most);
    c->of = PushArray(own, u32, c->most);
    c->what = PushArray(own, u8, c->most);
    c->queue_cap = 2 * n + 16;
    c->queue = PushArrayNoZero(own, u32, c->queue_cap);
    c->place_cap = GO_CARRIED;
    c->places = (void *)PushArrayNoZero(own, u8, GO_CARRIED * sizeof(*c->places));
    c->seen = Rt_CacheMake(own, 2 * GO_CARRIED);
    c->tables = Rt_CacheMake(own, 1 << 17);
    c->types_at = Rt_CacheMake(own, 1 << 17);
    for (u32 i = 0; i < c->row_count; i++)
        c->tiny_cap += c->rows[i].size == GO_TINY_BLOCK && c->rows[i].cls == GO_SMALL ? 4 * c->rows[i].count : 0;
    c->tiny = PushArrayNoZero(own, GoTiny, c->tiny_cap + 1);
    c->in_block = PushArray(own, u32, c->most);
    c->cap = 1 << 16;
    c->types = PushArrayNoZero(own, HeapType, c->cap);
    c->links = PushStruct(own, GoLinks);
    c->links->at = Rt_CacheMake(own, 4 * GO_LINKS);
    c->links->items = PushArrayNoZero(own, HeapTypeLink, GO_LINKS);
    g->greentea = (u8)go_has_marks(c);
    g->counts++;
    for (GoRoot const *r = c->roots; r; r = r->next)
        go_reach_words(c, r->bytes, r->len);
    return c;
}

/* those that say their type, as what they are counted */
internal void go_said(GoCount *c) {
    for (u32 i = 0; i < c->n; i++) {
        GoType *t = c->by[i];
        if (!t || c->of[i])
            continue;
        GoObject const *k = &c->chunks[i];
        b32 many = (k->size - go_header(k)) / t->size > 1 && go_size_class(c->g, t->size, b_true) != k->size;
        b32 of_map = Str8HasPrefix(t->name, Str8Lit("map.group["));
        go_give(c, i, t, of_map ? GO_MAP_PART : many ? GO_ARRAY : GO_ONE);
    }
}

internal void go_variables(GoCount *c) {
    Proc *p = c->p;
    Go *g = c->g;
    for (u32 i = 0; i < g->vars.global_count; i++) {
        DwGlobal const *v = &g->vars.globals[i];
        GoType *t = v->type == DW_NONE ? 0 : go_type(p, g, go_dw_address(g, v->type));
        if (!t || !t->size || t->size > MB(64))
            continue;
        go_slots(p, g, t);
        go_place(c, v->addr, t, 1);
    }
}

/* as far as this look has time for; true: all is done */
internal b32 go_go_on(GoCount *c) {
    c->until_ms = OS_NowMs() + GO_LOOK_MS;
    c->maps = Proc_Maps(c->p, c->own); /* (the last look's went with its arena) */
    for (;;) {
        switch (c->step) {
        case GO_REACHES:
            if (!go_reach_on(c))
                return b_false;
            go_said(c);
            break;
        case GO_SAID:
            if (!go_carry_on(c))
                return b_false;
            go_variables(c);
            break;
        case GO_VARIABLES:
            if (!go_carry_on(c))
                return b_false;
            break;
        case GO_LINKING:
            if (!go_link_on(c))
                return b_false;
            break;
        case GO_DONE:
            return b_true;
        }
        c->step++;
    }
}

/* how far it is, in hundredths: by what has been found of what there is, roughly */
internal u32 go_done(GoCount const *c) {
    u32 typed = 0;
    switch (c->step) {
    case GO_REACHES:
        return 5 + (u32)((u64)c->in_use * 25 / Max(c->n, 1u));
    case GO_SAID:
    case GO_VARIABLES:
        for (u32 i = 0; i < c->n; i += 16)
            typed += c->of[i] != 0;
        return 30 + Min((u32)((u64)typed * 16 * 55 / Max(c->n, 1u)), 55u);
    default:
        return 85 + (u32)((u64)c->at * 14 / Max(c->n, 1u));
    }
}

/* What a count leaves for whoever asks for single objects: which are of what type. What is in them is read anew, as long as no
 * collection came since: none is freed but by one. After that another may be where one was, and they are said as they were
 * when they were counted, all of one time, from what was read then */
struct GoKnown {
    Arena *own;
    u32 n, count;
    GoObject *objects;
    u32 *of; /* the type it is counted as, and 1; 0: not known, or dropped by then */
    u8 *what;
    GoType **by;
    u64 *slices;   /* where the slice is that uses most of it, if one does; 0: none was seen */
    String8 *keys; /* by type */
    Arena *heap;   /* of what was read: 0: it isn't kept, it was too much */
    u8 *data;      /* lo..hi */
    u64 lo, hi;
    struct GoRoot *roots;
    GoSpan *spans;
    u32 span_count, gen;
    b32 texts;
};

internal void go_keep(GoCount *c) {
    Go *g = c->g;
    if (g->known && g->known->heap)
        ArenaRelease(g->known->heap);
    if (g->known)
        ArenaRelease(g->known->own);
    u64 most = (u64)c->n + c->tinies;
    Arena *own = ArenaAlloc(most * 48 + MB(64) + c->row_count * sizeof(GoSpan));
    GoKnown *k = g->known = PushStruct(own, GoKnown);
    *k = (GoKnown){ .own = own, .count = c->count, .lo = c->lo, .hi = c->hi, .gen = c->gen, .texts = c->texts };
    k->span_count = c->row_count;
    k->spans = PushArrayNoZero(own, GoSpan, k->span_count);
    MemCopy(k->spans, c->spans, k->span_count * sizeof(GoSpan));
    if (c->gen != GO_NO_GEN && c->copied <= MB(512)) {
        k->heap = c->heap;
        k->data = c->data;
        k->roots = c->roots;
        c->heap = 0;
    }
    k->objects = PushArrayNoZero(own, GoObject, most);
    k->of = PushArrayNoZero(own, u32, most);
    k->what = PushArrayNoZero(own, u8, most);
    k->by = PushArrayNoZero(own, GoType *, most);
    k->slices = PushArrayNoZero(own, u64, most);
    for (u32 i = 0; i < c->n; i++) {
        if (!c->reached[i]) /* what is dropped is somebody else soon */
            continue;
        if (c->what[i] == GO_BLOCK) { /* each in it by itself, by its place */
            for (u32 from = 0, next; from < GO_TINY_BLOCK; from = next) {
                GoTiny const *first = 0;
                for (u32 t = c->in_block[i]; t; t = c->tiny[t - 1].next)
                    if (c->tiny[t - 1].at >= from && (!first || c->tiny[t - 1].at < first->at))
                        first = &c->tiny[t - 1];
                if (!first)
                    break;
                next = first->at + first->len;
                u32 one = k->n++;
                k->objects[one] = (GoObject){ c->chunks[i].addr + first->at, first->len, GO_SMALL };
                k->of[one] = first->of;
                k->what[one] = first->what;
                k->by[one] = first->by;
                k->slices[one] = 0;
            }
            continue;
        }
        u32 at = k->n++;
        k->objects[at] = c->chunks[i];
        k->of[at] = c->of[i];
        k->what[at] = c->what[i];
        k->by[at] = c->by[i];
        k->slices[at] = c->slices[i].at;
    }
    k->keys = PushArray(own, String8, c->count + 1);
    for (u32 i = 0; i < c->count; i++)
        k->keys[i] = Str8Copy(own, c->types[i].key);
}

internal b32 go_types(Proc *p, Chunk const *chunks, u32 n, Arena *arena, HeapTypes *out) {
    MemZero(out, sizeof(*out));
    Go *g = go_ctx(p, 0, arena);
    if (!g || !g->types) {
        out->never =
            Str8Lit("Go's heap is not read without the program's symbols (it was built with -ldflags=-s, or stripped)");
        return b_false;
    }
    if (!g->width[S_LARGETYPE]) {
        out->never = Str8Lit("the heap of a Go older than 1.22 is not read by type: its objects don't say theirs");
        return b_false;
    }
    if (!g->going && n)
        g->going = go_begin(p, g, chunks[0].allocator, arena);
    GoCount *c = g->going;
    if (!c) /* collections one after the other: at the next look then; or no room for the copy */
        return b_false;
    if (!go_go_on(c)) {
        out->working = Max(go_done(c), 1u);
        return b_false;
    }

    u64 dropped = 0, rest = 0;                         /* rest: of blocks of 16 bytes, what nothing known points to */
    u32 *parts = PushArray(c->own, u32, c->count + 1); /* those that are part of one, by type */
    for (u32 i = 0; i < c->n + c->later; i++) {
        if (!c->of[i]) { /* what nobody said the type of; if it is dropped, too, nobody asks */
            *(c->reached[i] ? &out->unread : &dropped) += c->chunks[i].size;
            continue;
        }
        if (!c->reached[i]) {
            dropped += c->chunks[i].size;
            continue;
        }
        if (c->what[i] == GO_BLOCK) {
            u32 told = 0;
            for (u32 k = c->in_block[i]; k; k = c->tiny[k - 1].next) {
                HeapType *h = &c->types[c->tiny[k - 1].of - 1];
                h->count++;
                h->bytes += c->tiny[k - 1].len;
                told += c->tiny[k - 1].len;
            }
            rest += GO_TINY_BLOCK - Min(told, (u32)GO_TINY_BLOCK);
            continue;
        }
        HeapType *h = &c->types[c->of[i] - 1];
        b32 counts = c->what[i] != GO_MAP_PART && c->what[i] != GO_CHANNEL_ITEMS;
        h->count += counts;
        parts[c->of[i] - 1] += !counts;
        h->bytes += c->chunks[i].size;
    }
    out->types = PushArrayNoZero(arena, HeapType, c->count + 1);
    for (u32 i = 0; i < c->count; i++) {
        HeapType t = c->types[i];
        if (!t.count && parts[i]) { /* the maps themselves were not found: nothing known leads to them */
            t.name = Str8Cat2(arena, Str8Lit("parts of a "), t.name);
            t.key = Str8Cat2(arena, Str8Lit("parts:"), t.key);
            t.count = parts[i];
        }
        t.key = Str8Copy(arena, t.key);
        t.module = Str8Copy(arena, t.module);
        t.name = Str8Copy(arena, t.name);
        out->types[i] = t;
    }
    out->count = c->count;
    out->links = PushArrayNoZero(arena, HeapTypeLink, c->links->count + 1);
    MemCopy(out->links, c->links->items, c->links->count * sizeof(HeapTypeLink));
    out->link_count = c->links->count;
    out->counted = b_true; /* what is dropped is told apart */
    out->rooms = PushArray(arena, HeapRoom, 5);
    out->rooms[out->room_count++] =
        (HeapRoom){ Str8Lit("dropped, not collected yet"),
                    Str8Lit("nothing leads to it any more; the next collection takes it"), dropped };
    out->rooms[out->room_count++] =
        (HeapRoom){ Str8Lit("free slots"), Str8Lit("in spans, for objects of their size"), g->slots_free };
    out->rooms[out->room_count++] =
        (HeapRoom){ Str8Lit("the rest of small blocks"),
                    Str8Lit("Go puts what is less than 16 bytes together; between them, and what is gone"), rest };
    out->rooms[out->room_count++] = (HeapRoom){ Str8Lit("the goroutines' stacks"), Str8(0, 0), g->stacks };
    /* pages without a span, still in memory: Go counts them */
    char const *free_member[1] = { "heapFree" };
    i64 free_off;
    u32 free_width;
    u64 pacer = Proc_SymbolAddress(p, Str8Lit("runtime.gcController"));
    b32 ok = b_false;
    if (pacer &&
        Dwarf_Layout(p, g->program, Str8Lit("runtime.gcControllerState"), free_member, 1, &free_off, &free_width) &&
        free_off >= 0) {
        u64 bytes = Rt_ReadWord(p, pacer + (u64)free_off, &ok);
        if (ok && bytes < GB(1024))
            out->rooms[out->room_count++] = (HeapRoom){
                Str8Lit("free pages Go keeps"),
                Str8Lit("for what comes next; after a while it gives them back (debug.FreeOSMemory at once)"), bytes
            };
    }
    String8 later = !c->later ? Str8(0, 0)
                              : Str8F(arena,
                                      ". %u of the objects came while the heap was read: what only they lead to isn't "
                                      "counted",
                                      c->later);
    out->told =
        Str8F(arena,
              "the program's own: the package main%s%.*s. What nothing leads to any more, and no collection has "
              "taken yet, is said apart%s%.*s",
              g->own.size ? ", and those of its module, " : "", Str8Expand(g->own),
              g->vars.global_count ? ""
                                   : ". Without debug info (-ldflags=-w leaves it out) the types of the program's "
                                     "variables aren't known: what only they lead to is \"in use, not read\"",
              Str8Expand(later));
    go_keep(c);
    go_let_go(c);
    g->going = 0;
    return b_true;
}

/* ---- single objects ---- */

enum {
    GO_ITEMS_SHOWN = 16, /* of an array or a map */
    GO_FIELDS_SHOWN = 64,
    GO_SAID_MOST = 80,
};

typedef struct {
    Proc *p;
    Go *g;
    GoKnown const *k;
    Arena *arena;
    ObjectField *fields;
    u32 count;
    u64 full; /* of the value said last, if that is its beginning only */
    /* one of them whole: the field of that place (~0: none), at most so many letters of it */
    u32 which;
    u64 most, all;
    String8 whole;
    b32 then; /* as it was when it was counted */
} GoSaying;

internal u32 go_known_at(GoKnown const *k, u64 addr) {
    u32 lo = 0, hi = k->n;
    while (lo < hi) {
        u32 mid = lo + (hi - lo) / 2;
        if (k->objects[mid].addr <= addr)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo && addr < k->objects[lo - 1].addr + k->objects[lo - 1].size ? lo - 1 : ~0u;
}

internal String8 go_known_key(GoKnown const *k, u32 at) {
    return at != ~0u && k->of[at] ? k->keys[k->of[at] - 1] : Str8(0, 0);
}

/* is it in Go's own memory? */
internal b32 go_known_heap(GoKnown const *k, u64 addr) {
    return addr >= (k->lo & ~(u64)(MB(64) - 1)) && addr < ((k->hi + MB(64) - 1) & ~(u64)(MB(64) - 1));
}

/* of an object, as it was read when it was counted; 0: not known */
internal u8 *go_bytes_then(GoKnown const *k, u64 addr, u64 len) {
    u32 at = k->data ? go_known_at(k, addr) : ~0u;
    if (at == ~0u || (!k->texts && !go_has_pointers(&k->objects[at])))
        return 0;
    /* (in a block of 16 of several each is known by itself) */
    u64 end = k->objects[at].addr + k->objects[at].size;
    return addr + len <= end ? k->data + (addr - k->lo) : 0;
}

internal u8 *go_bytes(GoSaying *y, u64 addr, u32 len) {
    if (y->then && go_known_heap(y->k, addr))
        return go_bytes_then(y->k, addr, len);
    return Rt_ReadBytes(y->p, y->arena, addr, len);
}

/* a text in quotes, or how long it is if it can't be read */
internal String8 go_quoted(GoSaying *y, u64 ptr, u64 len) {
    u32 want = (u32)Min(len, (u64)GO_SAID_MOST - 8);
    u8 *b = ptr && want ? go_bytes(y, ptr, want) : 0;
    y->full = len > want ? len : 0;
    if (len && !b)
        return Str8F(y->arena, "%llu bytes", (unsigned long long)len);
    return Str8F(y->arena, "\"%.*s%s\"", Str8Expand(Rt_Text(y->arena, b, want, want)), len > want ? "..." : "");
}

/* a map's entries: `used` is its first word */
internal String8 go_entries(GoSaying *y, u64 addr) {
    u8 const *b = go_bytes(y, addr, 8);
    u64 used = b ? GetLE(b, 8) : 0;
    return b ? Str8F(y->arena, "%llu entr%s", (unsigned long long)used, used == 1 ? "y" : "ies") : Str8(0, 0);
}

/* how many of an array's places a slice uses */
internal String8 go_used(Arena *arena, u64 used, u64 all) {
    return used == all ? Str8F(arena, "%llu of them", (unsigned long long)all)
                       : Str8F(arena, "%llu used of %llu", (unsigned long long)used, (unsigned long long)all);
}

/* a value of this type, in a few words; and if it leads to an object, to which (*to). Empty: it is one of many parts */
internal String8 go_say(GoSaying *y, GoType const *t, u8 const *b, u64 *to) {
    Arena *a = y->arena;
    u64 w = t->size >= 8 ? GetLE(b, 8) : GetLE(b, (u32)t->size);
    *to = 0;
    switch (t->kind) {
    case K_BOOL:
        return b[0] ? Str8Lit("true") : Str8Lit("false");
    case K_FLOAT32: {
        f32 v;
        MemCopy(&v, b, 4);
        return Rt_Real(a, v, 4);
    }
    case K_FLOAT64: {
        f64 v;
        MemCopy(&v, b, 8);
        return Rt_Real(a, v, 8);
    }
    case K_STRING:
        *to = w;
        return go_quoted(y, w, GetLE(b + 8, 8));
    case K_SLICE:
        *to = w;
        if (!w)
            return Str8Lit("nil");
        GoType *el = go_type(y->p, y->g, t->elem);
        if (el && el->kind == K_UINT8)
            return go_quoted(y, w, GetLE(b + 8, 8));
        y->full = GetLE(b + 8, 8);
        return go_used(a, GetLE(b + 8, 8), GetLE(b + 16, 8));
    case K_INTERFACE: {
        u64 value = GetLE(b + 8, 8), type = w;
        if (!w)
            return Str8Lit("nil");
        *to = value;
        b32 ok = b_true;
        type = t->len ? Rt_ReadWord(y->p, w + 8, &ok) : w;
        GoType *is = ok ? go_type(y->p, y->g, type) : 0;
        if (!is)
            return Str8(0, 0);
        if (!is->direct && is->size && is->size <= 64 && is->kind != K_STRUCT && is->kind != K_ARRAY) {
            u64 unused; /* a number or a text says itself */
            u8 *v = go_bytes(y, value, (u32)is->size);
            String8 says = v ? go_say(y, is, v, &unused) : Str8(0, 0);
            return Str8F(a, "%.*s %.*s", Str8Expand(is->name), Str8Expand(says));
        }
        return is->name;
    }
    case K_MAP:
        *to = w;
        return w ? go_entries(y, w) : Str8Lit("nil");
    case K_CHAN: {
        *to = w;
        u8 *h = w ? go_bytes(y, w, 16) : 0;
        return !w  ? Str8Lit("nil")
               : h ? Str8F(a, "%llu waiting, at most %llu", (unsigned long long)GetLE(h, 8),
                           (unsigned long long)GetLE(h + 8, 8))
                   : Str8(0, 0);
    }
    case K_POINTER:
    case K_UNSAFEPTR:
    case K_FUNC:
        *to = w;
        return w ? Str8(0, 0) : Str8Lit("nil");
    }
    if (t->kind >= K_INT && t->kind <= K_UINTPTR && t->size && t->size <= 8) {
        u32 spare = 64 - (u32)t->size * 8;
        return t->kind <= K_INT64 ? Str8F(a, "%lld", (long long)((i64)(w << spare) >> spare))
                                  : Str8F(a, "%llu", (unsigned long long)w);
    }
    return Str8(0, 0);
}

/* a time.Time: the second and its billionths, in one of two ways (its top bit says which: with it the word has both, the
 * seconds from 1885 on; else the second word has them, from the year 1 on). Said in UTC, wherever its own clock is */
internal String8 go_say_time(Arena *arena, u8 const *b) {
    u64 wall = GetLE(b, 8);
    i64 secs = (i64)GetLE(b + 8, 8), from = -62135596800; /* the year 1, by 1970's clock */
    if (!wall && !secs)
        return Str8Lit("no time yet");
    if (wall >> 63)
        secs = (i64)(wall << 1 >> 31) + 59453308800; /* 1885, from the year 1 */
    time_t at = (time_t)(secs + from);
    struct tm tm;
    if (!gmtime_r(&at, &tm) || tm.tm_year > 9999)
        return Str8(0, 0);
    return Str8F(arena, "%04d-%02d-%02d %02d:%02d:%02d.%03u UTC", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                 tm.tm_hour, tm.tm_min, tm.tm_sec, (u32)(wall & ((1u << 30) - 1)) / 1000000);
}

/* so many bytes of text as they are, cut between two letters; empty if they are none */
internal String8 go_text(GoSaying *y, u64 ptr, u64 len) {
    u64 want = Min(len, Min(y->most * 4, (u64)MB(16))), letters = 0, end = 0;
    u8 *b = ptr && want ? go_bytes(y, ptr, (u32)want) : 0;
    while (b && end < want && letters < y->most) {
        u8 c = b[end];
        u32 n = c < 0x80 ? 1 : (c & 0xe0) == 0xc0 ? 2 : (c & 0xf0) == 0xe0 ? 3 : (c & 0xf8) == 0xf0 ? 4 : 0;
        b32 plain = n && !(c < 32 && c != '\n' && c != '\t' && c != '\r');
        if (end + n > want && want < len)
            break; /* the cut is in the middle of it */
        for (u32 i = 1; plain && i < n; i++)
            plain = end + i < want && (b[end + i] & 0xc0) == 0x80;
        if (!plain)
            return Str8(0, 0);
        end += n;
        letters++;
    }
    y->all = len;
    return Str8(b, b ? end : 0);
}

/* the value whole: a text as it is, of a list its first items */
internal void go_say_whole(GoSaying *y, GoType const *t, u8 const *b) {
    enum {
        ITEMS = 300
    };
    if (t->kind == K_STRING) {
        y->whole = go_text(y, GetLE(b, 8), GetLE(b + 8, 8));
        return;
    }
    GoType *el = t->kind == K_SLICE ? go_type(y->p, y->g, t->elem) : 0;
    u64 ptr = el ? GetLE(b, 8) : 0, len = el ? GetLE(b + 8, 8) : 0;
    if (!ptr || !el->size || el->size > KB(4))
        return;
    if (el->kind == K_UINT8) {
        y->whole = go_text(y, ptr, len);
        return;
    }
    u64 n = Min(len, (u64)ITEMS), unused;
    u8 *items = n ? go_bytes(y, ptr, (u32)(n * el->size)) : 0;
    String8List said = { 0 };
    for (u64 i = 0, letters = 0; items && i < n && letters < y->most; i++) {
        String8 one = go_say(y, el, items + i * el->size, &unused);
        one = one.size ? one : el->name;
        letters += one.size + 1;
        Str8ListPush(y->arena, &said, one);
    }
    y->all = len;
    y->whole = Str8ListJoin(y->arena, &said, Str8Lit("\n"));
}

internal void go_say_field(GoSaying *y, GoType const *t, u8 const *b, u64 off, String8 name, u32 depth) {
    if (!t || y->count == GO_FIELDS_SHOWN || depth > 6)
        return;
    Arena *a = y->arena;
    if (t->kind == K_STRUCT && t->size == 24 && Str8Match(t->package, Str8Lit("time")) &&
        Str8Match(t->name, Str8Lit("time.Time"))) {
        y->fields[y->count++] =
            (ObjectField){ .name = name, .off = (u32)off, .len = 24, .says = go_say_time(y->arena, b) };
        return;
    }
    if (t->kind == K_STRUCT && t->field_count) { /* one in it is shown by its fields: "home.city" */
        for (u32 i = 0; i < t->field_count; i++) {
            GoType *f = go_type(y->p, y->g, t->fields[i].type);
            if (!f || !f->size || Str8Match(t->fields[i].name, Str8Lit("_")) || t->fields[i].off + f->size > t->size)
                continue;
            String8 path =
                name.size ? Str8F(a, "%.*s.%.*s", Str8Expand(name), Str8Expand(t->fields[i].name)) : t->fields[i].name;
            go_say_field(y, f, b + t->fields[i].off, off + t->fields[i].off, path, depth + 1);
        }
        return;
    }
    if (t->kind == K_ARRAY) {
        GoType *el = go_type(y->p, y->g, t->elem);
        ObjectField *f = &y->fields[y->count++];
        *f = (ObjectField){ .name = name, .off = (u32)off, .len = (u32)t->size };
        f->says = el && el->kind == K_UINT8 ? Str8F(a, "\"%.*s\"", Str8Expand(Rt_Text(a, b, Min(t->len, 40ull), 40)))
                                            : Str8F(a, "%llu of them", (unsigned long long)t->len);
        return;
    }
    u64 to;
    y->full = 0;
    String8 says = go_say(y, t, b, &to);
    u64 full = y->full;
    if (y->which == y->count)
        go_say_whole(y, t, b);
    u32 at = to ? go_known_at(y->k, to) : ~0u;
    y->fields[y->count++] = (ObjectField){ .name = name,
                                           .off = (u32)off,
                                           .len = (u32)t->size,
                                           .says = says,
                                           .to = at == ~0u ? 0 : y->k->objects[at].addr,
                                           .to_key = go_known_key(y->k, at),
                                           .full = full };
}

/* a type's name without its package: `Person` */
internal String8 go_short(GoType const *t) {
    usize dot = Str8FindByte(t->name, '.'), bracket = Str8FindByte(t->name, '[');
    return dot == STR8_NOT_FOUND || bracket < dot ? t->name : Str8Skip(t->name, dot + 1);
}

/* one of an array's, as short as it is still known by: `Person "person-0"`, also behind a pointer to it */
internal String8 go_say_item(GoSaying *y, GoType *t, u8 const *b) {
    u64 to, unused;
    y->full = 0;
    String8 says = go_say(y, t, b, &to);
    if (says.size)
        return says;
    if (t->kind == K_POINTER) {
        t = go_type(y->p, y->g, t->elem);
        b = t && t->size && t->size <= KB(4) ? go_bytes(y, to, (u32)t->size) : 0;
        if (!t || !b)
            return t ? go_short(t) : Str8Lit("?");
    }
    /* its first text says best which it is; else its first two numbers */
    String8 first = Str8(0, 0);
    for (u32 way = 0, n = 0; way < 2 && !first.size && t->kind == K_STRUCT; way++)
        for (u32 i = 0; i < t->field_count && n < 2; i++) {
            GoType *f = go_type(y->p, y->g, t->fields[i].type);
            if (!f || t->fields[i].off + f->size > t->size || (way ? f->kind > K_FLOAT64 : f->kind != K_STRING))
                continue;
            String8 one = go_say(y, f, b + t->fields[i].off, &unused);
            first = Str8F(y->arena, "%.*s%s%.*s", Str8Expand(first), n++ ? ", " : " ", Str8Expand(one));
            n += !way;
            if (!way)
                break;
        }
    if (!first.size)
        return go_short(t);
    b32 text = first.str[1] == '"';
    return Str8F(y->arena, "%.*s %s%.*s%s", Str8Expand(go_short(t)), text ? "" : "{", Str8Expand(Str8Skip(first, 1)),
                 text ? "" : "}");
}

/* An array that slices lead to: its first items, of those that are used; and how many are, as a slice that was seen says it now */
internal String8 go_say_array(GoSaying *y, GoObject const *o, u32 head, GoType *t, u8 const *data, u64 room,
                              u64 slice) {
    enum {
        ITEMS = 3,
        LETTERS = 36
    };
    Arena *a = y->arena;
    u64 all = (o->size - head) / t->size, begin = o->addr + head;
    u8 const *b = slice ? go_bytes(y, slice, 24) : 0;
    u64 ptr = b ? GetLE(b, 8) : 0, used = b ? GetLE(b + 8, 8) : 0, cap = b ? GetLE(b + 16, 8) : 0;
    b32 known = ptr >= begin && ptr < o->addr + o->size && (ptr - begin) % t->size == 0 && used <= cap &&
                cap <= all - (ptr - begin) / t->size;
    /* (what it was made for is less than what it got, by its size) */
    all = known ? (ptr - begin) / t->size + cap : all;
    used = known ? (ptr - begin) / t->size + used : all;
    String8 said = Str8(0, 0);
    u64 i = 0;
    for (; i < Min(used, (u64)ITEMS) && (i + 1) * t->size <= room; i++) {
        String8 one = go_say_item(y, t, data + i * t->size);
        if (i && said.size + one.size > LETTERS)
            break;
        if (one.size > LETTERS)
            one = Str8F(a, "%.*s...", Str8Expand(Str8PrefixUtf8(one, LETTERS)));
        said = Str8F(a, "%.*s%s%.*s", Str8Expand(said), i ? ", " : "", Str8Expand(one));
    }
    y->full = 0;
    said = Str8F(a, "[%.*s%s]", Str8Expand(said), i == used ? "" : i ? ", ..." : "...");
    if (i == all)
        return said;
    return known ? Str8F(a, "%.*s: %.*s", Str8Expand(go_used(a, used, all)), Str8Expand(said))
                 : Str8F(a, "%llu places: %.*s", (unsigned long long)all, Str8Expand(said));
}

/* a group of a map's entries: 8 bytes that say which of its 8 places are taken (their top bit: free), then those */
internal void go_say_group(GoSaying *y, GoType *group, u64 addr) {
    GoType *slots = group && group->field_count == 2 ? go_type(y->p, y->g, group->fields[1].type) : 0;
    GoType *slot = slots && slots->kind == K_ARRAY && slots->len == 8 ? go_type(y->p, y->g, slots->elem) : 0;
    u8 *b = slot && slot->field_count == 2 && group->size <= KB(64) ? go_bytes(y, addr, (u32)group->size) : 0;
    for (u32 i = 0; b && i < 8 && y->count < GO_ITEMS_SHOWN; i++) {
        if (b[i] & 0x80)
            continue;
        u64 at = group->fields[1].off + i * slot->size, unused;
        GoType *key = go_type(y->p, y->g, slot->fields[0].type), *value = go_type(y->p, y->g, slot->fields[1].type);
        if (!key || !value)
            return;
        String8 name = go_say(y, key, b + at, &unused);
        if (value->kind == K_STRUCT || !value->size) {
            y->fields[y->count++] = (ObjectField){ .name = name, .says = value->size ? value->name : Str8(0, 0) };
            continue;
        }
        go_say_field(y, value, b + at + slot->fields[1].off, 0, name, 5);
        if (y->count) /* (where it is, is in another object than the map's first part) */
            y->fields[y->count - 1].off = y->fields[y->count - 1].len = 0;
    }
}

internal void go_say_map(GoSaying *y, GoType *group, u8 const *b) {
    u64 dir = GetLE(b + 16, 8), tables = GetLE(b + 24, 8);
    if (!dir || !group)
        return;
    if (!tables) {
        go_say_group(y, group, dir);
        return;
    }
    u8 *list = go_bytes(y, dir, (u32)Min(tables, 64ull) * 8);
    for (u64 i = 0; list && i < Min(tables, 64ull) && y->count < GO_ITEMS_SHOWN; i++) {
        u64 table = GetLE(list + i * 8, 8);
        if (i && table == GetLE(list + i * 8 - 8, 8))
            continue;
        u8 *t = go_bytes(y, table, 32);
        for (u64 k = 0; t && k <= Min(GetLE(t + 24, 8), 63ull) && y->count < GO_ITEMS_SHOWN; k++)
            go_say_group(y, group, GetLE(t + 16, 8) + k * group->size);
    }
}

/* false: something else is there by now, as far as can be told. then: as it was when it was counted */
internal b32 go_object_read(Proc *p, Go *g, GoKnown const *k, u32 at, b32 then, Arena *arena, HeapObject *out,
                            GoSaying *whole) {
    GoObject const *o = &k->objects[at];
    GoType *t = k->by[at];
    u32 len = (u32)Min((u64)o->size, (u64)KB(64)), head = o->cls == GO_HEADER ? 8 : 0;
    GoSaying y = { p, g, k, arena, .fields = PushArray(arena, ObjectField, GO_FIELDS_SHOWN + 1), .which = ~0u };
    y.then = then;
    u8 *b = go_bytes(&y, o->addr, len);
    if (!b)
        return b_false;
    if (head && k->what[at] <= GO_ARRAY && GetLE(b, 8) != t->addr)
        return b_false;
    if (!then && o->cls == GO_SMALLP && t &&
        (k->what[at] == GO_ONE || k->what[at] == GO_CLOSURE)) { /* pointers where its type has some? */
        u64 page = o->addr & ~(u64)(GO_PAGE - 1);
        u8 *end = Rt_ReadBytes(p, arena, page + GO_PAGE - 256, 256);
        u8 const *bits = end ? end + (g->greentea && o->size >= 16 ? 0 : 128) : 0;
        for (u32 s = 0; bits && s < t->slot_count; s++) {
            u64 word = (o->addr - page + t->slots[s].off) / 8;
            if (!(bits[word / 8] >> (word % 8) & 1))
                return b_false;
        }
    }
    if (whole)
        y.which = whole->which, y.most = whole->most;
    *out = (HeapObject){ .addr = o->addr, .size = (u32)Min((u64)o->size, 0xffffffffull), .key = go_known_key(k, at) };
    u8 const *data = b + head;
    u64 room = len - head, unused;
    switch (k->what[at]) {
    case GO_TEXT: /* how long it is, only what points to it knows: up to its first 0 it is text for certain */
        for (room = 0; room < len && b[room];)
            room++;
        out->data = o->addr;
        out->data_len = room;
        out->says =
            Str8F(arena, "\"%.*s%s\"", Str8Expand(Rt_Text(arena, b, Min(room, 72ull), 72)), room > 72 ? "..." : "");
        break;
    case GO_ONE:
        go_say_field(&y, t, data, head, Str8(0, 0), 0);
        if (t->kind != K_STRUCT) /* a number by itself */
            out->says = go_say(&y, t, data, &unused);
        break;
    case GO_CLOSURE:
        if (t && t->size <= room)
            go_say_field(&y, t, data, head, Str8(0, 0), 0);
        break;
    case GO_ARRAY: {
        u64 count = (o->size - head) / t->size;
        if (t->kind == K_UINT8) {
            out->data = o->addr + head;
            out->data_len = o->size - head;
        }
        out->says = t->kind == K_UINT8
                        ? Str8F(arena, "\"%.*s%s\"", Str8Expand(Rt_Text(arena, data, Min(room, 60ull), 60)),
                                room > 60 ? "..." : "")
                        : go_say_array(&y, o, head, t, data, room, k->slices[at]);
        for (u64 i = 0; t->kind != K_UINT8 && i < Min(count, (u64)GO_ITEMS_SHOWN) && (i + 1) * t->size <= room; i++)
            go_say_field(&y, t, data + i * t->size, head + i * t->size, Str8F(arena, "[%llu]", (unsigned long long)i),
                         0);
        break;
    }
    case GO_MAP_HEAD:
        out->says = go_entries(&y, o->addr);
        out->full = GetLE(b, 8);
        go_say_map(&y, t, b);
        break;
    case GO_CHANNEL:
        out->says = Str8F(arena, "%llu waiting, at most %llu", (unsigned long long)GetLE(data, 8),
                          (unsigned long long)GetLE(data + 8, 8));
        break;
    }
    out->fields = y.fields;
    out->field_count = y.count;
    if (whole)
        *whole = y;
    return b_true;
}

/* The object as it is now, if it is still the one that was counted; or as it was then; false: that isn't known */
internal b32 go_object(Proc *p, Go *g, GoKnown const *k, u32 at, Arena *arena, HeapObject *out, GoSaying *whole) {
    GoSaying asked = whole ? *whole : (GoSaying){ 0 };
    if (k->gen == GO_NO_GEN || go_gen(p, g) == k->gen) {
        b32 there = go_object_read(p, g, k, at, b_false, arena, out, whole);
        if (k->gen == GO_NO_GEN || go_gen(p, g) == k->gen)
            return there;
        if (whole)
            *whole = asked;
    }
    if (k->data)
        return go_object_read(p, g, k, at, b_true, arena, out, whole);
    /* one collection later: did it leave this one? (What it leads to is what it left, then, too) */
    u32 lo = 0, hi = k->span_count;
    while (lo < hi) {
        u32 mid = lo + (hi - lo) / 2;
        if (k->spans[mid].start <= k->objects[at].addr)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (!lo)
        return b_false;
    GoSpan its = k->spans[lo - 1];
    u64 nth = (k->objects[at].addr - its.start) / its.elemsize;
    if (nth >= its.nelems)
        return b_false;
    its.used = PushArray(arena, u8, (its.nelems + 7) / 8);
    its.used[nth / 8] = (u8)(1u << (nth % 8));
    GoWatch w = { .p = p, .g = g, .spans = &its, .n = 1, .gen = k->gen };
    if (!go_watch(&w) || !its.used[nth / 8] || !go_object_read(p, g, k, at, b_false, arena, out, whole))
        return b_false;
    return go_gen(p, g) == w.gen;
}

/* is it counted as one of this type, by itself? (a map's entries are part of the map) */
internal b32 go_is_of(GoKnown const *k, u32 at, String8 key) {
    return k->of[at] && k->what[at] != GO_MAP_PART && k->what[at] != GO_CHANNEL_ITEMS &&
           Str8Match(k->keys[k->of[at] - 1], key);
}

internal u32 go_values(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, u64 skip, u32 max,
                       HeapObject *out) {
    Unused(chunks);
    Unused(n);
    Go *g = go_ctx(p, 0, arena);
    GoKnown const *k = g ? g->known : 0;
    u32 count = 0;
    u8 *of = k ? PushArray(arena, u8, k->count + 1) : 0; /* (a type may be there by several places) */
    for (u32 i = 0; k && i < k->count; i++)
        of[i] = Str8Match(k->keys[i], key);
    for (u32 i = 0; k && i < k->n && count < max; i++) {
        if (!k->of[i] || !of[k->of[i] - 1] || k->what[i] == GO_MAP_PART || k->what[i] == GO_CHANNEL_ITEMS)
            continue;
        if (skip) {
            skip--;
            continue;
        }
        count += go_object(p, g, k, i, arena, &out[count], 0);
    }
    return count;
}

internal String8 go_value_whole(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, u64 addr, u64 mark,
                                u64 when, u32 field, u64 most, u64 *all) {
    Unused(chunks);
    Unused(n);
    Unused(mark);
    *all = 0;
    Go *g = go_ctx(p, 0, arena);
    GoKnown const *k = g ? g->known : 0;
    u32 at = k && !when ? go_known_at(k, addr) : ~0u;
    HeapObject x;
    GoSaying y = { .which = field, .most = most };
    if (at == ~0u || k->objects[at].addr != addr || !go_is_of(k, at, key) || !go_object(p, g, k, at, arena, &x, &y))
        return Str8(0, 0);
    if (field == ~0u && x.data_len) { /* the object itself is the text */
        y.most = most;
        y.whole = go_text(&y, x.data, x.data_len);
    }
    *all = y.all;
    return y.whole;
}

internal b32 go_value_at(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, u64 addr, u64 mark, u64 when,
                         HeapObject *out) {
    Unused(chunks);
    Unused(n);
    Unused(mark);
    Go *g = go_ctx(p, 0, arena);
    GoKnown const *k = g ? g->known : 0;
    u32 at = k && !when ? go_known_at(k, addr) : ~0u;
    return at != ~0u && k->objects[at].addr == addr && go_is_of(k, at, key) && go_object(p, g, k, at, arena, out, 0);
}

/* Whose the addresses are, of the objects that were counted last: what came since isn't among them. A map's entries are in blocks of
 * their own, and of which map only a search would tell: no object */
internal b32 go_objects_at(Proc *p, Chunk const *chunks, u32 n, Arena *arena, u64 const *addrs, u32 count, Object *out,
                           Field *field_of, ObjectLife *life) {
    Unused(chunks);
    Unused(n);
    Unused(life); /* (its marks are of the last collection, and only if that has ended) */
    Go *g = go_ctx(p, 0, arena);
    if (!g || !g->known)
        return b_false;
    /* (never as it was when it was counted: what stands at the address is asked about, as it is now) */
    GoKnown k = *g->known;
    k.data = 0;
    for (u32 i = 0; i < count; i++) {
        u32 at = go_known_at(&k, addrs[i]);
        Object of;
        if (at == ~0u || !go_is_of(&k, at, go_known_key(&k, at)) || !go_object(p, g, &k, at, arena, &of, 0))
            continue;
        Rt_ObjectOf(&of, addrs[i], &out[i], &field_of[i]);
    }
    return b_true;
}

/* the name of the field of t that is at off */
internal String8 go_field_at(Proc *p, Go *g, Arena *arena, GoType *t, u64 off, u32 depth) {
    if (!t || depth > 8)
        return Str8(0, 0);
    if (t->kind == K_ARRAY && t->len) {
        GoType *el = go_type(p, g, t->elem);
        if (!el || !el->size)
            return Str8(0, 0);
        String8 in = go_field_at(p, g, arena, el, off % el->size, depth + 1);
        return Str8F(arena, "[%llu]%s%.*s", (unsigned long long)(off / el->size), in.size ? "." : "", Str8Expand(in));
    }
    for (u32 i = 0; t->kind == K_STRUCT && i < t->field_count; i++) {
        GoType *f = go_type(p, g, t->fields[i].type);
        if (!f || off < t->fields[i].off || off >= t->fields[i].off + f->size)
            continue;
        String8 in = go_field_at(p, g, arena, f, off - t->fields[i].off, depth + 1);
        return in.size ? Str8F(arena, "%.*s.%.*s", Str8Expand(t->fields[i].name), Str8Expand(in)) : t->fields[i].name;
    }
    return Str8(0, 0);
}

/* what points into [lo, hi): looked for in every object that is in use, then among the variables, then on the stacks */
internal u32 go_held_by(Proc *p, Chunk const *chunks, u32 n, Arena *arena, u64 addr, u32 max, HeapObject *out,
                        ObjectField *field_of) {
    Unused(chunks);
    Unused(n);
    enum {
        BATCH = 512
    };
    Go *g = go_ctx(p, 0, arena);
    GoKnown const *k = g ? g->known : 0;
    u32 target = k ? go_known_at(k, addr) : ~0u, count = 0;
    if (target == ~0u)
        return 0;
    u64 lo = k->objects[target].addr, hi = lo + k->objects[target].size;
    b32 then = k->data && go_gen(p, g) != k->gen;
again:
    count = 0;
    ArenaTemp t = ScratchGet(&arena, 1);
    for (u32 i = 0; i < k->n;) {
        ArenaTemp now = ArenaTempBegin(t.arena);
        u64 src[BATCH];
        u8 *dst[BATCH];
        u32 len[BATCH], got[BATCH], which[BATCH], b = 0;
        for (u64 room = 0; i < k->n && b < BATCH && room < MB(8); i++) {
            u32 cls = k->objects[i].cls;
            if (!k->by[i] || (cls != GO_SMALLP && cls != GO_HEADER && cls != GO_LARGE))
                continue;
            src[b] = k->objects[i].addr;
            len[b] = (u32)Min((u64)k->objects[i].size, (u64)MB(256));
            dst[b] = then ? k->data + (src[b] - k->lo) : PushArrayNoZero(t.arena, u8, len[b]);
            got[b] = len[b];
            room += len[b];
            which[b++] = i;
        }
        if (!then)
            Proc_ReadMany(p, src, dst, len, got, b);
        for (u32 j = 0; j < b; j++) {
            u32 at = which[j], head = k->objects[at].cls == GO_HEADER ? 8 : 0;
            GoType *type = k->by[at];
            b32 plain = k->what[at] == GO_MAP_HEAD || k->what[at] == GO_CHANNEL; /* its pointers are the runtime's */
            u64 found = ~0ull;
            if (plain || type->cut) {
                for (u32 o = head; o + 8 <= got[j] && found == ~0ull; o += 8)
                    found = GetLE(dst[j] + o, 8) - lo < hi - lo ? o : ~0ull;
            } else {
                u64 many =
                    k->what[at] == GO_ONE || k->what[at] == GO_CLOSURE ? 1 : (len[j] - head) / Max(type->size, 1ull);
                for (u64 e = 0; e < many && found == ~0ull && head + (e + 1) * type->size <= got[j]; e++)
                    for (u32 s = 0; s < type->slot_count && found == ~0ull; s++) {
                        u64 o = head + e * type->size + type->slots[s].off;
                        found = GetLE(dst[j] + o, 8) - lo < hi - lo ? o : ~0ull;
                    }
            }
            if (found == ~0ull || at == target)
                continue;
            if (count++ >= max)
                continue;
            HeapObject *h = &out[count - 1];
            ObjectField *f = &field_of[count - 1];
            *h = (HeapObject){ .addr = src[j], .size = len[j], .key = go_known_key(k, at) };
            *f = (ObjectField){ .off = (u32)found, .len = 8, .to = lo, .to_key = go_known_key(k, target) };
            u64 in = (found - head) % Max(type->size, 1ull), nth = (found - head) / Max(type->size, 1ull);
            if (!plain && k->what[at] != GO_MAP_PART) {
                f->name = go_field_at(p, g, arena, type, in, 0);
                if (k->what[at] == GO_ARRAY)
                    f->name = Str8F(arena, "[%llu]%s%.*s", (unsigned long long)nth, f->name.size ? "." : "",
                                    Str8Expand(f->name));
            }
        }
        ArenaTempEnd(now);
    }
    ScratchRelease(t);

    /* a variable of the program: found by its bytes, called by its name */
    Mappings maps = Proc_Maps(p, arena);
    char const *const sections[][2] = { { "runtime.data", "runtime.edata" }, { "runtime.bss", "runtime.ebss" } };
    for (u32 s = 0; s < 2; s++) {
        u64 from = Proc_SymbolAddress(p, Str8C(sections[s][0])), to = Proc_SymbolAddress(p, Str8C(sections[s][1]));
        u8 const *b =
            then && from && to > from ? go_root_at(k->roots, (from + 7) & ~7ull, to - ((from + 7) & ~7ull)) : 0;
        from = b ? (from + 7) & ~7ull : from;
        if (!then && from && to > from && to - from < MB(256))
            b = Rt_ReadBytes(p, arena, from, (u32)(to - from));
        for (u64 o = 0; b && o + 8 <= to - from; o += 8) {
            if (GetLE(b + o, 8) - lo >= hi - lo || count++ >= max)
                continue;
            Symbol v = Proc_DataSymbol(p, maps, from + o, arena);
            out[count - 1] = (HeapObject){ .addr = from + o,
                                           .says = v.name.size ? Str8Cat2(arena, Str8Lit("the variable "), v.name)
                                                               : Str8Lit("a variable") };
            field_of[count - 1] = (ObjectField){ .len = 8, .to = lo, .to_key = go_known_key(k, target) };
        }
    }
    /* a goroutine's stack: any word there that could be it */
    GoStack *stacks;
    u32 all = go_stacks(p, g, 0, arena, &stacks);
    for (u32 i = 0; i < all; i++) {
        u64 len = stacks[i].hi - (stacks[i].lo & ~7ull), from = stacks[i].lo & ~7ull;
        u8 const *b = then            ? go_root_at(k->roots, from, len)
                      : len <= MB(64) ? Rt_ReadBytes(p, arena, from, (u32)len)
                                      : 0;
        u64 at = 0;
        while (b && at + 8 <= len && GetLE(b + at, 8) - lo >= hi - lo)
            at += 8;
        if (!b || at + 8 > len || count++ >= max)
            continue;
        String8 says = Str8F(arena, "the stack of goroutine %llu%s", (unsigned long long)stacks[i].id,
                             stacks[i].whole ? ", or what is left over there" : "");
        out[count - 1] = (HeapObject){ .addr = from + at, .says = says };
        field_of[count - 1] = (ObjectField){ .len = 8, .to = lo, .to_key = go_known_key(k, target) };
    }
    /* (a collection came meanwhile: it is another moment now) */
    if (!then && k->data && go_gen(p, g) != k->gen) {
        then = b_true;
        goto again;
    }
    return count;
}

internal Runtime const Runtime_Go = {
    .name = "go",
    .language = "Go",
    .no_malloc = "it has no malloc to tap (it maps its memory itself): its heap is walked each look, by the program's "
                 "symbols; of one built without them (-ldflags=-s, or stripped) it can't be read",
    .read_max = 1024,
    .walk = go_walk,
    .describe = go_describe,
    .mapping = go_mapping,
    .region = go_region,
    .fields = go_fields,
    .types = go_types,
    .values = go_values,
    .value_at = go_value_at,
    .objects_at = go_objects_at,
    .held_by = go_held_by,
    .value_whole = go_value_whole,
};

HEAP_RUNTIME_EXPORT(Runtime_Go);
