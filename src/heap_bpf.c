/*
 * Events from eBPF: the probes of heap_bpf.bpf.c (embedded, built by the
 * justfile) put on the malloc family of the C library a running program
 * has mapped, for that process only. A thread polls the probes' ring
 * buffer and hands what comes to the model, as the tap's ring would.
 *
 * This is what `heap:PID` uses: nothing has to be loaded into the program
 * beforehand. It costs the program a trap into the kernel per call (a
 * microsecond or two) while the probes are in; taken out, it runs as
 * before. Putting them in needs CAP_BPF and CAP_PERFMON (`just caps`).
 */

#define _GNU_SOURCE
#include "heap.h"

#include <bpf/bpf.h>
#include <bpf/libbpf.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <linux/capability.h>
#include <sys/syscall.h>

#include "heap_bpf_o.h" /* dist/: the compiled probes, as a C array (just bpf) */

#define FRAMES 8 /* heap_bpf.bpf.c's */

/* what the probes write: heap_bpf.bpf.c's struct event */
typedef struct {
    u32 kind, nframes;
    u64 addr, size, time_ns;
    u64 frames[FRAMES];
} BpfEvent;

#define BATCH 512

struct Bpf {
    Arena *arena;
    Model *model;
    struct bpf_object *obj;
    struct bpf_link *links[32];
    u32 link_count;
    struct ring_buffer *ring;
    int config_fd;
    pthread_t thread;
    b32 stop;
    pthread_mutex_t poll_lock; /* the ring is polled by one at a time: the thread, or Bpf_Drain */
    b32 multi;                 /* the probes are uprobe multi links (else perf events) */
    TapEvent batch[BATCH];
    u32 batched;
};

internal int quiet_print(enum libbpf_print_level level, char const *fmt, va_list args) {
    if (level == LIBBPF_DEBUG || !OS_Env("HEAPPOPOTAMUS_DEBUG").size)
        return 0;
    return vfprintf(stderr, fmt, args);
}

internal void flush(Bpf *b) {
    Model_Feed(b->model, b->batch, b->batched);
    b->batched = 0;
}

internal int on_event(void *ctx, void *data, size_t size) {
    Bpf *b = (Bpf *)ctx;
    if (size < sizeof(BpfEvent))
        return 0;
    BpfEvent const *e = (BpfEvent const *)data;
    TapEvent *t = &b->batch[b->batched++];
    MemZero(t, sizeof(*t));
    t->kind = e->kind;
    t->nframes = Min(e->nframes, (u32)Min(FRAMES, TAP_FRAMES));
    t->addr = e->addr;
    t->size = e->size;
    t->time_ns = e->time_ns;
    MemCopy(t->frames, e->frames, t->nframes * sizeof(u64));
    if (b->batched == BATCH)
        flush(b);
    return 0;
}

internal void *bpf_main(void *arg) {
    Bpf *b = (Bpf *)arg;
    while (!__atomic_load_n(&b->stop, __ATOMIC_ACQUIRE)) {
        pthread_mutex_lock(&b->poll_lock);
        ring_buffer__poll(b->ring, 0);
        flush(b);
        pthread_mutex_unlock(&b->poll_lock);
        struct timespec ts = { 0, 2 * 1000000 }; /* events wait in the ring meanwhile */
        nanosleep(&ts, 0);
    }
    return 0;
}

/* which of the capabilities attaching needs this process has, in effect */
internal String8 caps_in_effect(Arena *arena) {
    struct __user_cap_header_struct head = { _LINUX_CAPABILITY_VERSION_3, 0 };
    struct __user_cap_data_struct data[2] = { 0 };
    if (syscall(SYS_capget, &head, data) != 0)
        return Str8Lit("unknown");
    struct {
        int cap;
        char const *name;
    } wanted[] = { { CAP_BPF, "bpf" }, { CAP_PERFMON, "perfmon" }, { CAP_SYS_PTRACE, "sys_ptrace" } };
    String8 out = Str8(0, 0);
    for (u32 i = 0; i < ArrayCount(wanted); i++) {
        int c = wanted[i].cap;
        b32 on = (data[c / 32].effective >> (c % 32)) & 1;
        out = Str8F(arena, "%.*s%s%s %s", Str8Expand(out), out.size ? ", " : "", wanted[i].name, on ? "yes" : "no");
    }
    return out;
}

