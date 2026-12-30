/*
 * The probes (eBPF, compiled with clang -target bpf, loaded by heap_bpf.c):
 * on the malloc family of a program's C library, for one process only.
 * Each call becomes an event in a ring buffer, the same as the tap writes
 * (tap.h's TapEvent, less its sequence number).
 *
 * An allocation is known only when its function returns: on entry the
 * size and the stack are put aside (by thread and function), on return
 * the address comes and the event goes. A free goes on entry, before the
 * memory goes back, as the tap does it, so an address is freed in the
 * ring before it can be given out again.
 *
 * The program's own mmap, munmap, mremap, brk and sbrk are probed too:
 * memory it maps for itself (its own allocator, a runtime). malloc calls
 * the same functions for its chunks' memory; those calls come from
 * inside the C library, so a call whose caller is in it (config [2], [3])
 * is let be.
 *
 * Other allocators (heap_alloc.c's specs) go through two programs of their
 * own, spec_in and spec_out, put on each of their functions with a cookie:
 * which entry of `specs` says what the function does and where its size and
 * address are (an argument, what it returned, a word they point to).
 *
 * The stack: the return address is read off the stack pointer on entry
 * (the caller), then the kernel walks the frame pointers for the rest
 * (bpf_get_stack). Its first frame is the function's own address and the
 * second its caller's caller, as the caller has not pushed a frame yet.
 * (Newer kernels know that, and the caller is there twice: heap_bpf.c.)
 * Who keeps no frame pointer is missing there, or its caller is. So the
 * registers and the first WORDS of the stack go along, and the reader finds
 * by the program's unwind tables what they mean (heap_callers.h).
 *
 * NO PROBE MAY USE 64 BYTES OF STACK OR MORE, and none keeps anything by
 * processor. A probe in a program can be put aside halfway, for another
 * thread that runs into the same probe on the same processor. Newer kernels
 * (from about 6.13) give a probe of 64 bytes or more a stack of its own by
 * processor, not by thread, so the second wrote over the first one's: with
 * several threads allocating the kernel went down (Linux 7.2, 7.3). So what
 * a call has to keep is built where it is kept, in its thread's own entry of
 * a map, or in the event itself. (The build says no to a larger stack:
 * justfile, `bpf`)
 *
 * The program can be halted in a call (heap_when.h): one that may be the one looked for (`asked`, tap.h's TapAsk) tells of itself
 * and goes round in its probe until the reader has judged it. If it is, the reader has taken hold of the threads by then
 * (ptrace), and as the probe ends the thread stands, before the next instruction of the program's own. Going round needs bpf_loop
 * (Linux 5.17): these probes are built twice, with WAITS and without, and an older kernel never sees the first (heap_bpf.c)
 */

#include <linux/bpf.h>
#include <linux/ptrace.h>
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_tracing.h>

#include ARCH_HEAD /* what differs by the machine: arch_x86_64.bpf.h or arch_arm64.bpf.h */

typedef unsigned long long u64;
typedef unsigned int u32;

#define FRAMES 12
#ifndef WORDS
#define WORDS 64
#endif

#define CALLS (1 << 13) /* that go on at one time, in all threads: the kernel sets room aside for them all */

enum {
    Alloc = 1,
    Free = 2,
    Map = 3,
    Unmap = 4,
    Brk = 5,
};
enum {
    F_Malloc = 1,
    F_Calloc,
    F_Realloc,
    F_Memalign,
    F_PosixMemalign,
    F_Valloc,
    F_Mmap,
    F_Mremap,
    F_Sbrk,
    F_Brk,
};

/* where a call came from */
struct calls {
    u32 nframes, nwords;
    u64 sp, fp; /* as the function began */
    u64 frames[FRAMES];
    u64 words[WORDS]; /* the stack from sp on */
};

struct event {
    u32 kind, pad;
    u64 addr, size, time_ns;
    u64 lost;  /* so many events had found no room before this one */
    u64 waits; /* the thread that waits for the reader's word; 0: none does */
};
/* most frees say nothing of where they came from, and take that much less of the ring */
struct event_from {
    struct event is;
    struct calls calls;
};

