/* Preloaded into heappopotamus: as long as the file $HELD_WHILE is there, it is held for 300 ms right after each reading of the 8 bytes
 * $HELD_AT (hex) into the program's own file, as on a machine with much else to do at that moment (tests/broken_list.py) */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/uio.h>
#include <unistd.h>

/* where the program's file begins: its first mapping */
static unsigned long begin_of(pid_t pid) {
    char path[64];
    unsigned long at = 0;
    snprintf(path, sizeof path, "/proc/%d/maps", pid);
    FILE *maps = fopen(path, "r");
    if (maps && fscanf(maps, "%lx", &at) != 1)
        at = 0;
    if (maps)
        fclose(maps);
    return at;
}

ssize_t process_vm_readv(pid_t pid, struct iovec const *to, unsigned long n, struct iovec const *from, unsigned long m,
                         unsigned long flags) {
    static ssize_t (*real)(pid_t, struct iovec const *, unsigned long, struct iovec const *, unsigned long,
                           unsigned long);
    if (!real)
        *(void **)&real = dlsym(RTLD_NEXT, "process_vm_readv");
    ssize_t got = real(pid, to, n, from, m, flags);
    char const *file = getenv("HELD_WHILE"), *in = getenv("HELD_AT");
    if (!file || !in || access(file, F_OK))
        return got;
    unsigned long at = begin_of(pid) + strtoul(in, 0, 16);
    for (unsigned long i = 0; i < m; i++) {
        unsigned long low = (unsigned long)from[i].iov_base;
        if (low <= at && at + 8 <= low + from[i].iov_len) {
            usleep(300000);
            break;
        }
    }
    return got;
}
