/* fruits: four types, and nothing ever changes. tests/ids.py goes from one to the next: whose box has which id */
#include <stdlib.h>
#include <unistd.h>

struct apple {
    int number, a[20];
};
struct brick {
    int number;
    long b[14];
};
struct coin {
    int number;
    char c[90];
};
struct drum {
    int number;
    short d[70];
};

static struct apple *apples[300];
static struct brick *bricks[10];
static struct coin *coins[300];
static struct drum *drums[300];

#define MAKE(all, count, from)                                                                                         \
    for (int i = 0; i < (count); i++) {                                                                                \
        (all)[i] = calloc(1, sizeof *(all)[i]);                                                                        \
        (all)[i]->number = (from) + i;                                                                                 \
    }

int main(void) {
    MAKE(apples, 300, 100000)
    MAKE(bricks, 10, 200000)
    MAKE(coins, 300, 300000)
    MAKE(drums, 300, 400000)
    for (;;)
        pause();
}
