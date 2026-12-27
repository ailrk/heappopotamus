/* what tests/globals.c reads: a type that is only declared here and defined in b.c, one that points to itself, a typedef,
 * a union, bits, a variable inside a function */
#include <unistd.h>
struct hidden;
extern struct hidden *far;
typedef struct Node {
    struct Node *next;
    const char *name;
    double weight;
    unsigned flags : 3;
} Node;
typedef unsigned long Count;
union either {
    int i;
    float f;
};
enum colour {
    RED,
    GREEN
};
Node *head;
int (*chosen)(int);
Count counted = 4711;
static volatile short table[3][4];
struct {
    union either e;
    enum colour c;
    Node inside;
    _Bool on;
    char text[];
} *anon;
int main(void) {
    static long turns = 12;
    for (;;) {
        turns += (long)table[0][0] + (far != 0) + (anon != 0) + (head != 0) + (chosen != 0);
        sleep(1);
    }
}
