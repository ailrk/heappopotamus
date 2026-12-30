/*
 * A program held: every thread of it stands still until it is let go (the real pause; Proc_Pause is for the moment of a
 * write). By ptrace, for what happens if heappopotamus is killed: the kernel lets go of all that it traced, where a SIGSTOP
 * would leave the user's program stopped for good.
 *
 * Whoever traces is a thread, not a process. So one is started for each halt, and to let go is for it to end: the kernel then
 * lets go of every thread, also of one that was asked to stop and hasn't yet, and a signal that a thread was stopped with
 * reaches it. It is the way it goes if heappopotamus dies, and the only one there is.
 *
 * Which threads are held is asked of the kernel, round after round, and not kept: threads begin, end, and start another program
 * in the place of all (exec) while we go round.
 */
#define _GNU_SOURCE
#include "heap.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/kcmp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <string.h>
#include <sys/ptrace.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define HALT_MS   1000 /* a thread that hasn't stopped by then: none is held */
#define MANY      1000 /* threads: with more, it may be only that they are so many */
#define BESIDE_MS 20   /* what takes longer to hold may be stuck (ended_reap_beside) */
#define WATCH_MS  10   /* so often whether something is to be read (Halt_Watch) */
#define GIVE_MS   1000 /* so long the one thread may take to let the next one in */
#define REAP_MS   50   /* so often it is asked whether one that is held has ended */

struct Halt {
    Arena *arena;
    i32 pid;
    i32 tracer; /* the thread that holds it */
    pthread_t thread;
    pthread_mutex_t lock;
    pthread_cond_t moved;
    enum {
        Halt_Begins,
        Halt_Holds,
        Halt_Fails,
        Halt_Over
    } state;
    b32 ours;      /* a child of heappopotamus' own */
    i32 first;     /* the thread to be taken before all others; 0: none, or it was */
    u32 threads;   /* so many it had, when last counted */
    b32 wanted;    /* until it is to be let go */
    u64 until_ms;  /* let go then, if nobody has said more */
    i32 fd;        /* or when there is something to read here; -1: nowhere */
    b32 was_asked; /* that was why */
    void (*on_leave)(void *ctx);
    void *leave_ctx;
    HaltNext next;
    b32 was_given;
    String8 error; /* why it couldn't be held */
};

typedef struct {
    char state; /* `t`: stopped, for whoever traces it; 0: it is gone */
    i32 tracer; /* 0: nobody */
    u32 threads;
} ThreadIs;

