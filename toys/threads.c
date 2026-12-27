/* Eight threads that allocate at once, with every function of malloc's, for the probes (tests/run.sh): so many that they put
 * each other aside in the middle of one, as brought Linux 7.2 and 7.3 down (heap_bpf.bpf.c). Told by SIGUSR1, each thread
 * makes 100 blocks of each kind and frees thousands more. What lives then is known: 800 of each by_..., none of gone's */
#define _GNU_SOURCE
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>
#define KEEP  __attribute__((noinline))
#define AFTER __asm__("") /* (a call at the end of a function is made a jump, and that function is not on the stack) */
static volatile sig_atomic_t go;
static void on(int s) {
    (void)s;
    go = 1;
}
static void *volatile sink[8][8][100];
KEEP void by_malloc(int t, int i) {
    sink[t][0][i] = malloc(100);
    AFTER;
}
KEEP void by_calloc(int t, int i) {
    sink[t][1][i] = calloc(7, 30);
    AFTER;
}
KEEP void by_realloc(int t, int i) {
    sink[t][2][i] = realloc(sink[t][2][i], sink[t][2][i] ? 300 : 50);
    AFTER;
}
KEEP void by_memalign(int t, int i) {
    sink[t][3][i] = aligned_alloc(64, 640);
    AFTER;
}
KEEP void by_posix(int t, int i) {
    void *p = 0;
    if (posix_memalign(&p, 128, 512) != 0)
        p = 0;
    sink[t][4][i] = p;
    AFTER;
}
KEEP void gone(int i) {
    void *volatile p = malloc(40 + i);
    free(p);
    AFTER;
}
KEEP void by_mmap(int t) {
    void *p = mmap(0, 256 << 10, 3, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    *(char *)p = 1;
    sink[t][6][0] = p;
    void *q = mmap(0, 64 << 10, 3, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    munmap(q, 64 << 10);
    AFTER;
}
static pthread_barrier_t all;
static void *work(void *x) {
    int t = (int)(long)x;
    while (!go)
        usleep(1000);
    for (int i = 0; i < 100; i++) {
        by_malloc(t, i);
        by_calloc(t, i);
        by_realloc(t, i);
        by_realloc(t, i);
        by_memalign(t, i);
        by_posix(t, i);
        for (int k = 0; k < 200; k++)
            gone(k);
    }
    by_mmap(t);
    pthread_barrier_wait(&all);
    for (;;)
        pause();
}
int main(void) {
    signal(SIGUSR1, on);
    pthread_barrier_init(&all, 0, 9);
    for (long t = 0; t < 8; t++) {
        pthread_t th;
        pthread_create(&th, 0, work, (void *)t);
    }
    pthread_barrier_wait(&all);
    for (;;)
        pause();
}
