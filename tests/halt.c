/* halt [ROUNDS]: a program held and let go (src/heap_halt.c), of kinds that make it hard: threads that begin and end without a
 * pause, a thousand of them, signals, children, programs started in its place. Each program is this one's own. While held
 * nothing in it moves; let go, or left by a heappopotamus that was killed, it goes on, and no signal was lost. Prints what is
 * wrong; exits 1 if anything is */
#define _GNU_SOURCE
#include "heap.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/ptrace.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    atomic_ulong moves[64]; /* each goes up as long as its thread runs */
    atomic_ulong sent, met; /* signals */
    atomic_ulong interrupted;
    atomic_ulong execs;
} Shared;
global Shared *g;
global u32 g_wrong;

#define WRONG(...) (g_wrong++, printf(__VA_ARGS__), printf("; "))

internal void nap(u64 us) {
    struct timespec ts = { (time_t)(us / 1000000), (long)(us % 1000000) * 1000 };
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

internal void *busy(void *of) {
    for (;;)
        atomic_fetch_add(&g->moves[(usize)of], 1);
    return 0;
}
internal void *sleepy(void *of) {
    for (;;) {
        atomic_fetch_add(&g->moves[(usize)of % 64], 1);
        nap(1000);
    }
    return 0;
}
internal void *brief(void *of) {
    atomic_fetch_add(&g->moves[(usize)of], 1);
    return 0;
}
/* starts others that end at once, and never waits */
internal void *spawner(void *of) {
    pthread_attr_t small;
    pthread_attr_init(&small);
    pthread_attr_setstacksize(&small, 64 << 10);
    pthread_attr_setdetachstate(&small, PTHREAD_CREATE_DETACHED);
    for (;;) {
        pthread_t t;
        if (pthread_create(&t, &small, brief, of) != 0)
            sched_yield();
    }
    return 0;
}
/* each thread's successor is started by itself, and it ends: there is always one, and never the same */
internal void *relay(void *of) {
    atomic_fetch_add(&g->moves[(usize)of], 1);
    pthread_attr_t small;
    pthread_attr_init(&small);
    pthread_attr_setstacksize(&small, 64 << 10);
    pthread_attr_setdetachstate(&small, PTHREAD_CREATE_DETACHED);
    pthread_t t;
    while (pthread_create(&t, &small, relay, of) != 0)
        sched_yield();
    return 0;
}
internal void met(int sig) {
    Unused(sig);
    atomic_fetch_add(&g->met, 1);
}

typedef enum {
    Busy,
    Thousand,
    Spawns,
    Relay,
    Signals,
    Forks,
    Execs,
    KINDS
} Kind;
global char const *const g_names[] = {
    "busy threads", "a thousand threads", "threads without end", "threads in relay", "signals", "children", "exec"
};

internal void start(void *(*run)(void *), usize of) {
    pthread_attr_t small;
    pthread_attr_init(&small);
    pthread_attr_setstacksize(&small, 64 << 10);
    pthread_t t;
    if (pthread_create(&t, &small, run, (void *)of) != 0)
        _exit(3);
}

internal void program(Kind kind) {
    prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY); /* (who holds it is not always its parent) */
    switch (kind) {
    case Busy:
        for (usize i = 0; i < 4; i++)
            start(busy, i);
        break;
    case Thousand:
        for (usize i = 0; i < 1000; i++)
            start(sleepy, i);
        break;
    case Spawns:
        for (usize i = 0; i < 3; i++)
            start(spawner, i);
        break;
    case Relay:
        for (usize i = 0; i < 8; i++)
            start(relay, i);
        break;
    case Signals: {
        /* real-time ones: each is kept, however many wait; so not one may be missing in the end */
        struct sigaction a = { .sa_handler = met };
        sigaction(SIGRTMIN, &a, 0);
        start(busy, 0);
        for (;;) {
            if (sigqueue(getpid(), SIGRTMIN, (union sigval){ 0 }) == 0)
                atomic_fetch_add(&g->sent, 1);
            atomic_fetch_add(&g->moves[1], 1);
            nap(50);
        }
    }
    case Forks:
        start(busy, 0);
        for (;;) {
            pid_t child = atomic_load(&g->moves[1]) & 1 ? vfork() : fork();
            if (child == 0)
                _exit(0);
            while (child > 0 && waitpid(child, 0, 0) < 0 && errno == EINTR) {
            }
            atomic_fetch_add(&g->moves[1], 1);
        }
    default: { /* (another thread than the first does it: the first's place is taken) */
        start(busy, 0);
        start(sleepy, 1);
        nap(500);
        atomic_fetch_add(&g->execs, 1);
        execl("/proc/self/exe", "halt", "program", "exec", getenv("HALT_FD"), (char *)0);
        _exit(4);
    }
    }
    for (;;)
        pause();
}

