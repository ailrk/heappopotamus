/* a program in which it is known whose each copy of a text is (tests/whose.py): 293 of parse_row, 20 of keep_name, 3 in its variables,
 * one on the main thread's stack and one on another's, one in memory it mapped; 3 freed, two of them kept aside by malloc and one
 * not; and 2 that nobody sees being got: from the system without a function of the C library's, and from malloc by its inner name,
 * as what is got before the tap is there */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

enum {
    LETTERS = 24,
    AT = 64
};

/* (made, so that the program's file has no copy) */
__attribute__((noinline)) static void put(volatile char *to) {
    for (int k = 0; k < LETTERS; k++)
        to[k] = (char)('A' + (k * 11 + 5) % 26);
    to[LETTERS] = 0;
}

void *__libc_malloc(size_t size);

static void *volatile kept[380];
static volatile char variable[3][AT];

/* (behind its beginning, which free writes over) */
__attribute__((noinline)) static char *parse_row(void) {
    char *row = calloc(1, 160);
    put(row + AT);
    return row;
}
__attribute__((noinline)) static char *keep_name(void) {
    char *name = calloc(1, 48);
    put(name);
    return name;
}
/* a struct with a text in it, and one beside it */
typedef struct Order {
    long id;
    char who[24];
    char *note;
    struct Order *next;
} Order;
static Order *volatile orders;
__attribute__((noinline)) static void order_new(int id) {
    Order *order = calloc(1, sizeof(Order));
    order->id = id;
    snprintf(order->who, sizeof(order->who), "whoever-%d", id);
    order->note = calloc(1, 40);
    snprintf(order->note, 40, "noted-down %d", id);
    order->next = orders;
    orders = order;
}

/* one that is held by its beginning at five chunks and a variable, and by its middle at one more */
static void *volatile holder;
__attribute__((noinline)) static char *held_new(void) {
    char *held = calloc(1, 80);
    for (int k = 0; k < 20; k++)
        held[k] = (char)('a' + (k * 7 + 1) % 26);
    return held;
}
__attribute__((noinline)) static void *hold_new(void *what) {
    void **holds = calloc(4, sizeof(void *));
    holds[1] = what;
    return holds;
}
/* living ones that nobody saw being got, alike where malloc's mark would be, behind what may be the end of its list */
__attribute__((noinline)) static void unseen_alike(void *volatile *keep) {
    for (int i = 0; i < 20; i++) {
        char *lives = __libc_malloc(100);
        memset(lives, 0, 100);
        memcpy(lives + 8, "customer", 8);
        snprintf(lives + 40, 40, "nobody-saw %d", i);
        keep[i] = lives;
        keep[20 + i] = malloc(60);
    }
}
/* the program's own memory right behind malloc's, laid out so that it reads like malloc's headers */
__attribute__((noinline)) static void own_behind(void) {
    struct {
        long length, room;
        char text[48];
    } *own = sbrk(4096);
    for (int i = 0; i < 20; i++) {
        own[i].length = 8;
        own[i].room = 64;
        snprintf(own[i].text, 48, "right-behind %d", i);
    }
}
static void *stands(void *unused) {
    volatile char mine[AT];
    put(mine);
    for (;;)
        pause();
    return unused;
}

int main(void) {
    volatile char mine[AT];
    pthread_t thread;
    unseen_alike(kept + 330); /* (first: later it would be given what was freed) */
    for (int i = 0; i < 290; i++)
        kept[i] = parse_row();
    void *gone[5];
    for (int i = 0; i < 5; i++)
        gone[i] = parse_row();
    for (int i = 0; i < 20; i++)
        kept[290 + i] = keep_name();
    for (int i = 0; i < 30; i++)
        order_new(i);
    for (int i = 0; i < 3; i++)
        put(variable[i]);
    put(mine);
    char *own = mmap(0, 1 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    put(own + 4096);
    put((char *)syscall(SYS_mmap, 0, 1 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) + 8192);
    pthread_create(&thread, 0, stands, 0);
    kept[310] = gone[0], kept[311] = gone[2], kept[312] = gone[4]; /* 293 of parse_row in all */
    char *large = malloc(4000);
    kept[313] = malloc(4000); /* (so that it isn't joined to the rest of the heap) */
    put(large + 3000);
    free(large);
    char *unseen = __libc_malloc(300);
    put(unseen + AT);
    kept[314] = unseen;
    void *more[4]; /* (malloc's mark is only believed where it stands several times) */
    for (int i = 0; i < 4; i++)
        kept[315 + i] = more[i] = malloc(100), kept[319 + i] = malloc(100);
    for (int i = 0; i < 4; i++)
        kept[315 + i] = 0, free(more[i]);
    free(gone[1]);
    free(gone[3]);
    char *held = held_new();
    holder = held;
    for (int i = 0; i < 6; i++)
        kept[323 + i] = hold_new(i < 5 ? held : held + 8);
    own_behind();
    puts("there");
    fflush(stdout);
    for (;;)
        pause();
}
