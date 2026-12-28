/* Two files with types of the same names and sizes, and not the same types: what is in one mustn't be read as the other's.
 * names FILE: its values as it knows them, written there again and again */
#include "names.h"

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

struct node {
    int x;
    float y;
};
struct list { /* the same in both files, but for what a `struct node` is */
    struct node *first;
    int count;
};
typedef int reading;
enum state {
    Idle,
    Busy
};
struct job {
    enum state state;
    int number;
};
struct list *numbers[5];
reading *readings;
struct job *jobs[6];
struct owner *owners[8];
struct node **some;
const struct node **same; /* (as good as the ones before: one kind of list) */

int main(int argc, char **argv) {
    for (int i = 0; i < 5; i++) {
        numbers[i] = malloc(sizeof *numbers[i]);
        numbers[i]->first = malloc(sizeof *numbers[i]->first);
        numbers[i]->count = 1;
        *numbers[i]->first = (struct node){ 11 + i, 1.5f };
    }
    readings = malloc(40 * sizeof *readings);
    for (int i = 0; i < 40; i++)
        readings[i] = 100 + i;
    for (int i = 0; i < 6; i++) {
        jobs[i] = malloc(sizeof *jobs[i]);
        *jobs[i] = (struct job){ i % 2 ? Busy : Idle, 60 + i };
    }
    some = malloc(3 * sizeof *some);
    same = malloc(3 * sizeof *same);
    for (int i = 0; i < 3; i++)
        same[i] = some[i] = numbers[i]->first;
    hidden_make();
    others_make();
    for (;;) {
        FILE *to = argc > 1 ? fopen(argv[1], "w") : 0;
        if (to) {
            fprintf(to, "node %d %g\n", numbers[0]->first->x, numbers[0]->first->y);
            others_say(to);
            fclose(to);
        }
        usleep(100000);
    }
}
