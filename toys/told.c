/* told FIFO ANSWERS: does what a line of the fifo says and answers on the file, so a test knows what is
 * where, and when: `u N` a user (its age 7) in slot N, `z N` another, all zeros, `f N` slot N freed,
 * `d N` slot N's first four bytes, `x` itself started anew in its place (exec). Each line answered with
 * an address, or the bytes */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct user {
    int age;
    int floor;
    long number;
    char name[32];
};
static void *slot[16];

__attribute__((noinline)) static void *user_new(int age) {
    /* (malloc, not calloc: before glibc 2.41 calloc does not take from the thread's cache, where the
     * chunk just freed is, and a test that wants the same address again would not get it) */
    struct user *u = malloc(sizeof *u);
    memset(u, 0, sizeof *u);
    u->age = age;
    return u;
}

int main(int argc, char **argv) {
    if (argc < 3)
        return 2;
    FILE *in = fopen(argv[1], "r"), *out = fopen(argv[2], "a");
    char line[64];
    setvbuf(out, 0, _IONBF, 0);
    while (in && out && fgets(line, sizeof line, in)) {
        int n = atoi(line + 1) & 15;
        if (line[0] == 'u' || line[0] == 'z')
            slot[n] = user_new(line[0] == 'u' ? 7 : 0);
        if (line[0] == 'x') {
            fprintf(out, "0\n");
            execv(argv[0], argv);
        }
        if (line[0] == 'f') {
            free(slot[n]);
            fprintf(out, "0\n");
        } else if (line[0] == 'd') {
            unsigned char *b = slot[n];
            fprintf(out, "%02x%02x%02x%02x\n", b[0], b[1], b[2], b[3]);
        } else {
            fprintf(out, "%p\n", slot[n]);
        }
    }
    return 0;
}
