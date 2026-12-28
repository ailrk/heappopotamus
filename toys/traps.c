/* traps: what real C programs do that could give a chunk a wrong type. Each case has types of its own; how many there
 * are of each is in the loops of main, and in tests/c_types.py. (Written by who tried to break it) */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#define NI __attribute__((noinline))
NI static void *xmalloc(size_t n) {
    void *p = calloc(1, n);
    if (!p)
        abort();
    return p;
}

/* 1: a header all objects share; made by one function that knows only the header; everybody points to the header */
typedef struct Head {
    struct Head *next;
    int tag;
} Head; /* 16 */
typedef struct Num {
    Head h;
    double v;
} Num; /* 24 */
typedef struct Str {
    Head h;
    long len;
    char *s;
} Str; /* 32 */
typedef struct Fun {
    Head h;
    void (*f)(void);
    long a, b;
} Fun; /* 40 */
typedef struct Pair3 {
    Head h;
    Head *x, *y, *z, *w;
} Pair3; /* 48: three Heads as well */
Head *all_heads;
NI static Head *head_new(size_t n, int tag) {
    Head *h = xmalloc(n);
    h->tag = tag;
    h->next = all_heads;
    all_heads = h;
    return h;
}

/* 2: the kernel's lists: a link as first member */
typedef struct Link {
    struct Link *next, *prev;
} Link; /* 16 */
typedef struct Task {
    Link link;
    long id;
    long prio;
} Task; /* 32: two Links as well */
Link tasks = { &tasks, &tasks };
NI static void task_add(long id) {
    Task *t = xmalloc(sizeof *t);
    t->id = id;
    t->link.next = &tasks;
    t->link.prev = tasks.prev;
    tasks.prev->next = &t->link;
    tasks.prev = &t->link;
}
/* 2b: the same, made by a function that hands on, sized by a number */
typedef struct Job {
    Link link;
    long id;
    long prio;
    long more[2];
} Job; /* 48 */
Link jobs = { &jobs, &jobs };
NI static void link_in(Link *l) {
    l->next = &jobs;
    l->prev = jobs.prev;
    jobs.prev->next = l;
    jobs.prev = l;
}

/* 3: an arena without a header: its first object is at its beginning */
typedef struct Node {
    struct Node *left, *right;
    int key;
} Node; /* 24 */
typedef struct Name {
    char const *text;
    struct Name *next;
} Name; /* 16 */
static char *arena_at, *arena_end;
Node *tree;
Name *names;
NI static void *arena_alloc(size_t n) {
    n = (n + 7) & ~7ul;
    if (!arena_at || arena_at + n > arena_end) {
        arena_at = malloc(65536);
        arena_end = arena_at + 65536;
    }
    void *p = arena_at;
    arena_at += n;
    return p;
}

/* 4: flexible arrays, pointed to by their own type */
typedef struct Vec {
    int n, cap;
    int items[];
} Vec; /* 8 and more */
typedef struct Row {
    struct Row *next;
    long n;
    struct Cell {
        char *text;
        long w;
    } cells[];
} Row; /* 16 and more */
Vec *vecs[25];
Row *rows;

/* 5: two of one size, from one place, by a tag */
typedef struct Cat {
    int tag, lives;
    char *purr;
} Cat; /* 16 */
typedef struct Dog {
    int tag, bones;
    long bark;
} Dog; /* 16 */
void *zoo[60];
NI static void *animal_new(int tag) {
    if (tag) {
        Cat *c = malloc(sizeof *c);
        c->tag = tag;
        c->lives = 9;
        c->purr = "rrr";
        return c;
    }
    Dog *d = malloc(sizeof *d);
    d->tag = tag;
    d->bones = 3;
    d->bark = 70000;
    return d;
}
/* 5b: the same, each pointed to by its type */
Cat *cats[20];
Dog *dogs[20];

/* 6: a union of pointers with a tag; what is in it is of one size with another's */
typedef struct Circle {
    double x, y, r;
} Circle; /* 24 */
typedef struct Label {
    char *text;
    long at;
    long size;
} Label; /* 24 */
typedef struct Item {
    int kind;
    union {
        Circle *circle;
        Label *label;
        void *any;
    } is;
} Item; /* 16 */
Item *items;

/* 7: arrays of structs, grown by realloc by one function for all */
typedef struct Edge {
    int from, to;
    double cost;
} Edge; /* 16 */
typedef struct Pt {
    float x, y, z;
} Pt; /* 12 */
Edge *edges;
Pt *pts;
NI static void *grow(void *p, size_t n, size_t each) {
    return realloc(p, n * each);
}

