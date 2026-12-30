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

/* 500 dropped, and their addresses left on the stack below where main waits: nobody's any more, and they hold nothing. (Not right below:
 * so far a function may use the stack without saying so, and what is there counts) */
__attribute__((noinline)) static void lost_many(void) {
    void *volatile mine[500];
    for (int i = 0; i < 500; i++)
        mine[i] = lost_new();
}
__attribute__((noinline)) static void lost_below(void) {
    volatile char between[1024];
    for (unsigned i = 0; i < sizeof between; i++)
        between[i] = 0;
    lost_many();
    between[0] = 0;
}

/* (registers aren't read, only what is saved of them; and arm64's pause saves none of its caller's: this does, on every machine) */
__attribute__((noinline)) static void waits(void) {
    __builtin_unwind_init();
    pause();
}

int main(void) {
    table = table_new();
    for (long i = 0; i < 300; i++)
        link_push(i);
    lost_below();
    sink = 0;
    long *kept =
        kept_new(); /* (after them: malloc's own word of where its free memory begins may be one in the newest block) */
    printf("ready\n");
    fflush(stdout);
    while (*kept == 7)
        waits();
    return 0;
}
