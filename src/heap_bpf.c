/*
 * Events from eBPF: the probes of heap_bpf.bpf.c (embedded, built by the
 * justfile) put on the malloc family of the C library a running program
 * has mapped, for that process only. A thread polls the probes' ring
 * buffer and hands what comes to the model, as the tap's ring would.
 *
 * This is what `lopan PID --with heappopotamus` uses: nothing has to be loaded into the program
 * beforehand. It costs the program a trap into the kernel per call (a
 * microsecond or two) while the probes are in; taken out, it runs as
 * before. Putting them in needs CAP_BPF and CAP_PERFMON (`just caps`).
 *
 * The allocators of heap_alloc.c's specs found in the program's files get
 * probes too: spec_in and spec_out on each of their functions, a cookie on
 * each saying which entry of the probes' `specs` map describes it.
 */

#define _GNU_SOURCE
#include "arch.h"
#include "heap.h"
#include "heap_callers.h"
#include "heap_elf.h"
#include "heap_when.h"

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
#include <sched.h>
#include <sys/epoll.h>
#include <sys/resource.h>
#include <sys/syscall.h>

#include "heap_bpf_o.h"       /* dist/: the compiled probes, as a C array (just bpf) */
#include "heap_bpf_waits_o.h" /* and those that can wait for our word, for kernels that have bpf_loop */

#define FRAMES 12 /* heap_bpf.bpf.c's */
#ifndef WORDS
#define WORDS 64
#endif
/* a heap that can't be read just then is walked again after 1 ms, 2, 4 ... so long at most; if to stop it and walk takes no longer than that */
#define AGAIN_MS      16
#define AGAIN_WALK_MS 50

/* what the probes write: heap_bpf.bpf.c's struct event, or its event_from, with the calls */
typedef struct {
    u32 kind, pad;
    u64 addr, size, time_ns;
    u64 lost;
    u64 waits;
    struct {
        u32 nframes, nwords;
        u64 sp, fp;
        u64 frames[FRAMES];
        u64 words[WORDS];
    } calls;
} BpfEvent;

/* struct wait, there */
enum {
    JUDGING = 2,
    JUDGED
};
typedef struct {
    u64 time_ns, state;
} BpfWait;

#define BATCH 512
#define LINKS 1024

/* heap_bpf.bpf.c's struct spec */
typedef struct {
    u32 kind, allocator;
    AllocValue size, addr, old;
} BpfSpec;

struct Bpf {
    Arena *arena;
    Model *model;
    struct bpf_object *obj;
    struct bpf_link *links[LINKS];
    u32 link_count;
    u64 allocators;  /* bit i: allocator i has probes in */
    u32 spec_probes; /* functions of theirs probed */
    String8 libc;    /* the C library's path, as the program has it */
    struct ring_buffer *ring;
    int config_fd;
    int asked_fd, waiting_fd; /* which calls wait for our word, and those that do; -1: these probes can't */
    int woken_fd;             /* epoll's: each time a call wakes us, and not as long as the ring has something */
    pthread_t thread;
    b32 stop;
    pthread_mutex_t poll_lock; /* the ring is read by one at a time: the thread, or who asks (take_up_to_now) */
    b32 multi;                 /* the probes are uprobe multi links (else perf events) */
    i32 pid;
    char *libc_path;    /* the C library, by the name that its probes were put in with; 0: none were */
    b32 free_return_in; /* there is a probe on free's return */
    Callers *callers;
    TapEvent batch[BATCH];
    u32 batched;
    u64 lost_before; /* the last event's */
    u64 until;       /* an event later than this ends the reading of the ring */
};

internal int quiet_print(enum libbpf_print_level level, char const *fmt, va_list args) {
    if (level == LIBBPF_DEBUG || !OS_Env("HEAPPOPOTAMUS_DEBUG").size)
        return 0;
    return vfprintf(stderr, fmt, args);
}

internal void flush(Bpf *b, i32 last_waits) {
    Model_Feed(b->model, b->batch, b->batched, last_waits);
    b->batched = 0;
}

/* The call that told of itself so waits still: then it is told how far we are with it. (It gives up if we are late, and its thread may
 * wait in another by now) */