/* 8: two structs of one name and one size, in two files (traps_other.c has the other) */
struct state {
    long a;
    struct state *next;
}; /* 16 */
struct state *states;
void other_states(void);

/* 9: a pointer to letters and a void pointer to a struct */
typedef struct Secret {
    double k[5];
} Secret; /* 40 */
char *raw[10];
void *voids[15];

/* 10: freed, and its place taken by something else, while an old pointer still points there */
typedef struct Old {
    long v[4];
    struct Old *o;
} Old; /* 40 */
typedef struct New {
    double d[3];
    char *name;
    long n;
} New; /* 40 */
Old *stale[30];
void *fresh[30];

/* 11: pointers in a hash table, of a type whose table is one chunk: a pointer to pointers */
typedef struct Ent {
    struct Ent *next;
    char *key;
    long val;
} Ent; /* 24 */
Ent **table;

/* 12: a pointer one past the end of one array, which is the beginning of nobody's; and to the middle */
typedef struct Tok {
    int a, b, c, d;
} Tok; /* 16 */
Tok *tok_begin, *tok_cur;

int main(void) {
    for (int i = 0; i < 11; i++)
        ((Num *)head_new(sizeof(Num), 1))->v = i;
    for (int i = 0; i < 12; i++)
        ((Str *)head_new(sizeof(Str), 2))->len = i;
    for (int i = 0; i < 13; i++)
        ((Fun *)head_new(sizeof(Fun), 3))->a = i;
    for (int i = 0; i < 14; i++)
        ((Pair3 *)head_new(sizeof(Pair3), 4))->x = all_heads;
    for (int i = 0; i < 15; i++)
        task_add(i);
    for (int i = 0; i < 16; i++) {
        Job *j = xmalloc(sizeof *j);
        j->id = i;
        link_in(&j->link);
    }
    for (int i = 0; i < 1000; i++) {
        Node *n = arena_alloc(sizeof *n);
        n->key = i;
        n->left = tree;
        n->right = 0;
        tree = n;
        Name *m = arena_alloc(sizeof *m);
        m->text = "x";
        m->next = names;
        names = m;
    }
    for (int i = 0; i < 25; i++) {
        vecs[i] = xmalloc(sizeof(Vec) + 10 * sizeof(int));
        vecs[i]->n = 10;
    }
    for (int i = 0; i < 18; i++) {
        Row *r = xmalloc(sizeof(Row) + 3 * sizeof(struct Cell));
        r->n = 3;
        r->next = rows;
        rows = r;
    }
    for (int i = 0; i < 60; i++)
        zoo[i] = animal_new(i % 3 == 0);
    for (int i = 0; i < 20; i++) {
        cats[i] = animal_new(1);
        dogs[i] = animal_new(0);
    }
    items = xmalloc(40 * sizeof(Item));
    for (int i = 0; i < 40; i++) {
        items[i].kind = i & 1;
        if (i & 1) {
            Label *l = xmalloc(24);
            l->text = "label";
            l->at = i;
            items[i].is.label = l;
        } else {
            Circle *c = xmalloc(24);
            c->r = i;
            items[i].is.circle = c;
        }
    }
    edges = grow(0, 100, sizeof *edges);
    pts = grow(0, 50, sizeof *pts);
    for (int i = 0; i < 100; i++)
        edges[i] = (Edge){ i, i + 1, 0.5 };
    for (int i = 0; i < 50; i++)
        pts[i] = (Pt){ 1, 2, 3 };
    for (int i = 0; i < 17; i++) {
        struct state *s = xmalloc(sizeof *s);
        s->a = i;
        s->next = states;
        states = s;
    }
    other_states();
    for (int i = 0; i < 10; i++)
        raw[i] = xmalloc(sizeof(Secret));
    for (int i = 0; i < 15; i++)
        voids[i] = xmalloc(sizeof(Secret));
    for (int i = 0; i < 30; i++) {
        stale[i] = xmalloc(sizeof(Old));
        stale[i]->o = 0;
    }
    for (int i = 0; i < 30; i++)
        free(stale[i]);
    for (int i = 0; i < 30; i++) {
        New *n = xmalloc(sizeof *n);
        n->name = "n";
        n->d[0] = 1.5;
        fresh[i] = n;
    }
    table = xmalloc(64 * sizeof *table);
    for (int i = 0; i < 90; i++) {
        Ent *e = xmalloc(sizeof *e);
        e->key = "k";
        e->val = i;
        e->next = table[i % 64];
        table[i % 64] = e;
    }
    tok_begin = grow(0, 32, sizeof(Tok));
    memset(tok_begin, 0, 32 * sizeof(Tok));
    tok_cur = tok_begin + 32;
    puts("ready");
    fflush(stdout);
    for (;;)
        sleep(1);
}
