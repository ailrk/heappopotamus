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

/* what took a finer look to tell right: trees whose nodes name their parent, several structures made
 * at one place, and a word that is an address by chance */
struct up {
    long key;
    struct up *left, *right, *parent;
};
struct up_first {
    struct up_first *parent, *left, *right;
    long key;
};
struct loop {
    struct loop *next;
    long n;
};
struct odd {
    struct odd *next;
    long n;
    void *old;
};

static void *volatile sink;
static void *volatile kept[8];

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

NOINLINE static struct up *up_new(long lo, long hi, struct up *parent) {
    if (lo > hi)
        return 0;
    struct up *u = malloc(sizeof *u);
    u->key = (lo + hi) / 2;
    u->parent = parent;
    u->left = up_new(lo, u->key - 1, u);
    u->right = up_new(u->key + 1, hi, u);
    sink = u;
    return u;
}
NOINLINE static struct up_first *up_first_new(long lo, long hi, struct up_first *parent) {
    if (lo > hi)
        return 0;
    struct up_first *u = malloc(sizeof *u);
    u->key = (lo + hi) / 2;
    u->parent = parent;
    u->left = up_first_new(lo, u->key - 1, u);
    u->right = up_first_new(u->key + 1, hi, u);
    sink = u;
    return u;
}
/* a ring of n: the last points to the first */
NOINLINE static struct loop *loop_new(struct loop *next, long n) {
    struct loop *l = malloc(sizeof *l);
    l->next = next;
    l->n = n;
    sink = l;
    return l;
}
NOINLINE static struct loop *loop_too_new(struct loop *next, long n) {
    struct loop *l = malloc(sizeof *l);
    l->next = next;
    l->n = n;
    sink = l;
    return l;
}
NOINLINE static struct odd *odd_new(struct odd *next, long n) {
    struct odd *o = calloc(1, sizeof *o);
    o->next = next;
    o->n = n;
    sink = o;
    return o;
}

int main(int argc, char **argv) {
    /* (not one from malloc, which would be a chunk of main's or of printf's, as the compiler has it) */
    static char out[4096];
    setvbuf(stdout, out, _IOFBF, sizeof out);
    /* shape N: nothing but a list of N, to see what a list longer than the map takes does */
    if (argc > 1) {
        struct item *first = 0, *last = 0;
        for (long i = 0; i < atol(argv[1]); i++) {
            first = item_new(first, i);
            if (!last)
                last = first;
        }
        printf("long first %p last %p\n", (void *)first, (void *)last);
        fflush(stdout);
        for (;;)
            pause();
    }
    struct world *w = world_new();
    kept[0] = up_new(1, 1023, 0);
    kept[1] = up_first_new(1, 127, 0);
    /* five rings of four */
    for (int r = 0; r < 5; r++) {
        struct loop *last = loop_new(0, 0), *first = last;
        for (int i = 1; i < 4; i++)
            first = loop_new(first, i);
        last->next = first;
        kept[2] = first;
    }
    /* a ring of six and a list of three, made at one place */
    {
        struct loop *last = loop_too_new(0, 0), *first = last;
        for (int i = 1; i < 6; i++)
            first = loop_too_new(first, i);
        last->next = first;
        kept[3] = first;
        first = 0;
        for (int i = 0; i < 3; i++)
            first = loop_too_new(first, i);
        kept[4] = first;
    }
    /* a list of a hundred, one node with an old address of the world's tree in it */
    {
        struct odd *first = 0;
        for (int i = 0; i < 100; i++)
            first = odd_new(first, i);
        first->next->next->old = w->tree->left;
        kept[5] = first;
    }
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
    struct up *up = kept[0];
    while (up->left)
        up = up->left;
    printf("world %p items %p tree %p ring %p table %p last %p leaf %p mid %p up %p\n", (void *)w, (void *)w->items,
           (void *)w->tree, (void *)w->ring, (void *)w->table, (void *)last, (void *)leaf, (void *)mid, (void *)up);
    fflush(stdout);
    for (;;)
        pause();
}