struct pending {
    u64 size, arg; /* realloc: the old pointer; posix_memalign: where the pointer is to be written;
                      mremap: the old address; sbrk: the increment; brk: the address */
    u64 arg2;      /* mremap: the old length */
    struct calls calls;
};

struct key {
    u64 tid;
    u64 fn;
};

/* a value of a spec (heap_alloc.c's Value, laid out alike): a * b << shift, each term a
 * register's value (an argument, what was returned) or a constant, or what it points to */
struct term {
    unsigned char src; /* 0 none (1 in a product), 1..6 an argument, 7 what was returned, 8 the constant off */
    unsigned char deref, width, pad;
    int off;
};
struct value {
    struct term a, b;
    u32 shift, pad;
};
struct spec {
    u32 kind; /* 1 alloc, 2 free, 3 realloc */
    u32 allocator;
    struct value size, addr, old;
};
struct saved {
    u64 args[6];
    struct calls calls;
};

struct {
    __uint(type, BPF_MAP_TYPE_ARRAY);
    __uint(max_entries, 512);
    __type(key, u32);
    __type(value, struct spec);
} specs SEC(".maps");

struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, CALLS);
    __type(key, struct key);
    __type(value, struct saved);
} saved SEC(".maps");

struct {
    __uint(type, BPF_MAP_TYPE_RINGBUF);
    __uint(max_entries, 1 << 26); /* bytes: 0.1 s of a program with a million events a second (measured) */
} events SEC(".maps");

struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, CALLS);
    __type(key, struct key);
    __type(value, struct pending);
} pending SEC(".maps");

/* [0]: the process watched (its tgid); [1]: events the ring had no room for;
 * [2], [3]: where its C library is (lo, hi); [4]: is there a probe on free's return (free_out)?
 * [5]: how far behind free's beginning malloc's own code goes on, up to realloc; 0: not known */
struct {
    __uint(type, BPF_MAP_TYPE_ARRAY);
    __uint(max_entries, 6);
    __type(key, u32);
    __type(value, u64);
} config SEC(".maps");

/* ---- calls that wait ---- */

#ifdef WAITS

#define ASK_SIZES 16
#define WAIT_NS   20000000 /* whatever comes of it */
#define LEAST_NS  1000000  /* (the reader comes after 10 µs, on a slow machine after 300) */

/* tap.h's TapAsk */
struct ask {
    u32 kinds, size_count;
    u64 sizes[ASK_SIZES];
    u64 addr;
};

struct {
    __uint(type, BPF_MAP_TYPE_ARRAY);
    __uint(max_entries, 1);
    __type(key, u32);
    __type(value, struct ask);
} asked SEC(".maps");

/* When a call last gave up, as the reader hadn't taken it up. Where a probe is never interrupted, calls that wait on every processor
 * keep the reader from its turn: so for a while after that the others wait less. One that comes seldom has all the time */
struct {
    __uint(type, BPF_MAP_TYPE_ARRAY);
    __uint(max_entries, 1);
    __type(key, u32);
    __type(value, u64);
} given_up SEC(".maps");

/* by thread: what becomes of its call, whose event had this time. (The time, as the word on a call that gave up waiting may come
 * while the thread waits in its next) */
enum {
    WAITS_ALONE = 1, /* nobody has taken it up */
    JUDGING,         /* the reader has: WAIT_NS at most, as it runs then */
    JUDGED
};
struct wait {
    u64 time_ns, state;
};
struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, 1 << 14);
    __type(key, u64);
    __type(value, struct wait);
} waiting SEC(".maps");

/* (functions of their own: each has less than 64 bytes of stack, and so have those that call them) */
static __noinline int is_asked(u32 kind, u64 addr, u64 size) {
    u32 k = 0;
    struct ask *a = bpf_map_lookup_elem(&asked, &k);
    if (!a || kind > Free || !(a->kinds >> kind & 1))
        return 0;
    if (kind == Free)
        return !a->addr || a->addr == addr;
    for (u32 i = 0; i < ASK_SIZES && i < a->size_count; i++)
        if (a->sizes[i] == size)
            return 1;
    return !a->size_count;
}

static __noinline int wait_begins(u64 time_ns) {
    u64 tid = bpf_get_current_pid_tgid();
    struct wait w = { time_ns, WAITS_ALONE };
    return bpf_map_update_elem(&waiting, &tid, &w, BPF_ANY) == 0;
}