internal u64 moved(void) {
    u64 sum = atomic_load(&g->execs) + atomic_load(&g->met);
    for (u32 i = 0; i < 64; i++)
        sum += atomic_load(&g->moves[i]);
    return sum;
}

internal b32 goes_on(void) {
    u64 was = moved();
    for (u32 i = 0; i < 2000; i++) {
        if (moved() != was)
            return b_true;
        nap(1000);
    }
    return b_false;
}

/* is any thread of it stopped, or held by anybody? (Once what let it go has had its time) */
internal b32 left_behind(pid_t pid) {
    Arena *a = ArenaAlloc(MB(64));
    b32 any = b_true;
    for (u32 k = 0; k < 500 && any; k++) {
        ArenaClear(a);
        any = b_false;
        OS_DirEntries tasks = OS_DirListKinds(a, Str8F(a, "/proc/%d/task", pid));
        for (u32 i = 0; i < tasks.count && !any; i++) {
            int fd =
                open(Str8CStr(a, Str8F(a, "/proc/%d/task/%.*s/status", pid, Str8Expand(tasks.names[i]))), O_RDONLY);
            String8 s = fd < 0 ? Str8(0, 0) : OS_ReadAll(a, fd);
            if (fd >= 0)
                close(fd);
            usize at = Str8FindSubstr(s, Str8Lit("\nState:\t"));
            any = at != STR8_NOT_FOUND && (s.str[at + 8] == 't' || s.str[at + 8] == 'T');
        }
        if (any)
            nap(2000);
    }
    ArenaRelease(a);
    return any;
}

internal pid_t begun(Kind kind) {
    MemZero(g, sizeof(*g));
    pid_t pid = fork();
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        program(kind);
    }
    nap(kind == Thousand ? 300000 : 30000);
    return pid;
}

internal void ended(pid_t pid) {
    kill(pid, SIGKILL);
    while (waitpid(pid, 0, 0) != pid && errno == EINTR) {
    }
}

internal u64 now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64)ts.tv_sec * 1000000 + (u64)ts.tv_nsec / 1000;
}

