/* 1,000 orders in a list, and 1,000 notes just as big, which only a `void *` leads to: one function makes both, at the same place, and a
 * third thing. So its word isn't enough, and what is known of the orders says nothing of the notes (tests/two_sizes.py) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct order {
    int number;
    char buyer[16];
    int cents, state;
    struct order *next;
    char more[24];
};

static struct order *first;
static void *notes[1000], *third[1000];

__attribute__((noinline)) static void *made(size_t size) {
    void *p = malloc(size);
    if (!p)
        abort();
    return p;
}

__attribute__((noinline)) static void add(int i) {
    struct order *o = made(sizeof *o);
    memset(o, 0, sizeof *o);
    o->number = i;
    o->next = first;
    first = o;
    notes[i] = made(sizeof *o);
    memset(notes[i], 'n', sizeof *o);
    third[i] = malloc(700);
}

int main(void) {
    for (int i = 0; i < 1000; i++)
        add(i);
    for (;;)
        pause();
}
