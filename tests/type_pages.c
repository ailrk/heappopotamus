/* 250 cats in a row, each held by the one after it, and a chunk of which nobody says what it is (tests/type_pages.py) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct Cat {
    char name[16];
    int age;
    double weight;
    struct Cat *next;
} Cat;

/* with fields behind long arrays, of all kinds of them */
typedef struct Point {
    int x, y;
} Point;
typedef struct Shelf {
    char name[8];
    Cat *cats[250];
    Point way[150];
    short many[50000];
    char lines[300][8];
    int last;
} Shelf;

Cat *g_first;
Shelf *g_shelf;
void *g_blob;

__attribute__((noinline)) static Cat *cat_new(int i) {
    Cat *c = calloc(1, sizeof(Cat));
    snprintf(c->name, sizeof(c->name), "cat %d", i);
    c->age = i;
    c->weight = i * 0.5;
    return c;
}

__attribute__((noinline)) static void *blob_new(void) {
    void *b = malloc(77);
    memset(b, 0xa5, 77);
    return b;
}

__attribute__((noinline)) static Shelf *shelf_new(void) {
    Shelf *s = calloc(1, sizeof(Shelf));
    snprintf(s->name, sizeof(s->name), "shelf");
    for (int i = 0; i < 150; i++)
        s->way[i] = (Point){ i, -i };
    for (int i = 0; i < 50000; i++)
        s->many[i] = (short)(i % 30000);
    for (int i = 0; i < 300; i++)
        snprintf(s->lines[i], sizeof(s->lines[i]), "l%d", i);
    s->last = 4711;
    return s;
}

int main(void) {
    g_shelf = shelf_new();
    for (int i = 0; i < 250; i++) {
        Cat *c = cat_new(i);
        c->next = g_first;
        g_first = c;
    }
    g_blob = blob_new();
    for (;;)
        pause();
}
