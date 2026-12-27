/* typed: one chunk of each kind of field the editor's panel shows and writes, and an array of structs.
 * tests/panel.py builds it, with debug info and without, and looks for its lines by their words */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define NOINLINE __attribute__((noinline))

typedef enum {
    RAW,
    RIPE,
    ROTTEN = 7
} State;
typedef enum {
    UNKNOWN = -1,
    SMALL,
    BIG
} Size;

typedef struct Place {
    short row, column;
} Place;

typedef struct Fruit {
    char name[12];
    int count;
    double weight;
    float price;
    State state;
    bool sold;
    unsigned sweet : 3;
    Place at;
    char *note;
    struct Fruit *next;
    union {
        long number;
        double real;
    } either;
    Size size;
    unsigned char seeds;
    signed char ripeness;
} Fruit;

typedef struct Row {
    long id;
    long value;
} Row;

Fruit *first; /* a global holds them */
Row *rows;

NOINLINE static Fruit *fruit_new(char const *name, Fruit *next) {
    Fruit *f = calloc(1, sizeof *f);
    strcpy(f->name, name);
    f->count = -3;
    f->weight = 0.1;
    f->price = 2.5f;
    f->state = RIPE;
    f->sold = true;
    f->at.column = 9;
    f->next = next;
    f->either.number = 77;
    f->size = UNKNOWN;
    f->seeds = 200;
    f->ripeness = -56;
    return f;
}

NOINLINE static char *note_new(char const *text) {
    char *note = malloc(strlen(text) + 1);
    return strcpy(note, text);
}

NOINLINE static Row *rows_new(int n) {
    Row *all = calloc(n, sizeof *all);
    for (int i = 0; i < n; i++)
        all[i].id = 100 + i;
    return all;
}

int main(void) {
    first = fruit_new("apple", 0);
    first = fruit_new("pear", first);
    first->note = note_new("from the garden");
    rows = rows_new(10);
    for (;;)
        sleep(1);
}
