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
 * If the program starts another in its place (exec: a wrapper, a script), the
 * tap goes along, see "another in its place". What it merely runs has none.
 *
 * The environment:
 *   HEAPPOPOTAMUS_FD      `FD,HOLD`: the ring (a memfd heappopotamus made); without it the tap does nothing. HOLD 1: when the
 *                         program ends, wait there to be looked at, until killed. From a tap to the next `FD,HOLD,FRAMES`
 *   HEAPPOPOTAMUS_FRAMES  return addresses kept per call: 0 to 12 (default 12). 0: only the program's own call,
 *                         which costs next to nothing; more walk the stack (tap_walk.c)
 */

#define _GNU_SOURCE
#include "tap.h"
#include "tap_walk.h"

#include <elf.h>
#include <fcntl.h>
#include <link.h>
#include <linux/futex.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <errno.h>
#include <malloc.h>
#include <stdarg.h>
#include <stdint.h>
#include <sys/syscall.h>
#include <sys/xattr.h>

extern void *__libc_malloc(size_t size);
extern void __libc_free(void *ptr);
extern void *__libc_calloc(size_t n, size_t size);
extern void *__libc_realloc(void *ptr, size_t size);
extern void *__libc_memalign(size_t align, size_t size);

#define EXPORT __attribute__((visibility("default")))

global TapRing *g_ring;
global u32 g_frames = TAP_FRAMES;
global b32 g_hold;
global u32 *g_ours;         /* 1 in the process that the ring is for; a child of its has 0 there (page_ours) */
global int g_fd = -1;       /* the ring's, kept for the next program (close-on-exec: nobody else gets it) */
global struct stat g_was;   /* what it is of: the program may have closed it, and another file have its number */
global char g_tap[1024];    /* the tap's own file, as LD_PRELOAD had it; empty: it is not handed on */
global __thread b32 t_busy; /* inside the tap: what is allocated now is the tap's own (backtrace's) */

internal u64 now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64)ts.tv_sec * 1000000000ull + (u64)ts.tv_nsec;
}

/* may the reader want to halt the program in this call? */
internal b32 is_asked(TapRing const *r, u32 kind, u64 addr, u64 size) {
    u32 kinds = __atomic_load_n(&r->ask.kinds, __ATOMIC_ACQUIRE);
    if (!(kinds >> kind & 1))
        return b_false;
    if (kind == Tap_Free)
        return !r->ask.addr || r->ask.addr == addr;
    u32 count = Min(r->ask.size_count, (u32)TAP_ASK_SIZES);
    for (u32 i = 0; i < count; i++)
        if (r->ask.sizes[i] == size)
            return b_true;
    return !count;
}

/* A debugger that wants in is named to the kernel, once. b_true: it is to be waited for. (errno is the caller's to keep) */
internal b32 guest_waits(TapRing *r) {
    if (!Tap_Wanted(r))
        return b_false;
    u32 who = __atomic_load_n(&r->wants_in, __ATOMIC_ACQUIRE);
    if (!who)
        return b_false;
    if (syscall(SYS_kill, (pid_t)who, 0) != 0 && errno == ESRCH) { /* (killed before it could say that it goes) */
        Tap_Gone(r, who);
        return b_false;
    }
    u32 said = __atomic_load_n(&r->let_in, __ATOMIC_ACQUIRE);
    if (said != who && said != TAP_REFUSED) {
        b32 named = syscall(SYS_prctl, PR_SET_PTRACER, (unsigned long)who, 0ul, 0ul, 0ul) == 0;
        __atomic_store_n(&r->let_in, named ? who : TAP_REFUSED, __ATOMIC_RELEASE);
    }
    return b_true;
}

/* Until the reader has taken the event before number `until`, and as long as the program is halted or a debugger waits. `mine`: it is this thread's,
 * and waits for the answer. false: nobody reads any more */
