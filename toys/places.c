/* places: 300 particles in one array (tests/places.py). MODE
 *   moves   all of them move all the time: each stays the one it is
 *   again   twice a second the block is freed, and one as big gets its place at once: others, whatever they say
 *   gap     twice a second one is taken out, and the last one goes into its place, as one does where the order is no matter
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct particle {
    double x, y, dx, dy;
    long number;
};

enum {
    MANY = 300
};

static struct particle *all;

static void make(long first) {
    all = malloc(MANY * sizeof *all);
    for (int i = 0; i < MANY; i++)
        all[i] = (struct particle){ i, i * 2.5, 1 + i % 7, 1 + i % 5, first + i };
}

int main(int argc, char **argv) {
    char const *mode = argc > 1 ? argv[1] : "moves";
    int count = MANY;
    make(100000);
    for (int turn = 1;; turn++) {
        usleep(20000);
        if (!strcmp(mode, "moves")) {
            for (int i = 0; i < MANY; i++) {
                all[i].x += all[i].dx * 0.01;
                all[i].y += all[i].dy * 0.01;
            }
        } else if (turn % 25 == 0 && !strcmp(mode, "again")) {
            free(all);
            make(100000 + turn);
        } else if (turn % 25 == 0 && count > 100) {
            all[turn / 25 % 50] = all[--count];
            memset(&all[count], 0, sizeof all[count]);
        }
    }
}
