/* untouched: a program attached to stays as it is while its heap is walked and it is asked who holds what: 900 MB that it never
 * touched take no page tables, a thread's guard page is nothing in swap, and all its chunks are found. What stands in memory it
 * shares and has not looked at itself is read all the same. It is a child of ours, and no probe is put in. Prints what is wrong;
 * exits 1 if anything is. (Built with all of heappopotamus but main.c) */
#define _GNU_SOURCE
#include "heap_look.h"
#include "heap_memory.h"

#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

enum {
    CHUNKS = 1000
};
#define UNTOUCHED (900ull << 20)

internal void *waits(void *unused) {
    for (;;)
        pause();
    return unused;
}

/* a line of /proc/PID/status, in KB */
internal u64 status_kb(pid_t pid, char const *what) {
    char path[64], line[256], form[32];
    unsigned long long kb = 0;
    snprintf(path, sizeof path, "/proc/%d/status", (int)pid);
    snprintf(form, sizeof form, "%s: %%llu", what);
    FILE *f = fopen(path, "r");
    while (f && fgets(line, sizeof line, f) && sscanf(line, form, &kb) != 1)
        ;
    if (f)
        fclose(f);
    return kb;
}

/* a chunk whose address stands in the shared page only; what is given back is its address, and doesn't read like one */
__attribute__((noinline)) internal u64 only_shared(void *volatile *shared) {
    shared[7] = calloc(1, 3000);
    return ~(u64)(usize)shared[7];
}

internal void child_run(int to) {
    static void *volatile kept[CHUNKS];
    pthread_t thread;
    for (u32 i = 0; i < CHUNKS; i++)
        kept[i] = calloc(1, 5000);
    void *mine = mmap(0, UNTOUCHED, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (mine == MAP_FAILED || pthread_create(&thread, 0, waits, 0) != 0 || write(to, (void *)&kept, sizeof(kept)) < 0)
        _exit(1);
    for (;;)
        pause();
}

int main(void) {
    int told[2];
    /* (shared from here on: the child has no page of it, as it never looks) */
    void *volatile *shared = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (pipe(told) != 0 || shared == MAP_FAILED)
        return 1;
    u64 not_it = only_shared(shared);
    pid_t pid = fork();
    if (pid == 0)
        child_run(told[1]);
    static void *kept[CHUNKS];
    usize had = 0;
    for (isize n; had < sizeof(kept) && (n = read(told[0], (u8 *)kept + had, sizeof(kept) - had)) > 0;)
        had += (usize)n;
    usleep(100000); /* (the thread waits by then) */
    Arena *arena = ArenaAlloc(GB(4));
    String8 error;
    Proc *p = pid > 0 && had == sizeof(kept) ? Proc_Attach(pid, 0, arena, &error) : 0;
    b32 wrong = !p;
    if (p) {
        u64 before = status_kb(pid, "VmPTE"), in_swap = 0;
        Look look = { .maps = Proc_Maps(p, arena) };
        WalkStats walked;
        look.chunks = Heap_Walk(p, look.maps, arena, 0, &look.count, &walked);
        look.site = PushArray(arena, u32, look.count + 1);
        look.sites = PushArray(arena, Site, 1);
        look.site_count = 1;
        Memory *memory = Memory_Live(p);
        b32 all_read;
        SiteLink *links;
        u32 link_count, found = 0, held_too = 0;
        HeldBy *by;
        u8 *held = Look_Held(arena, &look, memory, &all_read, &in_swap, &links, &link_count, &by, 0);
        for (u32 i = 0; i < CHUNKS; i++) {
            i64 at = Look_ChunkAt(look.chunks, look.count, (u64)(usize)kept[i]);
            found += at >= 0 && look.chunks[at].addr == (u64)(usize)kept[i];
            held_too += at >= 0 && held[at];
        }
        i64 other = Look_ChunkAt(look.chunks, look.count, ~not_it);
        u64 after = status_kb(pid, "VmPTE"), swap = status_kb(pid, "VmSwap");
        /* (the machine may have put some of it in swap by itself: then it isn't all read, rightly) */
        wrong = found != CHUNKS || after > before + 200 || (in_swap && !swap) ||
                (!swap && (!all_read || held_too != CHUNKS || other < 0 || !held[other]));
        if (wrong)
            printf("%u of %u chunks found, %u held, the one only shared memory holds: %d; page tables from %llu to "
                   "%llu KB; %llu "
                   "bytes told to be in swap, %llu KB are; all read: %d",
                   found, (u32)CHUNKS, held_too, other >= 0 && held[other], (unsigned long long)before,
                   (unsigned long long)after, (unsigned long long)in_swap, (unsigned long long)swap, all_read);
        HeldBy_Release(by);
        Memory_Release(memory);
    } else {
        printf("nothing to attach to");
    }
    Proc_Stop(p);
    if (pid > 0) {
        kill(pid, SIGKILL);
        waitpid(pid, 0, 0);
    }
    return wrong;
}