struct until {
    u64 time_ns, taken_up, judged;
};

static __always_inline u64 state_of(u64 time_ns) {
    u64 tid = bpf_get_current_pid_tgid();
    struct wait *w = bpf_map_lookup_elem(&waiting, &tid);
    if (!w)
        return JUDGED;
    return w->time_ns == time_ns ? *(volatile u64 *)&w->state : WAITS_ALONE;
}

static long wait_goes(u32 i, struct until *u) {
    u64 state = state_of(u->time_ns);
    return state == JUDGED || bpf_ktime_get_ns() > (state == JUDGING ? u->judged : u->taken_up);
}

static __noinline int wait_ends(u64 time_ns) {
    u32 k = 0;
    u64 *last = bpf_map_lookup_elem(&given_up, &k), now = bpf_ktime_get_ns();
    if (last) {
        u64 most = now > *last ? (now - *last) / 4 : 0;
        most = most < LEAST_NS ? LEAST_NS : most > WAIT_NS ? WAIT_NS : most;
        struct until u = { time_ns, now + most, now + WAIT_NS };
        bpf_loop(1 << 23, wait_goes, &u, 0);
        if (state_of(time_ns) == WAITS_ALONE)
            *last = bpf_ktime_get_ns();
    }
    u64 tid = bpf_get_current_pid_tgid();
    bpf_map_delete_elem(&waiting, &tid);
    return 0;
}

#else

static __always_inline int is_asked(u32 kind, u64 addr, u64 size) {
    return 0;
}
static __always_inline int wait_begins(u64 time_ns) {
    return 0;
}
static __always_inline int wait_ends(u64 time_ns) {
    return 0;
}

#endif

static __always_inline int ours(void) {
    u32 k = 0;
    u64 *target = bpf_map_lookup_elem(&config, &k);
    return target && (bpf_get_current_pid_tgid() >> 32) == *target;
}

static __always_inline u64 caller_of(struct pt_regs *ctx) {
    u64 caller = 0;
    ARCH_CALLER(ctx, caller);
    return caller;
}

/* the calls that led here, into `to` (which is in a map or an event: not on the stack) */
static __always_inline void calls_of(struct pt_regs *ctx, struct calls *to) {
    long got = bpf_get_stack(ctx, to->frames, sizeof(to->frames), BPF_F_USER_STACK);
    to->frames[0] = caller_of(ctx);
    to->nframes = got > 8 ? got / 8 : 1;
    to->sp = PT_REGS_SP(ctx);
    to->fp = PT_REGS_FP(ctx);
    /* (a thread that has just begun may have less) */
    if (bpf_probe_read_user(to->words, sizeof(to->words), (void *)to->sp) == 0)
        to->nwords = WORDS;
    else
        to->nwords = bpf_probe_read_user(to->words, 4 * sizeof(u64), (void *)to->sp) == 0 ? 4 : 0;
}

/* an event had no room */
static __always_inline void lose(void) {
    u32 k = 1;
    u64 *lost = bpf_map_lookup_elem(&config, &k);
    if (lost)
        __sync_fetch_and_add(lost, 1);
}

static __always_inline void fill(struct event *e, u32 kind, u64 addr, u64 size) {
    e->kind = kind;
    e->pad = 0;
    e->addr = addr;
    e->size = size;
    e->time_ns = bpf_ktime_get_ns();
    u32 k = 1;
    u64 *lost = bpf_map_lookup_elem(&config, &k);
    e->lost = lost ? *lost : 0;
    e->waits = 0;
}

static __always_inline void send(struct event *e, int waits) {
    u64 time_ns = e->time_ns;
    waits = waits && wait_begins(time_ns);
    if (waits)
        e->waits = bpf_get_current_pid_tgid();
    bpf_ringbuf_submit(e, waits ? BPF_RB_FORCE_WAKEUP : BPF_RB_NO_WAKEUP); /* (the others are read soon enough) */
    if (waits)
        wait_ends(time_ns);
}

static __always_inline void emit_without(u32 kind, u64 addr, u64 size) {
    int waits = is_asked(kind, addr, size);
    struct event *e = bpf_ringbuf_reserve(&events, sizeof(*e), 0);
    if (!e) {
        lose();
        return;
    }
    fill(e, kind, addr, size);
    send(e, waits);
}

