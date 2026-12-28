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

Cat *g_first;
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

int main(void) {
    for (int i = 0; i < 250; i++) {
        Cat *c = cat_new(i);
        c->next = g_first;
        g_first = c;
    }
    g_blob = blob_new();
    for (;;)
        pause();
}
