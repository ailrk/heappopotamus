/*
 * The tap: loaded into a program with LD_PRELOAD, it stands in for malloc
 * and its family and writes each call into the ring heappopotamus reads
 * (tap.h). The memory itself still comes from glibc's malloc, through the
 * names glibc gives it besides malloc (__libc_malloc...), so nothing has
 * to be looked up with dlsym before the first allocation.
 *
 * It uses the C library and nothing of base_ but its types: it lives in
 * someone else's program, so it keeps no arenas and starts no threads.
 *
 * It also stands in for mmap, munmap, mremap, brk and sbrk, for the memory
 * a program maps itself (its own allocator, a runtime), so that has a call
 * site too.
 *
 * The environment:
 *   HEAPPOPOTAMUS_FD      the ring (a memfd heappopotamus made); without it the tap does nothing
 *   HEAPPOPOTAMUS_FRAMES  return addresses kept per call: 0 to 8 (default 8). 0: only the caller's,
 *                         which costs next to nothing; more walk the stack (backtrace), about a microsecond
 *   HEAPPOPOTAMUS_HOLD    1: when the program ends, wait there to be looked at, until killed
 */

#define _GNU_SOURCE
#include "tap.h"

#include <execinfo.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <errno.h>
#include <malloc.h>
#include <stdarg.h>
#include <stdint.h>
#include <sys/syscall.h>

extern void *__libc_malloc(size_t size);
extern void __libc_free(void *ptr);
extern void *__libc_calloc(size_t n, size_t size);
extern void *__libc_realloc(void *ptr, size_t size);
extern void *__libc_memalign(size_t align, size_t size);

#define EXPORT __attribute__((visibility("default")))

global TapRing *g_ring;
global u32 g_frames = TAP_FRAMES;
global b32 g_hold;
global __thread b32 t_busy; /* inside the tap: what is allocated now is the tap's own (backtrace's) */

internal u64 now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64)ts.tv_sec * 1000000000ull + (u64)ts.tv_nsec;
}

/* One call, into the ring. `caller` is the return address in the program,
 * for when the stack is not walked. */
__attribute__((noinline)) internal void tap_record(u32 kind, void *addr, u64 size, void *caller) {
    TapRing *r = g_ring;
    if (!r || t_busy || !addr)
        return;
    t_busy = b_true;

    u64 frames[TAP_FRAMES];
    u32 n = 0;
    if (g_frames > 0) {
        void *raw[TAP_FRAMES];
        int got = backtrace(raw, (int)g_frames);
        for (int i = 0; i < got; i++)
            frames[n++] = (u64)raw[i];
    } else {
        frames[n++] = (u64)caller;
    }

    u64 i = __atomic_fetch_add(&r->head, 1, __ATOMIC_RELAXED);
    /* full: wait for the reader, unless it has stopped beating */
    while (i - __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE) >= r->cap) {
        __atomic_fetch_add(&r->waits, 1, __ATOMIC_RELAXED);
        u64 beat = __atomic_load_n(&r->beat_ms, __ATOMIC_RELAXED);
        if (now_ns() / 1000000 > beat + 3000) {
            g_ring = 0; /* nobody reads: stop writing, let the program run */
            t_busy = b_false;
            return;
        }
        sched_yield();
    }
    TapEvent *e = &r->ev[i & (r->cap - 1)];
    e->kind = kind;
    e->nframes = n;
    e->addr = (u64)addr;
    e->size = size;
    e->time_ns = now_ns();
    memcpy(e->frames, frames, n * sizeof(u64));
    __atomic_store_n(&e->seq, i + 1, __ATOMIC_RELEASE);
    t_busy = b_false;
}

/* a child made by fork shares the ring's memory but not the address space: it stays quiet */
internal void tap_forked(void) {
    g_ring = 0;
}

/* a number of the environment's, up to what is no digit. Not atoi: built with glibc 2.38 or later it needs that one, and in a
 * program with an older glibc the loader then ends the program. The tap asks for nothing newer than 2.17 (tests/run.sh) */
internal int number(char const *text) {
    int n = 0;
    for (; *text >= '0' && *text <= '9' && n < 100000000; text++)
        n = n * 10 + (*text - '0');
    return n;
}

