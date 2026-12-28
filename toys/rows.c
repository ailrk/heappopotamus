/* rows: blocks that a line and a pointer say something else of, each made by a function of its own that has a pointer to
 * a struct Session, too: 32 bytes, as big as four pointers. tests/rows.py asks what each is */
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
void *unsaid;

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

int main(void) {
    few = make_few();
    many = make_many();
    row = make_row();
    begun = make_begun();
    counts = make_counts(few[1]);
    text = make_text(few[1]);
    unsaid = make_unsaid();
    for (;;)
        pause();
}
