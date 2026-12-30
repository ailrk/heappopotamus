/* when: a program is halted in the very call that meets a condition (src/heap_when.c, the tap's waiting in src/tap.c), and
 * goes on. The program is this one again, opened with the tap: four threads take and give back blocks, and each change is
 * counted in memory it shares with the test, right before and after the call. Prints what is wrong; exits 1 if anything is.
 * HEAPPOPOTAMUS_TAP: the tap. (Built with all of heappopotamus but main.c) */
#define _GNU_SOURCE
#include "heap.h"
#include "heap_when.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define THREADS 4
#define SIZE    88
#define NOISE   200

typedef struct {
    u32 go;           /* the test's word: what the program does next */
    u32 done;         /* and it did it */
    u64 asked, given; /* blocks of SIZE: calls begun, calls that returned */
    u64 freeing, freed;
    u64 noise;         /* calls of the other threads that returned */
    u64 block, second; /* addresses */
    u32 errnos_kept;
    u32 cancel, cancelled; /* the test's word, and that it is done */
} Shared;

global Shared *g_shared;

__attribute__((noinline)) internal void *made(void) {
    __atomic_fetch_add(&g_shared->asked, 1, __ATOMIC_SEQ_CST);
    void *p = malloc(SIZE);
    __atomic_fetch_add(&g_shared->given, 1, __ATOMIC_SEQ_CST);
    return p;
}

__attribute__((noinline)) internal void unmade(void *p) {
    __atomic_fetch_add(&g_shared->freeing, 1, __ATOMIC_SEQ_CST);
    errno = 77;
    free(p);
    if (errno == 77)
        __atomic_fetch_add(&g_shared->errnos_kept, 1, __ATOMIC_SEQ_CST);
    __atomic_fetch_add(&g_shared->freed, 1, __ATOMIC_SEQ_CST);
}

internal void nap_us(long us) {
    struct timespec ts = { 0, us * 1000 };
    nanosleep(&ts, 0);
}

internal void *noise(void *seed) {
    void *mine[32] = { 0 };
    for (u32 x = (u32)(usize)seed + 1;; x = x * 1103515245 + 12345) {
        u32 at = x >> 8 & 31;
        free(mine[at]);
        mine[at] = malloc(NOISE + (x >> 16) % 100);
        __atomic_fetch_add(&g_shared->noise, 1, __ATOMIC_SEQ_CST);
    }
    return 0;
}

internal void *allocates_once(void *arg) {
    made();
    return arg;
}

/* the program: at each word some blocks, or a fault */
internal void program(void) {
    static void *all[4096];
    u32 n = 0;
    for (usize i = 1; i < THREADS; i++) {
        pthread_t t;
        pthread_create(&t, 0, noise, (void *)i);
    }
    for (u32 did = 0;; did++) {
        while (__atomic_load_n(&g_shared->go, __ATOMIC_ACQUIRE) == did)
            nap_us(100);
        char what = "maFCTx"[did];
        if (what == 'm') /* 50 blocks */
            for (u32 i = 0; i < 50; i++)
                all[n++] = made();
        if (what == 'a') /* 30 go, 100 come, one after the other: 120 in the end */
            for (u32 i = 0; i < 130; i++) {
                if (i < 30)
                    unmade(all[--n]);
                else
                    all[n++] = made();
            }
        if (what == 'F') { /* one of them goes */
            g_shared->block = (u64)(usize)all[7];
            nap_us(200000);
            unmade(all[7]);
            all[7] = 0;
        }
        if (what == 'C') { /* a thread is cancelled as it stands in its malloc */
            pthread_t t;
            pthread_create(&t, 0, allocates_once, 0);
            while (!__atomic_load_n(&g_shared->cancel, __ATOMIC_ACQUIRE))
                nap_us(100);
            pthread_cancel(t);
            __atomic_store_n(&g_shared->cancelled, 1, __ATOMIC_RELEASE);
            pthread_join(t, 0);
        }
        if (what == 'T') { /* one goes twice; what comes between makes glibc not notice at once */
            void *p = all[3];
            unmade(p);
            for (u32 i = 0; i < 12; i++)
                unmade(all[20 + i]);
            g_shared->second = (u64)(usize)p;
            unmade(p);
        }
        __atomic_store_n(&g_shared->done, did + 1, __ATOMIC_RELEASE);
    }
}

