#define _GNU_SOURCE
#include "arch.h"
#include "heap_rt.h"

#include <stdio.h>

/* ================================================================== */
/* The threads' stacks                                                 */
/* ================================================================== */

/*
 * A thread's stack is not an allocator's, but it reads as one: its frames one after another from the
 * stack pointer up, each a function's. Here each is a chunk, each thread's stack a region of its own
 * ("Stack: main thread"), before the others on the map, so a stack is found where the heap is looked at
 * and a frame is read as a chunk is: its bytes, and what each is.
 *
 * Where a thread is, it says only while it waits in a system call (its stack pointer, in
 * /proc/PID/task/TID/syscall: no stopping it); a thread that runs is taken where it last waited. Its
 * frames are followed by their frame pointers: a frame's is the address of its caller's, saved, with the
 * address it returns to after it. The first such pair above the stack pointer whose chain goes on is
 * where the following starts; what is under it (the system call's wrapper, a library built without frame
 * pointers) is one chunk, the top of the stack. Past the outermost frame, and for a program built without
 * frame pointers, only the main thread's stack is known to be all stack (its mapping is its own); another
 * thread's has its frames and no more.
 *
 * What of this is the machine's (the record's shape, whether a frame can be followed at all) is in
 * arch.h. A frame ends at its canonical address (Dwarf_FrameBase), and the record is somewhere in it:
 * at its end on x86-64, where the compiler puts it on arm64. Where that address is not known a chunk is
 * cut after the record, and may have the start of its caller's frame missing, or its own end.
 *
 * A frame is its function's by the address its callee returns to; its variables are said by the
 * program's debug info (Dwarf_FrameFields: those kept in the frame, not in registers), and left where
 * debug info can take them as places to type the heap's chunks from (RtFrames).
 */

#define ST_RECORD ((u64)Arch_Here()->frame_record)

enum {
    ST_READ_MAX = 1 << 20, /* bytes of a stack read, from its stack pointer up */
    ST_FRAMES_MAX = 256,   /* of one thread: the innermost; so that a deep one leaves room for others */
    ST_THREADS_MAX = 256,
};

enum {
    ST_FRAME,     /* a function's frame */
    ST_INNERMOST, /* the top of the stack: from the stack pointer to the first frame pointer found */
    ST_ABOVE,     /* past the outermost frame: where the thread started */
    ST_WHOLE,     /* all that is in use: no frame pointers to follow */
};

typedef struct {
    u64 pc, fp;
    u8 kind;
} StFrame;

typedef struct {
    i32 tids[ST_THREADS_MAX]; /* each thread seen, and where it last waited */
    u64 sps[ST_THREADS_MAX];
    u32 thread_count;
    /* the frames of the last walk, by where each starts */
    Arena *walk_arena;
    u64 *frame_at;
    StFrame *frames;
    u32 frame_count;
} St;

/* the threads' names and numbers, by their place in St.tids: for the regions' names and ids (asked without the program). By its
 * number, as a place is given to another thread after it, and whoever had chosen its box would be shown that one */
global char g_stack_names[ST_THREADS_MAX][112];
global i32 g_stack_tids[ST_THREADS_MAX];

internal St *st_ctx(Proc *p) {
    b32 fresh;
    St *s = Rt_Kept(p, "stack", sizeof(St), &fresh);
    if (fresh)
        s->walk_arena = ArenaAlloc(MB(64));
    return s;
}

internal b32 st_code(Mappings maps, u64 addr) {
    Mapping *m = addr > 4096 ? Maps_Find(maps, addr) : 0;
    return m && m->executable;
}

/* a frame's record at off of what was read of a stack (from lo; its top at hi): the caller's frame
 * pointer saved (further up the same stack, or 0 at a thread's start), then an address in code */
