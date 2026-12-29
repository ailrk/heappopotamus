/* stacks_cut.c threads N | deep N | wide: more of the stacks than is read. N threads that wait; N calls, one in another; a thread with
 * an array of 400 KB in a function's variables, and 40 plums that only the array leads to */
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct Plum {
    long stone, weight;
};

enum {
    MANY = 50000
};

static void *waits(void *x) {
    for (;;)
        sleep(100);
    return x;
}

__attribute__((noinline)) static int deep(int n) {
    int volatile here = n;
    if (!n)
        waits(0);
    return deep(n - 1) + here;
}

__attribute__((noinline)) static void *bytes(size_t n) {
    return calloc(1, n);
}

static void *wide(void *x) {
    struct Plum *volatile plums[MANY];
    for (int i = 0; i < MANY; i++)
        plums[i] = i < 40 ? bytes(sizeof(struct Plum)) : 0;
    for (;;) {
        pause();
        if (plums[1] == (void *)plums)
            return x;
    }
}

int main(int count, char **args) {
    pthread_t thread;
    pthread_attr_t small;
    int n = count > 2 ? atoi(args[2]) : 0;
    if (count < 2)
        return 1;
    pthread_attr_init(&small);
    pthread_attr_setstacksize(&small, 64 << 10);
    if (!strcmp(args[1], "threads"))
        for (int i = 0; i < n; i++)
            pthread_create(&thread, &small, waits, 0);
    if (!strcmp(args[1], "wide"))
        pthread_create(&thread, 0, wide, 0);
    if (!strcmp(args[1], "deep"))
        return deep(n);
    waits(0);
}