/* the C library the program has mapped: its path */
internal String8 libc_of(Proc *p, Arena *arena) {
    Mappings maps = Proc_Maps(p, arena);
    for (u32 i = 0; i < maps.count; i++) {
        String8 base = Str8PathBase(maps.maps[i].path);
        if (Str8HasPrefix(base, Str8Lit("libc.so")) || Str8HasPrefix(base, Str8Lit("libc-")))
            return maps.maps[i].path;
    }
    return Str8(0, 0);
}

/* each function: its probe on entry and on return; the first two must be there */
typedef struct {
    char const *func, *in, *out;
    b32 needed;
} Probe;
global Probe const g_probes[] = {
    { "malloc", "malloc_in", "malloc_out", b_true },
    { "free", "free_in", 0, b_true },
    { "calloc", "calloc_in", "calloc_out", b_false },
    { "realloc", "realloc_in", "realloc_out", b_false },
    { "memalign", "memalign_in", "memalign_out", b_false },
    { "aligned_alloc", "memalign_in", "memalign_out", b_false },
    { "posix_memalign", "posix_memalign_in", "posix_memalign_out", b_false },
};

internal void probes_out(Bpf *b) {
    for (u32 i = 0; i < b->link_count; i++)
        bpf_link__destroy(b->links[i]);
    b->link_count = 0;
    if (b->obj)
        bpf_object__close(b->obj);
    b->obj = 0;
}

/* The probes loaded and put in, one way: `multi`, as uprobe multi links
 * (bpf(BPF_LINK_CREATE), kernel 6.6 and later), which need CAP_BPF and
 * CAP_PERFMON; else as perf events, which kernels since 6.16 allow only
 * with CAP_SYS_ADMIN (commit ba677dbe77af). False, with *error, if not. */
internal b32 probes_in(Bpf *b, Proc *p, String8 const *paths, u32 path_count, b32 multi, Arena *arena, String8 *error) {
    b->obj = bpf_object__open_mem(heap_bpf_o, heap_bpf_o_len, 0);
    if (!b->obj) {
        *error = Str8F(arena, "the probes could not be read: %s", strerror(errno));
        return b_false;
    }
    if (multi) {
        struct bpf_program *prog;
        bpf_object__for_each_program(prog, b->obj) bpf_program__set_expected_attach_type(prog, BPF_TRACE_UPROBE_MULTI);
    }
    if (bpf_object__load(b->obj) != 0) {
        int e = errno;
        *error = e == EPERM || e == EACCES ? Str8Lit("they could not be loaded: no privileges (run `just caps`)")
                                           : Str8F(arena, "they could not be loaded: %s", strerror(e));
        probes_out(b);
        return b_false;
    }
    b->config_fd = bpf_map__fd(bpf_object__find_map_by_name(b->obj, "config"));
    u32 zero = 0;
    u64 target = (u64)Proc_Pid(p);
    bpf_map_update_elem(b->config_fd, &zero, &target, BPF_ANY);

    char *cpath = 0;
    String8 tried = Str8(0, 0);
    for (u32 i = 0; i < ArrayCount(g_probes); i++) {
        for (u32 ret = 0; ret < 2; ret++) {
            char const *name = ret ? g_probes[i].out : g_probes[i].in;
            if (!name)
                continue;
            struct bpf_program *prog = bpf_object__find_program_by_name(b->obj, name);
            struct bpf_link *link = 0;
            /* the first probe finds which name of the file works; the others use it */
            for (u32 k = 0; prog && !link && k < (cpath ? 1u : path_count); k++) {
                char *try_path = cpath ? cpath : Str8CStr(arena, paths[k]);
                if (multi) {
                    LIBBPF_OPTS(bpf_uprobe_multi_opts, opts, .retprobe = ret != 0);
                    link = bpf_program__attach_uprobe_multi(prog, Proc_Pid(p), try_path, g_probes[i].func, &opts);
                } else {
                    LIBBPF_OPTS(bpf_uprobe_opts, opts, .func_name = g_probes[i].func, .retprobe = ret != 0);
                    link = bpf_program__attach_uprobe_opts(prog, Proc_Pid(p), try_path, 0, &opts);
                }
                if (link)
                    cpath = try_path;
                else
                    tried = Str8F(arena, "%.*s%s%s: %s", Str8Expand(tried), tried.size ? "; " : "", try_path,
                                  strerror(errno));
            }
            if (!link) {
                if (g_probes[i].needed) {
                    *error = Str8F(arena, "no probe on %s (%.*s)", g_probes[i].func, Str8Expand(tried));
                    probes_out(b);
                    return b_false;
                }
                continue;
            }
            b->links[b->link_count++] = link;
        }
    }
    return b_true;
}