internal b32 st_record(Mappings maps, u8 const *b, u64 len, u64 lo, u64 hi, u64 off, u64 *up) {
    if (off + ST_RECORD > len)
        return b_false;
    u64 saved = GetLE(b + off, 8), ret = Arch_ReturnAddress(Arch_Here(), GetLE(b + off + 8, 8));
    if (saved && (saved <= lo + off || saved + ST_RECORD > hi || (saved & 7)))
        return b_false;
    *up = saved;
    return st_code(maps, ret);
}

/* where the frame with its record at fp ends: at its canonical address, if that can be (past the record, and not
 * past the caller's, whose record is at `caller`; 0: it has none); else after the record */
internal u64 st_frame_end(Proc *p, Mappings maps, u64 pc, u64 fp, u64 caller, u64 hi) {
    u64 end;
    b32 said = Dwarf_FrameBase(p, maps, pc, fp, &end) && !(end & 7) && end >= fp + ST_RECORD;
    return said && end <= (caller ? caller : hi) ? end : fp + ST_RECORD;
}

/* a place whose thread has ended; ST_THREADS_MAX: all are there still. (A program that starts a thread for each request has
 * had more than there are places for in minutes, and has few at any time) */
internal u32 st_slot_ended(St const *s, ProcThread const *threads, u32 count) {
    for (u32 slot = 0; slot < s->thread_count; slot++) {
        b32 there = b_false;
        for (u32 i = 0; i < count && !there; i++)
            there = threads[i].tid == s->tids[slot];
        if (!there)
            return slot;
    }
    return ST_THREADS_MAX;
}

/* what is shown of a thread's stack, if not all: behind its name */
internal void st_name_more(u32 slot, String8 shown) {
    char *name = g_stack_names[slot];
    usize size = Str8C(name).size;
    snprintf(name + size, sizeof(g_stack_names[slot]) - size, ", only its %.*s", Str8Expand(shown));
}

/* does the stack go on where it wasn't read any more: is there a frame's record at `at`, which leads on or is the last? */
internal b32 st_goes_on(Proc *p, Mappings maps, u64 at, u64 hi) {
    b32 ok, ok2;
    if (at & 7 || at + ST_RECORD > hi)
        return b_false;
    u64 up = Rt_ReadWord(p, at, &ok), ret = Arch_ReturnAddress(Arch_Here(), Rt_ReadWord(p, at + 8, &ok2));
    return ok && ok2 && st_code(maps, ret) && (!up || (up > at && up < hi));
}

