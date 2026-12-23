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
 * The stack: the return address is read off the stack pointer on entry
 * (the caller), then the kernel walks the frame pointers for the rest
 * (bpf_get_stack). Its first frame is the function's own address and the
 * second its caller's caller, as the caller has not pushed a frame yet.
 */

#include <linux/bpf.h>
#include <linux/ptrace.h>
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_tracing.h>

typedef unsigned long long u64;
typedef unsigned int u32;

#define FRAMES 8

enum {
    Alloc = 1,
    Free = 2,
};
enum {
    F_Malloc = 1,
    F_Calloc,
    F_Realloc,
    F_Memalign,
    F_PosixMemalign,
};

struct event {
    u32 kind, nframes;
    u64 addr, size, time_ns;
    u64 frames[FRAMES];
};

struct pending {
    u64 size, arg; /* realloc: the old pointer; posix_memalign: where the pointer is to be written */
    u32 nframes, pad;
    u64 frames[FRAMES];
};

struct key {
    u64 tid;
    u64 fn;
};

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

/* [0]: the process watched (its tgid); [1]: events the ring had no room for */
struct {
    __uint(type, BPF_MAP_TYPE_ARRAY);
    __uint(max_entries, 2);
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
    bpf_probe_read_user(&caller, sizeof(caller), (void *)PT_REGS_SP(ctx));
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

static __always_inline int enter(struct pt_regs *ctx, u64 fn, u64 size, u64 arg) {
    if (!ours())
        return 0;
    struct pending p = {};
    p.size = size;
    p.arg = arg;
    stack_of(ctx, &p);
    struct key k = { bpf_get_current_pid_tgid(), fn };
    bpf_map_update_elem(&pending, &k, &p, BPF_ANY);
    return 0;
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
    if (fn == F_PosixMemalign) {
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

char LICENSE[] SEC("license") = "GPL";
