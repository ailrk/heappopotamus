/* heaps [all | some] [THREADS]: heaps too big to be read whole, or in several pieces, of a program that runs already
 * (src/heap_walk.c). Each block that lives is found, or lies in what is said to be left out; none that was freed is found.
 * `all`: every one is found; `some`: something is left out in each. Prints what is wrong; exits 1 if anything is. Next to
 * nothing of the blocks is touched. (Built with all of heappopotamus but main.c, with small limits for `some`) */
#define _GNU_SOURCE
#include "heap.h"

#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#define BLOCK    100000 /* less than what malloc maps by itself */
#define A_THREAD 1500   /* blocks: two heaps of 64 MB and a part of a third */
#define MOST     (1 << 17)

typedef struct {
    u32 live_count, freed_count, ready;
    u64 live[MOST], freed[MOST];
} Made;

global Made *g_made; /* shared with the program looked at */
global u32 g_threads = 3;

internal void *lives(usize size) {
    void *block = malloc(size);
    if (block) /* (a small machine doesn't give 5 GB) */
        g_made->live[__atomic_fetch_add(&g_made->live_count, 1, __ATOMIC_RELAXED)] = (u64)(usize)block;
    return block;
}

/* some that malloc keeps to give out again: more of a size than its first list takes, for the second */
internal void frees_some(void) {
    enum {
        SIZES = 6,
        EACH = 12
    };
    void *blocks[SIZES * EACH];
    for (u32 i = 0; i < SIZES * EACH; i++)
        blocks[i] = malloc(24 + i / EACH * 16);
    lives(24); /* (so that they aren't one with the free rest) */
    for (u32 i = 0; i < SIZES * EACH; i++) {
        g_made->freed[__atomic_fetch_add(&g_made->freed_count, 1, __ATOMIC_RELAXED)] = (u64)(usize)blocks[i];
        free(blocks[i]);
    }
}

internal void is_ready(void) {
    __atomic_fetch_add(&g_made->ready, 1, __ATOMIC_RELEASE);
}

internal void *thread_heaps(void *comes_and_goes) {
    enum {
        GO = 1400
    };
    for (u32 i = 0; i < A_THREAD; i++) {
        lives(BLOCK);
        if (i % 500 == 499)
            frees_some();
    }
    is_ready();
    static __thread void *more[GO];
    while (comes_and_goes) { /* two heaps more, and they are given back */
        for (u32 i = 0; i < GO; i++)
            more[i] = malloc(BLOCK);
        for (u32 i = GO; i--;)
            free(more[i]);
    }
    for (;;)
        pause();
}

typedef enum {
    One_Heap,
    Forked,
    Threads,
    Come_And_Go,
    Big_Blocks,
    Areas,
    KINDS
} Kind;
global char const *const g_kinds[] = { "the main heap",  "the main heap after a fork",
                                       "threads' heaps", "threads' heaps that come and go",
                                       "big blocks",     "big areas of the program's own" };