/* with the calls as they were put aside on entry */
static __always_inline void emit_with(u32 kind, u64 addr, u64 size, struct calls *calls) {
    int waits = is_asked(kind, addr, size);
    struct event_from *e = bpf_ringbuf_reserve(&events, sizeof(*e), 0);
    if (!e) {
        lose();
        return;
    }
    fill(&e->is, kind, addr, size);
    e->calls = *calls;
    send(&e->is, waits);
}
static __always_inline void emit(u32 kind, u64 addr, u64 size, struct pending *p) {
    if (p)
        emit_with(kind, addr, size, &p->calls);
    else
        emit_without(kind, addr, size);
}

/* with the stack as it is now */
static __always_inline void emit_here(struct pt_regs *ctx, u32 kind, u64 addr, u64 size, int waits) {
    struct event_from *e = bpf_ringbuf_reserve(&events, sizeof(*e), 0);
    if (!e) {
        lose();
        return;
    }
    fill(&e->is, kind, addr, size);
    calls_of(ctx, &e->calls);
    send(&e->is, waits);
}

/* called from inside the C library (malloc mapping its chunks' memory) */
static __always_inline int from_libc(u64 caller) {
    u32 k = 2;
    u64 *lo = bpf_map_lookup_elem(&config, &k);
    k = 3;
    u64 *hi = bpf_map_lookup_elem(&config, &k);
    return lo && hi && caller >= *lo && caller < *hi;
}

/* ---- the C library enters its own functions again ----
 *
 * A thread's first free sets up its cache and then jumps to its own beginning (seen in glibc 2.44); realloc(0, n) goes on
 * in malloc, and realloc(p, 0) in free; and before glibc 2.34 a program's first realloc sets up the heap and calls realloc with the
 * same again. That is one call: told twice, a block is taken for one that was freed twice */
#define NEAR 4096 /* so far down the stack at most */

static __always_inline int inside(struct pt_regs *ctx, u64 began_sp) {
    u64 sp = PT_REGS_SP(ctx);
    return sp <= began_sp && began_sp - sp < NEAR;
}

/* is this thread in a call to fn already, which has not returned? (The probe on fn's return is there before the one on its entry:
 * who is here comes by there. Where the kernel couldn't take over that return, for want of memory or 64 calls deep, what this thread
 * does just below stays unseen until its next realloc) */
static __noinline int is_in(struct pt_regs *ctx, u64 fn) {
    struct key k = { bpf_get_current_pid_tgid(), fn };
    struct pending *p = bpf_map_lookup_elem(&pending, &k);
    return p && inside(ctx, p->calls.sp);
}

/* the same realloc, entered again? */
static __noinline int is_reallocating(struct pt_regs *ctx) {
    struct key k = { bpf_get_current_pid_tgid(), F_Realloc };
    struct pending *p = bpf_map_lookup_elem(&pending, &k);
    return p && p->arg == PT_REGS_PARM1(ctx) && p->size == PT_REGS_PARM2(ctx) && inside(ctx, p->calls.sp);
}

/* the frees that go on, by thread, as long as their return is seen, too (config [4]) */
struct freeing {
    u64 addr, sp;
};
struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, 1 << 14);
    __type(key, u64);
    __type(value, struct freeing);
} freeing SEC(".maps");

/* As a thread ends, the C library gives back what lay in its cache, block by block, and may do that by calling free: for each that the
 * program freed before, a second time (seen in Ubuntu's glibc 2.39 on arm64 and in 2.42 on x86-64; in Ubuntu's on x86-64 the compiler
 * put free's work into the caller). These calls come from the code between free and realloc, in every glibc looked at, 2.31 to 2.44.
 * What else of the C library calls free, as fclose, lies elsewhere, and so does free_sized */
static __noinline int empties_cache(struct pt_regs *ctx) {
    u32 k = 5;
    u64 *own = bpf_map_lookup_elem(&config, &k);
    u64 behind = caller_of(ctx) - PT_REGS_IP(ctx);
    return own && behind < *own;
}

