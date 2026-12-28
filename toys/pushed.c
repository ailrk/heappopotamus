/* clang -O2 without a frame pointer: two arguments are pushed for the call it waits in; five things, each of its own size */
#include <stdlib.h>
#include <unistd.h>
typedef struct Apple {
    long a[4];
} Apple;
typedef struct Berry {
    double b[4];
} Berry;
typedef struct Cherry {
    float c[8];
} Cherry;
typedef struct Date {
    short d[16];
} Date;
__attribute__((noinline)) void far(long a, long b, long c, long d, long e, long f, long g, long h) {
    __asm__ volatile("" ::"r"(a + b + c + d + e + f), "r"(g), "r"(h) : "memory");
    for (;;)
        pause();
}
__attribute__((noinline)) void touch(void *p) {
    __asm__ volatile("" ::"r"(p) : "memory");
}
#define NEW(T)                                                                                                         \
    __attribute__((noinline)) void *new_##T(void) {                                                                    \
        void *p = malloc(32);                                                                                          \
        __asm__ volatile("" : "+r"(p));                                                                                \
        return p;                                                                                                      \
    }
NEW(Apple) NEW(Berry) NEW(Cherry) NEW(Date) int main(int argc, char **argv) {
    Apple *apple[1];
    Berry *berry[1];
    Cherry *cherry[1];
    Date *date[1];
    apple[0] = new_Apple();
    berry[0] = new_Berry();
    cherry[0] = new_Cherry();
    date[0] = new_Date();
    touch(apple);
    touch(berry);
    touch(cherry);
    touch(date);
    far(argc, 2, 3, 4, 5, 6, 7, argc);
    touch(apple);
    touch(berry);
    touch(cherry);
    touch(date);
    return 0;
}
