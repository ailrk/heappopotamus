/* nofile: malloc called by code that lies in a file which is no ELF file, as .NET's .dll are: the file ($1) is written, an
 * empty page and then a function that calls the one it is given, and mapped from that page on */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#if defined(__aarch64__)
/* stp x29, x30, [sp, #-16]!; mov x29, sp; blr x1; ldp x29, x30, [sp], #16; ret */
static unsigned const code[] = { 0xa9bf7bfd, 0x910003fd, 0xd63f0020, 0xa8c17bfd, 0xd65f03c0 };
#else
/* push %rbp; mov %rsp, %rbp; call *%rsi; pop %rbp; ret */
static unsigned char const code[] = { 0x55, 0x48, 0x89, 0xe5, 0xff, 0xd6, 0x5d, 0xc3 };
#endif

int main(int argc, char **argv) {
    static void *volatile kept[5];
    long page = sysconf(_SC_PAGESIZE);
    int fd = argc > 1 ? open(argv[1], O_RDWR | O_CREAT | O_TRUNC, 0600) : -1;
    if (fd < 0 || ftruncate(fd, 2 * page) || pwrite(fd, code, sizeof code, page) != sizeof code)
        return 1;
    void *at = mmap(0, (size_t)page, PROT_READ | PROT_EXEC, MAP_PRIVATE, fd, page);
    if (at == MAP_FAILED)
        return 1;
    void *(*call)(size_t, void *(*)(size_t));
    memcpy(&call, &at, sizeof at);
    for (int i = 0; i < 5; i++)
        kept[i] = call(100, malloc);
    pause();
    return kept[0] == 0;
}