Bpf *Bpf_Attach(Proc *p, Model *m, Arena *arena, String8 *error) {
    *error = Str8(0, 0);
    libbpf_set_print(quiet_print);
    String8 libc = libc_of(p, arena);
    if (!libc.size) {
        *error = Str8F(arena, "%.*s has no C library mapped (a static program?): nothing to probe",
                       Str8Expand(Proc_Name(p)));
        return 0;
    }
    /* the file, by two names: its path, and the program's own view of it (another root: a container) */
    String8 paths[2] = { libc, Str8F(arena, "/proc/%d/root%.*s", Proc_Pid(p), Str8Expand(libc)) };

    Arena *ba = ArenaAlloc(MB(64));
    Bpf *b = PushStruct(ba, Bpf);
    b->arena = ba;
    b->model = m;
    pthread_mutex_init(&b->poll_lock, 0);

    /* multi links first: they need less; perf events on kernels without them */
    String8 why_multi, why_perf;
    b->multi = probes_in(b, p, paths, ArrayCount(paths), b_true, arena, &why_multi);
    if (!b->multi && !probes_in(b, p, paths, ArrayCount(paths), b_false, arena, &why_perf)) {
        String8 caps = caps_in_effect(arena);
        if (Str8FindSubstr(caps, Str8Lit("no")) != STR8_NOT_FOUND)
            *error = Str8F(arena,
                           "putting probes in a running program needs privileges: run `just caps` (it sets CAP_BPF, "
                           "CAP_PERFMON and CAP_SYS_PTRACE on heappopotamus) [now: %.*s]",
                           Str8Expand(caps));
        else
            *error = Str8F(arena,
                           "the probes could not be put in. As uprobe multi links: %.*s. As perf events (since "
                           "Linux 6.16 they need CAP_SYS_ADMIN): %.*s",
                           Str8Expand(why_multi), Str8Expand(why_perf));
        Bpf_Detach(b);
        return 0;
    }
    b->ring = ring_buffer__new(bpf_map__fd(bpf_object__find_map_by_name(b->obj, "events")), on_event, b, 0);
    if (!b->ring) {
        *error = Str8F(arena, "no ring for the probes: %s", strerror(errno));
        Bpf_Detach(b);
        return 0;
    }
    pthread_create(&b->thread, 0, bpf_main, b);
    return b;
}

void Bpf_Drain(Bpf *b) {
    pthread_mutex_lock(&b->poll_lock);
    while (ring_buffer__consume(b->ring) > 0) {
    }
    flush(b);
    pthread_mutex_unlock(&b->poll_lock);
}

u64 Bpf_Lost(Bpf *b) {
    u32 one = 1;
    u64 lost = 0;
    bpf_map_lookup_elem(b->config_fd, &one, &lost);
    return lost;
}

void Bpf_Detach(Bpf *b) {
    if (!b)
        return;
    if (b->ring) {
        __atomic_store_n(&b->stop, b_true, __ATOMIC_RELEASE);
        pthread_join(b->thread, 0);
    }
    if (b->ring)
        ring_buffer__free(b->ring);
    probes_out(b);
    pthread_mutex_destroy(&b->poll_lock);
    ArenaRelease(b->arena);
}

/* Attached to a running program: the probes first, so nothing done from
 * now on is missed; then, paused, the events so far taken and the heap
 * walked for what it had before (heap_walk.c). A chunk the events already
 * know is theirs; a chunk freed since is not in the walk. Then it goes on. */
Bpf *Bpf_Begin(Proc *p, Model *m, Arena *arena, WalkStats *walked, String8 *error) {
    Bpf *b = Bpf_Attach(p, m, arena, error);
    if (!b)
        return 0;
    ArenaTemp t = ScratchGet(&arena, 1);
    if (!Proc_Pause(p)) {
        *error = Str8F(arena, "process %d could not be paused to read its heap", Proc_Pid(p));
        ScratchRelease(t);
        Bpf_Detach(b);
        return 0;
    }
    Bpf_Drain(b);
    u32 n = 0;
    Chunk *before = Heap_Walk(p, Proc_Maps(p, t.arena), t.arena, &n, walked);
    Model_Seed(m, before, n);
    Proc_Resume(p);
    ScratchRelease(t);
    return b;
}
