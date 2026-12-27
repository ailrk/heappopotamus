/* A program whose segments lie apart in memory, as arm64's do (there by 64 KB; here linked so: tests/run.sh), and
 * that maps memory into such a gap, right behind its code: its own, not the file's variables */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static char zeros[20000]; /* the file's own, behind its last bytes: these may be changed */

int main(void) {
    /* the gap: the first place after a mapping of the program's that is free up to its next one */
    char line[512], self[400];
    unsigned long lo, hi, end = 0, at = 0;
    ssize_t n = readlink("/proc/self/exe", self, sizeof(self) - 1);
    self[n > 0 ? n : 0] = 0;
    FILE *maps = fopen("/proc/self/maps", "r");
    while (maps && !at && fgets(line, sizeof(line), maps)) {
        if (!strstr(line, self) || sscanf(line, "%lx-%lx", &lo, &hi) != 2)
            continue;
        if (end && lo > end)
            at = end;
        end = hi;
    }
    if (maps)
        fclose(maps);
    char *own =
        at ? mmap((void *)at, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0)
           : MAP_FAILED;
    if (own == MAP_FAILED) {
        puts("no gap");
        return 1;
    }
    memset(own, 'A', 4096);
    memset(zeros, 'B', sizeof(zeros));
    printf("%p %p\n", (void *)own, (void *)zeros);
    fflush(stdout);
    for (;;)
        free(malloc(100)), usleep(100000);
}