/* the same free, entered again? If not, it begins */
static __noinline int is_freeing(struct pt_regs *ctx) {
    u32 k = 4;
    u64 *seen = bpf_map_lookup_elem(&config, &k);
    if (!seen || !*seen)
        return 0;
    if (empties_cache(ctx))
        return 1;
    u64 tid = bpf_get_current_pid_tgid();
    struct freeing *was = bpf_map_lookup_elem(&freeing, &tid);
    if (was && was->addr == PT_REGS_PARM1(ctx) && inside(ctx, was->sp))
        return 1;
    struct freeing now = { PT_REGS_PARM1(ctx), PT_REGS_SP(ctx) };
    bpf_map_update_elem(&freeing, &tid, &now, BPF_ANY);
    return 0;
}

/* what a new entry of a map begins as (it lies in the program's own constants, not on the stack) */
static const struct pending no_call;
static const struct saved no_saved;

/* a call begins: this thread's entry for fn, filled in; 0: there is no room for it */
static __always_inline struct pending *begin(struct pt_regs *ctx, u64 fn, u64 size, u64 arg, u64 arg2) {
    struct key k = { bpf_get_current_pid_tgid(), fn };
    bpf_map_update_elem(&pending, &k, &no_call, BPF_ANY);
    struct pending *p = bpf_map_lookup_elem(&pending, &k);
    if (!p) {
        lose();
        return 0;
    }
    p->size = size;
    p->arg = arg;
    p->arg2 = arg2;
    calls_of(ctx, &p->calls);
    return p;
}

static __always_inline int enter2(struct pt_regs *ctx, u64 fn, u64 size, u64 arg, u64 arg2, int own) {
    if (ours() && !(own && from_libc(caller_of(ctx))))
        begin(ctx, fn, size, arg, arg2);
    return 0;
}

static __always_inline int enter(struct pt_regs *ctx, u64 fn, u64 size, u64 arg) {
    return enter2(ctx, fn, size, arg, 0, 0);
}

/* the pending call of this thread to fn, taken */
static __always_inline int leave(struct pt_regs *ctx, u64 fn) {
    if (!ours())
        return 0;
    struct key k = { bpf_get_current_pid_tgid(), fn };
    struct pending *p = bpf_map_lookup_elem(&pending, &k);
    if (!p)
        return 0;
    u64 ret = PT_REGS_RC(ctx);
    u64 failed = ~0ull; /* MAP_FAILED, (void *)-1 */
    if (fn == F_Mmap) {
        if (ret != failed)
            emit(Map, ret, p->size, p);
    } else if (fn == F_Mremap) {
        if (ret != failed) {
            emit(Unmap, p->arg, p->arg2, p);
            emit(Map, ret, p->size, p);
        }
    } else if (fn == F_Sbrk) {
        if (ret != failed && p->arg)
            emit(Brk, ret + p->arg, 0, p);
    } else if (fn == F_Brk) {
        if (ret == 0)
            emit(Brk, p->arg, 0, p);
    } else if (fn == F_PosixMemalign) {
        u64 addr = 0;
        if (ret == 0 && bpf_probe_read_user(&addr, sizeof(addr), (void *)p->arg) == 0 && addr)
            emit(Alloc, addr, p->size, p);
    } else if (ret) {
        emit(Alloc, ret, p->size, p);
    } else if (fn == F_Realloc && p->arg && p->size) {
        emit(Alloc, p->arg, p->size, p); /* it failed: the old one is still there */
    }
    bpf_map_delete_elem(&pending, &k);
    return 0;
}

SEC("uprobe")
int malloc_in(struct pt_regs *ctx) {
    if (is_in(ctx, F_Realloc))
        return 0;
    return enter(ctx, F_Malloc, PT_REGS_PARM1(ctx), 0);
}
SEC("uretprobe")
int malloc_out(struct pt_regs *ctx) {
    return leave(ctx, F_Malloc);
}

SEC("uprobe")
int calloc_in(struct pt_regs *ctx) {
    return enter(ctx, F_Calloc, PT_REGS_PARM1(ctx) * PT_REGS_PARM2(ctx), 0);
}
SEC("uretprobe")
int calloc_out(struct pt_regs *ctx) {
    return leave(ctx, F_Calloc);
}

