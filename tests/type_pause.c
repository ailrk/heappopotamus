/*
 * A program with a heap for the made-up runtime (tests/by_type_rt.c) that changes when it is told: at each SIGUSR1 there are ten
 * objects fewer, each is filled with the next number, and malloc gives three chunks more. For tests/type_pause.py.
 */
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

enum {
    HEAP = 2 * 4096,
    EACH = 64
};

void *volatile last; /* (what nobody has, a compiler doesn't ask malloc for) */

void *table_put(size_t size);
void *table_put(size_t size) {
    return calloc(1, size);
}

/* what one object of the heap points to, and nobody else; what nobody does; and what points into the heap itself */
__attribute__((noinline)) static void *of_an_object(void) {
    return memset(malloc(7000), 2, 7000);
}
__attribute__((noinline)) static void *of_nobody(void) {
    return memset(malloc(9000), 3, 9000);
}
__attribute__((noinline)) static void *leads_in(void) {
    return memset(malloc(6000), 4, 6000);
}
unsigned char **leads; /* (its own word in the program, so it is held) */

int main(void) {
    /* (low, so that it is the first mapping without a file) */
    unsigned char *heap = mmap((void *)0x10000000, HEAP, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (heap == MAP_FAILED)
        return 1;
    sigset_t told;
    sigemptyset(&told);
    sigaddset(&told, SIGCONT); /* (never taken: once it was stopped and went on, that stays to be seen as pending) */
    sigaddset(&told, SIGUSR1);
    sigprocmask(SIG_BLOCK, &told, 0);
    sigdelset(&told, SIGCONT);
    void *held = of_an_object();
    last = of_nobody();
    leads = leads_in();
    leads[0] = heap + 2 * 2 * EACH + 8;
    for (uint32_t step = 0;; step++) {
        for (uint32_t at = 0; at < HEAP; at += 2 * EACH)
            memset(heap + at, (int)(0x11 * (step + 1)), EACH);
        memcpy(heap + 2 * EACH, &held, sizeof(held));
        uint32_t says[2] = { 0x454b4146, 64 - 10 * step }; /* behind the first object, where nothing is */
        memcpy(heap + EACH, says, sizeof(says));
        for (int i = 0; i < 3; i++)
            memset(last = table_put(5000), 1, 5000);
        int got;
        sigwait(&told, &got);
        memcpy(&held, heap + 2 * EACH, sizeof(held));
        explicit_bzero(&got, sizeof(got));
    }
}
