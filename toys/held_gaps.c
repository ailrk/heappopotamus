/* held_gaps: malloc's main heap where brk can't grow it: then it is made of mappings, and here a thread's stack lies right above one, the
 * two one mapping to the kernel. Two tables with the addresses of LOST blocks each are freed in it, one between other blocks and one at
 * its end; and the thread, which runs on, holds 300 from its stack alone. Prints "ready", and rests; "no room": it came to lie elsewhere */
#include <malloc.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define STACK ((size_t)1 << 20)
#define ROOM  (8 * STACK)
#define HOLDS 300
#define LOST  12000 /* a table of them is 96 KB */

static void *volatile sink;
static void *volatile last;
static int volatile ready;
static void *lost[LOST];

#define NEW(name, size)                                                                                                \
    __attribute__((noinline)) static void *name(void) {                                                                \
        void *p = malloc(size);                                                                                        \
        sink = p;                                                                                                      \
        return p;                                                                                                      \
    }
NEW(beside_gaps_new, 72)
NEW(lost_between_new, 40)
NEW(lost_at_end_new, 24)

__attribute__((noinline)) static void stack_wiped(void) {
    volatile char below[16384];
    for (unsigned i = 0; i < sizeof below; i++)
        below[i] = 0;
}

/* the blocks, then a table of them behind them all */
__attribute__((noinline)) static void **table_of(void *(*one)(void)) {
    for (int i = 0; i < LOST; i++)
        lost[i] = one();
    void **table = malloc(sizeof lost);
    memcpy(table, lost, sizeof lost);
    memset(lost, 0, sizeof lost);
    return table;
}

__attribute__((noreturn)) static void *holds(void *arg) {
    void *volatile kept[HOLDS];
    (void)arg;
    for (int i = 0; i < HOLDS; i++)
        kept[i] = beside_gaps_new();
    stack_wiped();
    ready = 1;
    for (;;)
        sink = kept[0];
}

/* where the mapping ends that an address is in; 0: in none */
static uintptr_t end_of(uintptr_t at) {
    FILE *maps = fopen("/proc/self/maps", "r");
    char line[512];
    unsigned long lo, hi;
    uintptr_t end = 0;
    while (maps && fgets(line, sizeof line, maps))
        if (sscanf(line, "%lx-%lx", &lo, &hi) == 2 && at >= lo && at < hi)
            end = hi;
    if (maps)
        fclose(maps);
    return end;
}

int main(void) {
    uintptr_t page = (uintptr_t)sysconf(_SC_PAGESIZE);
    void *end = (void *)(((uintptr_t)sbrk(0) + page - 1) & ~(page - 1));
    pthread_attr_t attr;
    pthread_t t;
    mallopt(M_MMAP_THRESHOLD, 8 << 20);
    if (mmap(end, page, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) == MAP_FAILED)
        exit(1);
    /* what malloc maps next is to lie right below the room for the stack: no gap above it is left that has space for that */
    void *room = mmap(0, ROOM, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0), *filled = room;
    for (int i = 0; i < 1000 && filled >= room; i++)
        filled = mmap(0, STACK, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    munmap(filled, STACK);
    for (int i = 0; i < 400; i++)
        sink = malloc(1000); /* (what is left of the first piece) */
    void **between = table_of(lost_between_new);
    void **at_end = table_of(lost_at_end_new);
    last = at_end;
    free(between);
    free(at_end);
    sink = 0;
    stack_wiped();
    munmap(room, ROOM);
    void *place = (void *)end_of((uintptr_t)last);
    void *stack = mmap(place, STACK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    int beside = stack == place && end_of((uintptr_t)last) == (uintptr_t)place + STACK;
    last = 0;
    if (beside) {
        if (pthread_attr_init(&attr) || pthread_attr_setstack(&attr, stack, STACK) ||
            pthread_create(&t, &attr, holds, 0))
            exit(1);
        while (!ready)
            usleep(1000);
    }
    printf("%s\n", beside ? "ready" : "no room");
    fflush(stdout);
    for (;;)
        pause();
}
