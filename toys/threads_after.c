/* threads_after.c FILE: 200 threads that wait; once FILE is there they end, and 200 others begin. Never more than 201, and yet more
 * than are told apart at a time */
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

enum {
    MANY = 200
};

static void *waits(void *x) {
    for (;;)
        sleep(100);
    return x;
}

static void begin(pthread_t *threads) {
    pthread_attr_t small;
    pthread_attr_init(&small);
    pthread_attr_setstacksize(&small, 64 << 10);
    for (int i = 0; i < MANY; i++)
        pthread_create(&threads[i], &small, waits, 0);
}

int main(int count, char **args) {
    pthread_t threads[MANY];
    if (count < 2)
        return 1;
    begin(threads);
    while (access(args[1], F_OK))
        usleep(20000);
    for (int i = 0; i < MANY; i++)
        pthread_cancel(threads[i]), pthread_join(threads[i], 0);
    begin(threads);
    for (;;)
        sleep(100);
}