internal Chunk *st_walk(Proc *p, Mappings maps, u32 allocator, Arena *arena, u32 *count) {
    *count = 0;
    St *s = st_ctx(p);
    ArenaClear(s->walk_arena);
    RtChunks out = { 0 };
    u32 cap = ST_THREADS_MAX * 8, nf = 0;
    u64 *frame_at = PushArrayNoZero(arena, u64, cap);
    StFrame *frames = PushArrayNoZero(arena, StFrame, cap);
    b32 fresh;
    RtFrames *roots = Rt_Kept(p, "frames", sizeof(RtFrames), &fresh);
    roots->count = 0;
    RtStacksCut *cut = Rt_StacksCut(p);
    MemZero(cut, sizeof(*cut));
    u32 nthreads = 0;
    ProcThread *threads = Proc_Threads(p, arena, &nthreads);
    b32 none_ended = b_false; /* of those that have a place: not asked again for each of thousands */
    for (u32 i = 0; i < nthreads; i++) {
        ProcThread *th = &threads[i];
        /* its place among those seen; where it is now, or where it last waited */
        u32 slot = 0;
        while (slot < s->thread_count && s->tids[slot] != th->tid)
            slot++;
        if (slot == s->thread_count) {
            if (slot == ST_THREADS_MAX && !none_ended)
                slot = st_slot_ended(s, threads, nthreads), none_ended = slot == ST_THREADS_MAX;
            if (slot == ST_THREADS_MAX) {
                cut->threads++;
                continue;
            }
            s->thread_count = Max(s->thread_count, slot + 1);
            s->tids[slot] = th->tid;
            s->sps[slot] = 0;
        }
        g_stack_tids[slot] = th->tid;
        if (th->tid == Proc_Pid(p))
            snprintf(g_stack_names[slot], sizeof(g_stack_names[slot]), "main thread");
        else
            snprintf(g_stack_names[slot], sizeof(g_stack_names[slot]), "thread %.*s (%d)",
                     (int)Min(th->name.size, (u64)32), th->name.str, th->tid);
        if (th->sp)
            s->sps[slot] = th->sp;
        u64 sp = s->sps[slot] & ~7ull;
        Mapping *m = sp ? Maps_Find(maps, sp) : 0;
        /* a stack: memory of the program's own, not a file's ([stack] is the main thread's) */
        if (!m || !m->readable || !m->writable || (m->path.size && m->path.str[0] != '['))
            continue;
        /* (a program may have dozens of threads, each read every look: a quarter of the most is enough
         * for any but the deepest) */
        b32 main_stack = Str8Match(m->path, Str8Lit("[stack]"));
        u64 hi = m->hi, len = Min(hi - sp, (u64)(main_stack ? ST_READ_MAX : ST_READ_MAX / 4));
        /* (Linux from 6.13 on and glibc from 2.42 on have the threads' stacks side by side in one mapping, and between two a
         * page that can't be read and that the mappings don't tell: there this one ends) */
        u32 const want = (u32)len;
        u32 got = 0;
        u8 *b = PushArrayNoZero(arena, u8, want + 8);
        Proc_ReadMany(p, &sp, &b, &want, &got, 1);
        if (got < want)
            hi = sp + (len = got & ~7u);
        if (!len)
            continue;
        u16 cls = (u16)(slot + 1);
        /* By the unwind tables, for debug info alone (a program without frame pointers has its frames there); what they
         * don't reach is taken from the frame pointers, below */
        u32 const by_tables = roots->count;
        FramesRead by_them = th->sp && th->pc && !(th->sp & 7)
                                 ? Dwarf_Frames(p, maps, th->pc, sp, b, len, ST_FRAMES_MAX, roots)
                                 : Frames_Some;
        b32 whole = by_them == Frames_All;
        u32 const tables_end = roots->count, begun = nf;
        cut->cut |= by_them == Frames_Past;
        b32 more = b_false; /* the stack goes on, and that isn't shown */
#define ST_ADD(lo_, hi_, kind_, pc_, fp_)                                                                              \
    do {                                                                                                               \
        if ((hi_) > (lo_) && nf < cap) {                                                                               \
            Rt_ChunkAdd(&out, arena, (Chunk){ (lo_), (hi_) - (lo_), BORN_BEFORE, 0, (u16)allocator, cls, 0 });         \
            frame_at[nf] = (lo_);                                                                                      \
            frames[nf++] = (StFrame){ (pc_), (fp_), (kind_) };                                                         \
        } else if ((hi_) > (lo_)) {                                                                                    \
            more = b_true;                                                                                             \
        }                                                                                                              \
    } while (0)
        /* The first frame pointer saved whose chain goes on: a record whose caller's is one too. One that leads nowhere is a
         * thread's outermost, or just a 0 that an earlier call left beside an address of code: so it counts only if there is no other.
         * Where the tables know all the frames, it is among those */
        u64 first = ~0ull, last = ~0ull, up, up2, until = len;
        for (u32 k = by_tables; whole && k < tables_end; k++)
            until = k > by_tables ? Max(until, roots->base[k] - sp) : roots->base[k] - sp;
        until = Min(until, len);
        for (u64 off = 0; ST_RECORD && off + ST_RECORD <= until && first == ~0ull; off += 8) {
            if (!st_record(maps, b, len, sp, hi, off, &up))
                continue;
            if (up && st_record(maps, b, len, sp, hi, up - sp, &up2))
                first = off;
            else if (!up && last == ~0ull)
                last = off;
        }
        first = first == ~0ull ? last : first;
        /* how far the stack goes is known of the main thread's alone ([stack] is all its own); another's
         * is in a mapping that may hold more (a neighbour merged with it, a heap: a goroutine's is in Go's),
         * so past its frames nothing is taken for stack */
        b32 own = main_stack;
        if (first == ~0ull) {
            if (own)
                ST_ADD(sp, sp + len, ST_WHOLE, th->pc, 0);
            cut->threads += more;
            if (own && !more && len < hi - sp)
                st_name_more(slot, Str8F(arena, "innermost %.*s", Str8Expand(Rt_SizeText(arena, len))));
            continue;
        }
        st_record(maps, b, len, sp, hi, first, &up);
        u64 from = st_frame_end(p, maps, th->pc, sp + first, up, sp + len); /* where the next frame begins */
        ST_ADD(sp, from, ST_INNERMOST, th->pc, sp + first);
        u64 at = first; /* the record under the frame being added */
        for (u32 depth = 0;; depth++) {
            u64 caller = GetLE(b + at, 8), ret = Arch_ReturnAddress(Arch_Here(), GetLE(b + at + 8, 8));
            if (caller > sp + at && caller - sp + ST_RECORD > len)
                more = more || st_goes_on(p, maps, caller, hi);
            if (!caller || caller - sp + ST_RECORD > len || !st_record(maps, b, len, sp, hi, caller - sp, &up))
                break;
            if (depth == ST_FRAMES_MAX) {
                more = b_true;
                break;
            }
            /* the caller's frame, at the call it is back from */
            u64 end = st_frame_end(p, maps, ret - 1, caller, up, sp + len);
            ST_ADD(from, end, ST_FRAME, ret - 1, caller);
            from = end;
            b32 known = whole;
            for (u32 k = by_tables; k < tables_end && !known; k++)
                known = roots->pc[k] == ret - 1 && roots->base[k] == end;
            if (!known && roots->count < Min(by_tables + ST_FRAMES_MAX, ArrayCount(roots->pc))) {
                roots->pc[roots->count] = ret - 1;
                roots->fp[roots->count] = caller;
                roots->sp[roots->count] = roots->base[roots->count] = 0;
                roots->count++;
            }
            at = caller - sp;
        }
        if (own)
            ST_ADD(from, sp + len, ST_ABOVE, 0, 0);
#undef ST_ADD
        cut->cut |= more;
        cut->threads += more && nf == begun;
        if (more && nf > begun) /* (not how many: that changes as the thread runs, and its name would each time) */
            st_name_more(slot, Str8Lit("innermost calls"));
    }
    cut->of = nthreads;
    cut->cut |= cut->threads > 0;
    /* by where each starts, for what is asked of the chunks after */
    s->frame_at = PushArrayNoZero(s->walk_arena, u64, nf + 1);
    s->frames = PushArrayNoZero(s->walk_arena, StFrame, nf + 1);
    u32 *order = PushArrayNoZero(arena, u32, nf + 1);
    for (u32 i = 0; i < nf; i++)
        order[i] = i;
    for (u32 i = 1; i < nf; i++)
        for (u32 j = i; j > 0 && frame_at[order[j - 1]] > frame_at[order[j]]; j--) {
            u32 x = order[j];
            order[j] = order[j - 1];
            order[j - 1] = x;
        }
    for (u32 i = 0; i < nf; i++) {
        s->frame_at[i] = frame_at[order[i]];
        s->frames[i] = frames[order[i]];
    }
    s->frame_count = nf;
    *count = out.count;
    return out.items;
}

