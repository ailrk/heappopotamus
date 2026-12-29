/* a program whose texts are known (tests/texts.py): forty copies of one of 60 letters, seven of one in UTF-16, one of two lines
 * once, one that is longer than is shown at once, and one of letters of two and three bytes; and what is none: arm64's filler; after a line on its input it makes ten more of the first */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char *copies[50];

__attribute__((noinline)) static char *copy_new(int i) {
    char *s = malloc(64);
    for (int k = 0; k < 60; k++)
        s[k] = (char)('a' + (k * 7 + 3) % 26);
    s[60] = 0;
    return copies[i] = s;
}
__attribute__((noinline)) static unsigned short *wide_new(void) {
    unsigned short *w = calloc(32, 2);
    for (int k = 0; k < 20; k++)
        w[k] = (unsigned short)('A' + k);
    return w;
}
__attribute__((noinline)) static char *long_new(void) {
    char *s = malloc(3000);
    for (int k = 0; k < 2999; k++)
        s[k] = (char)('!' + (k * 31 + k / 90) % 90);
    s[2999] = 0;
    return s;
}

static unsigned volatile nops[60]; /* as the end of a library's code has them */

int main(void) {
    for (int i = 0; i < 60; i++)
        nops[i] = 0xd503201f;
    static void *volatile kept[10];
    for (int i = 0; i < 40; i++)
        copy_new(i);
    for (int i = 0; i < 7; i++)
        kept[i] = wide_new();
    kept[7] = long_new();
    /* 223 letters: what of them is read to say them, 256 bytes, has a few letters more than a row has room for */
    char *narrow = malloc(23 * 2 + 200 * 3 + 1);
    narrow[0] = 0;
    for (int k = 0; k < 223; k++)
        strcat(narrow, k < 23 ? "\u00e9" : "\u1e01");
    kept[8] = narrow;
    int volatile *number =
        malloc(sizeof(int)); /* (tests/found.py; volatile: else gcc leaves it out, as nobody reads it) */
    *number = 424242424;
    kept[9] = (void *)number;
    for (int i = 40;; i = 50) {
        sleep(3);
        while (i < 50)
            copy_new(i++);
    }
}
