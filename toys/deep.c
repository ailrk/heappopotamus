/* the main thread waits deep in a recursion, more frames than are looked at in all; what another thread's variable leads to is
 * known by that alone */
#include <pthread.h>
#include <stdlib.h>
#include <unistd.h>
typedef struct Pear {
    long a[4];
} Pear;
long wait_here(long n); /* (toys/waits.c) */
__attribute__((noinline)) void touch(void *p) {
    __asm__ volatile("" ::"r"(p) : "memory");
}
__attribute__((noinline)) void *new_thing(void) {
    void *p = malloc(sizeof(Pear));
    __asm__ volatile("" : "+r"(p));
    return p;
}
__attribute__((noinline)) void *holds(void *arg) {
    Pear *pear[1];
    pear[0] = new_thing();
    touch(pear);
    wait_here((long)pear);
    touch(pear);
    return arg;
}
__attribute__((noinline)) int deep(int n) {
    int here[2] = { n, n + 1 };
    touch(here);
    if (n)
        here[0] += deep(n - 1);
    else
        for (;;)
            pause();
    touch(here);
    return here[0];
}
int main(void) {
    pthread_t other;
    pthread_create(&other, 0, holds, 0);
    return deep(2000);
}