internal b32 wait_halt(Model *m, WhenMet *met, u32 *tid) {
    for (u32 i = 0; i < 50000; i++) {
        if (Model_Halted(m, met, tid) && *tid)
            return b_true;
        nap_us(100);
    }
    return b_false;
}

internal b32 wait_done(u32 n) {
    for (u32 i = 0; i < 50000 && __atomic_load_n(&g_shared->done, __ATOMIC_ACQUIRE) < n; i++)
        nap_us(100);
    return __atomic_load_n(&g_shared->done, __ATOMIC_ACQUIRE) == n;
}

global b32 g_wrong;
internal void expect(char const *what, b32 ok) {
    if (!ok)
        printf("%s; ", what);
    g_wrong = g_wrong || !ok;
}

/* it stands: nothing is allocated or freed any more by anybody */
internal b32 stands(void) {
    nap_us(20000); /* (a call that was under way ends) */
    u64 noise = __atomic_load_n(&g_shared->noise, __ATOMIC_SEQ_CST), given = g_shared->given;
    nap_us(100000);
    return noise == __atomic_load_n(&g_shared->noise, __ATOMIC_SEQ_CST) && given == g_shared->given;
}

internal void go(void) {
    __atomic_fetch_add(&g_shared->go, 1, __ATOMIC_RELEASE);
}

/* by which calls a type's chunks are told from others': as few as do, and none where nothing tells them apart */
internal void paths_told(void) {
    Arena *arena = ArenaAlloc(MB(16));
    /* malloc, a function that hands memory on, who asked it, and who that */
    Stack node = { { 1, 2, 30, 40 }, 4 }, text = { { 1, 2, 31, 40 }, 4 }, other = { { 1, 2, 30, 41 }, 4 };
    WhenSeen seen[] = { { &node, 2, 48, b_true },
                        { &node, 2, 48, b_true },
                        { &text, 2, 48, b_false },
                        { &text, 2, 64, b_false },
                        { &text, 2, 56, b_true } };
    u32 n, unsure;
    CallPath *paths = When_Paths(arena, seen, 5, b_true, &n, &unsure);
    expect("a type's paths", n == 2 && !unsure && paths[0].nframes == 3 && paths[0].frames[2] == 30 &&
                                 paths[0].size == 48 && paths[1].nframes == 2 && paths[1].size == 56);
    WhenSeen site[] = { { &node, 3, 48, b_true }, { &node, 3, 9, b_true }, { &text, 3, 48, b_false } };
    paths = When_Paths(arena, site, 3, b_false, &n, &unsure);
    expect("a call site's path", n == 1 && !unsure && paths[0].nframes == 3 && !paths[0].size);
    WhenSeen same[] = { { &node, 2, 48, b_true }, { &node, 2, 48, b_false }, { &other, 2, 48, b_true } };
    paths = When_Paths(arena, same, 3, b_true, &n, &unsure);
    expect("two types from one call", n == 1 && unsure == 1 && paths[0].nframes == 4 && paths[0].frames[3] == 41);
    ArenaRelease(arena);
}

/* a block freed twice in a call that waited, but not until we came: it can't be halted in any more, and is told, once, with who freed it
 * both times. Not if the call never waited: it may be one that only looks like it, from before that could be told */
