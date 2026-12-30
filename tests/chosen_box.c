/* chosen_box.c PIPE SAID: leaves that come and go as PIPE says (tests/chosen_box.py), each order answered by a line in SAID. `f A B`: those
 * numbers are freed; `m N`: so many more are made; `r A N`: number A is freed, and one with the number N made, in its place as malloc has it */
#include <stdio.h>
#include <stdlib.h>

typedef struct Leaf {
    long id, twice;
} Leaf;

enum {
    LEAVES = 200000
};
static Leaf *leaves[LEAVES];
static int count;

static Leaf *leaf(long id) {
    Leaf *it = malloc(sizeof(Leaf));
    *it = (Leaf){ id, 2 * id };
    return it;
}

int main(int argc, char **argv) {
    if (argc < 3)
        return 2;
    for (; count < 12000; count++)
        leaves[count] = leaf(100000 + count);
    FILE *in = fopen(argv[1], "r"), *out = fopen(argv[2], "w");
    if (!in || !out)
        return 1;
    char what;
    long a, b;
    while (fscanf(in, " %c %ld %ld", &what, &a, &b) == 3) {
        for (long i = a; what == 'f' && i <= b; i++) {
            free(leaves[i]);
            leaves[i] = 0;
        }
        for (long i = 0; what == 'm' && i < a && count < LEAVES; i++, count++)
            leaves[count] = leaf(100000 + count);
        void *was = 0;
        if (what == 'r') {
            was = leaves[a];
            free(leaves[a]);
            leaves[a] = leaf(b);
        }
        fprintf(out, "%d\n", what == 'r' && was == (void *)leaves[a]);
        fflush(out);
    }
    return 0;
}
