/* argument: so many a millisecond. Three structs of one malloc size (32: 24, 24 and 20 bytes) and texts of 20 to 24, each address handed from one to the next in turn.
 * Always alive: 300 Apple, 300 Brick, 300 Coin, 300 texts (held by Apple.name). Brick is held by a list, Coin by a table */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#define NI __attribute__((noinline))
typedef struct Apple {
    long id;
    char *name;
    double weight;
} Apple;
typedef struct Brick {
    struct Brick *next;
    long id;
    int w, h;
} Brick;
typedef struct Coin {
    int id, year;
    float worth;
    int mint;
    int side;
} Coin;
Apple *apples[300];
Brick *wall;
Coin *coins[300];
long made;
NI Apple *apple_new(long id) {
    Apple *a = malloc(sizeof *a);
    a->id = id;
    a->weight = id / 2.0;
    a->name = malloc(24);
    snprintf(a->name, 24, "apple number %ld", id % 1000000);
    return a;
}
NI Brick *brick_new(long id) {
    Brick *b = malloc(sizeof *b);
    b->id = id;
    b->w = 3;
    b->h = 4;
    b->next = 0;
    return b;
}
NI Coin *coin_new(long id) {
    Coin *c = malloc(sizeof *c);
    c->id = (int)id;
    c->year = 1900 + id % 100;
    c->worth = 1.5f;
    c->mint = 7;
    c->side = 1;
    return c;
}
int main(int argc, char **argv) {
    long rate = argc > 1 ? atol(argv[1]) : 100;
    for (int i = 0; i < 300; i++) {
        apples[i] = apple_new(i);
        coins[i] = coin_new(i);
        Brick *b = brick_new(i);
        b->next = wall;
        wall = b;
    }
    for (;;) {
        for (long n = 0; n < rate; n++) {
            int i = ++made % 300, j = made * 7 % 300;
            Coin *c = coins[i];
            coins[i] = 0;
            Apple *a = apples[j];
            apples[j] = 0;
            Brick *b = wall;
            wall = b->next;
            free(c);
            free(b);
            free(a->name);
            free(a);
            b = brick_new(made);
            Brick **end = &wall;
            if (made % 3) {
                b->next = wall;
                wall = b;
            } else {
                b->next = wall->next;
                wall->next = b;
            }
            (void)end;
            apples[j] = apple_new(made);
            coins[i] = coin_new(made);
        }
        usleep(1000);
    }
}
