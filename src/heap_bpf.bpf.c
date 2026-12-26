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
 */

#include <linux/bpf.h>
#include <linux/ptrace.h>
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_tracing.h>

#include ARCH_HEAD /* what differs by the machine: arch_x86_64.bpf.h or arch_arm64.bpf.h */

typedef unsigned long long u64;
typedef unsigned int u32;

#define FRAMES 8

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

struct event {
    u32 kind, nframes;
    u64 addr, size, time_ns;
    u64 frames[FRAMES];
};

struct pending {
    u64 size, arg; /* realloc: the old pointer; posix_memalign: where the pointer is to be written;
                      mremap: the old address; sbrk: the increment; brk: the address */
    u64 arg2;      /* mremap: the old length */
    u32 nframes, pad;
    u64 frames[FRAMES];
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
    u32 abi; /* 0 C's, 1 Go's registers */
    u32 pad;
    struct value size, addr, old;
};
struct saved {
    u64 args[6];
    u32 nframes, pad;
    u64 frames[FRAMES];
};

struct {
    __uint(type, BPF_MAP_TYPE_ARRAY);
    __uint(max_entries, 512);
    __type(key, u32);
    __type(value, struct spec);
} specs SEC(".maps");

struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, 1 << 16);
    __type(key, struct key);
    __type(value, struct saved);
} saved SEC(".maps");

/* a saved call's state, too big for the stack: built here */
struct {
    __uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
    __uint(max_entries, 1);
    __type(key, u32);
    __type(value, struct saved);
} scratch SEC(".maps");

struct {
    __uint(type, BPF_MAP_TYPE_RINGBUF);
    __uint(max_entries, 1 << 24);
} events SEC(".maps");

struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, 1 << 16);
    __type(key, struct key);
    __type(value, struct pending);
} pending SEC(".maps");

/* [0]: the process watched (its tgid); [1]: events the ring had no room for;
 * [2], [3]: where its C library is (lo, hi) */
struct {
    __uint(type, BPF_MAP_TYPE_ARRAY);
    __uint(max_entries, 4);
    __type(key, u32);
    __type(value, u64);
} config SEC(".maps");

static __always_inline int ours(void) {
    u32 k = 0;
    u64 *target = bpf_map_lookup_elem(&config, &k);
    return target && (bpf_get_current_pid_tgid() >> 32) == *target;
}

static __always_inline void stack_of(struct pt_regs *ctx, struct pending *p) {
    u64 caller = 0;
    ARCH_CALLER(ctx, caller);
    u64 walked[FRAMES];
    long got = bpf_get_stack(ctx, walked, sizeof(walked), BPF_F_USER_STACK);
    long n = got > 0 ? got / 8 : 0;
    p->frames[0] = caller;
    p->nframes = 1;
    for (int i = 1; i < FRAMES; i++) {
        if (i >= n)
            break;
        p->frames[i] = walked[i];
        p->nframes = i + 1;
    }
}

static __always_inline void emit(u32 kind, u64 addr, u64 size, struct pending *p) {
    struct event *e = bpf_ringbuf_reserve(&events, sizeof(*e), 0);
    if (!e) {
        u32 k = 1;
        u64 *lost = bpf_map_lookup_elem(&config, &k);
        if (lost)
            __sync_fetch_and_add(lost, 1);
        return;
    }
    e->kind = kind;
    e->addr = addr;
    e->size = size;
    e->time_ns = bpf_ktime_get_ns();
    e->nframes = p ? p->nframes : 0;
    for (int i = 0; i < FRAMES; i++)
        e->frames[i] = p ? p->frames[i] : 0;
    bpf_ringbuf_submit(e, 0);
}

/* called from inside the C library (malloc mapping its chunks' memory) */
static __always_inline int from_libc(u64 caller) {
    u32 k = 2;
    u64 *lo = bpf_map_lookup_elem(&config, &k);
    k = 3;
    u64 *hi = bpf_map_lookup_elem(&config, &k);
    return lo && hi && caller >= *lo && caller < *hi;
}

