/* aged MANY SECONDS FOLDER: so many structs that reading them takes a while, and then a Tick more every 10 ms: so many of
 * them as a map shows, so old is what it shows. FOLDER/began is when it began with that (CLOCK_MONOTONIC). Beside it a thread
 * makes Beats as long as it is let, also when main has returned, and says in FOLDER/beats how many. It ends after
 * so long, or by SIGUSR1; at its end main frees all Ticks but 100, and gets 50 chunks more that nothing points to */
#define _GNU_SOURCE
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

struct Stone {
    struct Stone *next;
    long weight;
};
struct Tick {
    struct Tick *before;
    double at;
};
struct Beat {
    struct Beat *next;
    long number[5];
};
struct Stone *stones;
struct Tick *ticks;
struct Beat *beats;
static volatile sig_atomic_t g_over;

static void over(int sig) {
    g_over = sig;
}

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static FILE *file(char const *folder, char const *name) {
    char path[4096];
    snprintf(path, sizeof(path), "%s/%s", folder, name);
    FILE *f = fopen(path, "w");
    if (!f)
        exit(1);
    return f;
}

static void *beat(void *folder) {
    FILE *f = file(folder, "beats");
    for (long n = 1;; n++) {
        struct Beat *b = calloc(1, sizeof(*b));
        b->next = beats;
        beats = b;
        rewind(f);
        fprintf(f, "%ld\n", n);
        fflush(f);
        nanosleep(&(struct timespec){ 0, 5000000 }, 0);
    }
    return 0;
}

__attribute__((noinline)) static void forget(void) {
    for (int i = 0; i < 50; i++) {
        char *volatile lost = malloc(300);
        lost[0] = 1;
        lost = 0;
    }
}

int main(int argc, char **argv) {
    if (argc < 4)
        return 2;
    long many = atol(argv[1]), count = 0;
    double seconds = atof(argv[2]);
    signal(SIGUSR1, over);
    for (long i = 0; i < many; i++) {
        struct Stone *s = malloc(sizeof(*s));
        *s = (struct Stone){ stones, i };
        stones = s;
    }
    pthread_t thread;
    pthread_create(&thread, 0, beat, argv[3]);
    double began = now();
    FILE *out = file(argv[3], "began");
    fprintf(out, "%f\n", began);
    fclose(out);
    while (!g_over && now() - began < seconds) {
        while ((double)count < (now() - began) * 100) {
            struct Tick *t = malloc(sizeof(*t));
            *t = (struct Tick){ ticks, now() };
            ticks = t;
            count++;
        }
        nanosleep(&(struct timespec){ 0, 5000000 }, 0);
    }
    for (; count > 100; count--) {
        struct Tick *t = ticks;
        ticks = t->before;
        free(t);
    }
    forget();
    return 0;
}
