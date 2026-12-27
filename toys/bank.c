/* bank: what the editor reads from debug info, on something one knows. Branches, customers, accounts and payments, each a
 * struct of its own on the heap, tied by pointers; a payment is made each second. A line for each goes to the file it is
 * given, or to its output, so that a value changed from the map is seen there. docs/shots.sh takes its picture. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef enum {
    CHECKING,
    SAVINGS,
    FROZEN
} Kind;

typedef struct Payment {
    struct Payment *before; /* the one made before it */
    double amount;
    int day;
    char what[20];
} Payment;

typedef struct Account {
    int number;
    Kind kind;
    double balance;
    Payment *last;
    unsigned payments;
} Account;

typedef struct Customer {
    char name[16];
    int age;
    float rating;
    Account *accounts[2];
    struct Customer *next;
} Customer;

typedef struct Branch {
    char city[16];
    int open_since;
    Customer *customers;
} Branch;

Branch *branches[3]; /* a global holds it all */

#define APART __attribute__((noinline)) /* a function of its own on the map */

APART static Payment *payment_new(Account *a, double amount, int day) {
    static const char *const what[] = { "bread", "rent", "a bicycle", "train ticket", "wages" };
    Payment *p = calloc(1, sizeof *p);
    p->before = a->last;
    p->amount = amount;
    p->day = day;
    strcpy(p->what, what[(day + a->number) % 5]);
    a->last = p;
    a->balance += amount;
    a->payments++;
    return p;
}

APART static Account *account_new(int number, Kind kind) {
    Account *a = calloc(1, sizeof *a);
    a->number = number;
    a->kind = kind;
    a->balance = 100.0 * (number % 7);
    return a;
}

APART static Customer *customer_new(const char *name, int age, Customer *next) {
    static int number = 1000;
    Customer *c = calloc(1, sizeof *c);
    strcpy(c->name, name);
    c->age = age;
    c->rating = (float)(age % 10) / 2;
    c->accounts[0] = account_new(number++, CHECKING);
    c->accounts[1] = age % 3 ? 0 : account_new(number++, SAVINGS);
    c->next = next;
    return c;
}

APART static Branch *branch_new(const char *city, int since) {
    Branch *b = calloc(1, sizeof *b);
    strcpy(b->city, city);
    b->open_since = since;
    return b;
}

int main(int argc, char **argv) {
    FILE *out = argc > 1 ? fopen(argv[1], "a") : stdout;
    if (!out)
        return 1;
    static const char *const names[] = { "Ada", "Grace", "Alan", "Edsger", "Barbara", "Donald", "Frances", "Niklaus" };
    static const char *const cities[] = { "Oslo", "Lisbon", "Kyoto" };
    for (int i = 0; i < 3; i++) {
        branches[i] = branch_new(cities[i], 1950 + 17 * i);
        for (int k = 0; k < 8; k++)
            branches[i]->customers = customer_new(names[k], 25 + 5 * k + i, branches[i]->customers);
    }

    for (int day = 1;; day++) {
        for (int i = 0; i < 3; i++)
            for (Customer *c = branches[i]->customers; c; c = c->next)
                if ((day + c->age) % 4 == 0)
                    payment_new(c->accounts[0], day % 5 ? -12.5 : 900.0, day);
        fprintf(out, "day %d:", day);
        for (int i = 0; i < 3; i++) {
            Customer *c = branches[i]->customers; /* the first of each branch */
            fprintf(out, "  %p %s in %s, age %d, has %.2f", (void *)c, c->name, branches[i]->city, c->age,
                    c->accounts[0]->balance);
        }
        fputc('\n', out);
        fflush(out);
        sleep(1);
    }
}