internal b32 waits_still(Bpf *b, BpfEvent const *e, u64 state) {
    BpfWait w;
    if (bpf_map_lookup_elem(b->waiting_fd, &e->waits, &w) != 0 || w.time_ns != e->time_ns)
        return b_false;
    w.state = state;
    return bpf_map_update_elem(b->waiting_fd, &e->waits, &w, BPF_EXIST) == 0;
}

internal void calls_in(Bpf *b, BpfEvent const *e, TapEvent *t) {
    /* the caller is the probe's own finding, as it has pushed no frame yet; since about 6.11 the kernel puts it there itself, if the
     * function begins as most do: then it is there twice */
    u32 count = Min(e->calls.nframes, (u32)FRAMES), twice = count > 1 && e->calls.frames[1] == e->calls.frames[0];
    CallSeen seen = { .kernel = e->calls.frames + twice,
                      .count = count - twice,
                      .full = count == FRAMES,
                      .sp = e->calls.sp +
                            (Arch_Here()->link_step ? 0 : sizeof(u64)), /* (it takes its return address off) */
                      .fp = e->calls.fp,
                      .words = e->calls.words,
                      .word_count = Min(e->calls.nwords, (u32)WORDS),
                      .low = e->calls.sp };
    b32 cut;
    t->nframes = (u16)Callers_Of(b->callers, &seen, e->time_ns / 1000000, t->frames, TAP_FRAMES, &cut);
    t->cut = cut != 0;
}

internal int on_event(void *ctx, void *data, size_t size) {
    Bpf *b = (Bpf *)ctx;
    if (size < offsetof(BpfEvent, calls))
        return 0;
    BpfEvent const *e = (BpfEvent const *)data;
    /* some were lost just before this one. (Each event says so itself: when we hear of a loss, what lies in the ring may be from
     * before it, and from after it) */
    if (e->lost != b->lost_before) {
        flush(b, 0);
        Model_Gap(b->model);
        b->lost_before = e->lost;
    }
    TapEvent *t = &b->batch[b->batched++];
    MemZero(t, sizeof(*t));
    t->kind = e->kind | (e->waits ? TAP_WAITS : 0);
    t->addr = e->addr;
    t->size = e->size;
    t->time_ns = e->time_ns;
    if (size >= sizeof(BpfEvent))
        calls_in(b, e, t);
    b32 waits = e->waits && waits_still(b, e, JUDGING);
    if (b->batched == BATCH || waits)
        flush(b, waits ? (i32)e->waits : 0);
    /* (if that was what the program is to be halted at, it is held by now: Model_OnHalt) */
    if (waits)
        waits_still(b, e, JUDGED);
    return e->time_ns > b->until ? -1 : 0; /* (this one is taken) */
}

/* The events up to now into the model: a free's is in the ring before the memory goes back, an allocation's before the
 * program has the address. No further than now: the ring is read as long as something comes, and from a program whose
 * threads never rest something always does. (A little further, as two processors' events may stand in the other order) */
internal void take_up_to_now(void *ctx) {
    Bpf *b = (Bpf *)ctx;
    pthread_mutex_lock(&b->poll_lock);
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now); /* (the events' clock) */
    b->until = (u64)now.tv_sec * 1000000000ull + (u64)now.tv_nsec + 20000;
    ring_buffer__consume(b->ring);
    flush(b, 0);
    Model_Lost(b->model, Bpf_Lost(b));
    pthread_mutex_unlock(&b->poll_lock);
}

/* Calls that wait for our word keep their processors busy: with more of them than processors we would come last. So: short turns, but
 * soon (needs no rights; since Linux 6.12, before that it changes nothing) */
internal void turns_soon(void) {
    struct {
        u32 size, policy;
        u64 flags;
        i32 nice;
        u32 priority;
        u64 runtime, deadline, period;
    } attr = { .size = sizeof(attr), .policy = SCHED_OTHER, .nice = getpriority(PRIO_PROCESS, 0), .runtime = 100000 };
    syscall(SYS_sched_setattr, 0, &attr, 0);
}

