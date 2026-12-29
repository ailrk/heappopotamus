/* chosen_far.c: 12,000 leaves, and a hub that leads to number 9000 of them (tests/chosen_far.py). SIGUSR1: the first 2000 are freed */
#include <signal.h>
#include <stdlib.h>
#include <unistd.h>

typedef struct Leaf {
    long id, twice;
} Leaf;

typedef struct Hub {
    long id;
    Leaf *leaf;
    long more[5];
} Hub;

static volatile sig_atomic_t fewer;

static void on_fewer(int sig) {
    (void)sig;
    fewer = 1;
}

int main(void) {
    enum {
        LEAVES = 12000,
        FREED = 2000
    };
    static Leaf *leaves[LEAVES];
    static Hub *volatile hub; /* (volatile: nothing else reads it, and it would not be made at all) */
    signal(SIGUSR1, on_fewer);
    for (int i = 0; i < LEAVES; i++) {
        leaves[i] = malloc(sizeof(Leaf));
        *leaves[i] = (Leaf){ i, 2L * i };
    }
    hub = malloc(sizeof *hub);
    *hub = (Hub){ 77, leaves[9000], { 0 } };
    for (;;) {
        pause();
        for (int i = 0; fewer && i < FREED; i++) {
            free(leaves[i]);
            leaves[i] = 0;
        }
        fewer = 0;
    }
}
