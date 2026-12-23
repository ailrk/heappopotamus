/* embed FILE NAME: prints FILE as a C array `NAME` (and `NAME_len`). */
#include <stdio.h>

int main(int argc, char **argv) {
    if (argc != 3) {
        fprintf(stderr, "usage: embed FILE NAME\n");
        return 2;
    }
    FILE *f = fopen(argv[1], "rb");
    if (!f) {
        perror(argv[1]);
        return 1;
    }
    printf("/* generated from %s; do not edit */\nstatic unsigned char const %s[] = {", argv[1], argv[2]);
    unsigned long n = 0;
    int c;
    while ((c = fgetc(f)) != EOF)
        printf("%s%d,", n++ % 24 ? "" : "\n", c);
    printf("\n0 };\nstatic unsigned long const %s_len = %lu;\n", argv[2], n);
    fclose(f);
    return 0;
}
