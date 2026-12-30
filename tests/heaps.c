/* heaps [all | some] [THREADS]: big heaps, some too big to be read whole, or in several pieces, of a program that runs already
 * (src/heap_walk.c). Each block that lives is found, or lies in what is said to be left out; none that was freed is found.
 * `all`: every one is found, but for a heap that can't be read; `some`: something is left out in each. Prints what is wrong;
 * exits 1 if anything is. Next to nothing of the blocks is touched. (Built with all of heappopotamus but main.c, with small
 * limits for `some`) */
#define _GNU_SOURCE
#include "heap.h"
#include "heap_look.h"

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
#define SMALL    1000
#define SMALLS   170000
#define MIXED    100000
#define MOST     (1 << 18)

typedef struct {
    u32 live_count, freed_count, ready;
    u64 live[MOST], freed[MOST];
} Made;

global Made *g_made; /* shared with the program looked at */
global int g_made_fd;
global u32 g_threads = 3;

internal void *lives(usize size) {
    void *block = malloc(size);
    if (block) /* (a small machine doesn't give 5 GB) */
        g_made->live[__atomic_fetch_add(&g_made->live_count, 1, __ATOMIC_RELAXED)] = (u64)(usize)block;
    return block;
}

internal void lives_at(usize align, usize size) {
    void *block;
    if (posix_memalign(&block, align, size) == 0)
        g_made->live[__atomic_fetch_add(&g_made->live_count, 1, __ATOMIC_RELAXED)] = (u64)(usize)block;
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

/* two heaps full of them and more; at this size a word of malloc's own, in front of the first, reads like a block that ends where another
 * begins */
internal void *small_blocks(void *none) {
    for (u32 i = 0; i < SMALLS; i++)
        lives(SMALL);
    is_ready();
    for (;;)
        pause();
    return none;
}

/* Of many sizes, so that what is left at a heap's end is given out, too: the arena still says where the last of it was split off, and
 * that block lives */
internal void *mixed_blocks(void *none) {
    u32 x = 1;
    for (u32 i = 0; i < MIXED; i++) {
        x = x * 1103515245 + 12345;
        lives(24 + (x >> 8) % 3000);
    }
    is_ready();
    for (;;)
        pause();
    return none;
}

/* freed at the end of its second heap, more than the first list takes: the second's beginning stands in the first heap (before
 * glibc 2.44) */
internal void *newest_freed(void *none) {
    for (u32 i = 0; i < 1000; i++)
        lives(BLOCK);
    frees_some();
    is_ready();
    for (;;)
        pause();
    return none;
}

typedef enum {
    One_Heap,
    Over_A_GB,
    Forked,
    Threads,
    Small_Blocks,
    Mixed_Blocks,
    Come_And_Go,
    Newest_Freed,
    Big_Blocks,
    Areas,
    End_Given_Back,
    Cut_In_A_Block,
    Shrinks,
    KINDS
} Kind;
global char const *const g_kinds[] = { "the main heap",
                                       "the main heap, over 1 GB",
                                       "the main heap after a fork",
                                       "threads' heaps",
                                       "a thread's small blocks",
                                       "a thread's blocks of many sizes",
                                       "threads' heaps that come and go",
                                       "a thread's newest heap, some freed in it",
                                       "big blocks",
                                       "big areas of the program's own",
                                       "the main heap, its top longer than it is",
                                       "the main heap, cut in a block",
                                       "the main heap, whose end is given back all the time" };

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
    case Over_A_GB: /* (what was freed last is kept first: these lists lead from its end to its beginning) */
        for (u32 i = 0; i < 12000; i++) {
            lives(BLOCK);
            if (i % 4000 == 100)
                frees_some();
        }
        break;
    case Small_Blocks:
    case Mixed_Blocks:
    case Newest_Freed: {
        pthread_t t;
        for (u32 i = 0; kind == Newest_Freed && i < 500; i++)
            lives(BLOCK); /* (with a small limit nothing older of the thread's is read behind these) */
        pthread_create(&t, 0,
                       kind == Small_Blocks   ? small_blocks
                       : kind == Mixed_Blocks ? mixed_blocks
                                              : newest_freed,
                       0);
        while (!__atomic_load_n(&g_made->ready, __ATOMIC_ACQUIRE))
            usleep(1000);
    } break;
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
    case End_Given_Back: /* as malloc has it for a moment, when the kernel has the end and its own top doesn't say so yet */
    case Cut_In_A_Block:
        for (u32 i = 0; i < 100; i++)
            lives(BLOCK);
        free(malloc(BLOCK)); /* (a top of some pages) */
        u64 end = (u64)(usize)sbrk(0), to = end - 4096;
        if (kind == Cut_In_A_Block)
            to = (g_made->live[99] + BLOCK / 2) & ~4095ull;
        if (sbrk(-(intptr_t)(end - to)) == (void *)-1)
            _exit(1);
        break;
    case Shrinks:
        for (u32 i = 0; i < 100; i++)
            lives(BLOCK);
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
        for (usize align = 32; align <= MB(4);
             align *= 2) /* (each is found at its own address, not at its mapping's beginning) */
            lives_at(align, 200000 + align);
        break;
    }
}

/* the main heap's end taken and given back, again and again */
internal void shrinks(void) {
    enum {
        TURN = 4000
    };
    static void *more[TURN];
    for (;;) {
        for (u32 i = 0; i < TURN; i++)
            if ((more[i] = malloc(1100 + i % 3000)))
                memset(more[i], 0x5b, 1100 + i % 3000);
        for (u32 i = TURN; i--;)
            free(more[i]);
    }
}

