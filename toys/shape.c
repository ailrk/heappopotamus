/* shape: structures to be traced from one chunk (the grain `shape`). A world holds a list of 5000, each
 * with a name of its own; a tree of 1023; a list of 100 linked both ways; and a table of 256 slots, 200
 * of them filled. It says where the world is, and then rests */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define NOINLINE __attribute__((noinline))

struct item {
    struct item *next;
    char *name;
    long n;
};
struct leaf {
    long key;
    struct leaf *left, *right;
};
struct both {
    struct both *next, *prev;
    long n;
};
struct cell {
    long n[4];
};
struct world {
    struct item *items;
    struct leaf *tree;
    struct both *ring;
    struct cell **table;
    long pad[4];
};

static void *volatile sink;

NOINLINE static char *name_new(long i) {
    char *s = malloc(24);
    snprintf(s, 24, "item %ld", i);
    sink = s;
    return s;
}
NOINLINE static struct item *item_new(struct item *next, long i) {
    struct item *it = malloc(sizeof *it);
    it->next = next;
    it->name = name_new(i);
    it->n = i;
    sink = it;
    return it;
}
NOINLINE static struct leaf *leaf_new(long lo, long hi) {
    if (lo > hi)
        return 0;
    struct leaf *l = malloc(sizeof *l);
    l->key = (lo + hi) / 2;
    l->left = leaf_new(lo, l->key - 1);
    l->right = leaf_new(l->key + 1, hi);
    sink = l;
    return l;
}
NOINLINE static struct both *both_new(struct both *prev, long i) {
    struct both *b = malloc(sizeof *b);
    b->next = 0;
    b->prev = prev;
    b->n = i;
    if (prev)
        prev->next = b;
    sink = b;
    return b;
}
NOINLINE static struct cell *cell_new(long i) {
    struct cell *c = malloc(sizeof *c);
    c->n[0] = c->n[1] = c->n[2] = c->n[3] = i;
    sink = c;
    return c;
}
NOINLINE static struct cell **table_new(void) {
    struct cell **t = calloc(256, sizeof *t);
    for (long i = 0; i < 200; i++)
        t[i * 7 % 256] = cell_new(i);
    sink = t;
    return t;
}
NOINLINE static struct world *world_new(void) {
    struct world *w = calloc(1, sizeof *w);
    for (long i = 0; i < 5000; i++)
        w->items = item_new(w->items, i);
    w->tree = leaf_new(1, 1023);
    struct both *last = 0;
    for (long i = 0; i < 100; i++) {
        last = both_new(last, i);
        if (!w->ring)
            w->ring = last;
    }
    w->table = table_new();
    sink = w;
    return w;
}

int main(void) {
    struct world *w = world_new();
    /* others it does not reach */
    for (int i = 0; i < 3000; i++)
        sink = malloc(40);
    struct item *last = w->items;
    while (last->next)
        last = last->next;
    struct leaf *leaf = w->tree;
    while (leaf->left)
        leaf = leaf->left;
    struct both *mid = w->ring;
    for (int i = 0; i < 50; i++)
        mid = mid->next;
    printf("world %p items %p tree %p ring %p table %p last %p leaf %p mid %p\n", (void *)w, (void *)w->items,
           (void *)w->tree, (void *)w->ring, (void *)w->table, (void *)last, (void *)leaf, (void *)mid);
    fflush(stdout);
    for (;;)
        pause();
}
