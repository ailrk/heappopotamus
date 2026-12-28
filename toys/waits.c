/* What a thread of toys/deep.c waits in: functions with a frame pointer under one that has none, as a system's library is
 * often built. It jumps before it pushes what doesn't go into registers for its call */
#include <stddef.h>
#include <sys/syscall.h>
#include <unistd.h>
__attribute__((noinline)) long asleep(long a, long b, long c, long d, long e, long f, long g, long h) {
    for (;;)
        syscall(SYS_ppoll, NULL, 0, NULL, NULL, 0);
    return a + b + c + d + e + f + g + h;
}
long wait_here(long n) {
    char room[40];
    __asm__ volatile("" ::"r"(room) : "memory");
    if (n) {
        long a = 1; /* (a number the compiler can't put into asleep itself) */
        __asm__ volatile("" : "+r"(a));
        n += asleep(a, a, a, a, a, a, a, n);
    }
    __asm__ volatile("" ::"r"(room) : "memory");
    return n;
}
