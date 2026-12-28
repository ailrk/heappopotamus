/* walked: the big blocks that malloc mapped on their own are found in a program that runs already, those next to each other
 * and small ones (M_MMAP_THRESHOLD), too; and what only reads like such a block's header, in memory the program mapped
 * itself, is none. Prints what is wrong; exits 1 if anything is. (Built with all of heappopotamus but main.c) */
#define _GNU_SOURCE
#include "heap.h"

#include <malloc.h>
#include <signal.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#define BIG   6
#define SMALL 5

typedef struct {
    void *big[BIG], *small[SMALL];
    u8 *own; /* mapped by the program */
} Made;

internal void child_run(int to) {
    Made made;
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

int main(void) {
    int ends[2];
    if (pipe(ends) != 0)
        return 1;
    pid_t pid = fork();
    if (pid == 0)
        child_run(ends[1]);
    Made made;
    Arena *arena = ArenaAlloc(GB(1));
    String8 error;
    Proc *p = pid > 0 && read(ends[0], &made, sizeof(made)) == sizeof(made) ? Proc_Attach(pid, arena, &error) : 0;
    b32 wrong = !p;
    if (p) {
        u32 count, big = 0, small = 0;
        WalkStats stats;
        Chunk *chunks = Heap_Walk(p, Proc_Maps(p, arena), arena, &count, &stats);
        for (u32 c = 0; c < count; c++) {
            for (u32 i = 0; i < BIG; i++)
                big += chunks[c].addr == (u64)(usize)made.big[i] && chunks[c].size >= 200000 + i * 70001;
            for (u32 i = 0; i < SMALL; i++)
                small += chunks[c].addr == (u64)(usize)made.small[i];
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
    Proc_Stop(p);
    if (pid > 0) {
        kill(pid, SIGKILL);
        waitpid(pid, 0, 0);
    }
    return wrong;
}