internal void *bpf_main(void *arg) {
    Bpf *b = (Bpf *)arg;
    turns_soon();
    while (!__atomic_load_n(&b->stop, __ATOMIC_ACQUIRE)) {
        take_up_to_now(b);
        /* events wait in the ring meanwhile; a call that waits for our word wakes us */
        struct epoll_event woken;
        epoll_wait(b->woken_fd, &woken, 1, 2);
    }
    return 0;
}

internal struct bpf_link *attach_one(struct bpf_program *prog, i32 pid, char const *path, char const *func, u64 cookie,
                                     b32 ret, b32 multi);

/* how far it is from free to realloc in the C library at `path`: between them lies malloc's own code that calls free (heap_bpf.bpf.c,
 * empties_cache); 0 if they don't lie so, the file can't be read, or it is not glibc: in another allocator what lies there may be a
 * call that the program made, as operator delete */
internal u64 free_to_realloc(char const *path) {
    ArenaTemp t = ScratchGet(0, 0);
    ElfFile file = Elf_OpenPath(t.arena, Str8C(path));
    u64 from = 0, to = 0;
    b32 glibc = b_false;
    for (ElfSymbols it = Elf_Symbols(&file, b_false); (!from || !to || !glibc) && Elf_NextSymbol(&it);) {
        if (it.type != STT_FUNC)
            continue;
        if (Str8Match(it.name, Str8Lit("free")))
            from = it.value;
        else if (Str8Match(it.name, Str8Lit("realloc")))
            to = it.value;
        else if (Str8Match(it.name, Str8Lit("gnu_get_libc_version")))
            glibc = b_true;
    }
    Elf_Close(&file);
    ScratchRelease(t);
    return glibc && from && to > from && to - from < KB(16) ? to - from : 0;
}

/* What is freed twice is told from a free that begins anew (heap_bpf.bpf.c) by its return: a probe there costs each free something,
 * so it goes in when that is asked for first. It stays then */
internal b32 free_return_in(Bpf *b) {
    if (b->free_return_in || !b->libc_path)
        return b_true;
    struct bpf_program *prog = bpf_object__find_program_by_name(b->obj, "free_out");
    struct bpf_link *link =
        prog && b->link_count < LINKS ? attach_one(prog, b->pid, b->libc_path, "free", 0, b_true, b->multi) : 0;
    if (!link)
        return b_false;
    b->links[b->link_count++] = link;
    u32 at = 5;
    u64 own = free_to_realloc(b->libc_path), on = 1;
    bpf_map_update_elem(b->config_fd, &at, &own, BPF_ANY);
    at = 4;
    b->free_return_in = bpf_map_update_elem(b->config_fd, &at, &on, BPF_ANY) == 0;
    return b->free_return_in;
}

