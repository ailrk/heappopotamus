/* held_beside: two threads whose stacks lie right beside what malloc has mapped, so that the kernel makes one mapping of each two: one
 * below another thread's heap, one above a big block. Each holds 300 blocks from its stack alone; the second runs on, so that nobody
 * knows its frames. And 500 blocks are dropped in that heap, whose addresses still stand in a freed one there: nothing holds them.
 * And a third runs on a small stack above a page that can't be read, in one mapping with it: so glibc lays its threads' stacks.
 * Prints "ready", and rests; "no room": a place beside was taken */
#include <malloc.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

#define HEAP_SPAN ((uintptr_t)64 << 20) /* a thread's heap is at a multiple of it */
#define STACK     ((size_t)1 << 20)
#define HOLDS     300
#define DROPS     500
#define BIG       ((size_t)3 << 20) /* malloc maps it, with a page for its header */
#define PAGE      ((size_t)4096)
#define SMALL     ((size_t)256 << 10)
#define GUARD     ((size_t)64 << 10) /* (whole pages, whatever their size) */
#ifndef MADV_GUARD_INSTALL
#define MADV_GUARD_INSTALL 102 /* Linux 6.13 */
#endif

static void *volatile big;
static void *volatile sink;
static uintptr_t volatile heap;
static int volatile ready;

__attribute__((noinline)) static void *beside_heap_new(void) {
    void *p = malloc(48);
    sink = p;
    return p;
}
__attribute__((noinline)) static void *beside_big_new(void) {
    void *p = malloc(56);
    sink = p;
    return p;
}
__attribute__((noinline)) static void *behind_guard_new(void) {
    void *p = malloc(72);
    sink = p;
    return p;
}
__attribute__((noinline)) static void *dropped_new(void) {
    void *p = malloc(40);
    sink = p;
    return p;
}

/* (what earlier calls left on the stack below would hold what it is an address of) */
__attribute__((noinline)) static void stack_wiped(void) {
    volatile char below[16384];
    for (unsigned i = 0; i < sizeof below; i++)
        below[i] = 0;
}

__attribute__((noinline)) static void drop(void) {
    void *volatile *all = malloc(DROPS * sizeof *all);
    for (int i = 0; i < DROPS; i++)
        all[i] = dropped_new();
    sink = 0;
    heap = (uintptr_t)all & ~(HEAP_SPAN - 1);
    free((void *)all);
}

static void rest(void) {
    stack_wiped();
    __atomic_add_fetch(&ready, 1, __ATOMIC_SEQ_CST);
    for (;;)
        pause();
}

static void *drops(void *arg) {
    drop();
    rest();
    return arg;
}

__attribute__((noreturn)) static void *holds(void *arg) {
    void *volatile kept[HOLDS];
    for (int i = 0; i < HOLDS; i++)
        kept[i] = arg == &ready ? behind_guard_new() : arg ? beside_big_new() : beside_heap_new();
    if (!arg)
        rest();
    stack_wiped();
    __atomic_add_fetch(&ready, 1, __ATOMIC_SEQ_CST);
    for (;;)
        sink = kept[0];
}

static void started(pthread_attr_t const *attr, void *(*run)(void *), void *arg) {
    pthread_t t;
    int before = ready;
    if (pthread_create(&t, attr, run, arg))
        exit(1);
    while (ready == before)
        usleep(1000);
}

/* a thread whose stack begins at `at`; 0: that place is taken */
static int started_at(uintptr_t at, void *arg) {
    void *stack =
        mmap((void *)at, STACK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    pthread_attr_t attr;
    if (stack != (void *)at)
        return 0;
    if (pthread_attr_init(&attr) || pthread_attr_setstack(&attr, stack, STACK))
        exit(1);
    started(&attr, holds, arg);
    return 1;
}

/* (an older kernel has no such page: there it is a mapping of its own, and nothing is wrong) */
static void started_behind_guard(void) {
    char *at = mmap(0, GUARD + SMALL, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    pthread_attr_t attr;
    if (at == MAP_FAILED || (madvise(at, GUARD, MADV_GUARD_INSTALL) && mprotect(at, GUARD, PROT_NONE)) ||
        pthread_attr_init(&attr) || pthread_attr_setstack(&attr, at + GUARD, SMALL))
        exit(1);
    started(&attr, holds, (void *)&ready);
}

int main(void) {
    mallopt(M_MMAP_THRESHOLD, 1 << 20); /* (else it grows as a big one is freed) */
    started(0, drops, 0);
    int beside = started_at(heap - STACK, 0), found = 0;
    void *above = malloc(BIG);
    for (int i = 0; beside && i < 32; i++) { /* (until one lies right below the one before, which makes room) */
        big = malloc(BIG);
        uintptr_t end = ((uintptr_t)big & ~(PAGE - 1)) + BIG + PAGE;
        if (end == ((uintptr_t)above & ~(PAGE - 1))) {
            free(above);
            found = started_at(end, big);
            break;
        }
        above = big;
    }
    started_behind_guard();
    printf("%s\n", found ? "ready" : "no room");
    fflush(stdout);
    for (;;)
        pause();
}
