/* chosen.c: one hub, whose lines are known (tests/chosen.py): it leads twice to leaf 1, once to leaf 2, and to each of the others in turn;
 * two owners hold it. */
#include <stdlib.h>
#include <time.h>

/* (long: of a block from before it was attached to, only the room is known, and three of 8 bytes would fit in it) */
typedef struct Leaf {
    long id, twice;
} Leaf;

typedef struct Hub {
    int id;
    Leaf *first, *again, *second, *turning;
} Hub;

typedef struct Owner {
    int id;
    Hub *hub;
} Owner;

int main(void) {
    enum {
        LEAVES = 9
    };
    Leaf *leaves[LEAVES];
    for (int i = 0; i < LEAVES; i++) {
        leaves[i] = malloc(sizeof(Leaf));
        *leaves[i] = (Leaf){ i, 2L * i };
    }
    Hub *hub = malloc(sizeof *hub);
    *hub = (Hub){ 77, leaves[1], leaves[1], leaves[2], leaves[3] };
    Owner *owners[3];
    for (int i = 0; i < 3; i++) {
        owners[i] = malloc(sizeof(Owner));
        *owners[i] = (Owner){ 100 + i, i < 2 ? hub : 0 };
    }
    for (int i = 0;; i++) {
        owners[0]->hub->turning = leaves[3 + i % (LEAVES - 3)];
        nanosleep(&(struct timespec){ 1, 0 }, 0);
    }
}
