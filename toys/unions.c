/* unions: two tables at one place, whose members at the same slot are thousands apart in the type. In `either` what is there may be two
 * bolts or one apple, and nobody can say which; in `sized` only a pear is as big as what is there
 * (tests/run.sh: the first stay unknown, the others are known) */
#include <stdlib.h>
#include <unistd.h>

enum {
    SLOTS = 2000,
    MANY = 100000 /* (two of them are more pointers than are followed) */
};

struct apple {
    long weight, colour, from, to;
};
struct bolt {
    long length, thread;
};
struct pear {
    long weight, colour, ripe;
};
struct either {
    long leaf;
    union {
        struct apple *apples[SLOTS];
        struct bolt *bolts[SLOTS];
    } of;
};
struct sized {
    long leaf;
    union {
        struct apple *apples[SLOTS];
        struct pear *pears[SLOTS];
    } of;
};
struct cut {
    long leaf;
    union {
        struct apple *apples[MANY];
        struct bolt *bolts[MANY];
    } of;
};

struct either *either; /* (no `static` ones: nobody reads them, and gcc would leave them out) */
struct sized *sized;
struct cut *cut;

/* (its lines say no type: only the pointers do) */
static void *bytes(size_t size) {
    return calloc(1, size);
}

int main(void) {
    either = bytes(sizeof *either);
    sized = bytes(sizeof *sized);
    cut = bytes(sizeof *cut);
    for (int i = 0; i < SLOTS; i++) {
        either->of.bolts[i] = bytes(2 * sizeof(struct bolt));
        sized->of.pears[i] = bytes(sizeof(struct pear));
        cut->of.bolts[i] = bytes(2 * sizeof(struct bolt));
    }
    for (;;)
        pause();
}
