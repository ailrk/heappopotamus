/* table: a hash table as C has them, an array of 70,000 pointers, in a global and in a block; each leads to an item, and nothing else does
 * (tests/run.sh: all of them are known) */
#include <stdlib.h>
#include <unistd.h>

struct item {
    int number, twice;
};
struct table {
    long count;
    struct item *slots[70000];
};

struct item *all[70000];
struct table *table; /* (no `static` ones: nobody reads them, and gcc would leave them out) */

/* (its lines say no type: only the pointers do) */
static void *bytes(size_t size) {
    return calloc(1, size);
}

int main(void) {
    table = bytes(sizeof *table);
    for (int i = 0; i < 70000; i++) {
        all[i] = bytes(sizeof(struct item));
        table->slots[i] = bytes(sizeof(struct item));
        table->count++;
    }
    for (;;)
        pause();
}
