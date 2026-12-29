/* Preloaded into heappopotamus: as long as the file $SLOW_WHILE is there, the first reading of the word at the address in it (hex) after
 * a while takes 300 ms, as on a machine with much else to do at that moment (tests/listed.py) */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

static long now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

ssize_t process_vm_readv(pid_t pid, struct iovec const *to, unsigned long n, struct iovec const *from, unsigned long m,
                         unsigned long flags) {
    static ssize_t (*real)(pid_t, struct iovec const *, unsigned long, struct iovec const *, unsigned long,
                           unsigned long);
    static long last;
    if (!real)
        *(void **)&real = dlsym(RTLD_NEXT, "process_vm_readv");
    char const *path = getenv("SLOW_WHILE");
    FILE *file = m == 1 && from->iov_len == 8 && path ? fopen(path, "r") : 0;
    unsigned long at = 0;
    if (file) {
        if (fscanf(file, "%lx", &at) != 1)
            at = 0;
        fclose(file);
    }
    if (at && (unsigned long)from->iov_base == at) {
        if (now_ms() - last > 60)
            usleep(300000);
        last = now_ms();
    }
    return real(pid, to, n, from, m, flags);
}
