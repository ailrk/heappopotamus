/* A program whose chunks come from known lines, for tests/code.c: the lines with a word behind `// at:` are asked about by it */
#include <cstdio>
#include <cstdlib>
#include <unistd.h>

#define APART __attribute__((noinline))
#define PUT   inline __attribute__((always_inline))

struct Leaf { // at: type
    long a[3];
};
struct Hub {
    Leaf *leaf;
    char *text;
};

/* (what a function returns as its last call gave it has no frame of that function on the stack) */
template <typename T> PUT T *stays(void *p) {
    void *volatile here = p;
    return (T *)here;
}

/* one that only hands memory on, as every program has one of its own name */
APART void *my_memory(size_t size) {
    void *p = malloc(size); // at: wrapper
    if (!p)
        abort();
    return p;
}

template <typename T> struct Pool {
    APART T *some(size_t n) {
        return stays<T>(malloc(n * sizeof(T))); // at: pool
    }
};

PUT Leaf *leaf_new(long a) {
    Leaf *l = (Leaf *)my_memory(sizeof(Leaf)); // at: leaf
    l->a[0] = a;
    return l;
}

APART Hub *hub_new(long a) { // at: head
    Hub *h = (Hub *)calloc(1, sizeof(Hub)); // at: hub
    h->leaf = leaf_new(a);                  // at: put
    return h;
}

APART int *numbers(int) {
    return stays<int>(malloc(400)); // at: first
}
APART int *numbers(long) {
    return stays<int>(malloc(800)); // at: second
}

/* it is there, and what it makes is gone */
APART void gone() { // at: gone_head
    void *volatile p = malloc(77); // at: gone
    free(p);
}

Hub *volatile hubs[50];
void *volatile kept[8];

PUT void *small(size_t n) {
    return stays<void>(malloc(n)); // at: small
}
/* the same put in twice: beside a block, and into it */
APART void beside(size_t n) {
    kept[4] = small(n); // at: side
    {
        size_t volatile more = n + 8;
        kept[5] = small(more); // at: block
    }
}

int main(int argc, char **) {
    if (argc > 1) // (to be attached to before it makes anything)
        sleep(4);
    for (long i = 0; i < 50; i++)
        hubs[i] = hub_new(i); // at: main
    Pool<Leaf> pool;
    kept[0] = pool.some(9); // at: pooled
    kept[1] = numbers(1);
    kept[2] = numbers(1L);
    auto by_lambda = [](long n) APART { return stays<void>(malloc((size_t)n)); }; // at: lambda
    kept[3] = by_lambda(33);
    beside(40);
    gone();
    sleep(60);
    return 0; // at: end
}
