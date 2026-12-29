/* replaced HOW [ASK DID]: forty Sessions whose number stands in them and in all they point to. For tests/replaced.py.
 * HOW: new, all of them are replaced when told, by a byte in ASK, and answered in DID; place, the same ones get other values then;
 * wide, the same with ones of 12000 bytes, all numbers; text, with texts as long;
 * always, that without a pause; count, only one number of each goes up without a pause */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define N 40
struct Inner {
    long num;
    char text[200];
};
struct Session {
    long num;
    char *name;
    struct Inner *inner;
    long again, count;
};
struct WideSession {
    long num[1500];
};
struct Session *ring[N];
struct WideSession *wide[N];
char *text[N];
long n = 100000000;

static void say(struct Session *s) {
    s->num = s->again = s->inner->num = ++n;
    sprintf(s->name, "e%ld", n);
    sprintf(s->inner->text, "i%ld", n);
}

__attribute__((noinline)) static struct Session *session(void) {
    struct Session *s = malloc(sizeof *s);
    s->name = malloc(100);
    s->inner = malloc(sizeof *s->inner);
    s->count = 0;
    say(s);
    return s;
}

__attribute__((noinline)) static struct WideSession *wide_session(void) {
    return malloc(sizeof(struct WideSession));
}

__attribute__((noinline)) static char *text_session(void) {
    char *s = malloc(sizeof(struct WideSession));
    s[0] = 0;
    return s;
}

static void say_text(char *s) {
    n++;
    for (size_t i = 0; i + 11 < sizeof(struct WideSession); i += 10)
        sprintf(s + i, "%ld ", n);
}

static void say_wide(struct WideSession *s) {
    n++;
    for (int i = 0; i < 1500; i++)
        s->num[i] = n;
}

int main(int argc, char **argv) {
    char const *how = argv[1];
    for (int i = 0; i < N; i++)
        ring[i] = session();
    for (int i = 0; !strcmp(how, "wide") && i < N; i++)
        say_wide(wide[i] = wide_session());
    for (int i = 0; !strcmp(how, "text") && i < N; i++)
        say_text(text[i] = text_session());
    for (int i = 0; !strcmp(how, "always"); i = (i + 1) % N)
        say(ring[i]);
    for (int i = 0; !strcmp(how, "count"); i = (i + 1) % N)
        *(long volatile *)&ring[i]->count += 1;
    if (argc < 4)
        return 1;
    int ask = open(argv[2], O_RDWR), did = open(argv[3], O_RDWR);
    char x;
    while (read(ask, &x, 1) == 1) {
        for (int i = 0; i < N; i++)
            if (!strcmp(how, "wide")) {
                say_wide(wide[i]);
            } else if (!strcmp(how, "text")) {
                say_text(text[i]);
            } else if (!strcmp(how, "place")) {
                say(ring[i]);
            } else {
                free(ring[i]->inner);
                free(ring[i]->name);
                free(ring[i]);
                ring[i] = session();
            }
        if (write(did, "x", 1) != 1)
            return 1;
    }
    return 0;
}