SEC("uprobe")
int realloc_in(struct pt_regs *ctx) {
    if (!ours() || is_reallocating(ctx))
        return 0;
    u64 old = PT_REGS_PARM1(ctx);
    struct pending *p = begin(ctx, F_Realloc, PT_REGS_PARM2(ctx), old, 0);
    if (old)
        emit(Free, old, 0, p);
    return 0;
}
SEC("uretprobe")
int realloc_out(struct pt_regs *ctx) {
    return leave(ctx, F_Realloc);
}

/* memalign(align, size), aligned_alloc(align, size) */
SEC("uprobe")
int memalign_in(struct pt_regs *ctx) {
    return enter(ctx, F_Memalign, PT_REGS_PARM2(ctx), 0);
}
SEC("uretprobe")
int memalign_out(struct pt_regs *ctx) {
    return leave(ctx, F_Memalign);
}

/* posix_memalign(void **out, align, size) */
SEC("uprobe")
int posix_memalign_in(struct pt_regs *ctx) {
    return enter(ctx, F_PosixMemalign, PT_REGS_PARM3(ctx), PT_REGS_PARM1(ctx));
}
SEC("uretprobe")
int posix_memalign_out(struct pt_regs *ctx) {
    return leave(ctx, F_PosixMemalign);
}

SEC("uprobe")
int free_in(struct pt_regs *ctx) {
    if (!ours())
        return 0;
    u64 ptr = PT_REGS_PARM1(ctx);
    if (!ptr || is_in(ctx, F_Realloc) || is_freeing(ctx))
        return 0;
    if (is_asked(Free, ptr, 0)) /* (who frees it is asked for, too) */
        emit_here(ctx, Free, ptr, 0, 1);
    else
        emit_without(Free, ptr, 0);
    return 0;
}
/* (only put in when someone asks for what is freed twice: heap_bpf.c) */
SEC("uretprobe")
int free_out(struct pt_regs *ctx) {
    u64 tid = bpf_get_current_pid_tgid();
    if (ours())
        bpf_map_delete_elem(&freeing, &tid);
    return 0;
}

/* valloc(size), pvalloc(size): glibc's go straight to its own memalign, not through the probed one */
SEC("uprobe")
int valloc_in(struct pt_regs *ctx) {
    return enter(ctx, F_Valloc, PT_REGS_PARM1(ctx), 0);
}
SEC("uretprobe")
int valloc_out(struct pt_regs *ctx) {
    return leave(ctx, F_Valloc);
}

/* mmap(addr, len, prot, flags, fd, off) */
SEC("uprobe")
int mmap_in(struct pt_regs *ctx) {
    return enter2(ctx, F_Mmap, PT_REGS_PARM2(ctx), 0, 0, 1);
}
SEC("uretprobe")
int mmap_out(struct pt_regs *ctx) {
    return leave(ctx, F_Mmap);
}

/* munmap(addr, len): on entry, as a free */
SEC("uprobe")
int munmap_in(struct pt_regs *ctx) {
    if (ours() && !from_libc(caller_of(ctx)))
        emit_here(ctx, Unmap, PT_REGS_PARM1(ctx), PT_REGS_PARM2(ctx), 0);
    return 0;
}

/* mremap(old, old_len, new_len, flags, ...) */
SEC("uprobe")
int mremap_in(struct pt_regs *ctx) {
    return enter2(ctx, F_Mremap, PT_REGS_PARM3(ctx), PT_REGS_PARM1(ctx), PT_REGS_PARM2(ctx), 1);
}
SEC("uretprobe")
int mremap_out(struct pt_regs *ctx) {
    return leave(ctx, F_Mremap);
}

/* sbrk(increment): it answers the break as it was */
SEC("uprobe")
int sbrk_in(struct pt_regs *ctx) {
    return enter2(ctx, F_Sbrk, 0, PT_REGS_PARM1(ctx), 0, 1);
}
SEC("uretprobe")
int sbrk_out(struct pt_regs *ctx) {
    return leave(ctx, F_Sbrk);
}

/* brk(addr) */
SEC("uprobe")
int brk_in(struct pt_regs *ctx) {
    return enter2(ctx, F_Brk, 0, PT_REGS_PARM1(ctx), 0, 1);
}
SEC("uretprobe")
int brk_out(struct pt_regs *ctx) {
    return leave(ctx, F_Brk);
}