internal void judged_too_late(void) {
    WhenCond twice = { .kind = When_FreedTwice, .tag = 7, .seen_only = b_true };
    Stack made = { .nframes = 1, .frames = { 1 } }, first = { .nframes = 1, .frames = { 2 } };
    Stack second = { .nframes = 1, .frames = { 3 } };
    WhenMet met = { 0 };
    for (WhenCall call = Call_Over; call <= Call_Stands; call++) {
        When *w = When_Make(&twice, 1);
        b32 early = When_Free(w, 64, Call_GaveUp, &first, &made, 8, &met) || When_Missed(w, &met);
        b32 halts = When_Free(w, 64, call, &second, 0, 0, &met), told = When_Missed(w, &met);
        expect("freed once is told as freed twice", !early);
        expect("only a call that stands is halted in", halts == (call == Call_Stands));
        expect("freed twice in a call that gave up isn't told", told == (call == Call_GaveUp));
        expect("who freed it both times isn't told with it",
               call == Call_Over || (met.kind == When_FreedTwice && met.tag == 7 && met.addr == 64 &&
                                     met.freed_before && met.before.frames[0] == 2 && met.stack.frames[0] == 3));
        expect("it is told twice", !When_Missed(w, &met));
        When_Release(w);
    }
}

/* By lines, as addresses: malloc's callers are asked one after the other, up to the first that is the program's own. One that can't be
 * halted in is told, once until one is; and where the calls end before that is known, it is counted as not known */
internal void at_lines(void) {
    CodeRange own[] = { { 100, 200, CodeRange_Stops | CodeRange_StopsHanded }, { 200, 300, CodeRange_Stops } };
    CodeRange lines[] = { { 120, 130, CodeRange_On | CodeRange_OnHanded } };
    WhenCond at = { .kind = When_AllocatedAt, .tag = 3, .own = { own, 2 }, .lines = { lines, 1 } };
    struct {
        Stack stack;
        b32 on, unsure;
    } cases[] = { { { { 900, 126, 150 }, 3 }, b_true, b_false },  /* a library's, then the line */
                  { { { 900, 150, 126 }, 3 }, b_false, b_false }, /* something nearer is its own */
                  { { { 250, 126 }, 2 }, b_true, b_false },       /* a wrapper is between */
                  { { { 131, 126 }, 2 }, b_false, b_false },      /* a call's return address is after it */
                  { { { 130 }, 1 }, b_true, b_false },
                  { { { 120 }, 1 }, b_false, b_false },
                  { { { 900, 901 }, 2 }, b_false, b_true } };
    WhenMet met = { 0 };
    TapAsk ask;
    for (u32 i = 0; i < ArrayCount(cases); i++) {
        When *w = When_Make(&at, 1);
        b32 halts = When_Alloc(w, 64, 8, Call_Stands, &cases[i].stack, &met);
        if (halts != cases[i].on || (When_Unsure(w, 0) != 0) != cases[i].unsure || (halts && met.tag != 3)) {
            printf("(case %u) ", i);
            expect("by lines: which allocation is one", b_false);
        }
        When_Asks(w, &ask);
        expect("by lines: every allocation is to wait", ask.kinds == 1u << Tap_Alloc && !ask.size_count);
        When_Release(w);
    }
    When *w = When_Make(&at, 1), *next = When_Make(&at, 1);
    Stack *is = &cases[0].stack;
    b32 halts = When_Alloc(w, 64, 24, Call_GaveUp, is, &met) || When_Alloc(w, 128, 32, Call_GaveUp, is, &met);
    When_Remembers(next, w);
    When_Release(w);
    expect("one missed isn't told, also if they are set anew", !halts && When_Missed(next, &met) &&
                                                                   met.kind == When_AllocatedAt && met.size == 24);
    When_Alloc(next, 192, 24, Call_GaveUp, is, &met);
    expect("each missed one is told", !When_Missed(next, &met));
    expect("the next isn't halted in", When_Alloc(next, 256, 24, Call_Stands, is, &met));
    When_Alloc(next, 320, 40, Call_GaveUp, is, &met);
    expect("one missed after a halt isn't told", When_Missed(next, &met) && met.size == 40);
    When_Release(next);
}