/* (`kinds` last: what is read of the rest while it is written says nothing) */
internal b32 ask(void *ctx, TapAsk const *what, b32 freed_twice) {
    Bpf *b = (Bpf *)ctx;
    if (b->asked_fd < 0 || (freed_twice && !free_return_in(b)))
        return b_false;
    u32 zero = 0;
    TapAsk none = *what;
    none.kinds = 0;
    return bpf_map_update_elem(b->asked_fd, &zero, &none, BPF_ANY) == 0 &&
           (!what->kinds || bpf_map_update_elem(b->asked_fd, &zero, what, BPF_ANY) == 0);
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

/* each function: its probe on entry and on return; `needed`: without it none is put in */
typedef struct {
    char const *func, *in, *out;
    b32 needed;
} Probe;
/* In the order they go into a program that runs, each some milliseconds after the one before: what frees before what allocates, so that
 * no block is seen born whose end isn't seen, as it would be shown as living from then on. realloc does both, and frees first */
global Probe const g_probes[] = {
    { "free", "free_in", 0, b_true },
    { "munmap", "munmap_in", 0, b_false },
    { "realloc", "realloc_in", "realloc_out", b_false },
    { "mremap", "mremap_in", "mremap_out", b_false },
    { "malloc", "malloc_in", "malloc_out", b_true },
    { "calloc", "calloc_in", "calloc_out", b_false },
    { "memalign", "memalign_in", "memalign_out", b_false },
    { "aligned_alloc", "memalign_in", "memalign_out", b_false },
    { "posix_memalign", "posix_memalign_in", "posix_memalign_out", b_false },
    { "valloc", "valloc_in", "valloc_out", b_false },
    { "pvalloc", "valloc_in", "valloc_out", b_false },
    /* memory the program maps for itself (and munmap, mremap) */
    { "mmap", "mmap_in", "mmap_out", b_false },
    { "sbrk", "sbrk_in", "sbrk_out", b_false },
    { "brk", "brk_in", "brk_out", b_false },
};

/* the ring read from now on; false, with *error, if it can't be */
internal b32 reader_in(Bpf *b, Arena *arena, String8 *error) {
    int events_fd = bpf_map__fd(bpf_object__find_map_by_name(b->obj, "events"));
    struct epoll_event wakes = { .events = EPOLLIN | EPOLLET };
    b->ring = ring_buffer__new(events_fd, on_event, b, 0);
    b->woken_fd = b->ring ? epoll_create1(EPOLL_CLOEXEC) : -1;
    if (b->woken_fd < 0 || epoll_ctl(b->woken_fd, EPOLL_CTL_ADD, events_fd, &wakes) != 0) {
        *error = Str8F(arena, "no ring for the probes: %s", strerror(errno));
        if (b->woken_fd >= 0)
            close(b->woken_fd);
        ring_buffer__free(b->ring);
        b->ring = 0;
        return b_false;
    }
    b->stop = b_false;
    pthread_create(&b->thread, 0, bpf_main, b);
    return b_true;
}

internal void probes_out(Bpf *b) {
    if (b->ring) {
        __atomic_store_n(&b->stop, b_true, __ATOMIC_RELEASE);
        pthread_join(b->thread, 0);
        close(b->woken_fd);
        ring_buffer__free(b->ring);
        b->ring = 0;
    }
    for (u32 i = 0; i < b->link_count; i++)
        bpf_link__destroy(b->links[i]);
    b->link_count = 0;
    if (b->obj)
        bpf_object__close(b->obj);
    b->obj = 0;
}

/* the reason in a verifier's log: its last line before the summary ("processed N insns") */
internal String8 verifier_said(String8 log) {
    String8 said = Str8(0, 0);
    while (log.size) {
        String8 line = Str8Trim(Str8Eat(&log, '\n'));
        if (line.size && !Str8HasPrefix(line, Str8Lit("processed ")) &&
            !Str8HasPrefix(line, Str8Lit("verification time")) && !Str8HasPrefix(line, Str8Lit("stack depth")))
            said = line;
    }
    return said;
}

/* The probes loaded and put in, one way: `multi`, as uprobe multi links
 * (bpf(BPF_LINK_CREATE), kernel 6.6 and later), which need CAP_BPF and
 * CAP_PERFMON; else as perf events, which kernels since 6.16 allow only
 * with CAP_SYS_ADMIN (commit ba677dbe77af). False, with *error, if not. */
internal b32 probes_in(Bpf *b, Proc *p, String8 const *paths, u32 path_count, b32 multi, Arena *arena, String8 *error) {
    /* what the kernel's verifier says when it refuses a probe (it answers EACCES, as for missing rights) */
    ArenaTemp t = ScratchGet(&arena, 1);
    u32 log_size = 256 * 1024;
    char *log = (char *)PushArray(t.arena, u8, log_size);
    LIBBPF_OPTS(bpf_object_open_opts, opts, .kernel_log_buf = log, .kernel_log_size = log_size);
    b32 waits = libbpf_probe_bpf_helper(BPF_PROG_TYPE_KPROBE, BPF_FUNC_loop, 0) == 1;
    b->obj = waits ? bpf_object__open_mem(heap_bpf_waits_o, heap_bpf_waits_o_len, &opts)
                   : bpf_object__open_mem(heap_bpf_o, heap_bpf_o_len, &opts);
    if (!b->obj) {
        *error = Str8F(arena, "the probes could not be read: %s", strerror(errno));
        ScratchRelease(t);
        return b_false;
    }
    if (multi) {
        struct bpf_program *prog;
        bpf_object__for_each_program(prog, b->obj) bpf_program__set_expected_attach_type(prog, BPF_TRACE_UPROBE_MULTI);
    }
    if (bpf_object__load(b->obj) != 0) {
        int e = errno;
        String8 said = verifier_said(Str8C(log));
        *error = said.size ? Str8F(arena, "the kernel's verifier refused them: %.*s", Str8Expand(said))
                 : e == EPERM || e == EACCES ? Str8Lit("they could not be loaded: no privileges (run `just caps`)")
                                             : Str8F(arena, "they could not be loaded: %s", strerror(e));
        probes_out(b);
        ScratchRelease(t);
        return b_false;
    }
    ScratchRelease(t);
    b->config_fd = bpf_map__fd(bpf_object__find_map_by_name(b->obj, "config"));
    b->asked_fd = waits ? bpf_map__fd(bpf_object__find_map_by_name(b->obj, "asked")) : -1;
    b->waiting_fd = waits ? bpf_map__fd(bpf_object__find_map_by_name(b->obj, "waiting")) : -1;
    u32 zero = 0;
    u64 target = (u64)Proc_Pid(p);
    bpf_map_update_elem(b->config_fd, &zero, &target, BPF_ANY);
    /* Read before the first probe is in: they go in one after the other, and until the last is there a program that allocates
     * without rest has filled the ring. What is lost then may be the end of a block seen born, which would stay on the map */
    if (!reader_in(b, arena, error)) {
        probes_out(b);
        return b_false;
    }

    /* glibc's malloc family, in the C library */
    char *cpath = 0;
    String8 tried = Str8(0, 0);
    for (u32 i = 0; i < ArrayCount(g_probes) && path_count; i++) {
        /* (the return first: a call seen to begin is always seen to end) */
        for (u32 ret = 2; ret--;) {
            char const *name = ret ? g_probes[i].out : g_probes[i].in;
            if (!name)
                continue;
            struct bpf_program *prog = bpf_object__find_program_by_name(b->obj, name);
            struct bpf_link *link = 0;
            /* the first probe finds which name of the file works; the others use it */
            for (u32 k = 0; prog && !link && k < (cpath ? 1u : path_count); k++) {
                char *try_path = cpath ? cpath : Str8CStr(arena, paths[k]);
                link = attach_one(prog, Proc_Pid(p), try_path, g_probes[i].func, 0, ret != 0, multi);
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
                    Model_Forget(b->model); /* (what those that were in have seen: its end may come while none is) */
                    return b_false;
                }
                continue;
            }
            if (b->link_count < LINKS)
                b->links[b->link_count++] = link;
        }
    }
    b->libc_path = cpath ? Str8CStr(b->arena, Str8C(cpath)) : 0;
    b->pid = Proc_Pid(p);
    return b_true;
}

