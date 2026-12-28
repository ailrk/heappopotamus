/* a shop that is always at work: 200 customers stay, each with its last 4 orders, 800 in all with 2,400 lines at any moment;
 * argument: so many orders come and go in a millisecond. For tests/c_churn.py: what is told of a heap that is another by the
 * time it is read */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#define NI __attribute__((noinline))
typedef struct Line {
    int article, many;
    double price;
} Line;
typedef struct Order {
    long number;
    struct Order *next;
    char *note;
    int nlines;
    Line *lines;
} Order;
typedef struct Customer {
    long id;
    char name[24];
    Order *open;
    long bought;
} Customer;
typedef struct Shop {
    char const *title;
    Customer *customers[200];
    long made, gone;
} Shop;
Shop *shop;
NI static char *note_new(long n) {
    char b[64];
    snprintf(b, 64, "please ring twice, order %ld", n);
    return strdup(b);
}
NI static Order *order_new(long n) {
    Order *o = malloc(sizeof *o);
    o->number = n;
    o->nlines = 1 + n % 5;
    o->lines = calloc(o->nlines, sizeof *o->lines);
    for (int i = 0; i < o->nlines; i++)
        o->lines[i] = (Line){ (int)n, i, 2.5 };
    o->note = note_new(n);
    o->next = 0;
    return o;
}
NI static void order_free(Order *o) {
    free(o->note);
    free(o->lines);
    free(o);
}
NI static Customer *customer_new(long id) {
    Customer *c = calloc(1, sizeof *c);
    c->id = id;
    snprintf(c->name, 24, "customer %ld", id);
    return c;
}
int main(int argc, char **argv) {
    long rate = argc > 1 ? atol(argv[1]) : 100;
    shop = calloc(1, sizeof *shop);
    shop->title = "corner shop";
    for (int i = 0; i < 200; i++)
        shop->customers[i] = customer_new(i);
    for (;;) {
        for (long i = 0; i < rate; i++) {
            Customer *c = shop->customers[shop->made % 200];
            Order *o = order_new(++shop->made);
            o->next = c->open;
            c->open = o;
            int deep = 0;
            for (Order **p = &c->open; *p; deep++)
                if (deep >= 4) {
                    Order *x = *p;
                    *p = x->next;
                    order_free(x);
                    shop->gone++;
                    c->bought++;
                } else
                    p = &(*p)->next;
        }
        usleep(1000);
    }
}