__attribute__((constructor)) internal void tap_start(void) {
    char const *fd_text = getenv("HEAPPOPOTAMUS_FD");
    if (!fd_text)
        return;
    int fd = number(fd_text);
    char const *frames = getenv("HEAPPOPOTAMUS_FRAMES");
    if (frames)
        g_frames = (u32)Clamp(0, number(frames), TAP_FRAMES);
    char const *hold = getenv("HEAPPOPOTAMUS_HOLD");
    g_hold = hold && hold[0] == '1';
    /* programs this one runs are not ours to watch: they would write into the same ring */
    unsetenv("HEAPPOPOTAMUS_FD");
    unsetenv("LD_PRELOAD");

    TapRing head;
    if (pread(fd, &head, sizeof(head), 0) != (ssize_t)sizeof(head) || head.magic != TAP_MAGIC ||
        head.version != TAP_VERSION)
        return;
    void *mem = mmap(0, TAP_RING_BYTES(head.cap), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (mem == MAP_FAILED)
        return;
    TapRing *r = (TapRing *)mem;
    r->pid = (u32)getpid();
    r->start_ns = now_ns();
    pthread_atfork(0, 0, tap_forked);

    /* backtrace loads libgcc_s the first time, which allocates; done here,
     * before any lock of the program's could be held around a malloc */
    if (g_frames > 0) {
        void *one[2];
        t_busy = b_true;
        backtrace(one, 2);
        t_busy = b_false;
    }
    g_ring = r;
}

__attribute__((destructor)) internal void tap_end(void) {
    if (!g_ring || !g_hold)
        return;
    __atomic_store_n(&g_ring->held, 1, __ATOMIC_RELEASE);
    for (;;)
        pause();
}

/* ---- the family ---- */

EXPORT void *malloc(size_t size) {
    void *p = __libc_malloc(size);
    tap_record(Tap_Alloc, p, size, __builtin_return_address(0));
    return p;
}

EXPORT void free(void *ptr) {
    if (!ptr)
        return;
    tap_record(Tap_Free, ptr, 0, __builtin_return_address(0));
    __libc_free(ptr);
}

EXPORT void *calloc(size_t n, size_t size) {
    void *p = __libc_calloc(n, size);
    tap_record(Tap_Alloc, p, (u64)n * size, __builtin_return_address(0));
    return p;
}

EXPORT void *realloc(void *ptr, size_t size) {
    void *caller = __builtin_return_address(0);
    if (!ptr) {
        void *p = __libc_malloc(size);
        tap_record(Tap_Alloc, p, size, caller);
        return p;
    }
    tap_record(Tap_Free, ptr, 0, caller);
    void *p = __libc_realloc(ptr, size);
    if (p)
        tap_record(Tap_Alloc, p, size, caller);
    else if (size)
        tap_record(Tap_Alloc, ptr, malloc_usable_size(ptr), caller); /* it failed: the old one is still there */
    return p;
}

EXPORT void *reallocarray(void *ptr, size_t n, size_t size) {
    if (size && n > (size_t)-1 / size) {
        errno = ENOMEM;
        return 0;
    }
    return realloc(ptr, n * size);
}

EXPORT void *memalign(size_t align, size_t size) {
    void *p = __libc_memalign(align, size);
    tap_record(Tap_Alloc, p, size, __builtin_return_address(0));
    return p;
}

EXPORT void *aligned_alloc(size_t align, size_t size) {
    void *p = __libc_memalign(align, size);
    tap_record(Tap_Alloc, p, size, __builtin_return_address(0));
    return p;
}

EXPORT int posix_memalign(void **out, size_t align, size_t size) {
    if (align < sizeof(void *) || (align & (align - 1)))
        return EINVAL;
    void *p = __libc_memalign(align, size);
    if (!p)
        return ENOMEM;
    tap_record(Tap_Alloc, p, size, __builtin_return_address(0));
    *out = p;
    return 0;
}

EXPORT void *valloc(size_t size) {
    void *p = __libc_memalign((size_t)sysconf(_SC_PAGESIZE), size);
    tap_record(Tap_Alloc, p, size, __builtin_return_address(0));
    return p;
}

EXPORT void *pvalloc(size_t size) {
    size_t page = (size_t)sysconf(_SC_PAGESIZE);
    void *p = __libc_memalign(page, (size + page - 1) & ~(page - 1));
    tap_record(Tap_Alloc, p, size, __builtin_return_address(0));
    return p;
}

/* ---- memory asked of the kernel directly ----
 *
 * The program's own calls, by the names it links to. malloc's calls of
 * the same come from inside the C library, which binds them to itself, so
 * they never get here: what is recorded is only what the program (or a
 * library of its) maps for itself, its own allocator's heap, say. */

EXPORT void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off) {
    void *p = (void *)syscall(SYS_mmap, addr, len, prot, flags, fd, off);
    if (p != MAP_FAILED)
        tap_record(Tap_Map, p, len, __builtin_return_address(0));
    return p;
}

EXPORT void *mmap64(void *addr, size_t len, int prot, int flags, int fd, off_t off) {
    void *p = (void *)syscall(SYS_mmap, addr, len, prot, flags, fd, off);
    if (p != MAP_FAILED)
        tap_record(Tap_Map, p, len, __builtin_return_address(0));
    return p;
}

EXPORT int munmap(void *addr, size_t len) {
    /* before it goes, as a free: the range is unmapped in the ring before it can be mapped again */
    tap_record(Tap_Unmap, addr, len, __builtin_return_address(0));
    return (int)syscall(SYS_munmap, addr, len);
}

EXPORT void *mremap(void *old, size_t old_len, size_t new_len, int flags, ...) {
    void *want = 0;
    if (flags & MREMAP_FIXED) {
        va_list ap;
        va_start(ap, flags);
        want = va_arg(ap, void *);
        va_end(ap);
    }
    void *p = (void *)syscall(SYS_mremap, old, old_len, new_len, flags, want);
    if (p != MAP_FAILED) {
        void *caller = __builtin_return_address(0);
        tap_record(Tap_Unmap, old, old_len, caller);
        tap_record(Tap_Map, p, new_len, caller);
    }
    return p;
}

extern void *__sbrk(intptr_t increment);

EXPORT void *sbrk(intptr_t increment) {
    void *was = __sbrk(increment);
    if (was != (void *)-1 && increment)
        tap_record(Tap_Brk, (u8 *)was + increment, 0, __builtin_return_address(0));
    return was;
}

EXPORT int brk(void *addr) {
    /* through __sbrk, as glibc's own brk and sbrk share what they know of the break */
    void *now = __sbrk(0);
    if (now == (void *)-1 || __sbrk((u8 *)addr - (u8 *)now) == (void *)-1)
        return -1;
    tap_record(Tap_Brk, addr, 0, __builtin_return_address(0));
    return 0;
}
