/* held: what holds what, for the count of chunks nothing was found to point to. A table of 1 MB, every
 * word of it the address of a small chunk (so most are held from far past the table's first kilobytes);
 * a list of 300 held by a variable; 500 chunks dropped at once; and one kept only in a variable of main's
 * (a register, as it waits). Then it rests */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define SLOTS (1 << 17) /* 1 MB of pointers */

struct link {
    struct link *next;
    long n;
};
static void *volatile sink;
static void **volatile table; /* (volatile: GCC on arm64 drops one that is only written, and then nothing holds it) */
static struct link *volatile list;

__attribute__((noinline)) static void *small_new(void) {
    void *p = malloc(16);
    sink = p;
    return p;
}
__attribute__((noinline)) static void **table_new(void) {
    void **t = malloc(SLOTS * sizeof *t);
    for (long i = 0; i < SLOTS; i++)
        t[i] = small_new();
    return t;
}
__attribute__((noinline)) static void link_push(long n) {
    struct link *l = malloc(sizeof *l);
    l->next = list;
    l->n = n;
    list = l;
}
__attribute__((noinline)) static void *lost_new(void) {
    void *p = malloc(40);
    sink = p;
    return p;
}
__attribute__((noinline)) static long *kept_new(void) {
    long *p = malloc(64);
    *p = 7;
    return p;
}

int main(void) {
    table = table_new();
    for (long i = 0; i < 300; i++)
        link_push(i);
    for (int i = 0; i < 500; i++)
        lost_new();
    sink = 0;
    long *kept = kept_new();
    printf("ready\n");
    fflush(stdout);
    while (*kept == 7)
        pause();
    return 0;
}