/* (a file of /proc says that it is empty: read until its end) */
internal String8 proc_text(Arena *arena, String8 path) {
    int fd = open(Str8CStr(arena, path), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return Str8(0, 0);
    String8 text = OS_ReadAll(arena, fd);
    close(fd);
    return text;
}

/* a line of a /proc status file, what stands behind its name */
internal String8 status_line(String8 status, String8 name) {
    usize at = Str8FindSubstr(status, name);
    if (at == STR8_NOT_FOUND)
        return Str8(0, 0);
    String8 rest = Str8Skip(status, at + name.size);
    return Str8Trim(Str8Eat(&rest, '\n'));
}

internal ThreadIs thread_is(Arena *arena, i32 pid, i32 tid) {
    ThreadIs is = { 0 };
    String8 status = proc_text(arena, Str8F(arena, "/proc/%d/task/%d/status", pid, tid));
    String8 state = status_line(status, Str8Lit("\nState:"));
    if (!state.size)
        return is;
    is.state = (char)state.str[0];
    is.tracer = (i32)Str8ToU64(status_line(status, Str8Lit("\nTracerPid:")), 10);
    is.threads = (u32)Str8ToU64(status_line(status, Str8Lit("\nThreads:")), 10);
    return is;
}

internal String8 name_of(Arena *arena, i32 pid) {
    String8 name = Str8Trim(proc_text(arena, Str8F(arena, "/proc/%d/comm", pid)));
    return name.size ? name : Str8Lit("another program");
}

typedef enum {
    Round_All,
    Round_Some,
    Round_New,
    Round_Fails
} Round;

u32 Halt_PtraceScope(void) {
    char text[16];
    int fd = open("/proc/sys/kernel/yama/ptrace_scope", O_RDONLY | O_CLOEXEC);
    isize got = fd < 0 ? 0 : read(fd, text, sizeof text);
    if (fd >= 0)
        close(fd);
    return got > 0 ? (u32)Str8ToU64(Str8Trim(Str8((u8 *)text, (usize)got)), 10) : 0;
}

/* Each thread asked for once; those not held are told to stop. All: every one that there was is held; New: some were taken, or gone
 * before they could be. Taken first and asked about after it: one that starts the next and ends lives for microseconds, less than it
 * takes to read of it. And by the option what it starts before it stops is held from its birth on, so that such a line ends */
internal Round round_ask(Halt *h, String8 *error) {
    if (h->first && ptrace(PTRACE_SEIZE, h->first, 0, PTRACE_O_TRACECLONE) == 0)
        ptrace(PTRACE_INTERRUPT, h->first, 0, 0);
    h->first = 0;
    ArenaTemp t = ScratchGet(&h->arena, 1);
    OS_DirEntries tasks = OS_DirListKinds(t.arena, Str8F(t.arena, "/proc/%d/task", h->pid));
    h->threads = tasks.count;
    Round r = Round_All;
    u32 there = 0, said = 0;
    if (!tasks.count) {
        *error = Str8Lit("the program has ended");
        r = Round_Fails;
    }
    for (u32 i = 0; i < tasks.count && r != Round_Fails; i++) {
        i32 tid = (i32)Str8ToU64(tasks.names[i], 10);
        if (!tid)
            continue;
        if (ptrace(PTRACE_SEIZE, tid, 0, PTRACE_O_TRACECLONE) == 0) {
            ptrace(PTRACE_INTERRUPT, tid, 0, 0);
            r = Round_New;
            continue;
        }
        b32 forbidden = errno != ESRCH;
        ThreadIs is = thread_is(t.arena, h->pid, tid);
        if (!is.state) { /* (it ended since; the next round has it no more) */
            r = Round_New;
            continue;
        }
        there++;
        said = is.threads;
        if (is.state == 'Z' || is.state == 'X' || (is.state == 't' && is.tracer == h->tracer))
            continue;
        if (r == Round_All)
            r = Round_Some;
        if (is.tracer == h->tracer) {
            ptrace(PTRACE_INTERRUPT, tid, 0, 0);
        } else if (is.tracer) {
            *error =
                Str8F(h->arena, "%.*s (pid %d) holds it already", Str8Expand(name_of(t.arena, is.tracer)), is.tracer);
            r = Round_Fails;
        } else if (forbidden) {
            *error = Halt_PtraceScope() > 2
                         ? Str8Lit("this system lets nobody hold a program, not even root "
                                   "(/proc/sys/kernel/yama/ptrace_scope is 3)")
                         : Str8Lit("the system doesn't allow it to be held (`just caps`, or run as its user)");
            r = Round_Fails;
        }
    }
    if (r == Round_All && there != said)
        r = Round_Some; /* (the list was read while one began or ended) */
    ScratchRelease(t);
    return r;
}

/* A thread that is traced and killed isn't gone until its tracer has waited for it, and the program's parent is told nothing before
 * that: a shell would wait for a program that ended long ago. Of one that is our own child only its first thread is left: that it
 * ended is for Proc_Alive to learn */
internal void ended_reap(Halt *h) {
    int const mine = WNOHANG | __WALL | __WNOTHREAD;
    siginfo_t of = { 0 };
    /* (only what has ended. Of a stop nothing may be waited for: the kernel forgets with it the signal that the thread was stopped
     * with, and that would be lost) */
    for (;;) {
        of.si_pid = 0;
        if (waitid(P_ALL, 0, &of, WEXITED | WNOWAIT | mine) != 0 || !of.si_pid || (h->ours && of.si_pid == h->pid))
            return;
        waitid(P_PID, (id_t)of.si_pid, &of, WEXITED | mine);
    }
}

/* A thread that starts another program (exec) waits in the kernel until every other has ended, and one that is traced hasn't before
 * its tracer has waited for it. If that is just then asking for the one in exec, it waits in the kernel, too, for that: both for
 * ever, and the user's program with them. So another thread of ours waits for the ended ones as long as this goes on. (Not for the
 * first thread: the kernel sees to that one, and whose child it is learns of it) */
internal void ended_reap_beside(Halt *h) {
    ArenaTemp t = ScratchGet(&h->arena, 1);
    OS_DirEntries tasks = OS_DirListKinds(t.arena, Str8F(t.arena, "/proc/%d/task", h->pid));
    for (u32 i = 0; i < tasks.count; i++) {
        i32 tid = (i32)Str8ToU64(tasks.names[i], 10);
        if (!tid || tid == h->pid || thread_is(t.arena, h->pid, tid).state != 'Z')
            continue;
        siginfo_t of = { 0 };
        waitid(P_PID, (id_t)tid, &of, WEXITED | WNOHANG | __WALL); /* (nobody's but ours: it says so then) */
    }
    ScratchRelease(t);
}

internal void at_in(struct timespec *at, u64 ms) {
    clock_gettime(CLOCK_MONOTONIC, at);
    u64 ns = (u64)at->tv_nsec + ms * 1000000ull;
    at->tv_sec += (time_t)(ns / 1000000000ull);
    at->tv_nsec = (long)(ns % 1000000000ull);
}

/* is this thread of the program stopped, for us? */
internal b32 stands_here(Halt *h, i32 tid) {
    ArenaTemp t = ScratchGet(&h->arena, 1);
    ThreadIs is = thread_is(t.arena, h->pid, tid);
    ScratchRelease(t);
    return is.state == 't' && is.tracer == h->tracer;
}

/* Over to the next one (Halt_GiveTo). Its thread goes on with the signal that it was stopped with, if there was one, as it would when
 * let go. The SIGSTOP waits in the kernel for as long as every thread is held, and is met before any of them does anything */
internal void give(Halt *h, HaltNext next) {
    u64 until = OS_NowMs() + GIVE_MS;
    struct timespec ts = { 0, 200000 };
    b32 seen = b_false;
    if (next.tid && stands_here(h, next.tid)) {
        siginfo_t of = { 0 };
        b32 by_signal = ptrace(PTRACE_GETSIGINFO, next.tid, 0, &of) == 0 && of.si_code >> 8 != PTRACE_EVENT_STOP;
        ptrace(PTRACE_CONT, next.tid, 0, (void *)(uintptr_t)(by_signal ? of.si_signo : 0));
        while (!(seen = next.let_in(next.ctx)) && OS_NowMs() < until)
            nanosleep(&ts, 0);
        ptrace(PTRACE_INTERRUPT, next.tid, 0, 0);
        while (!stands_here(h, next.tid) && OS_NowMs() < until)
            nanosleep(&ts, 0);
    }
    if (seen) {
        kill(h->pid, SIGSTOP);
        next.left(next.ctx);
    }
}

internal void *halt_main(void *of) {
    Halt *h = of;
    h->tracer = (i32)syscall(SYS_gettid);
    String8 error = Str8(0, 0);
    u64 until = OS_NowMs() + HALT_MS;
    /* Twice in a row: a thread that a held one had started before it was held may have been missed by the first round, and
     * is there for the second */
    u32 clean = 0;
    Round r = Round_Some;
    while (clean < 2 && r != Round_Fails && OS_NowMs() < until) {
        r = round_ask(h, &error);
        ended_reap(h);
        clean = r == Round_All ? clean + 1 : 0;
        if (r == Round_Some) {
            struct timespec ts = { 0, 200000 };
            nanosleep(&ts, 0);
        }
    }
    if (clean < 2 && !error.size && h->threads > MANY)
        error = Str8F(h->arena, "it has %u threads, and not all of them could be stopped within a second", h->threads);
    else if (clean < 2 && !error.size)
        error = Str8Lit("one of its threads can't be stopped just now (it waits for a disk, or for a child, or they "
                        "start others all the time)");
    pthread_mutex_lock(&h->lock);
    h->error = error;
    h->state = clean == 2 ? Halt_Holds : Halt_Fails;
    pthread_cond_broadcast(&h->moved);
    while (h->state == Halt_Holds && h->wanted) {
        u64 now = OS_NowMs();
        struct pollfd input = { .fd = h->fd, .events = POLLIN };
        h->was_asked = h->fd >= 0 && poll(&input, 1, 0) > 0; /* (its end, too: the window is gone) */
        if (now >= h->until_ms || h->was_asked) {
            if (h->on_leave)
                h->on_leave(h->leave_ctx);
            break;
        }
        if (h->next.wanted && h->next.wanted(h->next.ctx)) {
            HaltNext next = h->next;
            pthread_mutex_unlock(&h->lock);
            give(h, next);
            pthread_mutex_lock(&h->lock);
            h->was_given = b_true;
            if (h->on_leave)
                h->on_leave(h->leave_ctx);
            break;
        }
        ended_reap(h);
        struct timespec at;
        at_in(&at, Min(h->until_ms - now, (u64)(h->fd >= 0 ? WATCH_MS : REAP_MS)));
        pthread_cond_timedwait(&h->moved, &h->lock, &at);
    }
    if (h->state == Halt_Holds)
        h->state = Halt_Over;
    pthread_mutex_unlock(&h->lock);
    return 0; /* (and all are let go) */
}

/* once its thread has ended the kernel lets go; until it has, the threads would be taken for stopped by somebody else */
internal void let_go_seen(Halt *h) {
    for (u32 k = 0; k < 2000; k++) {
        ArenaTemp t = ScratchGet(&h->arena, 1);
        OS_DirEntries tasks = OS_DirListKinds(t.arena, Str8F(t.arena, "/proc/%d/task", h->pid));
        b32 any = b_false;
        for (u32 i = 0; i < tasks.count && !any; i++)
            any = thread_is(t.arena, h->pid, (i32)Str8ToU64(tasks.names[i], 10)).tracer == h->tracer;
        ScratchRelease(t);
        if (!any)
            return;
        struct timespec ts = { 0, 100000 };
        nanosleep(&ts, 0);
    }
}

void Halt_End(Halt *h) {
    if (!h)
        return;
    pthread_mutex_lock(&h->lock);
    h->wanted = b_false;
    pthread_cond_broadcast(&h->moved);
    pthread_mutex_unlock(&h->lock);
    pthread_join(h->thread, 0);
    let_go_seen(h);
    pthread_cond_destroy(&h->moved);
    pthread_mutex_destroy(&h->lock);
    ArenaRelease(h->arena);
}

Halt *Halt_Begin(i32 pid, i32 first, b32 ours, u64 for_ms, Arena *arena, String8 *error) {
    Arena *own = ArenaAlloc(MB(64));
    Halt *h = PushStruct(own, Halt);
    h->arena = own;
    h->pid = pid;
    h->first = first;
    h->ours = ours;
    h->wanted = b_true;
    h->fd = -1;
    h->until_ms = OS_NowMs() + HALT_MS + for_ms;
    pthread_mutex_init(&h->lock, 0);
    pthread_condattr_t clock;
    pthread_condattr_init(&clock);
    pthread_condattr_setclock(&clock, CLOCK_MONOTONIC);
    pthread_cond_init(&h->moved, &clock);
    pthread_condattr_destroy(&clock);
    /* no signal is met in it: what ends heappopotamus is another thread's to meet */
    sigset_t all, was;
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, &was);
    b32 begun = pthread_create(&h->thread, 0, halt_main, h) == 0;
    pthread_sigmask(SIG_SETMASK, &was, 0);
    if (!begun) {
        *error = Str8Lit("no thread to hold it with");
        pthread_cond_destroy(&h->moved);
        pthread_mutex_destroy(&h->lock);
        ArenaRelease(own);
        return 0;
    }
    pthread_mutex_lock(&h->lock);
    while (h->state == Halt_Begins) {
        struct timespec at;
        at_in(&at, BESIDE_MS);
        if (pthread_cond_timedwait(&h->moved, &h->lock, &at) != ETIMEDOUT)
            continue;
        pthread_mutex_unlock(&h->lock);
        ended_reap_beside(h);
        pthread_mutex_lock(&h->lock);
    }
    b32 holds = h->state != Halt_Fails;
    pthread_mutex_unlock(&h->lock);
    if (holds)
        return h;
    *error = Str8Copy(arena, h->error);
    Halt_End(h);
    return 0;
}