/* the conditions are set anew as calls from new places come: nothing is lost by that */
internal void set_anew(void) {
    WhenCond twice = { .kind = When_FreedTwice, .tag = 7, .seen_only = b_true };
    Stack made = { .nframes = 1, .frames = { 1 } }, by = { .nframes = 1, .frames = { 2 } };
    WhenMet met = { 0 };
    When *was = When_Make(&twice, 1), *w = When_Make(&twice, 1);
    When_Free(was, 64, Call_Stands, &by, &made, 8, &met);
    When_Free(was, 64, Call_GaveUp, &by, 0, 0, &met);
    When_Remembers(w, was);
    When_Release(was);
    expect("freed twice just before they were set anew isn't told", When_Missed(w, &met) && met.addr == 64);
    expect("it is told twice", !When_Missed(w, &met));
    When_Free(w, 64, Call_Over, &by, 0, 0, &met);
    expect("freed twice while they were set anew isn't told", When_Missed(w, &met) && met.freed_before);
    When_Release(w);
}

/* thousands of others are freed between: it is still known then (65,536 are remembered; so many in order that none is lost by chance) */
internal void others_between(void) {
    WhenCond twice = { .kind = When_FreedTwice, .seen_only = b_true };
    Stack made = { .nframes = 1, .frames = { 1 } }, by = { .nframes = 1, .frames = { 2 } };
    WhenMet met = { 0 };
    u32 lost = 0;
    When *w = When_Make(&twice, 1);
    for (u64 k = 0; k < 200; k++) {
        u64 addr = 0x55d3a1c02000 + k * 3008, other = 0x7f1200000000 + (k << 24);
        When_Free(w, addr, Call_Stands, &by, &made, 8, &met);
        for (u64 i = 0; i < 2000; i++)
            When_Free(w, other + i * 48, Call_Stands, &by, &made, 8, &met);
        lost += !When_Free(w, addr, Call_Stands, &by, 0, 0, &met) || !met.freed_before;
    }
    When_Release(w);
    if (lost)
        printf("(%u of 200) ", lost);
    expect("freed twice with 2,000 others freed between isn't met", !lost);
}