static __always_inline int enter2(struct pt_regs *ctx, u64 fn, u64 size, u64 arg, u64 arg2, int own) {
    if (!ours())
        return 0;
    struct pending p = {};
    p.size = size;
    p.arg = arg;
    p.arg2 = arg2;
    stack_of(ctx, &p);
    if (own && from_libc(p.frames[0]))
        return 0;
    struct key k = { bpf_get_current_pid_tgid(), fn };
    bpf_map_update_elem(&pending, &k, &p, BPF_ANY);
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
    if (!ours())
        return 0;
    u64 old = PT_REGS_PARM1(ctx);
    if (old) {
        struct pending p = {};
        stack_of(ctx, &p);
        emit(Free, old, 0, &p);
    }
    return enter(ctx, F_Realloc, PT_REGS_PARM2(ctx), old);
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
    if (ptr)
        emit(Free, ptr, 0, 0);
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
    if (!ours())
        return 0;
    struct pending p = {};
    stack_of(ctx, &p);
    if (!from_libc(p.frames[0]))
        emit(Unmap, PT_REGS_PARM1(ctx), PT_REGS_PARM2(ctx), &p);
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

static __always_inline void args_of(struct pt_regs *ctx, u32 abi, u64 *a) {
    /* C's and Go's own, all read, then one taken. Not one or the other read: clang 18 (Ubuntu 24.04's, the
     * releases') made of the two branches one load from a chosen address, and the kernel's verifier refuses a
     * context's pointer that was reckoned with ("dereference of modified ctx ptr"): no probe went in at all */
    u64 c[6], go[6];
    c[0] = PT_REGS_PARM1(ctx);
    c[1] = PT_REGS_PARM2(ctx);
    c[2] = PT_REGS_PARM3(ctx);
    c[3] = PT_REGS_PARM4(ctx);
    c[4] = PT_REGS_PARM5(ctx);
    c[5] = PT_REGS_PARM6(ctx);
    ARCH_GO_ARGS(ctx, go);
#pragma unroll
    for (int i = 0; i < 6; i++) {
        barrier_var(c[i]);
        barrier_var(go[i]);
        a[i] = abi == 1 ? go[i] : c[i];
    }
}

static __always_inline u64 term_of(struct term *t, u64 *args, u64 ret) {
    u64 v = 0;
    u32 src = t->src;
    if (src >= 1 && src <= 6)
        v = args[(src - 1) & 7];
    else if (src == 7)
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
    struct event *e = bpf_ringbuf_reserve(&events, sizeof(*e), 0);
    if (!e) {
        u32 k = 1;
        u64 *lost = bpf_map_lookup_elem(&config, &k);
        if (lost)
            __sync_fetch_and_add(lost, 1);
        return;
    }
    e->kind = kind;
    e->addr = addr;
    e->size = size;
    e->time_ns = bpf_ktime_get_ns();
    e->nframes = s->nframes;
    for (int i = 0; i < FRAMES; i++)
        e->frames[i] = s->frames[i];
    bpf_ringbuf_submit(e, 0);
}

SEC("uprobe")
int spec_in(struct pt_regs *ctx) {
    if (!ours())
        return 0;
    u32 id = (u32)bpf_get_attach_cookie(ctx);
    struct spec *sp = bpf_map_lookup_elem(&specs, &id);
    u32 zero = 0;
    struct saved *s = bpf_map_lookup_elem(&scratch, &zero);
    if (!sp || !s)
        return 0;
    args_of(ctx, sp->abi, s->args);
    struct pending p = {};
    stack_of(ctx, &p);
    s->nframes = p.nframes;
    for (int i = 0; i < FRAMES; i++)
        s->frames[i] = p.frames[i];
    u32 tag = sp->allocator << 8;
    if (sp->kind == 2) {
        u64 addr = value_of(&sp->addr, s->args, 0);
        if (addr)
            emit_saved(Free | tag, addr, 0, s);
        return 0;
    }
    if (sp->kind == 3) {
        u64 old = value_of(&sp->old, s->args, 0);
        if (old)
            emit_saved(Free | tag, old, 0, s);
    }
    struct key k = { bpf_get_current_pid_tgid(), 0x10000 | id };
    bpf_map_update_elem(&saved, &k, s, BPF_ANY);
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
    if (ret && addr)
        emit_saved(Alloc | (sp->allocator << 8), addr, size, s);
    bpf_map_delete_elem(&saved, &k);
    return 0;
}

char LICENSE[] SEC("license") = "GPL";
