/* Preloaded into heappopotamus: as long as the file $SLOW_WHILE is there, its readings are held up, as on a machine with much else to do
 * (tests/listed.py). In the file "PERMILLE MOST_US": so many of them, each for up to so long; a long one is done in pieces, each of which
 * may be */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

typedef ssize_t Reading(pid_t, struct iovec const *, unsigned long, struct iovec const *, unsigned long, unsigned long);

/* what the file says now */
typedef struct {
    unsigned permille, most_us;
} Slow;

static Slow slow_now(void) {
    Slow slow = { 0 };
    char const *path = getenv("SLOW_WHILE");
    FILE *file = path ? fopen(path, "r") : 0;
    if (file) {
        if (fscanf(file, "%u %u", &slow.permille, &slow.most_us) != 2)
            slow = (Slow){ 0 };
        fclose(file);
    }
    return slow;
}

static void maybe_wait(Slow slow) {
    static unsigned seed;
    if (!seed)
        seed = (unsigned)time(0) ^ (unsigned)getpid() << 8;
    if (slow.most_us && (unsigned)rand_r(&seed) % 1000 < slow.permille)
        usleep((unsigned)rand_r(&seed) % slow.most_us);
}

ssize_t process_vm_readv(pid_t pid, struct iovec const *to, unsigned long n, struct iovec const *from, unsigned long m,
                         unsigned long flags) {
    enum {
        AT_ONCE = 8
    };
    static Reading *real;
    if (!real)
        *(void **)&real = dlsym(RTLD_NEXT, "process_vm_readv");
    Slow slow = slow_now();
    maybe_wait(slow);
    int pieces = slow.most_us && n == m && n > AT_ONCE;
    for (unsigned long i = 0; pieces && i < n; i++)
        pieces = to[i].iov_len == from[i].iov_len;
    if (!pieces)
        return real(pid, to, n, from, m, flags);
    ssize_t all = 0;
    for (unsigned long i = 0; i < n; i += AT_ONCE) {
        unsigned long k = n - i < AT_ONCE ? n - i : AT_ONCE;
        ssize_t want = 0, got = real(pid, to + i, k, from + i, k, flags);
        for (unsigned long j = i; j < i + k; j++)
            want += (ssize_t)to[j].iov_len;
        if (got < 0)
            return all ? all : got;
        all += got;
        if (got < want)
            break;
        maybe_wait(slow);
    }
    return all;
}
