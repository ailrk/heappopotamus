/* copies: chunks whose contents are known, each kind from a function of its own (tests/copies.py). At SIGUSR1 it
 * changes: first every other name is freed, then each of the rest gets a number of its own */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define APART __attribute__((noinline))
#define BIG   (3 << 19)

static char *volatile names[300], *volatile lines[200], *volatile empty[50], *volatile big[4], *volatile twin[2];

APART static char *name_new(char const *of) {
    return strcpy(malloc(32), of);
}
/* no two the same, and all as long */
APART static char *line_new(int i) {
    char *s = calloc(1, 40);
    snprintf(s, 40, "a line of its own, %d", i);
    return s;
}
APART static char *empty_new(void) {
    char *volatile s = calloc(1, 1000); /* (and not a jump to calloc, which would leave no trace of who called) */
    return s;
}
/* bigger than is read at once: the last differs from the others at its end alone */
APART static char *big_new(int i) {
    char *s = malloc(BIG);
    memset(s, 'b', BIG);
    s[BIG - 1] = i == 3;
    return s;
}
/* one of the two is the first of its content, whose copy another function made */
APART static char *left_new(void) {
    return strcpy(calloc(1, 24), "left and right");
}
APART static char *right_new(void) {
    char *volatile s = strcpy(calloc(1, 24), "left and right"); /* (another function than left_new to any compiler) */
    return s;
}

int main(void) {
    int got;
    sigset_t usr1;
    sigemptyset(&usr1);
    sigaddset(&usr1, SIGUSR1);
    sigprocmask(SIG_BLOCK, &usr1, 0);
    twin[0] = left_new();
    for (int i = 0; i < 300; i++) {
        names[i] = memset(name_new(""), 0, 32);
        strcpy(names[i], i % 3 ? "Ada" : "Grace");
    }
    for (int i = 0; i < 200; i++)
        lines[i] = line_new(i);
    for (int i = 0; i < 50; i++)
        empty[i] = empty_new();
    for (int i = 0; i < 4; i++)
        big[i] = big_new(i);
    twin[1] = right_new();
    sigwait(&usr1, &got);
    for (int i = 0; i < 300; i += 2)
        free(names[i]);
    sigwait(&usr1, &got);
    for (int i = 1; i < 300; i += 2)
        snprintf(names[i], 32, "%d", i);
    for (;;)
        pause();
}
