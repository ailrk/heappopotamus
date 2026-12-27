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

/* what the tester found, and what is seldom */
#define MANY(n) N##n##0, N##n##1, N##n##2, N##n##3, N##n##4, N##n##5, N##n##6, N##n##7, N##n##8, N##n##9
typedef enum {
    MANY(aaaaaaaaaa),
    MANY(bbbbbbbbbb),
    MANY(cccccccccc),
    MANY(dddddddddd),
    MANY(eeeeeeeeee),
    MANY(ffffffffff),
    MANY(gggggggggg),
    MANY(hhhhhhhhhh)
} Many;
typedef struct Odd {
    char names[3][6];
    int grid[2][3];
    char spare[8]; /* another text behind the first one's 0 */
    char accent[10];
    char title[60];
    long double wide;
    Many many;
} Odd;

struct Row;
typedef struct Big {
    char title[64];
    struct Row *slot[4000];
} Big;

typedef struct Row {
    long id;
    long value;
} Row;

Fruit *first; /* a global holds them */
Row *rows;
Odd *odd;
Big *big;

/* many pointers at one place, each to something, and fields after them */
#define EIGHT(x) x##0, x##1, x##2, x##3, x##4, x##5, x##6, x##7
typedef Fruit *FruitAt;
typedef struct Crowd {
    union {
        FruitAt EIGHT(a), EIGHT(b), EIGHT(c), EIGHT(d);
    } any;
    long EIGHT(e), EIGHT(f), EIGHT(g), EIGHT(h), EIGHT(i), EIGHT(j), last;
} Crowd;
Crowd *crowd;
short *small[250];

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

NOINLINE static Odd *odd_new(void) {
    Odd *o = calloc(1, sizeof *o);
    strcpy(o->names[0], "ann");
    strcpy(o->names[1], "bob");
    strcpy(o->names[2], "cyd");
    o->grid[1][2] = 12;
    memcpy(o->spare, "abc\0de", 7);
    strcpy(o->accent, "\303\251t\303\251");
    strcpy(o->title, "a title that is longer than its column is wide");
    o->wide = 1;
    o->many = Nbbbbbbbbbb1;
    return o;
}

NOINLINE static Crowd *crowd_new(Fruit *to) {
    Crowd *m = calloc(1, sizeof *m);
    m->any.a0 = to;
    m->last = 4711;
    return m;
}

NOINLINE static Big *big_new(Row *all, int n) {
    Big *b = calloc(1, sizeof *b);
    strcpy(b->title, "big");
    for (int i = 0; i < 4000; i++)
        b->slot[i] = &all[i % n];
    return b;
}

/* small ones, many: more pages of values than of bytes */
NOINLINE static short *small_new(int n) {
    short *s = malloc(sizeof *s);
    *s = (short)n;
    return s;
}

int main(int argc, char **argv) {
    (void)argv;
    first = fruit_new("apple", 0);
    first = fruit_new("pear", first);
    first->note = note_new("from the garden");
    rows = rows_new(10);
    odd = odd_new();
    big = big_new(rows, 10);
    crowd = crowd_new(first);
    for (int i = 0; i < 250 && argc > 1; i++) /* asked for by any argument */
        small[i] = small_new(i);
    for (;;)
        sleep(1);
}