/* One function's probe: on entry, or on return (`ret`), with a cookie. 0, errno set, if not. */
internal struct bpf_link *attach_one(struct bpf_program *prog, i32 pid, char const *path, char const *func, u64 cookie,
                                     b32 ret, b32 multi) {
    if (multi) {
        LIBBPF_OPTS(bpf_uprobe_multi_opts, opts, .retprobe = ret);
        if (cookie) {
            opts.syms = &func;
            __u64 c = cookie;
            opts.cookies = &c;
            opts.cnt = 1;
            return bpf_program__attach_uprobe_multi(prog, pid, path, 0, &opts);
        }
        return bpf_program__attach_uprobe_multi(prog, pid, path, func, &opts);
    }
    LIBBPF_OPTS(bpf_uprobe_opts, opts, .func_name = func, .retprobe = ret, .bpf_cookie = cookie);
    return bpf_program__attach_uprobe_opts(prog, pid, path, 0, &opts);
}

/* The allocators of the specs that the program's files have: each function of theirs probed in
 * every file that has it (by the name it has there). Its spec in the `specs` map, at its cookie. */
internal void spec_probes_in(Bpf *b, Proc *p, String8 const *files, u32 nfiles, b32 multi, Arena *arena) {
    u64 found = Alloc_ToProbe(files, nfiles);
    if (!found)
        return;
    int specs_fd = bpf_map__fd(bpf_object__find_map_by_name(b->obj, "specs"));
    struct bpf_program *in = bpf_object__find_program_by_name(b->obj, "spec_in");
    struct bpf_program *out = bpf_object__find_program_by_name(b->obj, "spec_out");
    /* each file's functions, once: "\nname\nname\n" */
    String8 *funcs = PushArray(arena, String8, nfiles + 1);
    for (u32 f = 0; f < nfiles; f++)
        funcs[f] = Elf_Functions(arena, files[f]);
    u32 cookie = 1;    /* 0: none */
    u64 done_at[1024]; /* the functions probed: by file and address, each once */
    u32 done_file[1024], done_count = 0;
    for (u32 id = 1; id < Alloc_Count(); id++) {
        if (!(found >> id & 1))
            continue;
        Allocator const *a = Alloc_Get(id);
        u32 before = b->spec_probes;
        /* (as g_probes: what frees, then what does both, then what allocates) */
        u8 const order[] = { Probe_Free, Probe_Realloc, Probe_Alloc };
        for (u32 all = 0; all < a->probe_count * ArrayCount(order) && cookie < 512; all++) {
            AllocProbe const *pr = &a->probes[all % a->probe_count];
            if (pr->kind != order[all / a->probe_count])
                continue;
            BpfSpec spec = { pr->kind, id, pr->size, pr->addr, pr->old };
            b32 used = b_false;
            for (u32 nm = 0; nm < pr->name_count; nm++) {
                for (u32 f = 0; f < nfiles; f++) {
                    /* the names this one has in the file: itself, or for "*SUFFIX" each that ends so */
                    String8 names[16];
                    u32 nfound = Alloc_FindNames(funcs[f], pr->names[nm], names, ArrayCount(names));
                    for (u32 q = 0; q < nfound; q++) {
                        /* one probe a function: two names of one address (malloc and tc_malloc) are one */
                        b32 fixed;
                        u64 at = Elf_Symbol(files[f], names[q], &fixed);
                        b32 seen = b_false;
                        for (u32 d = 0; d < done_count && !seen; d++)
                            seen = done_file[d] == f && done_at[d] == at;
                        if (seen || !at)
                            continue;
                        if (done_count < ArrayCount(done_at)) {
                            done_file[done_count] = f;
                            done_at[done_count++] = at;
                        }
                        char *path = Str8CStr(arena, files[f]);
                        char *func = Str8CStr(arena, names[q]);
                        struct bpf_link *lin = attach_one(in, Proc_Pid(p), path, func, cookie, b_false, multi);
                        struct bpf_link *lout = 0;
                        if (lin && pr->kind != Probe_Free) {
                            lout = attach_one(out, Proc_Pid(p), path, func, cookie, b_true, multi);
                            if (!lout) {
                                bpf_link__destroy(lin);
                                lin = 0;
                            }
                        }
                        if (!lin || b->link_count + 2 > LINKS)
                            continue;
                        b->links[b->link_count++] = lin;
                        if (lout)
                            b->links[b->link_count++] = lout;
                        used = b_true;
                        b->spec_probes++;
                    }
                }
            }
            if (used) {
                bpf_map_update_elem(specs_fd, &cookie, &spec, BPF_ANY);
                cookie++;
            }
        }
        if (b->spec_probes > before)
            b->allocators |= 1ull << id;
    }
}

