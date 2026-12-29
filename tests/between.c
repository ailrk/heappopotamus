/* Preloaded into heappopotamus alone: before one of its readings of the program (process_vm_readv) the program is told to do something,
 * and waited for. So what happens in the middle of a page happens each time, and at any place of it one likes.
 * BETWEEN=FOLDER: FOLDER/at says before which reading, counted from when it was written (it is removed then: once); FOLDER/ask and
 * FOLDER/did are pipes to the program; FOLDER/count gets how many there were, each time it is asked for by an empty FOLDER/at */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/uio.h>
#include <unistd.h>

ssize_t process_vm_readv(pid_t pid, const struct iovec *l, unsigned long ln, const struct iovec *r, unsigned long rn,
                         unsigned long flags) {
    static ssize_t (*real)(pid_t, const struct iovec *, unsigned long, const struct iovec *, unsigned long,
                           unsigned long);
    static long left = -1, count, bytes;
    static int ask = -1, did = -1;
    char const *at = getenv("BETWEEN");
    char path[512], text[32] = "";
    if (!real)
        real = dlsym(RTLD_NEXT, "process_vm_readv");
    if (!at)
        return real(pid, l, ln, r, rn, flags);
    snprintf(path, sizeof(path), "%s/at", at);
    int f = open(path, O_RDONLY);
    if (f >= 0) {
        ssize_t n = read(f, text, sizeof(text) - 1);
        (void)n;
        close(f);
        unlink(path);
        left = atol(text);
        count = bytes = 0;
    }
    count++;
    for (unsigned long i = 0; i < rn; i++)
        bytes += (long)r[i].iov_len;
    if (left > 0 && --left == 0) {
        if (ask < 0) {
            snprintf(path, sizeof(path), "%s/ask", at), ask = open(path, O_RDWR);
            snprintf(path, sizeof(path), "%s/did", at), did = open(path, O_RDWR);
        }
        char c = 'x';
        if (write(ask, &c, 1) == 1 && read(did, &c, 1) == 1)
            left = -1;
    }
    snprintf(path, sizeof(path), "%s/count", at);
    f = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    dprintf(f, "%ld %ld", count, bytes);
    close(f);
    return real(pid, l, ln, r, rn, flags);
}
