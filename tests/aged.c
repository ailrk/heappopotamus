/* aged MANY SECONDS: so many structs that reading them takes a while, and then a Tick more every 10 ms: so many of them as a
 * map shows, so old is what it shows. Writes when it began with that (CLOCK_MONOTONIC) */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

struct Stone {
    struct Stone *next;
    long weight;
};
struct Tick {
    struct Tick *before;
    double at;
};
struct Stone *stones;
struct Tick *ticks;

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

int main(int argc, char **argv) {
    if (argc < 4)
        return 2;
    long many = atol(argv[1]), count = 0;
    double seconds = atof(argv[2]);
    for (long i = 0; i < many; i++) {
        struct Stone *s = malloc(sizeof(*s));
        *s = (struct Stone){ stones, i };
        stones = s;
    }
    double began = now();
    FILE *out = fopen(argv[3], "w");
    if (!out)
        return 1;
    fprintf(out, "%f\n", began);
    fclose(out);
    while (now() - began < seconds) {
        while ((double)count < (now() - began) * 100) {
            struct Tick *t = malloc(sizeof(*t));
            *t = (struct Tick){ ticks, now() };
            ticks = t;
            count++;
        }
        nanosleep(&(struct timespec){ 0, 5000000 }, 0);
    }
    return 0;
}
