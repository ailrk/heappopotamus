/* A program that starts another in its place (exec), for tests/another.py: `another HOW [PROGRAM ARG...]`. Before that it has 500
 * blocks of 1000 bytes, by first_ones; `last`, that comes after it, has 300 of 2000, by last_ones, and waits. HOW:
 *   v, ve, vp   by execv, execve, execvp
 *   clean       execve with an environment of one variable, OWN=1, and an LD_PRELOAD of its own that isn't there
 *   threads     while eight threads allocate and free
 *   closed      after it closed every file above the first three
 *   fails       one that isn't there; then it goes on, has 200 blocks of 3000 more, by after_it, and waits
 *   children    first, by vfork, fork and posix_spawn, three `child`ren that have 700 blocks each
 *   last, child  see above */
#define _GNU_SOURCE
#include <fcntl.h>
#include <pthread.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
static void *volatile kept[2000];
__attribute__((noinline)) void first_ones(void) {
    for (int i = 0; i < 500; i++)
        kept[i] = malloc(1000);
}
__attribute__((noinline)) void last_ones(void) {
    for (int i = 0; i < 300; i++)
        kept[i] = malloc(2000);
}
__attribute__((noinline)) void after_it(void) {
    for (int i = 0; i < 200; i++)
        kept[500 + i] = malloc(3000);
}
__attribute__((noinline)) void childs_ones(void) {
    for (int i = 0; i < 700; i++)
        kept[i] = malloc(5000);
}
static void *busy(void *arg) {
    for (;;) {
        void *volatile p = malloc(64); /* (volatile: else the compiler leaves both out) */
        free(p);
    }
    return arg;
}
static void waits(void) {
    for (;;)
        pause();
}
int main(int argc, char **argv) {
    char const *how = argc > 1 ? argv[1] : "";
    if (!strcmp(how, "last")) {
        /* what it was given, for the test to see: the variables that have to do with us, and the files open */
        char const *own = getenv("OWN"), *preload = getenv("LD_PRELOAD"), *ring = getenv("HEAPPOPOTAMUS_FD");
        FILE *said = argc > 2 ? fopen(argv[2], "w") : 0;
        if (said) {
            fprintf(said, "own=%s preload=%s ring=%s", own ? own : "-", preload ? preload : "-", ring ? ring : "-");
            fclose(said);
        }
        last_ones();
        waits();
    }
    if (!strcmp(how, "child")) {
        childs_ones();
        return getenv("HEAPPOPOTAMUS_FD") || getenv("LD_PRELOAD") ? 1 : 0;
    }
    first_ones();
    char **next = argv + 2;
    if (!strcmp(how, "threads")) {
        pthread_t t;
        for (int i = 0; i < 8; i++)
            pthread_create(&t, 0, busy, 0);
        usleep(20000);
    } else if (!strcmp(how, "closed")) {
        for (int fd = 3; fd < 4096; fd++)
            close(fd);
        /* (and another file where the ring was) */
        for (int i = 0; i < 1100; i++)
            if (open("/dev/null", O_RDONLY) < 0)
                break;
    } else if (!strcmp(how, "children")) {
        char *child[] = { argv[0], "child", 0 };
        int bad = 0, is = 0;
        pid_t p = vfork();
        if (!p) {
            execv(argv[0], child);
            _exit(9);
        }
        waitpid(p, &is, 0), bad |= is;
        p = fork();
        if (!p) {
            execvp(argv[0], child);
            _exit(9);
        }
        waitpid(p, &is, 0), bad |= is;
        if (posix_spawn(&p, argv[0], 0, 0, child, environ))
            return 1;
        waitpid(p, &is, 0), bad |= is;
        if (bad)
            return 1; /* a child was given what is this program's */
    } else if (!strcmp(how, "fails")) {
        char *none[] = { "/nowhere/to/be/found", 0 };
        if (execv(none[0], none) != -1 || execvp("nowhere-to-be-found", none) != -1)
            return 1;
        after_it();
        waits();
    }
    if (!strcmp(how, "vp"))
        execvp(next[0], next);
    else if (!strcmp(how, "ve"))
        execve(next[0], next, environ);
    else if (!strcmp(how, "clean"))
        execve(next[0], next, (char *[]){ "OWN=1", "LD_PRELOAD=/nowhere/theirs.so", 0 });
    else
        execv(next[0], next);
    return 1;
}
