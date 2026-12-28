/* Six threads that wait, their stacks side by side in one mapping with pages between them that can't be read, as glibc has them
 * from 2.42 on. /proc/PID/maps doesn't tell of these pages. Each has a thing that only its own variable knows. Ends with 3 where
 * the kernel has no such pages (before 6.13) */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>
#define THREADS 6
#define ROOM    (128 * 1024)
#define GUARD   (64 * 1024) /* (a page, however big) */
#ifndef MADV_GUARD_INSTALL
#define MADV_GUARD_INSTALL 102
#endif
typedef struct Plum {
    long a[5];
} Plum;
__attribute__((noinline)) void touch(void *p) {
    __asm__ volatile("" ::"r"(p) : "memory");
}
__attribute__((noinline)) void *new_thing(void) {
    void *p = malloc(sizeof(Plum));
    __asm__ volatile("" : "+r"(p));
    return p;
}
__attribute__((noinline)) void *holds(void *arg) {
    Plum *plum[1];
    plum[0] = new_thing();
    touch(plum);
    for (;;)
        pause();
    touch(plum);
    return arg;
}
int main(void) {
    char *all =
        mmap(0, THREADS * (ROOM + GUARD), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_STACK, -1, 0);
    if (all == MAP_FAILED)
        return 1;
    for (int i = 0; i < THREADS; i++) {
        char *guard = all + i * (ROOM + GUARD);
        pthread_attr_t with;
        pthread_t thread;
        if (madvise(guard, GUARD, MADV_GUARD_INSTALL))
            return 3;
        if (pthread_attr_init(&with) || pthread_attr_setstack(&with, guard + GUARD, ROOM) ||
            pthread_create(&thread, &with, holds, 0))
            return 1;
    }
    for (;;)
        pause();
}