/* where the C library is: what it maps or moves for malloc is not the program's own (the probes on
 * mmap and the like let those be). Again when the program has exec'd (started with the probes) */
void Bpf_SetLibc(Bpf *b, Proc *p) {
    ArenaTemp t = ScratchGet(0, 0);
    Mappings maps = Proc_Maps(p, t.arena);
    u64 lo = ~0ull, hi = 0;
    for (u32 i = 0; i < maps.count; i++) {
        if (!Str8Match(maps.maps[i].path, b->libc))
            continue;
        lo = Min(lo, maps.maps[i].lo);
        hi = Max(hi, maps.maps[i].hi);
    }
    u32 k2 = 2, k3 = 3;
    if (hi) {
        bpf_map_update_elem(b->config_fd, &k2, &lo, BPF_ANY);
        bpf_map_update_elem(b->config_fd, &k3, &hi, BPF_ANY);
    }
    ScratchRelease(t);
}

Bpf *Bpf_Attach(Proc *p, Model *m, String8 const *files, u32 nfiles, Arena *arena, String8 *error) {
    *error = Str8(0, 0);
    libbpf_set_print(quiet_print);
    if (!files) {
        files = Proc_MappedFiles(p, arena, &nfiles);
    }
    String8 libc = Str8(0, 0);
    for (u32 i = 0; i < nfiles && !libc.size; i++) {
        String8 base = Str8PathBase(files[i]);
        if (Str8HasPrefix(base, Str8Lit("libc.so")) || Str8HasPrefix(base, Str8Lit("libc-")))
            libc = files[i];
    }
    if (!libc.size && !Alloc_ToProbe(files, nfiles)) {
        *error = Str8F(arena,
                       "%.*s has no C library mapped (a static program?) and no allocator heappopotamus "
                       "knows: nothing to probe",
                       Str8Expand(Proc_Name(p)));
        return 0;
    }
    /* the file, by two names: its path, and the program's own view of it (another root: a container) */
    String8 paths[2] = { libc, Str8F(arena, "/proc/%d/root%.*s", Proc_Pid(p), Str8Expand(libc)) };

    Arena *ba = ArenaAlloc(MB(64));
    Bpf *b = PushStruct(ba, Bpf);
    b->arena = ba;
    b->model = m;
    b->libc = Str8Copy(ba, libc);
    pthread_mutex_init(&b->poll_lock, 0);
    b->callers = Callers_Make(ba, p);

    /* multi links first: they need less; perf events on kernels without them */
    String8 why_multi, why_perf;
    u32 npaths = libc.size ? ArrayCount(paths) : 0;
    b->multi = probes_in(b, p, paths, npaths, b_true, arena, &why_multi);
    if (!b->multi && !probes_in(b, p, paths, npaths, b_false, arena, &why_perf)) {
        String8 caps = caps_in_effect(arena);
        if (Str8FindSubstr(caps, Str8Lit("no")) != STR8_NOT_FOUND)
            *error = Str8F(arena,
                           "putting probes in a running program needs privileges: run `just caps` (it sets CAP_BPF, "
                           "CAP_PERFMON and CAP_SYS_PTRACE on heappopotamus) [now: %.*s]. A program that heappopotamus "
                           "starts itself needs none: open the program, not its number",
                           Str8Expand(caps));
        else
            *error = Str8F(arena,
                           "the probes could not be put in. As uprobe multi links: %.*s. As perf events (since "
                           "Linux 6.16 they need CAP_SYS_ADMIN): %.*s",
                           Str8Expand(why_multi), Str8Expand(why_perf));
        Bpf_Detach(b);
        return 0;
    }
    spec_probes_in(b, p, files, nfiles, b->multi, arena);
    Bpf_SetLibc(b, p);
    Model_FedBy(m, take_up_to_now, b);
    if (b->asked_fd >= 0)
        Model_AskedBy(m, ask, b);
    return b;
}

