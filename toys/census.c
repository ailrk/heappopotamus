/* census: a C heap whose types and numbers are known, by the ways real programs ask for memory: through a function that
 * only hands it on, one behind another of them, behind a header, with marks in a pointer, in a union, several at once
 * beside the one that has them, and what nobody can know. tests/c_types.py has the same numbers */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define NOINLINE __attribute__((noinline))

NOINLINE static void *hand_on(size_t size) {
    void *p = malloc(size);
    if (!p)
        abort();
    return p;
}
NOINLINE static void *hand_on_zeroed(size_t size) {
    return memset(hand_on(size), 0, size);
}

typedef struct Shelf {
    struct Shelf *next;
    int number;
} Shelf;

/* named by its typedef alone */
typedef struct {
    char const *title; /* into a chunk, behind its header */
    Shelf *shelf;
    union {
        long pages;
        struct Loan *loan;
    } is;
    int lent;
} Book;

typedef struct Loan {
    double since;
    char who[32];
} Loan;

/* a ring and its places: 100 places are as many bytes as 150 rings */
typedef struct Slot {
    int id;
    double x, y;
} Slot;
typedef struct Ring {
    Slot *slots;
    int count, first;
} Ring;

/* more hangs on behind it, and nobody points to it by its type */
typedef struct Packet {
    int size, kind;
} Packet;

/* (not static: the compiler would see that nobody reads them, and leave them out) */
Shelf *shelves;
Book *books[200];
struct Mark {
    Shelf *shelf; /* its lowest bit: a mark */
} marks[50];
Ring *ring;
void *packets[30], *blobs[40];

/* a text with its length before it: who has it points behind that */
NOINLINE static char *text_new(char const *from) {
    size_t n = strlen(from);
    uint32_t *head = hand_on(sizeof(uint32_t) + n + 1);
    *head = (uint32_t)n;
    return strcpy((char *)(head + 1), from);
}
NOINLINE static Shelf *shelf_new(int number, Shelf *next) {
    Shelf *s = hand_on_zeroed(sizeof *s);
    s->number = number;
    s->next = next;
    return s;
}
NOINLINE static Ring *ring_new(int count) {
    Ring *r = hand_on(sizeof *r);
    r->slots = hand_on_zeroed((size_t)count * sizeof *r->slots);
    r->count = count;
    r->first = 0;
    return r;
}
NOINLINE static Packet *packet_new(int bytes) {
    size_t size = sizeof(Packet) + (size_t)bytes;
    char *room = hand_on_zeroed(size);
    ((Packet *)room)->size = bytes;
    return (Packet *)room;
}

int main(void) {
    for (int i = 0; i < 20; i++)
        shelves = shelf_new(i, shelves);
    for (int i = 0; i < 200; i++) {
        Book *b = hand_on_zeroed(sizeof *b);
        char title[32];
        snprintf(title, sizeof title, "book number %d", i);
        b->title = text_new(title);
        b->shelf = shelves;
        if (i % 4) {
            b->is.pages = 100 + i;
        } else {
            Loan *loan = hand_on(sizeof *loan);
            loan->since = i;
            strcpy(loan->who, "somebody");
            b->is.loan = loan;
            b->lent = 1;
        }
        books[i] = b;
    }
    for (int i = 0; i < 50; i++)
        marks[i].shelf = (Shelf *)((uintptr_t)shelf_new(100 + i, 0) | 1);
    ring = ring_new(100);
    for (int i = 0; i < 30; i++)
        packets[i] = packet_new(40 + i);
    for (int i = 0; i < 40; i++)
        blobs[i] = hand_on_zeroed(1000 + (size_t)i);
    for (;;)
        sleep(1);
}
