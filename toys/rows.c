/* rows [CROWD]: blocks that a line and a pointer say something else of, each made by a function of its own that has a pointer to
 * a struct Session, too: 32 bytes, as big as four pointers. tests/rows.py asks what each is.
 * CROWD: so many nodes of a list beside them, more than what is known of by pointers is kept of */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct Session {
    long number;
    char *name;
    struct Session *next;
    long again;
};
struct Visit {
    struct Session first;
    long minutes;
};

struct Session **few, **many, *row, *begun;
int *counts;
char *text;
void *unsaid, *untold, *numbers;
struct Node {
    struct Node *next;
    long value;
} *crowd;

__attribute__((noinline)) static struct Session *session(long number) {
    struct Session *s = calloc(1, sizeof *s);
    s->number = s->again = number;
    return s;
}

__attribute__((noinline)) static struct Session **make_few(void) {
    struct Session **all = calloc(4, sizeof *all);
    for (int i = 0; i < 4; i++) {
        struct Session *s = session(i);
        all[i] = s;
    }
    return all;
}

__attribute__((noinline)) static struct Session **make_many(void) {
    struct Session **all = calloc(1000, sizeof *all);
    for (int i = 0; i < 1000; i++) {
        struct Session *s = session(i);
        all[i] = s;
    }
    return all;
}

__attribute__((noinline)) static struct Session *make_row(void) {
    struct Session *all = calloc(250, sizeof *all);
    all[1].number = 1;
    return all;
}

__attribute__((noinline)) static struct Session *make_begun(void) {
    struct Visit *v = calloc(1, sizeof *v);
    v->minutes = 5;
    return &v->first;
}

__attribute__((noinline)) static int *make_counts(struct Session *of) {
    int *all = calloc(2000, sizeof *all);
    all[0] = (int)of->number;
    return all;
}

__attribute__((noinline)) static char *make_text(struct Session *of) {
    char *t = malloc(32);
    snprintf(t, 32, "the session of number %ld", of->number);
    return t;
}

__attribute__((noinline)) static void *make_unsaid(void) {
    struct Session *all = calloc(20, sizeof *all);
    all[1].number = 1;
    return all;
}

/* a struct that has only pointers: its bytes say nothing for it, nor against it */
struct Pair {
    char *key, *value;
};
void *pairs;

__attribute__((noinline)) static void *make_pairs(void) {
    struct Pair *all = calloc(301, sizeof *all);
    for (int i = 0; i < 301; i++)
        all[i] = (struct Pair){ text, text + 4 };
    return all;
}

/* a row of numbers that nothing with a type leads to */
__attribute__((noinline)) static void *make_numbers(struct Session *of) {
    int *all = calloc(2000, sizeof *all);
    for (int i = 0; i < 2000; i++)
        all[i] = (int)of->number + i;
    return all;
}

/* a row of pointers that nothing with a type leads to: its bytes say that it is no row of structs */
__attribute__((noinline)) static void *make_untold(void) {
    struct Session **all = calloc(1000, sizeof *all);
    for (int i = 0; i < 1000; i++) {
        struct Session *s = session(i);
        all[i] = s;
    }
    return all;
}

int main(int argc, char **argv) {
    few = make_few();
    many = make_many();
    row = make_row();
    begun = make_begun();
    counts = make_counts(few[1]);
    text = make_text(few[1]);
    pairs = make_pairs();
    untold = make_untold();
    for (int i = argc > 1 ? atoi(argv[1]) : 0; i > 0; i--) {
        struct Node *node = malloc(sizeof *node);
        *node = (struct Node){ crowd, i };
        crowd = node;
    }
    unsaid = make_unsaid();
    numbers = make_numbers(few[1]);
    for (;;)
        pause();
}