b32 Bpf_Privileged(void) {
    ArenaTemp t = ScratchGet(0, 0);
    /* (in a user namespace, as a container without root has one, they are in effect and of no use: the kernel wants the machine's own,
     * where every user is themselves) */
    String8 users = Proc_FileText(t.arena, Str8Lit("/proc/self/uid_map"));
    b32 all = Str8FindSubstr(users, Str8Lit("4294967295")) != STR8_NOT_FOUND &&
              Str8FindSubstr(caps_in_effect(t.arena), Str8Lit("no")) == STR8_NOT_FOUND;
    ScratchRelease(t);
    return all;
}

u64 Bpf_WantsProbes(String8 program, Arena *arena) {
    String8 force = OS_Env("HEAPPOPOTAMUS_PROBES");
    if (force.size && force.str[0] == '0')
        return 0;
    u32 n = 0;
    String8 *files = Proc_FilesOf(program, arena, &n);
    u64 found = Alloc_ToProbe(files, n);
    /* those whose runtime walks its own heap (GHC's) are seen without probes: no need for them */
    for (u32 id = 1; id < Alloc_Count() && id < 64; id++) {
        if (!(found >> id & 1))
            continue; /* only the program's runtimes are loaded */
        Allocator const *a = Alloc_Get(id);
        Runtime const *rt = Runtime_Of(id);
        if ((rt && rt->walk) || !a->probe_count)
            found &= ~(1ull << id);
    }
    if (force.size && force.str[0] == '1')
        found |= 1; /* glibc's alone, by request */
    return found;
}

