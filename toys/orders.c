/*
 * orders.c: 3,000 orders, each with a number of its own. Every fifth of a second five are freed and five made, and one is written: what
 * the boxes of single objects are checked by (tests/boxes.py). malloc gives a new one the place of one that went, and its notes the place
 * of that one's notes: so the address of the notes is the same, and the order is another
 */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

struct order {
    int number;
    char buyer[16];
    int cents, state;
    struct order *next;
    void *notes;
};

static struct order *first, *last;

static void add(int i) {
    struct order *o = calloc(1, sizeof *o);
    o->number = i;
    snprintf(o->buyer, sizeof(o->buyer), "buyer %d", i % 97);
    o->notes = malloc(700);
    o->cents = (int)((i * 7919LL) % 5000);
    if (last)
        last->next = o;
    else
        first = o;
    last = o;
}

int main(void) {
    for (int i = 100000; i < 103000; i++)
        add(i);
    for (int i = 103000;; i += 5) {
        usleep(200000);
        for (int k = 0; k < 5; k++) {
            struct order *o = first;
            first = o->next;
            free(o->notes);
            free(o);
        }
        for (int k = 0; k < 5; k++)
            add(i + k);
        struct order *o = first;
        for (int k = 0; k < 1500; k++)
            o = o->next;
        o->state = i;
    }
}