int main(int argc, char **argv) {
    int fd = argc > 3 ? atoi(argv[3]) : memfd_create("halt", 0);
    if (argc <= 3 && ftruncate(fd, sizeof(Shared)) != 0)
        return 2;
    g = mmap(0, sizeof(Shared), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (g == MAP_FAILED)
        return 2;
    if (argc > 3)
        program(Execs);
    char said[16];
    snprintf(said, sizeof(said), "%d", fd);
    setenv("HALT_FD", said, 1);
    u32 rounds = argc > 1 ? (u32)atoi(argv[1]) : 40;
    Arena *arena = ArenaAlloc(MB(64));
    for (Kind kind = 0; kind < KINDS; kind++) {
        pid_t pid = begun(kind);
        u64 longest = 0, sum = 0;
        u32 held = 0, refused = 0, not_said = 0;
        String8 error = Str8(0, 0);
        /* (one in exec and we could wait for each other: rarely, and then for ever) */
        u32 times = kind == Execs ? rounds * 25 : rounds;
        for (u32 r = 0; r < times && g_wrong < 10; r++) {
            ArenaClear(arena);
            u64 t0 = now_us();
            Halt *h = Halt_Begin(pid, 0, b_true, 60000, arena, &error);
            u64 took = now_us() - t0;
            if (!h) {
                refused++;
                not_said += !error.size;
                if (refused == 1)
                    fprintf(stderr, "%s: %.*s\n", g_names[kind], Str8Expand(error));
            } else {
                held++;
                sum += took;
                longest = Max(longest, took);
                u64 was = moved();
                nap(r % 10 ? kind == Execs ? 100 : 2000 : kind == Execs ? 5000 : 100000);
                if (moved() != was)
                    WRONG("%s: it moved while held (%llu)", g_names[kind], (unsigned long long)(moved() - was));
                Halt_End(h);
            }
            if (!goes_on())
                WRONG("%s: it does not go on", g_names[kind]);
        }
        /* (threads that start the next and end, without a pause, can't always be caught up with in its second: that is said then) */
        if ((refused > times / 10 && kind != Relay) || not_said)
            WRONG("%s: not held %u times of %u", g_names[kind], refused, times);
        if (left_behind(pid))
            WRONG("%s: a thread is left stopped", g_names[kind]);
        if (kind == Signals) { /* (what it sent is met before it sends the next) */
            u64 sent = 0, seen = 0;
            for (u32 i = 0; i < 100; i++) {
                seen = atomic_load(&g->met), sent = atomic_load(&g->sent);
                if (sent <= seen + 1)
                    break;
                nap(1000);
            }
            if (sent > seen + 1)
                WRONG("signals: %llu sent, %llu met", (unsigned long long)sent, (unsigned long long)seen);
        }
        fprintf(stderr, "%s: held %u of %u, middle %llu us, longest %llu\n", g_names[kind], held, times,
                (unsigned long long)(held ? sum / held : 0), (unsigned long long)longest);

        /* whoever holds it is killed, at any moment: while it goes round, while it holds, while it lets go */
        srand(1);
        for (u32 r = 0; r < rounds && g_wrong < 10; r++) {
            pid_t holder = fork();
            if (holder == 0) {
                for (;;) {
                    Halt *h = Halt_Begin(pid, 0, b_false, 60000, arena, &error);
                    nap(200);
                    Halt_End(h);
                }
            }
            nap((u64)(rand() % 12000));
            ended(holder);
            if (left_behind(pid) || !goes_on())
                WRONG("%s: its holder was killed, and it does not go on", g_names[kind]);
        }
        ended(pid);
    }

    /* by itself, after the time; and what somebody else holds is refused, and says who */
    pid_t pid = begun(Busy);
    String8 error = Str8(0, 0);
    Halt *h = Halt_Begin(pid, 0, b_true, 0, arena, &error); /* (what begins has a second) */
    if (h)
        Halt_Longer(h, 100);
    nap(50000);
    if (!Halt_Holding(h))
        WRONG("not held for its time (%.*s)", Str8Expand(error));
    nap(100000);
    if (Halt_Holding(h) || !goes_on())
        WRONG("held longer than its time");
    Halt_End(h);
    h = Halt_Begin(pid, 0, b_true, 60000, arena, &error);
    Halt *second = Halt_Begin(pid, 0, b_true, 60000, arena, &error);
    if (!h || second || Str8FindSubstr(error, Str8Lit("holds it already")) == STR8_NOT_FOUND)
        WRONG("held twice, or not said who holds it: %.*s", Str8Expand(error));
    if (h && (kill(pid, SIGKILL), waitpid(pid, 0, 0) != pid))
        WRONG("killed while held, it did not end");
    Halt_End(h);
    /* and one that isn't the holder's child: its own parent learns that it was killed, while it is held */
    pid = begun(Busy);
    int ends[2];
    if (pipe(ends) != 0)
        return 2;
    pid_t holder = fork();
    if (holder == 0) {
        h = Halt_Begin(pid, 0, b_false, 60000, arena, &error);
        char ok = h != 0;
        if (write(ends[1], &ok, 1) != 1)
            _exit(1);
        for (;;)
            pause();
    }
    char ok = 0;
    if (read(ends[0], &ok, 1) != 1 || !ok)
        WRONG("a program that is not the holder's child: not held");
    kill(pid, SIGKILL);
    pid_t told = 0;
    for (u32 i = 0; i < 1000 && !told; i++, nap(1000))
        told = waitpid(pid, 0, WNOHANG);
    if (told != pid)
        WRONG("killed while held, its parent isn't told");
    ended(holder);
    if (!told)
        waitpid(pid, 0, 0);
    /* its user's stop stays, before and after */
    pid = begun(Busy);
    kill(pid, SIGSTOP);
    nap(20000);
    h = Halt_Begin(pid, 0, b_true, 60000, arena, &error);
    if (!h)
        WRONG("stopped by its user, it can't be held: %.*s", Str8Expand(error));
    Halt_End(h);
    u64 was = moved();
    nap(50000);
    if (moved() != was)
        WRONG("stopped by its user, it went on after us");
    kill(pid, SIGCONT);
    if (!goes_on())
        WRONG("SIGCONT after us: it does not go on");
    /* and one that comes while it is held */
    h = Halt_Begin(pid, 0, b_true, 60000, arena, &error);
    kill(pid, SIGSTOP);
    Halt_End(h);
    nap(20000);
    was = moved();
    nap(50000);
    if (!h || moved() != was)
        WRONG("a stop sent while it was held is lost");
    ended(pid);
    return g_wrong != 0;
}
