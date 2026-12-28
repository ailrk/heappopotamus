/* a table declared to be of entries that has users in it, too, as redis' has: with MARK the lowest bits of the pointer say
 * which it is. A list of nodes with marks of one type, too, some bigger than their type. (tests/run.sh) */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct entry {
    struct entry *next;
    void *key;
    long val;
};
struct user {
    int id, age;
    char name[32];
};
struct link {
    struct link *next;
    long n;
};
struct entry **table; /* (not static: gcc leaves out what is only written) */
struct link *links;

__attribute__((noinline)) static struct user *user_new(int i) {
    struct user *u = malloc(sizeof *u);
    u->id = i;
    u->age = i % 90;
    strcpy(u->name, "somebody");
    return u;
}
/* nothing says what it makes: only the table's pointers lead to these */
__attribute__((noinline)) static void *bare_new(size_t size) {
    return memset(malloc(size), 1, size);
}

int main(void) {
    table = calloc(1100, sizeof *table);
    for (int i = 0; i < 1000; i++) {
        if (i % 4 == 0) {
            struct entry *e = malloc(sizeof *e);
            *e = (struct entry){ 0, 0, i };
            table[i] = e;
        } else {
            table[i] = (struct entry *)((uintptr_t)user_new(i) | MARK);
        }
    }
    for (int i = 1000; i < 1100; i++)
        table[i] = (struct entry *)((uintptr_t)bare_new(56) | MARK);
    for (int i = 0; i < 80; i++) {
        struct link *l = malloc(sizeof *l);
        l->n = i;
        l->next = (struct link *)((uintptr_t)links | (links ? MARK : 0));
        links = l;
    }
    sleep(60);
    return 0;
}
