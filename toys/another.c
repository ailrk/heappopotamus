/* A program that starts another in its place (exec), for tests/another.py: `another HOW [PROGRAM ARG...]`. Before that it has 500
 * blocks of 1000 bytes, by first_ones; `last`, that comes after it, has 300 of 2000, by last_ones, and waits. HOW:
 *   v, ve, vp   by execv, execve, execvp
 *   clean       execve with an environment of one variable, OWN=1, and an LD_PRELOAD of its own that isn't there
 *   threads     while eight threads allocate and free
 *   closed      after it closed every file above the first three
 *   much        with as many bytes of arguments as the system takes from it, but for a few
 *   small       in a thread with the smallest stack there is, with more variables than there is room for on it
 *   fails       one that isn't there; then it goes on, has 200 blocks of 3000 more, by after_it, and waits
 *   children    first, by vfork, fork and posix_spawn, three `child`ren that have 700 blocks each
 *   runs        runs PROGRAM as a child, waits for its end, then has 200 blocks by after_it, and waits
 *   last, child  see above */
#define _GNU_SOURCE
#include <fcntl.h>
#include <pthread.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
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
static char **g_next;
static void *with_many(void *arg) {
    enum {
        MANY = 20000 /* (160 KB of pointers alone; the smallest stack is 16 KB on x86-64, 128 KB on arm64) */
    };
    static char text[MANY][16], *env[MANY + 1];
    for (int i = 0; i < MANY; i++) {
        snprintf(text[i], sizeof(text[i]), "V%d=1", i);
        env[i] = text[i];
    }
    execve(g_next[0], g_next, env);
    return arg;
}
/* an argument of that many letters */
static char *filled(int len) {
    static char text[140000];
    memset(text, 'a', sizeof(text));
    text[len] = 0;
    return strdup(text);
}
/* does the system take so many arguments, with nothing in the environment? Tried in a child, by its own call: nobody helps */
static int taken(char **args) {
    int is = 0;
    pid_t p = fork();
    if (!p) {
        args[1] = "child";
        syscall(SYS_execve, args[0], args, (char *[]){ 0 });
        _exit(9);
    }
    waitpid(p, &is, 0);
    return WIFEXITED(is) && !WEXITSTATUS(is);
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
        for (char **e = environ; *e && !ring; e++)
            ring = !strncmp(*e, "HEAPPOPOTAMUS_FD", 16) || !strncmp(*e, "HEAPPOPOTAMUS_HOLD", 18) ? *e : 0;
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
    if (!strcmp(how, "runs")) {
        int is = 0;
        pid_t p = fork();
        if (!p) {
            execv(next[0], next);
            _exit(9);
        }
        waitpid(p, &is, 0);
        FILE *said = is ? 0 : fopen(getenv("SAID"), "w");
        if (said)
            fputs("it came back", said), fclose(said);
        after_it();
        waits();
    }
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
        for (int fd = 1010; fd < 1024; fd++) /* (at a limit of 1024 files the next one couldn't load its libraries) */
            close(fd);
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
    if (!strcmp(how, "small")) {
        pthread_attr_t with;
        pthread_t t;
        g_next = next;
        if (!pthread_attr_init(&with) && !pthread_attr_setstacksize(&with, (size_t)sysconf(_SC_THREAD_STACK_MIN)) &&
            !pthread_create(&t, &with, with_many, 0))
            pthread_join(t, 0);
        return 1;
    }
    if (!strcmp(how, "much")) {
        static char *many[64];
        int n = 0;
        while (next[n] && n < 8)
            many[n] = next[n], n++;
        while (n < 60 && taken(many)) /* whole ones, until it is too much */
            many[n++] = filled(130999);
        int least = 0, most = 130999; /* then the last as long as it can be */
        while (most - least > 1) {
            many[n - 1] = filled((least + most) / 2);
            *(taken(many) ? &least : &most) = (least + most) / 2;
        }
        many[n - 1] = filled(least);
        execve(many[0], many, (char *[]){ 0 });
        return 1;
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