internal StFrame *st_frame(St *s, u64 addr) {
    u32 i = Rt_LowerBound(s->frame_at, s->frame_count, addr);
    return i < s->frame_count && s->frame_at[i] == addr ? &s->frames[i] : 0;
}

internal String8 st_region(u32 cls, Arena *arena, String8 *name) {
    u32 slot = cls ? cls - 1 : 0;
    *name =
        Str8F(arena, "Stack: %s", slot < ST_THREADS_MAX && g_stack_names[slot][0] ? g_stack_names[slot] : "a thread");
    return Str8F(arena, "thread%d", slot < ST_THREADS_MAX ? g_stack_tids[slot] : 0);
}

/* the function an address is in, as people read it; empty if none is known */
internal String8 st_function(Proc *p, Mappings maps, Arena *arena, u64 pc) {
    Symbol sym = pc ? Proc_Symbol(p, maps, pc, arena) : (Symbol){ 0 };
    return sym.name.size ? Sym_Readable(arena, sym.name) : Str8(0, 0);
}

internal void st_describe(Proc *p, Chunk const *chunks, u8 *const *bytes, u32 const *got, u32 n, Arena *arena,
                          Described *out) {
    Unused(bytes);
    Unused(got);
    St *s = st_ctx(p);
    Mappings maps = Proc_Maps(p, arena);
    for (u32 i = 0; i < n; i++) {
        StFrame *f = st_frame(s, chunks[i].addr);
        if (!f)
            continue;
        String8 fn = st_function(p, maps, arena, f->pc);
        switch (f->kind) {
        case ST_FRAME:
            out[i].kind = fn.size ? fn : Str8Lit("a frame");
            break;
        case ST_INNERMOST:
            out[i].kind =
                fn.size ? Str8F(arena, "top of the stack: in %.*s", Str8Expand(fn)) : Str8Lit("top of the stack");
            break;
        case ST_ABOVE:
            out[i].kind = Str8Lit("where the thread started");
            break;
        default:
            out[i].kind = fn.size ? Str8F(arena, "in use, in %.*s (no frame pointers to follow)", Str8Expand(fn))
                                  : Str8Lit("in use (no frame pointers to follow)");
        }
    }
}

