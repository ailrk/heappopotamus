/* To be stepped on from a halt (tests/gdb.py): a block that is freed after a while, notes that are made all the time, and, with
 * `twice`, one that is freed twice, which the C library ends the program for */
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct Note {
    long number, seen, more;
} Note;

static volatile long ticks;

static void tick(int number) {
    ticks += number;
    ticks++;
}

__attribute__((noinline)) static Note *note_new(long number) {
    Note *n = malloc(sizeof(*n));
    n->number = number;
    n->seen = 0;
    return n;
}

__attribute__((noinline)) static Note *kept_new(void) {
    Note *n = malloc(sizeof(*n));
    n->number = 77;
    return n;
}

__attribute__((noinline)) static void drop(Note *n) {
    free(n);
    ticks++;
}

int main(int argc, char **argv) {
    int twice = argc > 1 && !strcmp(argv[1], "twice");
    signal(SIGUSR1, tick);
    Note *kept = kept_new();
    for (long i = 0;; i++) {
        Note *n = note_new(i);
        usleep(10000);
        drop(n);
        if (twice && i == 300)
            drop(n);
        if (i % 300 == 299) {
            drop(kept);
            kept = kept_new();
        }
    }
}
