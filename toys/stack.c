/* A program whose stack is worth looking at: three functions deep, each with variables of its own kept
 * in its frame (built without optimizing, with frame pointers), one of them the only pointer to a list
 * on the heap; a second thread too. Then it waits. `cc -g -O0 -fno-omit-frame-pointer -pthread`. */
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct Item {
    struct Item *next;
    int number;
    char label[12];
} Item;

/* all the program's allocations come through here, so where one was made says nothing of what it is: the
 * list's items are known for what they are only by the pointer to them in a frame */
static void *make(size_t size) {
    return malloc(size);
}

static void *helper(void *arg) {
    long ticks = (long)arg;
    for (;;) {
        ticks++;
        sleep(1);
    }
    return 0;
}

static void innermost(Item *list, int depth) {
    int counted = 0;
    char name[16] = "frame-local";
    for (Item *i = list; i; i = i->next)
        counted++;
    double ratio = counted / 8.0 + depth;
    /* what earlier calls leave may look like a thread's outermost frame: no caller's frame, and an address of code */
    void *volatile left[4] = { 0, (void *)make, 0, (void *)make };
    (void)left;
    (void)name;
    (void)ratio;
    for (;;)
        pause();
}

static void middle(int depth) {
    Item *list = 0; /* the only pointer to the list: no global has it */
    for (int i = 0; i < 40; i++) {
        Item *it = make(sizeof *it);
        it->next = list;
        it->number = i * 3;
        strcpy(it->label, "item");
        list = it;
    }
    long total = 12345;
    (void)total;
    innermost(list, depth + 1);
}

int main(void) {
    pthread_t t;
    pthread_create(&t, 0, helper, (void *)7);
    int answer = 42;
    (void)answer;
    middle(1);
    return 0;
}