__attribute__((noinline)) internal b32 stand(TapRing *r, u64 until, b32 mine) {
    int kept = errno; /* (free is to leave it alone, and so are we) */
    b32 reads = b_true;
    for (u32 n = 0;; n++) {
        /* (in this order: what is halted at an event is said before it is taken) */
        b32 taken = __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE) >= until;
        b32 halt = __atomic_load_n(&r->halt, __ATOMIC_ACQUIRE);
        b32 guest = guest_waits(r);
        if (taken && !halt && !guest)
            break;
        if (halt && mine && __atomic_load_n(&r->halt_at, __ATOMIC_RELAXED) == until)
            __atomic_store_n(&r->halt_tid, (u32)syscall(SYS_gettid), __ATOMIC_RELEASE);
        if (now_ns() / 1000000 > __atomic_load_n(&r->beat_ms, __ATOMIC_RELAXED) + 3000) {
            reads = b_false;
            break;
        }
        if (!halt && __atomic_exchange_n(&r->asleep, 0, __ATOMIC_ACQ_REL))
            syscall(SYS_futex, &r->asleep, FUTEX_WAKE, 1, 0, 0, 0);
        if (n < 256 && !halt && !guest) {
            sched_yield();
        } else {
            struct timespec ts = { 0, halt || guest ? 1000000 : 50000 };
            /* (not the C library's: a thread may be cancelled in that, and malloc and free are no such places) */
            syscall(SYS_nanosleep, &ts, 0);
        }
    }
    errno = kept;
    return reads;
}

/* One call, into the ring */
__attribute__((noinline)) internal void tap_record(u32 kind, void *addr, u64 size, TapCaller caller) {
    TapRing *r = g_ring;
    if (!r || t_busy || !addr || !*g_ours)
        return;
    t_busy = b_true;
    if ((__atomic_load_n(&r->halt, __ATOMIC_ACQUIRE) || Tap_Wanted(r)) && !stand(r, 0, b_false)) {
        g_ring = 0;
        t_busy = b_false;
        return;
    }

    u64 frames[TAP_FRAMES] = { caller.pc };
    b32 cut = b_false;
    u32 n = g_frames ? Tap_Walk(&caller, frames, g_frames, &cut) : 1;

    u64 i = __atomic_fetch_add(&r->head, 1, __ATOMIC_RELAXED);
    /* full: wait for the reader, unless it has stopped beating */
    for (u32 tries = 0; i - __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE) >= r->cap; tries++) {
        if (!tries)
            __atomic_fetch_add(&r->waits, 1, __ATOMIC_RELAXED);
        u64 beat = __atomic_load_n(&r->beat_ms, __ATOMIC_RELAXED);
        if (now_ns() / 1000000 > beat + 3000) {
            g_ring = 0; /* nobody reads: stop writing, let the program run */
            t_busy = b_false;
            return;
        }
        /* (many threads that ask for `tail` again and again keep the reader from moving it) */
        if (tries < 4) {
            sched_yield();
        } else {
            int kept = errno;
            struct timespec ts = { 0, 100000 };
            syscall(SYS_nanosleep, &ts, 0);
            errno = kept;
        }
    }
    TapEvent *e = &r->ev[i & (r->cap - 1)];
    b32 asked = is_asked(r, kind, (u64)addr, size); /* (before it can be taken: it may be over by then) */
    e->kind = kind | (asked ? TAP_WAITS : 0);
    e->nframes = (u16)n;
    e->cut = cut != 0;
    e->addr = (u64)addr;
    e->size = size;
    e->time_ns = now_ns();
    memcpy(e->frames, frames, n * sizeof(u64));
    __atomic_store_n(&e->seq, i + 1, __ATOMIC_RELEASE);
    if (asked && !stand(r, i + 1, b_true))
        g_ring = 0;
    t_busy = b_false;
}

/* A child made by fork shares the ring's memory but not the address space: it stays quiet */
internal void tap_forked(void) {
    g_ring = 0;
}

/* That is not called in one made by _Fork or by a bare clone. So there is a page that the kernel empties in every child with a memory of its
 * own (Linux 4.14 on; before that such a child goes on writing). One that shares the memory (vfork) finds it as it is */
