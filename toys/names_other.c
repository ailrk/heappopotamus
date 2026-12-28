/* the second file of toys/names.c: other types by the names that are there */
#include "names.h"

#include <stdio.h>
#include <stdlib.h>

struct node {
    float y;
    int x;
};
struct list {
    struct node *first;
    int count;
};
typedef float reading;
enum state {
    Open,
    Shut
};
struct job {
    enum state state;
    int number;
};
struct list *weights[7];
reading *measured;
struct job *doors[9];
struct hidden { /* not the one that an owner has */
    double other;
};
struct hidden *mine;

void others_make(void) {
    for (int i = 0; i < 7; i++) {
        weights[i] = malloc(sizeof *weights[i]);
        weights[i]->first = malloc(sizeof *weights[i]->first);
        weights[i]->count = 1;
        *weights[i]->first = (struct node){ 2.5f, 22 + i };
    }
    measured = malloc(30 * sizeof *measured);
    for (int i = 0; i < 30; i++)
        measured[i] = 0.5f + i;
    for (int i = 0; i < 9; i++) {
        doors[i] = malloc(sizeof *doors[i]);
        *doors[i] = (struct job){ i % 2 ? Shut : Open, 90 + i };
    }
    mine = malloc(sizeof *mine);
    mine->other = 7.5;
}
void others_say(void *file) {
    fprintf(file, "node of the other %d %g\n", weights[0]->first->x, weights[0]->first->y);
    fprintf(file, "sum %g\n", measured[0] + mine->other + doors[0]->number);
}