internal void program(Kind kind) {
    switch (kind) {
    case One_Heap:
    case Forked:
        for (u32 i = 0; i < 700; i++)
            lives(BLOCK);
        if (kind == Forked && fork() != 0)
            for (;;)
                pause(); /* (the one that is looked at is the child: it says who it is) */
        for (u32 i = 0; i < 300; i++)
            lives(BLOCK);
        frees_some();
        break;
    case Threads:
    case Come_And_Go:
        lives(MB(40));
        for (u32 i = 0; i < g_threads; i++) {
            pthread_t t;
            pthread_create(&t, 0, thread_heaps, kind == Come_And_Go ? g_made : 0);
        }
        while (__atomic_load_n(&g_made->ready, __ATOMIC_ACQUIRE) < g_threads)
            usleep(1000);
        for (u32 i = 0; i < 4; i++)
            lives(MB(30 + i));
        break;
    case Areas: /* no block of malloc's in them; and one that has to be found all the same */
        for (u32 i = 0; i < 12; i++) {
            u8 *area = mmap(0, GB(4) + MB(1), PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
            if (area != MAP_FAILED && mprotect(area, GB(4), PROT_READ | PROT_WRITE) == 0)
                area[GB(1)] = 1;
        }
        lives(MB(1500));
        break;
    default:
        lives(MB(1500));
        lives(MB(600));
        lives(MB(600));
        lives(MB(5000));
        break;
    }
}

internal int u64_cmp(void const *a, void const *b) {
    u64 x = *(u64 const *)a, y = *(u64 const *)b;
    return x < y ? -1 : x > y;
}

internal b32 has(u64 const *sorted, u32 n, u64 addr) {
    return bsearch(&addr, sorted, n, sizeof(u64), u64_cmp) != 0;
}

internal b32 looked_at(Kind kind, char const *want) {
    MemZero(g_made, sizeof(*g_made));
    int ends[2];
    if (pipe(ends) != 0)
        return b_true;
    pid_t pid = fork();
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        program(kind);
        pid_t self = getpid();
        if (write(ends[1], &self, sizeof(self)) != sizeof(self))
            _exit(1);
        for (;;)
            pause();
    }
    pid_t whom = 0;
    Arena *arena = ArenaAlloc(GB(8));
    String8 error;
    Proc *p = pid > 0 && read(ends[0], &whom, sizeof(whom)) == sizeof(whom) ? Proc_Attach(whom, arena, &error) : 0;
    b32 wrong = !p;
    for (u32 times = kind == Come_And_Go ? 15 : 1; p && times--;) {
        ArenaTemp t = ArenaTempBegin(arena);
        u32 count, found = 0, back = 0;
        WalkStats stats;
        b32 paused = Proc_Pause(p);
        u64 start = OS_NowMs();
        Chunk *chunks = Heap_Walk(p, Proc_Maps(p, arena), arena, &count, &stats);
        u64 took = OS_NowMs() - start;
        Proc_Resume(p);
        u64 *all = PushArrayNoZero(arena, u64, count + 1);
        for (u32 i = 0; i < count; i++)
            all[i] = chunks[i].addr;
        qsort(all, count, sizeof(u64), u64_cmp);
        u64 missing = 0;
        for (u32 i = 0; i < g_made->live_count; i++) {
            b32 there = has(all, count, g_made->live[i]);
            found += there;
            missing += there || i == 0 ? 0 : BLOCK;
        }
        for (u32 i = 0; i < g_made->freed_count && kind != Come_And_Go; i++)
            back += has(all, count, g_made->freed[i]);
        if (getenv("HEAPS_SAID"))
            fprintf(stderr, "%s: %u of %u found, %llu MB left out, %u heaps, %llu pages, %llu ms\n", g_kinds[kind],
                    found, g_made->live_count, (unsigned long long)(stats.left_out >> 20), stats.heaps,
                    (unsigned long long)stats.looked, (unsigned long long)took);
        /* (of small blocks among them a few more) */
        b32 told = missing <= stats.left_out + MB(1), as_wanted = b_true;
        if (!strcmp(want, "all"))
            as_wanted = found == g_made->live_count && !stats.left_out;
        else if (!strcmp(want, "some") && kind < Big_Blocks)
            as_wanted = found < g_made->live_count && stats.left_out;
        /* the program stands still for as long as pages are looked at: those of 4 GB, and a few */
        if (stats.looked > GB(4) / 4096 + 2048) {
            printf("%s: %llu pages looked at; ", g_kinds[kind], (unsigned long long)stats.looked);
            wrong = b_true;
        }
        if (!paused || !told || !as_wanted || back) {
            printf("%s: %u of %u blocks found, %llu MB left out, %u of %u freed ones found; ", g_kinds[kind], found,
                   g_made->live_count, (unsigned long long)(stats.left_out >> 20), back, g_made->freed_count);
            wrong = b_true;
        }
        ArenaTempEnd(t);
        if (times)
            usleep(7000);
    }
    Proc_Stop(p);
    ArenaRelease(arena);
    if (whom > 0)
        kill(whom, SIGKILL);
    if (pid > 0) {
        kill(pid, SIGKILL);
        waitpid(pid, 0, 0);
    }
    return wrong;
}

int main(int argc, char **argv) {
    char const *want = argc > 1 ? argv[1] : "";
    g_threads = argc > 2 ? (u32)atoi(argv[2]) : g_threads;
    prctl(PR_SET_THP_DISABLE, 1, 0, 0, 0); /* (else a header makes 2 MB of memory) */
    g_made = mmap(0, sizeof(Made), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    b32 wrong = g_made == MAP_FAILED;
    for (u32 kind = 0; kind < KINDS && !wrong; kind++)
        wrong = looked_at(kind, want);
    return wrong;
}
