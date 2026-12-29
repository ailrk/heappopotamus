/* sparse: a hash table of 1024 words with eight entries of one kind and two of another, each a block that holds two. SIGUSR1 puts one more
 * in, in between; SIGUSR2 drops that one; SIGHUP makes an entry of the first kind one of the second (tests/sparse.py: by shape, the
 * room it takes, and that the others stay where they are) */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

typedef struct Entry {
    struct Entry *left, *right;
    long key;
} Entry;

static Entry **table;
static volatile sig_atomic_t more, fewer, other;

static void on_more(int sig) {
    (void)sig;
    more = 1;
}

static void on_fewer(int sig) {
    (void)sig;
    fewer = 1;
}

static void on_other(int sig) {
    (void)sig;
    other = 1;
}

__attribute__((noinline)) static Entry *entry_new(Entry *left, Entry *right, long key) {
    Entry *e = malloc(sizeof(*e));
    e->left = left;
    e->right = right;
    e->key = key;
    return e;
}

__attribute__((noinline)) static Entry *other_new(Entry *left, Entry *right, long key) {
    Entry *e = malloc(sizeof(*e));
    e->right = right;
    e->left = left;
    e->key = -key;
    return e;
}

static void put(int at) {
    table[at] = entry_new(entry_new(0, 0, at), entry_new(0, 0, at), at);
}

static void put_other(int at) {
    table[at] = other_new(other_new(0, 0, at), other_new(0, 0, at), at);
}

static void drop(int at) {
    Entry *e = table[at];
    table[at] = 0;
    free(e->left);
    free(e->right);
    free(e);
}

int main(void) {
    signal(SIGUSR1, on_more);
    signal(SIGUSR2, on_fewer);
    signal(SIGHUP, on_other);
    table = calloc(1024, sizeof(*table));
    for (int i = 0; i < 8; i++)
        put(40 + i * 80);
    put_other(45);
    put_other(900);
    printf("table %p\n", (void *)table);
    fflush(stdout);
    for (;;) {
        pause();
        if (more)
            put(333);
        if (fewer)
            drop(333);
        if (other) {
            drop(40);
            put_other(40);
        }
        more = fewer = other = 0;
    }
}
