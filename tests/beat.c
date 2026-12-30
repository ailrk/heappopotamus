/* beat FILE: counts all the time, in FILE; every 3 s one more block of rare_new, which is kept, and counted behind it (tests/space.py) */
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

static volatile unsigned long *at;
static void *volatile kept[4096];

__attribute__((noinline)) static void *rare_new(void) {
    void *p = malloc(300);
    kept[4095] = p;
    return p;
}

static void *beats(void *arg) {
    for (;;) {
        at[0]++;
        usleep(500);
    }
    return arg;
}

int main(int argc, char **argv) {
    int f = open(argv[argc - 1], O_RDWR | O_CREAT, 0600);
    if (f < 0 || ftruncate(f, 4096))
        return 1;
    at = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, f, 0);
    pthread_t t;
    pthread_create(&t, 0, beats, 0);
    for (int i = 0;; i++) {
        kept[i % 4000] = rare_new();
        at[1]++;
        usleep(i ? 3000000 : 500000);
    }
}
