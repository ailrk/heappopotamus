/* Threads that do nothing but allocate and free, as fast as they can: attached to, it fills the probes' ring in some tenths of a
 * second. fast [THREADS], 24 if not said */
#include <pthread.h>
#include <stdlib.h>

#define MOST 64
#define KEPT 999

static void *volatile kept[MOST][KEPT];

static void *run(void *a) {
    void *volatile *mine = a;
    for (unsigned x = 1;; x = x * 1103515245 + 12345) {
        int i = x / 65536 % KEPT;
        free(mine[i]);
        mine[i] = i % 3 ? malloc(x % 199) : realloc(malloc(x % 99), x % 199);
    }
    return 0;
}

int main(int argc, char **argv) {
    int n = argc > 1 ? atoi(argv[1]) : 24;
    for (int i = 1; i < n && i < MOST; i++)
        pthread_create(&(pthread_t){ 0 }, 0, run, (void *)kept[i]);
    run((void *)kept[0]);
}
