/* walked: the big blocks that malloc mapped on their own are found in a program that runs already, those next to each other
 * and small ones (M_MMAP_THRESHOLD), too; and what only reads like such a block's header, in memory the program mapped
 * itself, is none. All living blocks are found, also many alike, none that was freed and malloc keeps to give out again,
 * and those from before the program forked, too: its heap lies in two mappings then, and a block across them. In the main
 * heap, and in a thread's. Prints what is wrong; exits 1 if anything is. (Built with all of heappopotamus but main.c) */
#define _GNU_SOURCE
#include "heap.h"

#include <malloc.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#define BIG    6
#define SMALL  5
#define ALIKE  300
#define FORKED 100 /* before the fork, and three times as many after it */
#define FREED  42  /* seven of each size: no more are kept (tcache_count) */

typedef struct {
    void *big[BIG], *small[SMALL];
    u8 *own; /* mapped by the program */
    void *alike[ALIKE], *freed[FREED], *forked[4 * FORKED];
} Made;

global void *g_before[FORKED];

internal void child_run(int to) {
    static Made made;
    for (u32 i = 0; i < 4 * FORKED; i++)
        made.forked[i] = i < FORKED ? g_before[i] : malloc(3000);
    for (u32 i = 0; i < FREED; i++)
        made.freed[i] = malloc(100 + (i / 7) * 32);
    /* the same text in the second word of each, where a block that is kept has malloc's mark; the first is a number, or 0 */
    for (u32 i = 0; i < ALIKE; i++) {
        u64 *words = made.alike[i] = malloc(40);
        words[0] = i % 2 ? i : 0;
        memcpy(words + 1, "somebody", 8);
    }
    for (u32 i = 0; i < FREED; i++)
        free(made.freed[i]);
    for (u32 i = 0; i < BIG; i++)
        made.big[i] = malloc(200000 + i * 70001);
    mallopt(M_MMAP_THRESHOLD, 8192);
    for (u32 i = 0; i < SMALL; i++)
        made.small[i] = malloc(20000 + i * 4096);
    made.own = mmap(0, MB(2), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    ((u64 *)(void *)(made.own + 0x12000))[1] = 0x10002;  /* as before a Python object's fields */
    ((u64 *)(void *)(made.own + 0x40000))[1] = 0x100102; /* big enough, but not whole pages */
    if (write(to, &made, sizeof(made)) != sizeof(made))
        _exit(1);
    for (;;)
        pause();
}

/* forks, after it had some; from a thread, the heap is that one's. Returns the child's number */
internal void *forks(void *to) {
    for (u32 i = 0; i < FORKED; i++)
        g_before[i] = malloc(3000);
    pid_t pid = fork();
    if (pid == 0)
        child_run(*(int *)to);
    return (void *)(isize)pid;
}

internal b32 one_wrong(b32 thread) {
    int ends[2];
    if (pipe(ends) != 0)
        return b_true;
    void *forked_as = 0;
    pthread_t by;
    if (!thread)
        forked_as = forks(&ends[1]);
    else if (pthread_create(&by, 0, forks, &ends[1]) != 0 || pthread_join(by, &forked_as) != 0)
        return b_true;
    pid_t pid = (pid_t)(isize)forked_as;
    static Made made;
    Arena *arena = ArenaAlloc(GB(1));
    String8 error;
    Proc *p = pid > 0 && read(ends[0], &made, sizeof(made)) == sizeof(made) ? Proc_Attach(pid, 0, arena, &error) : 0;
    b32 wrong = !p;
    u32 alike = 0, freed = 0, forked = 0;
    if (p) {
        u32 count, big = 0, small = 0;
        WalkStats stats;
        Chunk *chunks = Heap_Walk(p, Proc_Maps(p, arena), arena, 0, &count, &stats);
        for (u32 c = 0; c < count; c++) {
            for (u32 i = 0; i < BIG; i++)
                big += chunks[c].addr == (u64)(usize)made.big[i] && chunks[c].size >= 200000 + i * 70001;
            for (u32 i = 0; i < SMALL; i++)
                small += chunks[c].addr == (u64)(usize)made.small[i];
            for (u32 i = 0; i < ALIKE; i++)
                alike += chunks[c].addr == (u64)(usize)made.alike[i];
            for (u32 i = 0; i < 4 * FORKED; i++)
                forked += chunks[c].addr == (u64)(usize)made.forked[i];
            for (u32 i = 0; i < FREED; i++)
                freed += chunks[c].addr == (u64)(usize)made.freed[i];
            if (chunks[c].addr - (u64)(usize)made.own < MB(2)) {
                printf("%llu bytes at +0x%llx of the program's own memory are taken for malloc's; ",
                       (unsigned long long)chunks[c].size, (unsigned long long)(chunks[c].addr - (u64)(usize)made.own));
                wrong = b_true;
            }
        }
        if (big != BIG || small != SMALL) {
            printf("%u of %u big blocks found, %u of %u small ones; ", big, BIG, small, SMALL);
            wrong = b_true;
        }
    }
    if (p && (alike != ALIKE || freed)) {
        printf("%u of %u living blocks alike are found, and %u of %u that were freed; ", alike, ALIKE, freed, FREED);
        wrong = b_true;
    }
    if (p && forked != 4 * FORKED) {
        printf("%u of %u blocks from before and after a fork are found; ", forked, 4 * FORKED);
        wrong = b_true;
    }
    Proc_Stop(p);
    if (pid > 0) {
        kill(pid, SIGKILL);
        waitpid(pid, 0, 0);
    }
    return wrong;
}

int main(void) {
    b32 wrong = one_wrong(b_false);
    if (wrong)
        printf("(the main heap) ");
    if (one_wrong(b_true)) {
        printf("(a thread's)");
        wrong = b_true;
    }
    return wrong;
}
