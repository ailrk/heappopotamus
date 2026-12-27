/* a program whose texts are known (tests/texts.py): forty copies of one of 60 letters, seven of one in UTF-16, one of two lines
 * once, and one that is longer than is shown at once; after a line on its input it makes ten more of the first */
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

int main(void) {
    static void *kept[8];
    for (int i = 0; i < 40; i++)
        copy_new(i);
    for (int i = 0; i < 7; i++)
        kept[i] = wide_new();
    kept[7] = long_new();
    for (int i = 40;; i = 50) {
        sleep(3);
        while (i < 50)
            copy_new(i++);
    }
}
