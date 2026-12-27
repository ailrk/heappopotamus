#define _GNU_SOURCE
#include "arch.h"
#include "heap_rt.h"

#include <stdio.h>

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
    u64 from = begins[0].from;
    for (u32 i = 0; i < ArrayCount(begins); i++)
        if (Str8Match(Str8C(begins[i].machine), Str8C(Arch_Here()->name)))
            from = begins[i].from;
    if (!m->path.size && m->lo >= from && m->lo < from + (1ull << 40))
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
    S_COUNT
};

enum {
    GO_PAGE = 8192,
    GO_HEADER_MIN = 512, /* objects bigger than this, with pointers, start with their type */
    GO_SPAN_INUSE = 1,
    GO_TYPES_MAX = 1 << 14,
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
struct GoType {
    u64 addr, size, ptrbytes;
    u8 kind, tflag;
    String8 name;
    u64 elem; /* a pointer's, a slice's, an array's element type; a map's key */
    u64 len;  /* an array's */
    GoField *fields;
    u32 field_count;
};

typedef struct {
    b32 ok;
    String8 program;
    u64 mheap;
    i64 allspans; /* in mheap */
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
} Go;

internal char const *const go_span_members[S_COUNT] = { "startAddr", "npages",    "freeindex", "nelems",   "allocBits",
                                                        "elemsize",  "spanclass", "state.s",   "largeType" };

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
    static i64 const def_off[S_COUNT] = { 24, 32, 48, 50, 64, 104, 98, 99, 152 };
    static u32 const def_width[S_COUNT] = { 8, 8, 2, 2, 8, 8, 1, 1, 8 };
    g->span_size = 160;
    g->allspans = 65864;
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
        char const *heap_members[1] = { "allspans" };
        i64 hoff;
        u32 hw;
        if (Dwarf_Layout(p, g->program, Str8Lit("runtime.mheap"), heap_members, 1, &hoff, &hw) && hoff >= 0)
            g->allspans = hoff;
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
        case K_MAP:
        case K_CHAN:
            ty.elem = GetLE(b + 48, 8);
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
    u64 at; /* where it was read */
    u8 spanclass;
} GoSpan;

internal int go_span_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = ((GoSpan const *)a)->start, y = ((GoSpan const *)b)->start;
    return x < y ? -1 : x > y;
}

/* is it what it was when it was read? buf: room for one */
internal b32 go_span_still(Proc *p, Go *g, GoSpan const *was, u8 *buf) {
    u64 src = was->at;
    u32 len = g->span_size, got = 0;
    Proc_ReadMany(p, &src, &buf, &len, &got, 1);
    return got == len && go_field(g, buf, S_STATE) == GO_SPAN_INUSE && go_field(g, buf, S_START) == was->start &&
           go_field(g, buf, S_NPAGES) == was->npages && go_field(g, buf, S_ELEMSIZE) == was->elemsize;
}

