/* 120,000 objects with 40 pointers each: a page of their table has 4,000 links (tests/many_links.py) */
#include <stdlib.h>
#include <unistd.h>

typedef struct Hub {
    struct Hub *to[40];
    long number;
} Hub;
Hub *g_hubs[120000];

int main(void) {
    for (int i = 0; i < 120000; i++) {
        Hub *h = calloc(1, sizeof(Hub));
        for (int k = 0; k < 40 && i; k++)
            h->to[k] = g_hubs[(i * 7 + k) % i];
        h->number = i;
        g_hubs[i] = h;
    }
    for (;;)
        pause();
}