internal u32 st_fields(Proc *p, Chunk const *c, PageView const *page, Arena *arena, ChunkField **out) {
    St *s = st_ctx(p);
    StFrame *f = st_frame(s, c->addr);
    if (!f || (f->kind != ST_FRAME && f->kind != ST_INNERMOST))
        return 0;
    RtFields fields = { 0 };
    /* its variables, where its debug info says they are in the frame */
    if (f->kind == ST_FRAME) {
        ChunkField *vars = 0;
        u32 nv = Dwarf_FrameFields(p, Proc_Maps(p, arena), f->pc, f->fp, c->addr, page, arena, &vars);
        for (u32 i = 0; i < nv; i++)
            Rt_FieldAdd(&fields, arena, vars[i].off, vars[i].len, vars[i].note, 0);
    }
    /* its record: its caller's frame pointer, saved, and where it returns to */
    u64 record = f->fp - c->addr;
    if (f->fp >= c->addr && record + ST_RECORD <= c->size) {
        if (Rt_PageHas(page, record, 8))
            Rt_FieldAdd(&fields, arena, record, 8,
                        f->kind == ST_FRAME ? Str8Lit("its caller's frame pointer, saved ->")
                                            : Str8Lit("the frame pointer of the function above, saved ->"),
                        0);
        if (Rt_PageHas(page, record + 8, 8))
            Rt_FieldAdd(&fields, arena, record + 8, 8, Str8Lit("returns to ->"), 0);
    }
    *out = fields.items;
    return fields.count;
}

internal Runtime const Runtime_Stack = {
    .name = "stack",
    .language = "stacks",
    .read_max = 1024,
    .walk = st_walk,
    .describe = st_describe,
    .region = st_region,
    .regions_first = b_true,
    .fields = st_fields,
};

HEAP_RUNTIME_EXPORT(Runtime_Stack);