int main(int argc, char **argv) {
    char name[64];
    if (argc == 2) {
        g_shared = mmap(0, sizeof(Shared), PROT_READ | PROT_WRITE, MAP_SHARED, open(argv[1], O_RDWR), 0);
        program();
    }
    paths_told();
    judged_too_late();
    set_anew();
    at_lines();
    others_between();
    int fd = memfd_create("shared", 0);
    if (fd < 0 || ftruncate(fd, sizeof(Shared)) != 0)
        return 1;
    g_shared = mmap(0, sizeof(Shared), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    snprintf(name, sizeof(name), "/proc/%d/fd/%d", getpid(), fd);
    Arena *arena = ArenaAlloc(GB(1));
    char self[4096];
    ssize_t len = readlink("/proc/self/exe", self, sizeof(self) - 1);
    self[Max(len, 0)] = 0;
    /* (built with sanitizers it has a malloc of its own, which no tap sees: then the program is another build of it) */
    char const *plain = getenv("WHEN_PROGRAM");
    String8 args[] = { Str8C(plain ? plain : self), Str8C(name) }, error;
    Proc *p = Proc_Start(args, 2, Tap_Path(arena), Str8(0, 0), 1 << 14, arena, &error);
    if (!p) {
        printf("it didn't start: %.*s\n", Str8Expand(error));
        return 1;
    }
    Model *m = Model_Start(p);
    WhenMet met;
    u32 tid = 0;

    go();
    expect("the first 50 don't come", wait_done(1));
    Model_CatchUp(m);
    /* a call path as a chunk's stack has it: up to the function that made it */
    u32 count, seen = 0;
    ModelStats stats;
    Chunk *chunks = Model_Snapshot(m, arena, &count, &stats);
    CallPath path = { .size = SIZE };
    for (u32 i = 0; i < count; i++)
        if (chunks[i].size == SIZE) {
            Stack s = Model_Stack(m, chunks[i].stack);
            path.nframes = 1; /* made() */
            MemCopy(path.frames, s.frames, sizeof(path.frames));
            seen++;
        }
    expect("the model doesn't have the 50", seen == 50);

    /* more than 100 live: 50 do, 30 go and 100 come */
    WhenCond more = { .kind = When_MoreLive, .most = 100, .paths = &path, .path_count = 1 };
    expect("no tap to ask", Model_HaltWhen(m, &more, 1));
    expect("not 50 live as it is set", Model_WhenLive(m, 0) == 50);
    go();
    b32 halted = wait_halt(m, &met, &tid);
    expect("more than 100: it isn't halted", halted);
    expect("not at the 101st", halted && met.live == 101 && met.kind == When_MoreLive && met.size == SIZE);
    expect("the program has the block already", g_shared->asked == 131 && g_shared->given == 130);
    expect("it runs on while it is halted", stands());
    expect("nor by its first thread", tid == (u32)Proc_Pid(p));
    expect("the call it stands in isn't told", met.stack.nframes >= 1 && met.stack.frames[0] == path.frames[0]);
    /* longer than a reader may be silent: it is not */
    for (u32 i = 0; i < 35; i++)
        nap_us(100000);
    expect("it goes on by itself while we live", g_shared->given == 130);
    Model_GoOn(m, 0);
    halted = wait_halt(m, &met, &tid);
    expect("not at the next new high", halted && met.live == 102);
    more.high = 1000; /* (no matter any more up to there) */
    Model_HaltWhen(m, &more, 1);
    Model_GoOn(m, 0);
    expect("it doesn't go on", wait_done(2) && !Model_Halted(m, 0, 0));
    Model_CatchUp(m);
    expect("not 120 live after it", Model_WhenLive(m, 0) == 120);

    /* one block is freed: before it is */
    Model_HaltWhen(m, 0, 0);
    u64 freed = g_shared->freed;
    go();
    for (u32 i = 0; i < 50000 && !__atomic_load_n(&g_shared->block, __ATOMIC_ACQUIRE); i++)
        nap_us(100);
    WhenCond goes = { .kind = When_Freed, .addr = g_shared->block };
    Model_HaltWhen(m, &goes, 1);
    halted = wait_halt(m, &met, &tid);
    expect("one is freed: it isn't halted",
           halted && met.kind == When_Freed && met.addr == g_shared->block && met.size == SIZE);
    expect("it is freed already", g_shared->freeing == freed + 1 && g_shared->freed == freed);
    Model_GoOn(m, 0);
    expect("it doesn't go on after the free", wait_done(3));

    /* malloc is no place where a thread may be cancelled: it returns first, or a lock that the program holds there is never let go */
    WhenCond one = { .kind = When_Allocated, .paths = &path, .path_count = 1 };
    Model_HaltWhen(m, &one, 1);
    u64 asked = g_shared->asked;
    go();
    expect("one more: it isn't halted", wait_halt(m, &met, &tid) && g_shared->asked == asked + 1);
    __atomic_store_n(&g_shared->cancel, 1, __ATOMIC_RELEASE);
    for (u32 i = 0; i < 50000 && !__atomic_load_n(&g_shared->cancelled, __ATOMIC_ACQUIRE); i++)
        nap_us(100);
    nap_us(50000);
    Model_GoOn(m, 0);
    expect("it doesn't go on after a thread was cancelled", wait_done(4));
    expect("a thread was cancelled inside malloc", g_shared->given == asked + 1);

    /* and twice: halted before glibc hears of it; who freed it first is known */
    WhenCond twice = { .kind = When_FreedTwice };
    Model_HaltWhen(m, &twice, 1);
    go();
    halted = wait_halt(m, &met, &tid);
    expect("freed twice: it isn't halted", halted && met.kind == When_FreedTwice && met.addr == g_shared->second);
    expect("who freed it before isn't told", halted && met.freed_before && met.before.nframes >= 2);
    expect("that is the same call",
           halted && met.before.frames[0] == met.stack.frames[0] && met.before.frames[1] != met.stack.frames[1]);
    expect("errno is another after a free", g_shared->errnos_kept == g_shared->freed);
    Model_Stop(m);
    Proc_Stop(p);
    return g_wrong;
}
