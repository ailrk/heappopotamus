/* moving: threads that count, and one that makes and frees all the time; for tests/halt.py. What it counts lies in shared memory,
 * a file, which is read from outside to see whether it stands still. moving FILE [exec | big | shares] (big: a heap that
 * takes long to read; shares: a second process in the same memory counts, too) */
#define _GNU_SOURCE
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

typedef struct Leaf {
    long number;
    struct Leaf *next;
} Leaf;
static volatile unsigned long *counts;
Leaf *leaves;

static void *count(void *of) {
    for (;;)
        counts[(size_t)of]++;
    return 0;
}

static int count_apart(void *of) {
    count(of);
    return 0;
}

int main(int argc, char **argv) {
    int fd = argc > 1 ? open(argv[1], O_RDWR | O_CREAT, 0600) : -1;
    if (fd < 0 || ftruncate(fd, 4096) != 0)
        return 2;
    counts = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (counts == MAP_FAILED)
        return 2;
    counts[8] = (unsigned long)getpid();
    if (argc > 2 && !strcmp(argv[2], "shares")) {
        char *stack = malloc(65536);
        counts[9] = (unsigned long)clone(count_apart, stack + 65536, CLONE_VM | SIGCHLD, (void *)3);
    }
    pthread_t t;
    pthread_create(&t, 0, count, (void *)0);
    pthread_create(&t, 0, count, (void *)1);
    for (long n = 0; n < (argc > 2 && !strcmp(argv[2], "big") ? 1500000 : 1000); n++) {
        Leaf *leaf = malloc(sizeof *leaf);
        *leaf = (Leaf){ n, leaves };
        leaves = leaf;
    }
    for (long n = 0;; n++) { /* the newest goes, and one comes */
        Leaf *old = leaves;
        leaves = old->next;
        free(old);
        Leaf *leaf = malloc(sizeof *leaf);
        *leaf = (Leaf){ n, leaves };
        leaves = leaf;
        counts[2]++;
        if (n % 64 == 0)
            usleep(200);
        if (argc > 2 && !strcmp(argv[2], "exec") && n == 40000)
            execl("/proc/self/exe", "moving", argv[1], (char *)0);
    }
}