internal u32 *page_ours(void) {
    void *page = (void *)syscall(SYS_mmap, 0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (page == MAP_FAILED)
        return 0;
    madvise(page, 4096, MADV_WIPEONFORK);
    *(u32 *)page = 1;
    return page;
}

/* a number of the environment's, up to what is no digit. Not atoi: built with glibc 2.38 or later it needs that one, and in a
 * program with an older glibc the loader then ends the program. The tap asks for nothing newer than 2.17 (tests/run.sh) */
internal int number(char const *text) {
    int n = 0;
    for (; *text >= '0' && *text <= '9' && n < 100000000; text++)
        n = n * 10 + (*text - '0');
    return n;
}

/* fstat, asked of the kernel: the C library has it by this name only from 2.33 on */
internal b32 stat_of(int fd, struct stat *st) {
    return syscall(SYS_fstat, fd, st) == 0;
}

/* The environment at the start, by hand: a program may have a getenv and an unsetenv of its own, and the tap gets those (bash's
 * do nothing before it has begun) */
extern char **environ;

internal char *env_of(char const *name) {
    usize len = strlen(name);
    for (char **e = environ; e && *e; e++)
        if (!strncmp(*e, name, len) && (*e)[len] == '=')
            return *e + len + 1;
    return 0;
}

internal void env_drop(char const *name) {
    usize len = strlen(name);
    char **to = environ;
    for (char **e = environ; e && *e; e++)
        if (strncmp(*e, name, len) != 0 || (*e)[len] != '=')
            *to++ = *e;
    if (to)
        *to = 0;
}

/* The tap's own file is the first in LD_PRELOAD: taken out, and noted. What else is there the program is to have */
internal void preload_mine(void) {
    char *all = env_of("LD_PRELOAD");
    usize len = all ? strcspn(all, ": ") : 0;
    if (len && len < sizeof(g_tap))
        memcpy(g_tap, all, len);
    if (!len || !all[len])
        env_drop("LD_PRELOAD");
    else
        memmove(all, all + len + 1, strlen(all + len + 1) + 1);
}

/* the ring's descriptor out of the program's way: far up, and closed by any exec but the one that hands it on */
internal void fd_keep(int fd) {
    for (int at = 1000; at > 2 && g_fd < 0; at /= 2)
        g_fd = fcntl(fd, F_DUPFD_CLOEXEC, at);
    if (g_fd >= 0 && !stat_of(g_fd, &g_was)) {
        close(g_fd);
        g_fd = -1;
    }
    close(fd);
}

/* Slots that threads of the program before had taken when its exec ended them: nobody fills them any more, and the reader would
 * wait at the first for ever. This is the only thread there is. false: nobody reads */
internal b32 holes_fill(TapRing *r) {
    u64 end = __atomic_load_n(&r->head, __ATOMIC_ACQUIRE);
    for (u64 i = __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE); i < end; i++) {
        /* (a ring ahead of the reader: what is in the slot now it has not taken yet. The reader goes on meanwhile, past i too:
         * so it is `tail + cap` that is compared, and not how far i is before it) */
        while (i >= __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE) + r->cap) {
            if (now_ns() / 1000000 > __atomic_load_n(&r->beat_ms, __ATOMIC_RELAXED) + 3000)
                return b_false;
            sched_yield();
        }
        TapEvent *e = &r->ev[i & (r->cap - 1)];
        if (__atomic_load_n(&e->seq, __ATOMIC_ACQUIRE) == i + 1)
            continue;
        e->kind = Tap_Nothing;
        e->nframes = 0;
        __atomic_store_n(&e->seq, i + 1, __ATOMIC_RELEASE);
    }
    return b_true;
}

