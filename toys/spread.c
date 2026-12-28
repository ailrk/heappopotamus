/* spread: lists of 2,000 nodes each, laid out on purpose, and what it says of them itself: on how many cache lines
 * they lie, and how many of the steps from one to the next lead to another page. (It looks at each address by itself and sorts; heap_spread.c goes through once.) tests/spread.c looks at it and
 * has to find the same.
 *
 *   packed    one after another, each led to by the one before
 *   between   with something of another's after each: half of what lies there is not the list's
 *   shuffled  packed, but led to in any order
 *   small     four or so to a line
 *   aligned   each a line by itself
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define NOINLINE __attribute__((noinline))
#define N        2000
/* (else the call is the function's end, the compiler makes it a jump, and the function is on no stack) */
#define KEPT(p) __asm__ volatile("" : "+r"(p))

typedef struct Node {
    struct Node *next;
    long value;
} Node;

static size_t sizes[5] = { 40, 40, 40, 16, 64 };
static Node *heads[5];
void *others[N];

NOINLINE Node *packed_new(size_t size) {
    Node *p = malloc(size);
    KEPT(p);
    return p;
}
NOINLINE Node *between_new(size_t size) {
    Node *p = malloc(size);
    KEPT(p);
    return p;
}
NOINLINE Node *shuffled_new(size_t size) {
    Node *p = malloc(size);
    KEPT(p);
    return p;
}
NOINLINE Node *small_new(size_t size) {
    Node *p = malloc(size);
    KEPT(p);
    return p;
}
NOINLINE Node *aligned_new(size_t size) {
    Node *p = aligned_alloc(64, size);
    KEPT(p);
    return p;
}
NOINLINE void *other_new(void) {
    void *p = malloc(56);
    KEPT(p);
    return p;
}

static int by_number(void const *a, void const *b) {
    uint64_t x = *(uint64_t const *)a, y = *(uint64_t const *)b;
    return x < y ? -1 : x > y;
}

static size_t different(uint64_t *units, size_t n) {
    size_t count = 0;
    qsort(units, n, sizeof(*units), by_number);
    for (size_t i = 0; i < n; i++)
        count += !i || units[i] != units[i - 1];
    return count;
}

int main(void) {
    static char const *const names[] = { "packed", "between", "shuffled", "small", "aligned" };
    static Node *(*const make[])(size_t) = { packed_new, between_new, shuffled_new, small_new, aligned_new };
    static Node *all[5][N];
    long line = sysconf(_SC_LEVEL1_DCACHE_LINESIZE), page = sysconf(_SC_PAGESIZE);
    if (line <= 0)
        line = 64;
    srand(7);
    for (int k = 0; k < 5; k++) {
        for (int i = 0; i < N; i++) {
            all[k][i] = make[k](sizes[k]);
            if (k == 1)
                others[i] = other_new();
        }
        for (int i = N - 1; k == 2 && i > 0; i--) {
            int j = rand() % (i + 1);
            Node *t = all[k][i];
            all[k][i] = all[k][j], all[k][j] = t;
        }
        for (int i = 0; i < N; i++) {
            all[k][i]->value = 1;
            all[k][i]->next = i + 1 < N ? all[k][i + 1] : 0;
        }
        heads[k] = all[k][0];
    }
    for (int k = 0; k < 5; k++) {
        static uint64_t lines[N * 64];
        size_t n = 0, far = 0;
        for (int i = 0; i < N; i++) {
            uint64_t at = (uint64_t)all[k][i];
            for (size_t b = 0; b < sizes[k]; b++, n++)
                lines[n] = (at + b) / (uint64_t)line;
            if (i + 1 < N)
                far += at / (uint64_t)page != (uint64_t)all[k][i + 1] / (uint64_t)page;
        }
        printf("%s %zu %zu\n", names[k], different(lines, n), far);
    }
    printf("ready\n");
    fflush(stdout);
    for (int i = 0; i < N; i++) /* (only the lists are to lead to them) */
        for (int k = 0; k < 5; k++)
            all[k][i] = 0;
    for (;;)
        pause();
    return (int)(long)heads[0] + (int)(long)others[0];
}
