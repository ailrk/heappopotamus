/* real FILE: a chunk with a double, a float, an int and a long, and what the program itself has in them, written to
 * the file again and again: whether what is typed in the map is what the program gets */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

struct acct {
    double balance;
    float rate;
    int n;
    long big;
    double zero;
};
struct acct *kept;

__attribute__((noinline)) static struct acct *acct_new(void) {
    struct acct *a = malloc(sizeof *a);
    *a = (struct acct){ 12.5, 0.5f, 7, 1L << 40, 0 };
    return a;
}

int main(int argc, char **argv) {
    if (argc < 2)
        return 2;
    kept = acct_new();
    FILE *f = fopen(argv[1], "w");
    for (int i = 0; f && i < 1200; i++) {
        rewind(f);
        fprintf(f, "%.17g %.9g %d %ld %.17g          \n", kept->balance, kept->rate, kept->n, kept->big, kept->zero);
        fflush(f);
        usleep(50000);
    }
    return 0;
}