__attribute__((constructor)) internal void tap_start(void) {
    char const *said = env_of("HEAPPOPOTAMUS_FD");
    if (!said)
        return;
    int fd = number(said);
    char const *hold = strchr(said, ','), *handed = hold ? strchr(hold + 1, ',') : 0;
    char const *frames = handed ? handed + 1 : env_of("HEAPPOPOTAMUS_FRAMES");
    if (frames)
        g_frames = (u32)Clamp(0, number(frames), TAP_FRAMES);
    g_hold = hold && hold[1] == '1';
    /* programs this one runs are not ours to watch: they would write into the same ring */
    env_drop("HEAPPOPOTAMUS_FD");
    preload_mine();

    TapRing head;
    if (pread(fd, &head, sizeof(head), 0) != (ssize_t)sizeof(head) || head.magic != TAP_MAGIC ||
        head.version != TAP_VERSION)
        return;
    void *mem = mmap(0, TAP_RING_BYTES(head.cap), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mem == MAP_FAILED) {
        close(fd);
        return;
    }
    TapRing *r = (TapRing *)mem;
    u32 before = r->pid, pid = (u32)getpid();
    /* Not the process the ring is for: one that was started statically linked has no tap to take our variables out, so what it
     * runs is given them. Or nobody reads */
    if (r->meant != pid || (before && !holes_fill(r)) || !(g_ours = page_ours())) {
        munmap(mem, TAP_RING_BYTES(head.cap));
        close(fd);
        return;
    }
    fd_keep(fd);
    if (!before) {
        r->pid = pid;
        r->start_ns = now_ns();
    }
    pthread_atfork(0, 0, tap_forked);

    if (g_frames > 0) {
        t_busy = b_true;
        Tap_WalkStart();
        t_busy = b_false;
    }
    g_ring = r;
    if (before) {
        tap_record(Tap_Another, r, 0, TAP_CALLER());
        __atomic_fetch_add(&r->others, 1, __ATOMIC_RELEASE);
    }
}

__attribute__((destructor)) internal void tap_end(void) {
    if (!g_ring || !g_hold || !*g_ours)
        return;
    __atomic_store_n(&g_ring->held, 1, __ATOMIC_RELEASE);
    for (;;)
        pause();
}

/* ---- the family ---- */

EXPORT void *malloc(size_t size) {
    void *p = __libc_malloc(size);
    tap_record(Tap_Alloc, p, size, TAP_CALLER());
    return p;
}

EXPORT void free(void *ptr) {
    if (!ptr)
        return;
    tap_record(Tap_Free, ptr, 0, TAP_CALLER());
    __libc_free(ptr);
}

EXPORT void *calloc(size_t n, size_t size) {
    void *p = __libc_calloc(n, size);
    tap_record(Tap_Alloc, p, (u64)n * size, TAP_CALLER());
    return p;
}

internal void *size_again(void *ptr, size_t size, TapCaller caller) {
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

EXPORT void *realloc(void *ptr, size_t size) {
    return size_again(ptr, size, TAP_CALLER());
}

EXPORT void *reallocarray(void *ptr, size_t n, size_t size) {
    if (size && n > (size_t)-1 / size) {
        errno = ENOMEM;
        return 0;
    }
    return size_again(ptr, n * size, TAP_CALLER());
}

EXPORT void *memalign(size_t align, size_t size) {
    void *p = __libc_memalign(align, size);
    tap_record(Tap_Alloc, p, size, TAP_CALLER());
    return p;
}

EXPORT void *aligned_alloc(size_t align, size_t size) {
    void *p = __libc_memalign(align, size);
    tap_record(Tap_Alloc, p, size, TAP_CALLER());
    return p;
}

EXPORT int posix_memalign(void **out, size_t align, size_t size) {
    if (align < sizeof(void *) || (align & (align - 1)))
        return EINVAL;
    void *p = __libc_memalign(align, size);
    if (!p)
        return ENOMEM;
    tap_record(Tap_Alloc, p, size, TAP_CALLER());
    *out = p;
    return 0;
}

EXPORT void *valloc(size_t size) {
    void *p = __libc_memalign((size_t)sysconf(_SC_PAGESIZE), size);
    tap_record(Tap_Alloc, p, size, TAP_CALLER());
    return p;
}

EXPORT void *pvalloc(size_t size) {
    size_t page = (size_t)sysconf(_SC_PAGESIZE);
    void *p = __libc_memalign(page, (size + page - 1) & ~(page - 1));
    tap_record(Tap_Alloc, p, size, TAP_CALLER());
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
        tap_record(Tap_Map, p, len, TAP_CALLER());
    return p;
}

EXPORT void *mmap64(void *addr, size_t len, int prot, int flags, int fd, off_t off) {
    void *p = (void *)syscall(SYS_mmap, addr, len, prot, flags, fd, off);
    if (p != MAP_FAILED)
        tap_record(Tap_Map, p, len, TAP_CALLER());
    return p;
}

EXPORT int munmap(void *addr, size_t len) {
    /* before it goes, as a free: the range is unmapped in the ring before it can be mapped again */
    tap_record(Tap_Unmap, addr, len, TAP_CALLER());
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
        TapCaller caller = TAP_CALLER();
        tap_record(Tap_Unmap, old, old_len, caller);
        tap_record(Tap_Map, p, new_len, caller);
    }
    return p;
}