internal Chunk *go_walk(Proc *p, Mappings maps, u32 allocator, Arena *arena, u32 *count) {
    *count = 0;
    Go *g = go_ctx(p, &maps, arena);
    if (!g)
        return 0;
    ArenaClear(g->walk_arena);
    g->large_count = 0;
    b32 ok;
    u64 list = Rt_ReadWord(p, g->mheap + (u64)g->allspans, &ok);
    u64 nspans = ok ? Rt_ReadWord(p, g->mheap + (u64)g->allspans + 8, &ok) : 0;
    if (!ok || !list || nspans > (1u << 22))
        return 0;
    u8 *ptrs = Rt_ReadBytes(p, arena, list, (u32)(nspans * 8));
    if (!ptrs)
        return 0;
    /* the spans in use, read a batch at a time */
    GoSpan *spans = PushArrayNoZero(arena, GoSpan, nspans + 1);
    u32 nuse = 0;
    enum {
        BATCH = 512
    };
    u8 *buf = PushArrayNoZero(arena, u8, (u64)BATCH * g->span_size);
    u64 src[BATCH];
    u8 *dst[BATCH];
    u32 want[BATCH], got[BATCH];
    for (u64 at = 0; at < nspans; at += BATCH) {
        u32 k = (u32)Min((u64)BATCH, nspans - at);
        for (u32 j = 0; j < k; j++) {
            src[j] = GetLE(ptrs + (at + j) * 8, 8);
            dst[j] = buf + (u64)j * g->span_size;
            want[j] = src[j] ? g->span_size : 0;
            got[j] = 0;
        }
        Proc_ReadMany(p, src, dst, want, got, k);
        for (u32 j = 0; j < k; j++) {
            u8 const *s = dst[j];
            if (!want[j] || got[j] != g->span_size || go_field(g, s, S_STATE) != GO_SPAN_INUSE)
                continue;
            GoSpan sp = { go_field(g, s, S_START),        go_field(g, s, S_NPAGES),
                          go_field(g, s, S_ELEMSIZE),     go_field(g, s, S_NELEMS),
                          go_field(g, s, S_FREEINDEX),    go_field(g, s, S_ALLOCBITS),
                          go_field(g, s, S_LARGETYPE),    src[j],
                          (u8)go_field(g, s, S_SPANCLASS) };
            /* checked: a span's objects fit in its pages, its pages are where they are said to be */
            if (!sp.start || (sp.start & (GO_PAGE - 1)) || !sp.npages || sp.npages > (1u << 20) || !sp.elemsize ||
                !sp.nelems || sp.nelems * sp.elemsize > sp.npages * GO_PAGE || sp.freeindex > sp.nelems || !sp.bits)
                continue;
            spans[nuse++] = sp;
        }
    }
    /* by address, so their objects are too (the map wants them so) */
    Sort(spans, nuse, sizeof(GoSpan), go_span_cmp, 0);
    /* they are read while the program takes them back and hands them out anew, so two may lie over each other, of which one
     * is no more. Those are read once more: the one that is still in use there stays */
    u64 end = 0;
    for (u32 i = 0; i < nuse; i++) {
        u64 to = spans[i].start + spans[i].npages * GO_PAGE;
        b32 over = spans[i].start < end || (i + 1 < nuse && spans[i + 1].start < to);
        end = Max(end, to);
        if (over && !go_span_still(p, g, &spans[i], buf))
            spans[i].npages = 0;
    }
    u32 apart = 0;
    end = 0;
    for (u32 i = 0; i < nuse; i++) {
        if (!spans[i].npages || spans[i].start < end) /* (both still are: it is another moment by now) */
            continue;
        end = spans[i].start + spans[i].npages * GO_PAGE;
        spans[apart++] = spans[i];
    }
    nuse = apart;
    /* their allocBits, and their objects in use */
    RtChunks out = { 0 };
    u8 *bits_buf = PushArrayNoZero(arena, u8, (u64)BATCH * 1024);
    u64 *large_addr = PushArrayNoZero(g->walk_arena, u64, nuse + 1),
        *large_type = PushArrayNoZero(g->walk_arena, u64, nuse + 1);
    for (u32 at = 0; at < nuse; at += BATCH) {
        u32 k = Min((u32)BATCH, nuse - at);
        for (u32 j = 0; j < k; j++) {
            src[j] = spans[at + j].bits;
            dst[j] = bits_buf + (u64)j * 1024;
            want[j] = (u32)Min((spans[at + j].nelems + 7) / 8, 1024ull);
            got[j] = 0;
        }
        Proc_ReadMany(p, src, dst, want, got, k);
        for (u32 j = 0; j < k; j++) {
            GoSpan *sp = &spans[at + j];
            b32 noscan = sp->spanclass & 1, large = (sp->spanclass >> 1) == 0;
            u16 cls = large                          ? (noscan ? GO_LARGE_NOSCAN : GO_LARGE)
                      : sp->elemsize > GO_HEADER_MIN ? (noscan ? GO_MEDIUM : GO_HEADER)
                                                     : (noscan ? GO_SMALL : GO_SMALLP);
            if (large && !noscan && sp->large) {
                large_addr[g->large_count] = sp->start;
                large_type[g->large_count++] = sp->large;
            }
            for (u64 i = 0; i < sp->nelems; i++) {
                b32 used = i < sp->freeindex || (i / 8 < got[j] && (dst[j][i / 8] >> (i % 8) & 1));
                if (!used)
                    continue;
                Rt_ChunkAdd(
                    &out, arena,
                    (Chunk){ sp->start + i * sp->elemsize, sp->elemsize, BORN_BEFORE, 0, (u16)allocator, cls, 0 });
            }
        }
    }
    /* the big objects, by address as their spans are: for their types */
    g->large_addr = large_addr;
    g->large_type = large_type;
    *count = out.count;
    return out.items;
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
    if (c->cls == GO_HEADER) {
        *data = 8;
        u64 t = bytes && got >= 8 ? GetLE(bytes, 8) : 0;
        if (!bytes) {
            b32 ok;
            t = Rt_ReadWord(p, c->addr, &ok);
        }
        return go_type(p, g, t);
    }
    if (c->cls == GO_LARGE) {
        u32 lo = Rt_LowerBound(g->large_addr, g->large_count, c->addr);
        return lo < g->large_count && g->large_addr[lo] == c->addr ? go_type(p, g, g->large_type[lo]) : 0;
    }
    return 0;
}

/* "main.Person", or "[]main.Person (room for 12)" for more than one */
internal String8 go_type_text(Arena *arena, GoType *t, u64 room) {
    u64 n = t->size ? room / t->size : 0;
    return n > 1 ? Str8F(arena, "[]%.*s (room for %llu)", Str8Expand(t->name), (unsigned long long)n) : t->name;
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

internal Runtime const Runtime_Go = {
    .name = "go",
    .language = "Go",
    .no_malloc = "it has no malloc to tap (it maps its memory itself): its heap is walked each look, span by span",
    .read_max = 1024,
    .walk = go_walk,
    .describe = go_describe,
    .mapping = go_mapping,
    .region = go_region,
    .fields = go_fields,
};

HEAP_RUNTIME_EXPORT(Runtime_Go);