b32 Halt_Holding(Halt *h) {
    if (!h)
        return b_false;
    pthread_mutex_lock(&h->lock);
    b32 holds = h->state == Halt_Holds;
    pthread_mutex_unlock(&h->lock);
    return holds;
}

void Halt_Longer(Halt *h, u64 for_ms) {
    pthread_mutex_lock(&h->lock);
    h->until_ms = OS_NowMs() + for_ms;
    pthread_cond_broadcast(&h->moved);
    pthread_mutex_unlock(&h->lock);
}

void Halt_Watch(Halt *h, i32 fd) {
    pthread_mutex_lock(&h->lock);
    h->fd = fd;
    pthread_cond_broadcast(&h->moved);
    pthread_mutex_unlock(&h->lock);
}

b32 Halt_WasAsked(Halt *h) {
    pthread_mutex_lock(&h->lock);
    b32 asked = h->was_asked;
    pthread_mutex_unlock(&h->lock);
    return asked;
}

i32 Halt_Sharer(Halt *h, Arena *arena, String8 *name) {
    ArenaTemp t = ScratchGet(&arena, 1);
    OS_DirEntries all = OS_DirListKinds(t.arena, Str8Lit("/proc"));
    i32 found = 0;
    for (u32 i = 0; i < all.count && !found; i++) {
        i32 pid = (i32)Str8ToU64(all.names[i], 10); /* (0: none of a process) */
        if (pid > 0 && pid != h->pid && syscall(SYS_kcmp, h->pid, pid, KCMP_VM, 0, 0) == 0)
            found = pid;
    }
    if (found) {
        i32 fd = open((char const *)Str8F(t.arena, "/proc/%d/comm", found).str, O_RDONLY | O_CLOEXEC);
        *name = fd < 0 ? Str8Lit("?") : Str8Copy(arena, Str8Trim(OS_ReadAll(t.arena, fd)));
        if (fd >= 0)
            close(fd);
    }
    ScratchRelease(t);
    return found;
}

void Halt_OnLeave(Halt *h, void (*told)(void *ctx), void *ctx) {
    pthread_mutex_lock(&h->lock);
    h->on_leave = told;
    h->leave_ctx = ctx;
    pthread_mutex_unlock(&h->lock);
}

void Halt_GiveTo(Halt *h, HaltNext next) {
    pthread_mutex_lock(&h->lock);
    h->next = next;
    pthread_cond_broadcast(&h->moved);
    pthread_mutex_unlock(&h->lock);
}

b32 Halt_WasGiven(Halt *h) {
    pthread_mutex_lock(&h->lock);
    b32 given = h->was_given;
    pthread_mutex_unlock(&h->lock);
    return given;
}