extern void *__sbrk(intptr_t increment);

EXPORT void *sbrk(intptr_t increment) {
    void *was = __sbrk(increment);
    if (was != (void *)-1 && increment)
        tap_record(Tap_Brk, (u8 *)was + increment, 0, TAP_CALLER());
    return was;
}

EXPORT int brk(void *addr) {
    /* through __sbrk, as glibc's own brk and sbrk share what they know of the break */
    void *now = __sbrk(0);
    if (now == (void *)-1 || __sbrk((u8 *)addr - (u8 *)now) == (void *)-1)
        return -1;
    tap_record(Tap_Brk, addr, 0, TAP_CALLER());
    return 0;
}

/* ---- another in its place ----
 *
 * A program may start another in its place: exec, the same process with a new memory. Wrappers do (nix's python), and scripts.
 * The tap goes along: the ring's descriptor and the variables that load the tap are given to the next program, which says in the
 * ring that it is another (Tap_Another). Only by the process the ring is for: a child of its (fork, vfork, posix_spawn)
 * starts its programs as if there were no tap.
 *
 * And only into a program that is sure to take it: one of this machine, whose loader is glibc's, and that doesn't run with more
 * rights than its user's. Any other starts as it would without us; it isn't seen then.
 *
 * Nothing here allocates: a program may call exec in a signal's handler. */

/* the tap's own first bytes, where the linker put them: for which machine it is */
extern ElfW(Ehdr) const __ehdr_start __attribute__((visibility("hidden")));

/* would the program at `path` load the tap and run on? For a script, the program that runs it */
internal b32 takes_tap(char const *path) {
    char script[256];
    for (u32 depth = 0; depth < 5; depth++) {
        int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY);
        if (fd < 0)
            return b_false;
        union {
            ElfW(Ehdr) elf;
            char text[sizeof(script)];
        } first;
        MemZero(&first, sizeof(first));
        struct stat st;
        ssize_t got = pread(fd, &first, sizeof(first) - 1, 0);
        b32 file = stat_of(fd, &st) && S_ISREG(st.st_mode) && got > 2;
        if (file && first.text[0] == '#' && first.text[1] == '!') {
            close(fd);
            char *name = first.text + 2;
            name += strspn(name, " \t");
            usize len = strcspn(name, " \t\n");
            if (!len || !name[len]) /* (cut off: longer than we read) */
                return b_false;
            memcpy(script, name, len);
            script[len] = 0;
            path = script;
            continue;
        }
        b32 takes = b_false;
        if (file && got >= (ssize_t)sizeof(first.elf) && !(st.st_mode & (S_ISUID | S_ISGID)) &&
            fgetxattr(fd, "security.capability", 0, 0) <= 0 &&
            !memcmp(first.elf.e_ident, __ehdr_start.e_ident, EI_DATA + 1) &&
            first.elf.e_machine == __ehdr_start.e_machine && first.elf.e_phentsize == sizeof(ElfW(Phdr)))
            for (u32 i = 0; i < first.elf.e_phnum && i < 64; i++) {
                ElfW(Phdr) part;
                char loader[256] = { 0 };
                if (pread(fd, &part, sizeof(part), (off_t)(first.elf.e_phoff + i * sizeof(part))) !=
                    (ssize_t)sizeof(part))
                    break;
                if (part.p_type != PT_INTERP)
                    continue;
                takes = part.p_filesz < sizeof(loader) &&
                        pread(fd, loader, part.p_filesz, (off_t)part.p_offset) == (ssize_t)part.p_filesz &&
                        strstr(loader, "/ld-linux");
                break;
            }
        close(fd);
        return takes;
    }
    return b_false;
}

