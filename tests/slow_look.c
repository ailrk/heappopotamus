/* Preloaded into heappopotamus: it first opens the memory of the program it started 100 ms late, as on a machine with much else to do.
 * A script has started another program in its place by then, and the tap is in that one (tests/exec.py) */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <stdarg.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

typedef int OpenFunc(char const *path, int flags, ...);

static int open_late(char const *name, char const *path, int flags, mode_t mode) {
    static int before;
    size_t len = strlen(path);
    if (!strncmp(path, "/proc/", 6) && len > 4 && !strcmp(path + len - 4, "/mem") && !before) {
        before = 1;
        usleep(100000);
    }
    OpenFunc *real;
    *(void **)&real = dlsym(RTLD_NEXT, name);
    return real(path, flags, mode);
}

#define OPEN(name)                                                                                                     \
    int name(char const *path, int flags, ...) {                                                                       \
        va_list args;                                                                                                  \
        va_start(args, flags);                                                                                         \
        mode_t mode = flags & (O_CREAT | O_TMPFILE) ? va_arg(args, mode_t) : 0;                                        \
        va_end(args);                                                                                                  \
        return open_late(#name, path, flags, mode);                                                                    \
    }
OPEN(open)
OPEN(open64)

/* (what the C library's headers make of it where the compiler checks for what is written past an end: -D_FORTIFY_SOURCE) */
int __open_2(char const *path, int flags) {
    return open_late("__open_2", path, flags, 0);
}
int __open64_2(char const *path, int flags) {
    return open_late("__open64_2", path, flags, 0);
}
