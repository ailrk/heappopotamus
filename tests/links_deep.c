/* links_deep.c: blocks that come by more calls than are kept of each, and lines that nothing alive is known to come from (tests/links_deep.py) */
#include <stdlib.h>
#include <unistd.h>

typedef struct Deep {
    long id, more[8];
} Deep;

static void *volatile kept[200];

__attribute__((noinline)) static void go_down(int left, int at) {
    if (left)
        go_down(left - 1, at);
    else
        kept[at] = malloc(sizeof(Deep)); /* nearest */
    __asm__ volatile("" : : "r"(left));  /* (a call, no jump) */
}

__attribute__((noinline)) static void far_out(int at) {
    go_down(20, at); /* too far out */
    __asm__ volatile("" : : "r"(at));
}

__attribute__((noinline)) static void let_go(void) {
    void *volatile it = malloc(100); /* freed */
    free(it);
    __asm__ volatile("");
}

int main(void) {
    let_go();
    for (int i = 0; i < 200; i++)
        far_out(i);
    for (;;)
        pause();
}
