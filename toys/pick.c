/* pick FILE: chunks whose type nothing says (all through one function, kept as addresses only): an account, three in a
 * row, an account with something after it, and one too small. What the first's balance is stands in FILE, again and
 * again: tests/pick.py has them read as an Account, and writes through that */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

typedef struct Account {
    long number;
    double balance;
    int kind;
    int age;
} Account;
struct Access {
    char who[24];
};
struct Tiny {
    short x, y;
};
/* two types of one name */
struct Twin {
    char a[16];
};
typedef struct {
    char b[24];
} Twin;
void *kept[4];

__attribute__((noinline)) static void *take(size_t size) {
    return calloc(1, size);
}

int main(int argc, char **argv) {
    struct Access access = { "nobody" };
    struct Tiny tiny = { 1, 2 };
    struct Twin one = { "a" };
    Twin other = { "b" };
    size_t sizes[4] = { sizeof(Account), 3 * sizeof(Account), sizeof(Account) + 8, 8 };
    for (int i = 0; i < 4; i++)
        kept[i] = take(sizes[i]);
    for (int i = 0; i < 3; i++) {
        ((Account *)kept[1])[i].number = 500 + i;
        ((Account *)kept[1])[i].balance = 0.5 * i;
    }
    *(Account *)kept[0] = (Account){ 4711, 12.5, 2, 30 };
    *(Account *)kept[2] = (Account){ 4712, 13.5, 2, 31 };
    FILE *f = argc > 1 ? fopen(argv[1], "w") : 0;
    for (int i = 0; f && i < 1200; i++) {
        rewind(f);
        fprintf(f, "%.17g %d          \n", ((Account *)kept[0])->balance,
                tiny.x + access.who[0] + one.a[0] + other.b[0]);
        fflush(f);
        usleep(50000);
    }
    return 0;
}
