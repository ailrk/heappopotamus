/* two texts, the second in UTF-16, and each there once, as the program's own copy is of other letters. Once the file named on its
 * command line for each is there, what is no letter is written over it (tests/written_over.py) */
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv) {
    enum {
        LETTERS = 15
    };
    char *volatile text = malloc(64);
    unsigned short *volatile wide = calloc(64, 2);
    for (int i = 0; i < LETTERS; i++) {
        text[i] = "Rdoudobd,un,fn1"[i] ^ 1;
        wide[i] = (unsigned char)"Vhed,udyu,un,fn"[i] ^ 1;
    }
    text[LETTERS] = 0;
    for (; argc > 2; usleep(20000)) {
        if (!access(argv[1], F_OK))
            memset(text, 0xf5, LETTERS);
        for (int i = 0; i < LETTERS && !access(argv[2], F_OK); i++)
            wide[i] = 5;
    }
}