Bpf *Bpf_Start(String8 *argv, u32 argc, String8 log, Arena *arena, Proc **out_p, Model **out_m, String8 *error) {
    *out_p = 0;
    *out_m = 0;
    u32 nfiles = 0;
    String8 *files = Proc_FilesOf(argv[0], arena, &nfiles);
    Proc *p = Proc_Start(argv, argc, Str8(0, 0), log, 0, arena, error);
    if (!p)
        return 0;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    Model *m = Model_Make((u64)now.tv_sec * 1000000000ull + (u64)now.tv_nsec);
    /* probes on the files it will have: uprobes are on the file, for this process, mapped or not yet */
    Bpf *b = Bpf_Attach(p, m, files, nfiles, arena, error);
    if (!b) {
        Model_Stop(m);
        Proc_Stop(p);
        return 0;
    }
    if (!Proc_Continue(p, error)) {
        Bpf_Detach(b);
        Model_Stop(m);
        Proc_Stop(p);
        return 0;
    }
    Bpf_SetLibc(b, p); /* where its C library is now that it has one */
    *out_p = p;
    *out_m = m;
    return b;
}

String8 Bpf_Summary(Bpf *b, Arena *arena) {
    String8 out = Str8(0, 0);
    for (u32 id = 1; id < Alloc_Count(); id++)
        if (b->allocators >> id & 1)
            out = Str8F(arena, "%.*s%s%.*s", Str8Expand(out), out.size ? ", " : "", Str8Expand(Alloc_Get(id)->name));
    return out;
}

u64 Bpf_Allocators(Bpf *b) {
    return b->allocators;
}

void Bpf_Drain(Bpf *b) {
    take_up_to_now(b);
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
    Model_HaltWhen(b->model, 0, 0); /* (nobody is to wait any more) */
    Model_AskedBy(b->model, 0, 0);
    Model_FedBy(b->model, 0, 0);
    probes_out(b);
    if (b->callers)
        Callers_Release(b->callers);
    pthread_mutex_destroy(&b->poll_lock);
    ArenaRelease(b->arena);
}

/* Attached to a running program: the probes first, so nothing done from
 * now on is missed; then, paused, the events so far taken and the heap
 * walked for what it had before (heap_walk.c). A chunk the events already
 * know is theirs; a chunk freed since is not in the walk. Then it goes on. */
Bpf *Bpf_Begin(Proc *p, Model *m, Arena *arena, u64 each, WalkStats *walked, String8 *error) {
    Bpf *b = Bpf_Attach(p, m, 0, 0, arena, error);
    if (!b)
        return 0;
    /* nothing of a walk is kept until the last one: what the program did before that, the probes told */
    u64 back = 0;
    b32 missed = b_false;
    for (u32 again_ms = 1;; again_ms *= 2) {
        if (again_ms > 1)
            nanosleep(&(struct timespec){ 0, (long)(again_ms / 2) * 1000000 }, 0);
        u64 begun = OS_NowMs();
        if (!Proc_Pause(p)) {
            /* (it could be the time before: once more, as without this it would have been attached to by now) */
            if (again_ms > 1 && !missed) {
                missed = b_true;
                continue;
            }
            *error = Str8F(arena, "process %d could not be paused to read its heap: %.*s", Proc_Pid(p),
                           Str8Expand(Proc_WhyNotPaused(p)));
            Bpf_Detach(b);
            return 0;
        }
        Bpf_Drain(b);
        ArenaTemp t = ScratchGet(&arena, 1);
        u32 n = 0;
        Chunk *before = Heap_Walk(p, Proc_Maps(p, t.arena), t.arena, each, &n, walked);
        back += walked->back_from_swap;
        /* (if it takes long, to stop all its threads or to walk, it isn't done again: the program stands still for it each time) */
        b32 again = walked->caught && again_ms <= AGAIN_MS && OS_NowMs() - begun <= AGAIN_WALK_MS;
        if (!again)
            Model_Seed(m, before, n, walked->left_out);
        Proc_Resume(p);
        ScratchRelease(t);
        if (!again)
            break;
    }
    walked->back_from_swap = back;
    return b;
}
