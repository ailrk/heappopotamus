/*
 * A program with a heap worth looking at: a linked list of named nodes, a
 * binary tree, a hash table (a few of its entries freed for good), a leak,
 * one big buffer (mmapped by malloc), a pool it maps itself (mmap, not
 * malloc: as an allocator of its own would; a quarter given back), the
 * end of the heap moved by hand (sbrk),
 * and a thread with its own arena. Then it keeps changing: values in the
 * list are rewritten, table entries come and go, the list grows.
 *
 *   toy [N] [exit]     N: about how many of each (2000: some 10^4 chunks);
 *                      exit: end after a few rounds instead of running on
 */

#include <malloc.h>
#include <pthread.h>
#include <sys/mman.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef struct Node {
    struct Node *next;
    long value;
    char *name;
} Node;

typedef struct Tree {
    struct Tree *left, *right;
    long key;
    char tag[8];
} Tree;

typedef struct Entry {
    struct Entry *next;
    long key;
    double *values;
} Entry;

#define TABLE 1024

static Node *list;
static Tree *tree;
static Entry **table;

__attribute__((noinline)) static void list_push(long value) {
    Node *n = malloc(sizeof(Node));
    char buf[32];
    snprintf(buf, sizeof(buf), "node-%ld", value);
    n->name = strdup(buf);
    n->value = value;
    n->next = list;
    list = n;
}

__attribute__((noinline)) static Tree *tree_insert(Tree *t, long key) {
    if (!t) {
        t = calloc(1, sizeof(Tree));
        t->key = key;
        snprintf(t->tag, sizeof(t->tag), "k%ld", key % 100000);
        return t;
    }
    if (key < t->key)
        t->left = tree_insert(t->left, key);
    else
        t->right = tree_insert(t->right, key);
    return t;
}

__attribute__((noinline)) static void table_put(long key) {
    Entry *e = malloc(sizeof(Entry));
    e->key = key;
    e->values = malloc(4 * sizeof(double));
    for (int i = 0; i < 4; i++)
        e->values[i] = key * 0.5 + i;
    e->next = table[key % TABLE];
    table[key % TABLE] = e;
}

__attribute__((noinline)) static void table_drop(long key) {
    Entry **at = &table[key % TABLE];
    for (; *at; at = &(*at)->next) {
        if ((*at)->key == key) {
            Entry *e = *at;
            *at = e->next;
            free(e->values);
            free(e);
            return;
        }
    }
}

__attribute__((noinline)) static void leak_some(int n) {
    for (int i = 0; i < n; i++) {
        char *lost = malloc(48);
        snprintf(lost, 48, "lost buffer %d", i);
    }
}

static char *volatile big; /* (or a compiler that sees nobody read it leaves the malloc out: gcc 13) */

__attribute__((noinline)) static void big_buffer(void) {
    /* 2 MB: more than the room left at the top of the main heap anywhere (malloc takes a big one from
     * there when it fits, the threshold notwithstanding), so it is always a mapping of its own */
    big = malloc(2 << 20);
    memset(big, 'B', 2 << 20);
    strcpy(big, "a big buffer: malloc gives it a mapping of its own");
}

static void *worker(void *arg) {
    long n = (long)arg;
    Node *mine = 0;
    for (long i = 0; i < n; i++) {
        Node *x = malloc(sizeof(Node));
        x->value = i;
        x->name = 0;
        x->next = mine;
        mine = x;
    }
    for (;;) {
        sleep(1);
        if (mine) /* (none, of a toy asked for fewer than four) */
            mine->value++;
    }
    return 0;
}

/* memory of its own, from the kernel: 1 MB, the last quarter given back */
static char *pool;
__attribute__((noinline)) static void make_pool(void) {
    pool = mmap(0, 1 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (pool == MAP_FAILED)
        return;
    memset(pool, 0x5a, 4096);
    munmap(pool + (3 << 18), 1 << 18);
    /* and the end of the heap moved by hand, a page out and back (malloc copes: it was its own) */
    if (sbrk(4096) != (void *)-1)
        sbrk(-4096);
    pool[1] = 1; /* after the call, so it is a call from here, not a jump (its return address is here) */
}

static void nap(long ms) {
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000 };
    nanosleep(&ts, 0);
}

int main(int argc, char **argv) {
    /* big ones get a mapping of their own, always: glibc otherwise moves this line up as big chunks
     * are freed, so whether the big buffer is mapped would depend on what came before (it differs
     * between machines) */
    mallopt(M_MMAP_THRESHOLD, 128 * 1024);
    long n = argc > 1 ? atol(argv[1]) : 2000;
    int ends = argc > 2 && strcmp(argv[2], "exit") == 0;
    if (n < 1)
        n = 1;
    table = calloc(TABLE, sizeof(Entry *));
    srand(7);
    for (long i = 0; i < n; i++)
        list_push(i);
    for (long i = 0; i < n; i++)
        tree = tree_insert(tree, rand());
    for (long i = 0; i < n; i++)
        table_put(i);
    leak_some((int)(n / 2));
    /* some freed for good: malloc keeps a few aside for reuse (its tcache) */
    for (long i = n > 20 ? n - 20 : 0; i < n; i++) /* (fewer than twenty: all there are, none before the first) */
        table_drop(i);
    big_buffer();
    make_pool();
    pthread_t th;
    pthread_create(&th, 0, worker, (void *)(n / 4));
    pthread_detach(th);

    long next = n;
    for (int round = 0; !ends || round < 5; round++) {
        nap(200);
        /* values rewritten in place: no allocation says so */
        int k = 0;
        for (Node *x = list; x && k < 8; x = x->next, k++)
            x->value += 1000;
        /* entries come and go */
        for (int i = 0; i < 16; i++) {
            table_drop(next - n + i);
            table_put(next + i);
        }
        list_push(next);
        next += 16;
    }
    printf("done\n");
    return 0;
}
