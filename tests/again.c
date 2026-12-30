/* again MODE [SIZE]: what the C library does by entering its own functions again, and what only looks like it. At the
 * first SIGUSR1 a block is made that stays, and at the next each begins:
 *   threads  each thread's first malloc and its first free: glibc 2.44's free then sets up its cache and begins anew
 *   realloc  a block from realloc(0, SIZE), which is malloc; and one that goes back by realloc(p, 0), which is free
 *   first    the program's very first realloc: before glibc 2.34 it sets up the heap and calls realloc anew
 *   loop     a block freed twice by the same call, at once: that is a mistake, and the C library ends the program
 *   later    a block is freed; at the next signal blocks are made at ten new places; at the next it is freed again
 *   fast     64 threads allocate and free as fast as they can, each block once: more than anybody can read */
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>

static void *volatile kept[64];
static size_t size = 88;

__attribute__((noinline)) static void *first_made(void) {
    void *p = malloc(size);
    memset(p, 1, size);
    return p;
}
__attribute__((noinline)) static void *by_realloc(void) {
    void *volatile none = 0;
    void *p = realloc(none, size);
    memset(p, 1, size);
    return p;
}
__attribute__((noinline)) static void *grown(void) {
    void *p = realloc(malloc(size), size + 3000);
    memset(p, 1, size);
    return p;
}
static void *first_of_all(void *arg) {
    void *p = first_made();
    if (arg) /* (this one stays, for the map) */
        kept[(size_t)arg] = p;
    else
        free(p);
    return 0;
}
static void *as_fast_as_it_can(void *arg) {
    (void)arg;
    /* (many are kept, and freed in no order: so there are many freed addresses that will be given out again) */
    void *volatile mine[999] = { 0 };
    for (unsigned x = 1;; x = x * 1103515245 + 12345) {
        int at = x / 65536 % 999;
        free(mine[at]);
        mine[at] = malloc(x % 199);
    }
    return 0;
}
static sigset_t usr1;
static void signalled(void) {
    int which;
    sigwait(&usr1, &which);
}

#define PLACE(n)                                                                                                       \
    __attribute__((noinline)) static void place_##n(void) {                                                            \
        kept[10 + n] = malloc(200 + 16 * n);                                                                           \
    }
PLACE(0);
PLACE(1);
PLACE(2);
PLACE(3);
PLACE(4);
PLACE(5);
PLACE(6);
PLACE(7);
PLACE(8);
PLACE(9);

int main(int argc, char **argv) {
    char const *mode = argc > 1 ? argv[1] : "";
    sigemptyset(&usr1);
    sigaddset(&usr1, SIGUSR1);
    pthread_sigmask(SIG_BLOCK, &usr1, 0);
    size = argc > 2 ? strtoul(argv[2], 0, 10) : size;
    void *p = malloc(size);
    void *volatile again = p;
    free(malloc(8));
    signalled();
    kept[1] = strcmp(mode, "first") ? by_realloc() : malloc(size); /* (seen, also by who is attached) */
    signalled();
    if (!strcmp(mode, "threads")) {
        for (int i = 0; i < 100; i++) {
            pthread_t t;
            pthread_create(&t, 0, first_of_all, i % 10 ? 0 : (void *)(size_t)(50 + i / 10));
            pthread_join(t, 0);
        }
    } else if (!strcmp(mode, "realloc")) {
        for (int i = 0; i < 100; i++) {
            void *q = by_realloc();
            kept[2] = realloc(q, 0);
        }
        for (int i = 0; i < 20; i++)
            kept[20 + i] = by_realloc();
    } else if (!strcmp(mode, "first")) {
        for (int i = 0; i < 3; i++)
            kept[2 + i] = grown();
    } else if (!strcmp(mode, "fast")) {
        for (int i = 0; i < 64; i++) {
            pthread_t t;
            pthread_create(&t, 0, as_fast_as_it_can, 0);
        }
    } else if (!strcmp(mode, "loop")) {
        for (int i = 0; i < 2; i++)
            free(again);
    } else if (!strcmp(mode, "later")) {
        free(p);
        signalled();
        place_0(), place_1(), place_2(), place_3(), place_4(), place_5(), place_6(), place_7(), place_8(), place_9();
        signalled();
        free(again);
    }
    signalled();
    return 0;
}
