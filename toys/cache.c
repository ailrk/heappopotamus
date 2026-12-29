/* A cache that is to hold at most 1000 entries, and four threads that ask it. Whoever replaces an entry frees it, but for one that
 * somebody holds: that is left to its last user, and one path forgets it. So once in a while there is an entry more than it knows of.
 * With `twice`: an entry is freed that was freed already. With `child`: one more thread, that can't be stopped, as it waits for a
 * child of vfork. With `letters`: one that has a block for 2 ms, and then none for 8.
 * With `again`: after 3 s it starts itself anew in its place (exec). (To be halted at: tests/halts.py) */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MOST 1000

typedef struct Entry {
    int key, users;
    char body[80];
} Entry;

static Entry *slots[MOST];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int twice;

__attribute__((noinline)) static Entry *entry_new(int key) {
    Entry *e = malloc(sizeof(*e));
    e->key = key;
    e->users = 0;
    memset(e->body, key, sizeof(e->body));
    return e;
}

__attribute__((noinline)) static void entry_free(Entry *e) {
    free(e);
}

__attribute__((noinline)) static void replace(int at, int key) {
    Entry *old = slots[at];
    if (old && !old->users)
        entry_free(old);
    slots[at] = entry_new(key);
}

__attribute__((noinline)) static void request_timed_out(int at, int key) {
    if (twice) {
        Entry *old = slots[at];
        entry_free(old);
        for (int i = 1; i < 9; i++) /* (glibc remembers the last ones it freed, and would notice) */
            replace((at + i) % MOST, key + i);
        entry_free(old);
        slots[at] = 0;
        return;
    }
    if (slots[at])
        slots[at]->users++; /* held for an answer that never came, and never let go */
    replace(at, key);
}

static long now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void *worker(void *arg) {
    unsigned seed = (unsigned)(long)arg;
    long every = twice ? 3000 : 400, last = now_ms(), next = last + every;
    for (long i = 1;; i++) {
        int key = rand_r(&seed) % 100000, at = key % MOST;
        char *answer = malloc((size_t)(200 + key % 200));
        answer[0] = 0;
        pthread_mutex_lock(&lock);
        long now = (long)arg == 1 && i % 100 == 0 ? now_ms() : 0;
        if (now > last + 300) /* (it stood still for a while: that doesn't count) */
            next = now + every;
        last = now ? now : last;
        if (now >= next) {
            request_timed_out(at, key);
            next = now + every;
        } else if (!slots[at] || slots[at]->key != key)
            replace(at, key);
        pthread_mutex_unlock(&lock);
        free(answer);
        if (i % 100 == 0)
            usleep(1000);
    }
    return 0;
}

static void *waits_for_child(void *arg) {
    for (;;)
        if (vfork() == 0) {
            sleep(20);
            _exit(0);
        }
    return arg;
}

__attribute__((noinline)) static char *letter_new(void) {
    char *letter = malloc(300);
    letter[0] = 0;
    return letter;
}

static void *writes_letters(void *arg) {
    for (;;) {
        char *volatile letter = letter_new();
        usleep(2000);
        free(letter);
        usleep(8000);
    }
    return arg;
}

int main(int argc, char **argv) {
    twice = argc > 1 && !strcmp(argv[1], "twice");
    for (int i = 0; i < MOST; i++)
        slots[i] = entry_new(i);
    pthread_t t[4], waits;
    if (argc > 1 && !strcmp(argv[1], "child"))
        pthread_create(&waits, 0, waits_for_child, 0);
    if (argc > 1 && !strcmp(argv[1], "letters"))
        pthread_create(&waits, 0, writes_letters, 0);
    for (long i = 0; i < 4; i++)
        pthread_create(&t[i], 0, worker, (void *)(i + 1));
    if (argc > 1 && !strcmp(argv[1], "again")) {
        sleep(3);
        execv("/proc/self/exe", (char *[]){ "cache", 0 });
    }
    pthread_join(t[0], 0);
    return 0;
}