internal int u64_cmp(void const *a, void const *b) {
    u64 x = *(u64 const *)a, y = *(u64 const *)b;
    return x < y ? -1 : x > y;
}

internal b32 has(u64 const *sorted, u32 n, u64 addr) {
    return bsearch(&addr, sorted, n, sizeof(u64), u64_cmp) != 0;
}

/* what the map says at its top of what was left out */
internal b32 is_said(Proc *p, Chunk const *chunks, u32 count, WalkStats const *stats) {
    Model *m = Model_Make(0);
    Model_Seed(m, chunks, count, stats->left_out);
    Watch *watch = Watch_Make(p, m);
    Look *look = Look_Take(watch, b_false);
    b32 says = Str8FindSubstr(look->left_out, Str8Lit("of its heap from before are left out")) != STR8_NOT_FOUND;
    b32 right = says == (stats->left_out != 0) && look->count == count;
    if (!right)
        printf("the map says \"%.*s\" and has %u of %u chunks; ", Str8Expand(look->left_out), look->count, count);
    Look_Release(look);
    Watch_Release(watch);
    Model_Stop(m);
    return right;
}

internal b32 looked_at(Kind kind, char const *want) {
    MemZero(g_made, sizeof(*g_made));
    int ends[2];
    if (pipe(ends) != 0)
        return b_true;
    pid_t pid = fork();
    if (pid == 0) {
        /* (begun anew: of one that was only forked the kernel doesn't make neighbours one mapping) */
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        char args[4][16];
        int said[] = { (int)kind, (int)g_threads, g_made_fd, ends[1] };
        for (u32 i = 0; i < 4; i++)
            snprintf(args[i], sizeof(args[i]), "%d", said[i]);
        execl("/proc/self/exe", "heaps", "program", args[0], args[1], args[2], args[3], (char *)0);
        _exit(1);
    }
    pid_t whom = 0;
    Arena *arena = ArenaAlloc(GB(8));
    String8 error;
    Proc *p = pid > 0 && read(ends[0], &whom, sizeof(whom)) == sizeof(whom) && whom > 0
                  ? Proc_Attach(whom, 0, arena, &error)
                  : 0;
    b32 wrong = !p;
    for (u32 times = kind == Come_And_Go || kind == Shrinks ? 15 : 1; p && times--;) {
        ArenaTemp t = ArenaTempBegin(arena);
        u32 count, found = 0, back = 0;
        WalkStats stats;
        b32 paused = Proc_Pause(p);
        u64 start = OS_NowMs();
        Chunk *chunks = Heap_Walk(p, Proc_Maps(p, arena), arena, 0, &count, &stats);
        u64 took = OS_NowMs() - start;
        Proc_Resume(p);
        wrong = wrong || (kind == Over_A_GB && !is_said(p, chunks, count, &stats));
        u64 *all = PushArrayNoZero(arena, u64, count + 1);
        for (u32 i = 0; i < count; i++)
            all[i] = chunks[i].addr;
        qsort(all, count, sizeof(u64), u64_cmp);
        u64 missing = 0;
        for (u32 i = 0; i < g_made->live_count; i++) {
            b32 there = has(all, count, g_made->live[i]);
            found += there;
            missing += there || i == 0 ? 0 : kind == Small_Blocks || kind == Mixed_Blocks ? SMALL : BLOCK;
        }
        for (u32 i = 0; i < g_made->freed_count && kind != Come_And_Go; i++)
            back += has(all, count, g_made->freed[i]);
        if (getenv("HEAPS_SAID"))
            fprintf(stderr, "%s: %u of %u found, %llu MB left out, %u heaps, %llu pages, %llu ms\n", g_kinds[kind],
                    found, g_made->live_count, (unsigned long long)(stats.left_out >> 20), stats.heaps,
                    (unsigned long long)stats.looked, (unsigned long long)took);
        /* (of small blocks among them a few more) */
        b32 told = missing <= stats.left_out + MB(1), as_wanted = b_true;
        /* (threads that go on: one may be stopped in malloc, its heap as it can't be read. That is left out, and said) */
        if (!strcmp(want, "all") && (kind == Come_And_Go || kind == Shrinks))
            as_wanted = found == g_made->live_count || stats.left_out;
        else if (!strcmp(want, "all") && kind == Cut_In_A_Block)
            as_wanted = !found && stats.left_out;
        else if (!strcmp(want, "all"))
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

internal Made *made_shared(int fd) {
    void *shared = mmap(0, sizeof(Made), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    return shared == MAP_FAILED ? 0 : shared;
}

int main(int argc, char **argv) {
    if (argc == 6 && !strcmp(argv[1], "program")) {
        g_threads = (u32)atoi(argv[3]);
        g_made = made_shared(atoi(argv[4]));
        pid_t self = 0;
        if (g_made)
            program((Kind)atoi(argv[2])), self = getpid();
        if (write(atoi(argv[5]), &self, sizeof(self)) != sizeof(self))
            return 1;
        if (atoi(argv[2]) == Shrinks)
            shrinks();
        for (;;)
            pause();
    }
    char const *want = argc > 1 ? argv[1] : "";
    g_threads = argc > 2 ? (u32)atoi(argv[2]) : g_threads;
    prctl(PR_SET_THP_DISABLE, 1, 0, 0, 0); /* (else a header makes 2 MB of memory) */
    g_made_fd = memfd_create("made", 0);
    g_made = g_made_fd >= 0 && ftruncate(g_made_fd, sizeof(Made)) == 0 ? made_shared(g_made_fd) : 0;
    b32 wrong = !g_made;
    for (u32 kind = 0; kind < KINDS && !wrong; kind++)
        wrong = looked_at(kind, want);
    return wrong;
}