/* ---- the specs' functions ---- */

/* (each read by itself, from its fixed place: the kernel's verifier refuses a context's pointer that was reckoned with,
 * "dereference of modified ctx ptr", and then no probe goes in at all) */
static __always_inline void args_of(struct pt_regs *ctx, u64 *a) {
    a[0] = PT_REGS_PARM1(ctx);
    a[1] = PT_REGS_PARM2(ctx);
    a[2] = PT_REGS_PARM3(ctx);
    a[3] = PT_REGS_PARM4(ctx);
    a[4] = PT_REGS_PARM5(ctx);
    a[5] = PT_REGS_PARM6(ctx);
}

static __always_inline u64 term_of(struct term *t, u64 *args, u64 ret) {
    u64 v = 0;
    u32 src = t->src;
    if (src >= 1 && src <= 6) {
        /* (the mask is for the kernel's verifier. A compiler that knows the number is small enough leaves it out, clang 21,
         * and then no probe goes in at all: so it is not told) */
        u32 at = src - 1;
        barrier_var(at);
        v = args[at & 7];
    } else if (src == 7)
        v = ret;
    else if (src == 8)
        return (u64)(long)t->off;
    else
        return 1;
    if (!t->deref)
        return v;
    u64 got = 0;
    if (bpf_probe_read_user(&got, sizeof(got), (void *)(v + (long)t->off)) != 0)
        return 0;
    u32 w = t->width;
    if (w == 1)
        got &= 0xff;
    else if (w == 2)
        got &= 0xffff;
    else if (w == 4)
        got &= 0xffffffff;
    return got;
}

static __always_inline u64 value_of(struct value *v, u64 *args, u64 ret) {
    if (!v->a.src)
        return 0;
    return (term_of(&v->a, args, ret) * term_of(&v->b, args, ret)) << (v->shift & 63);
}

static __always_inline void emit_saved(u32 kind, u64 addr, u64 size, struct saved *s) {
    emit_with(kind, addr, size, &s->calls);
}

SEC("uprobe")
int spec_in(struct pt_regs *ctx) {
    if (!ours())
        return 0;
    u32 id = (u32)bpf_get_attach_cookie(ctx);
    struct spec *sp = bpf_map_lookup_elem(&specs, &id);
    if (!sp)
        return 0;
    struct key k = { bpf_get_current_pid_tgid(), 0x10000 | id };
    bpf_map_update_elem(&saved, &k, &no_saved, BPF_ANY);
    struct saved *s = bpf_map_lookup_elem(&saved, &k);
    if (!s) {
        lose();
        return 0;
    }
    args_of(ctx, s->args);
    calls_of(ctx, &s->calls);
    u32 tag = sp->allocator << 8;
    if (sp->kind == 2) {
        u64 addr = value_of(&sp->addr, s->args, 0);
        if (addr)
            emit_saved(Free | tag, addr, 0, s);
        bpf_map_delete_elem(&saved, &k); /* (a free is over with its entry) */
    } else if (sp->kind == 3) {
        u64 old = value_of(&sp->old, s->args, 0);
        if (old)
            emit_saved(Free | tag, old, 0, s);
    }
    return 0;
}

SEC("uretprobe")
int spec_out(struct pt_regs *ctx) {
    if (!ours())
        return 0;
    u32 id = (u32)bpf_get_attach_cookie(ctx);
    struct spec *sp = bpf_map_lookup_elem(&specs, &id);
    struct key k = { bpf_get_current_pid_tgid(), 0x10000 | id };
    struct saved *s = bpf_map_lookup_elem(&saved, &k);
    if (!sp || !s)
        return 0;
    u64 ret = PT_REGS_RC(ctx);
    u64 addr = value_of(&sp->addr, s->args, ret);
    u64 size = value_of(&sp->size, s->args, ret);
    /* (one that says by an argument where the memory is returns whether it went well: posix_memalign, 0 if it did) */
    int good = sp->addr.a.src == 7 ? ret != 0 : (u32)ret == 0;
    if (good && addr)
        emit_saved(Alloc | (sp->allocator << 8), addr, size, s);
    bpf_map_delete_elem(&saved, &k);
    return 0;
}

char LICENSE[] SEC("license") = "GPL";
