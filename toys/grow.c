/* grow N SECONDS: N chunks, a wait, a thousand more, and it ends. For a pause that the
 * program outlives: what the map shows after it (tests/pause.py) */
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void *volatile kept; /* so the compiler makes each one */

static void more(int count, int with) {
    for (int i = 0; i < count; i++) {
        kept = malloc(40);
        memset(kept, with, 40);
    }
}

int main(int argc, char **argv) {
    int first = argc > 1 ? atoi(argv[1]) : 200;
    double wait = argc > 2 ? atof(argv[2]) : 2;
    more(first, 1);
    usleep((useconds_t)(wait * 1e6));
    more(1000, 2);
    usleep(100000);
    return 0;
}