/* is it this process that the ring is for, and is the ring still at hand? */
internal b32 tap_at_hand(void) {
    struct stat is;
    return g_ring && *g_ours && g_tap[0] && g_fd >= 0 && (u32)getpid() == g_ring->pid && stat_of(g_fd, &is) &&
           is.st_dev == g_was.st_dev && is.st_ino == g_was.st_ino;
}

/* `path` as it was found; by_name: what execvp was asked for, which looks for it itself */
internal int start(char const *path, char const *by_name, char *const argv[], char *const envp[]) {
    return by_name ? execvpe(by_name, argv, envp) : (int)syscall(SYS_execve, path, argv, envp);
}

/* where it ends */
internal char *number_put(char *to, u32 n) {
    char digits[12];
    u32 k = 0;
    for (; n || !k; n /= 10)
        digits[k++] = (char)('0' + n % 10);
    while (k)
        *to++ = digits[--k];
    return to;
}

/* The start of another program, with the variables that it is given and two of ours, which the tap takes out again there. If it
 * fails so, it is tried as it was asked for: what comes with ours may have been too much for the system */
internal int start_another(char const *path, char const *by_name, char *const argv[], char *const envp[]) {
    u32 n = 0;
    char const *theirs = "";
    for (; envp && envp[n]; n++)
        if (!strncmp(envp[n], "LD_PRELOAD=", 11))
            theirs = envp[n] + 11;
    /* (its file still there by that name: a chroot may have come between) */
    if (!path || !tap_at_hand() || access(g_tap, R_OK) != 0 || !takes_tap(path))
        return start(path, by_name, argv, envp);
    usize mine = strlen(g_tap), more = strlen(theirs), room = (n + 3) * sizeof(char *) + 11 + mine + 1 + more + 1;
    /* (not on the stack: a thread's may be small, and an environment big) */
    char **env = (char **)syscall(SYS_mmap, 0, room, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (env == MAP_FAILED)
        return start(path, by_name, argv, envp);
    char *preload = (char *)(env + n + 3), ring[64], *to = ring;
    memcpy(preload, "LD_PRELOAD=", 11);
    memcpy(preload + 11, g_tap, mine);
    if (more) {
        preload[11 + mine] = ':';
        memcpy(preload + 11 + mine + 1, theirs, more);
    }
    memcpy(to, "HEAPPOPOTAMUS_FD=", 17);
    to += 17;
    to = number_put(to, (u32)g_fd);
    *to++ = ',';
    to = number_put(to, g_hold);
    *to++ = ',';
    to = number_put(to, g_frames);
    *to = 0;
    u32 count = 0;
    for (u32 i = 0; i < n; i++)
        if (strncmp(envp[i], "LD_PRELOAD=", 11) != 0 && strncmp(envp[i], "HEAPPOPOTAMUS_FD=", 17) != 0)
            env[count++] = envp[i];
    env[count++] = preload;
    env[count++] = ring;
    fcntl(g_fd, F_SETFD, 0);
    start(path, by_name, argv, env);
    /* it failed */
    fcntl(g_fd, F_SETFD, FD_CLOEXEC);
    syscall(SYS_munmap, env, room);
    return start(path, by_name, argv, envp); /* (if that fails too, this program goes on, and is seen as before) */
}

EXPORT int execve(char const *path, char *const argv[], char *const envp[]) {
    return start_another(path, 0, argv, envp);
}

EXPORT int execv(char const *path, char *const argv[]) {
    return start_another(path, 0, argv, environ);
}

EXPORT int execvp(char const *name, char *const argv[]) {
    /* which it will be: the first of that name in PATH that may be run */
    char at[4096];
    char const *found = strchr(name, '/') ? name : 0, *dirs = getenv("PATH");
    usize len = strlen(name);
    for (dirs = dirs ? dirs : "/bin:/usr/bin"; !found && len;) {
        usize dir = strcspn(dirs, ":");
        if (dir + 1 + len + 1 <= sizeof(at)) {
            memcpy(at, dirs, dir);
            at[dir] = '/';
            memcpy(at + dir + !!dir, name, len + 1); /* (an empty one: where we are) */
            if (access(at, X_OK) == 0)
                found = at;
        }
        if (!dirs[dir])
            break;
        dirs += dir + 1;
    }
    return start_another(found, name, argv, environ);
}
