/* the second file of toys/traps.c: a struct of the same name and size as one there, and another thing */
#include <stdlib.h>
struct state {
    double temperature;
    char *unit;
}; /* 16, too */
struct state *weather[19];
void other_states(void) {
    for (int i = 0; i < 19; i++) {
        struct state *s = malloc(sizeof *s);
        s->temperature = 20.5;
        s->unit = "C";
        weather[i] = s;
    }
}
