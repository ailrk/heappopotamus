/* still: sixty thousand chunks, some freed, and then nothing more: a program at rest, so that two
 * looks at it, or two builds of heappopotamus looking (tests/same.py), must say the same */
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
struct node {
    struct node *next;
    char tag[24];
};
static void *keep[60000];
int main(void) {
    struct node *head = 0;
    for (int i = 0; i < 60000; i++) {
        size_t size = 16 + (size_t)(i * 37 % 400);
        if (i % 3 == 0) {
            struct node *n = malloc(sizeof *n);
            n->next = head;
            strcpy(n->tag, "node");
            head = n;
            keep[i] = n;
        } else {
            keep[i] = malloc(size);
            memset(keep[i], i, size);
        }
    }
    for (int i = 0; i < 60000; i += 7) {
        free(keep[i]);
        keep[i] = 0;
    }
    for (;;)
        pause();
}
