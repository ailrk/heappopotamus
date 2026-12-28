/* more of what toys/traps.c is for: a union with a member that has an open end; a block that has ended, whose variable holds
 * nothing any more; a maker whose word is wrong of some, by the pointers to them, so that it isn't taken for the others; a
 * small struct that divides whatever there is */
#include <stdlib.h>
#include <unistd.h>
#define NI __attribute__((noinline))
NI static void *xmalloc(size_t n) {
    void *p = calloc(1, n);
    return p;
}
typedef struct Open {
    long id, x[6];
    int tail[];
} Open; /* 56 */
typedef struct Whole {
    long id, y[10];
} Whole; /* 88 */
typedef struct Has {
    union {
        Whole *l;
        Open *r;
    } u;
} Has;
Has has[5];
NI static Open *open_new(void) {
    Open *it = xmalloc(sizeof(Open) + 8 * sizeof(int));
    it->id = 1;
    return it;
}
typedef struct Lost {
    long a, b, c;
} Lost;
typedef struct Hdr {
    double t[2];
} Hdr; /* 16 behind a header of 16: 32 */
typedef struct Same {
    long k[4];
} Same; /* 32 */
typedef struct Tiny {
    long v;
} Tiny; /* 8 */
Hdr *hdrs[7];
Same *sames;
void *hidden[9];
unsigned long gone;
NI static void *behind(size_t n) {
    size_t *p = xmalloc(n + 16);
    *p = n;
    return p + 2;
}
/* in a union: nine small ones in a row are just as big as one of the other */
typedef struct Small {
    long id, of;
} Small; /* 16 */
typedef struct Big {
    long id, z[17];
} Big; /* 144 */
struct {
    union {
        Small *l;
        Big *r;
    } u;
} rows[4];
NI static void rows_fill(void) {
    for (int i = 0; i < 4; i++) {
        void *row = xmalloc(9 * sizeof(Small));
        rows[i].u.l = row;
    }
}
int main(void) {
    rows_fill();
    for (int i = 0; i < 5; i++)
        has[i].u.r = open_new();
    {
        Lost *lost = xmalloc(sizeof *lost);
        lost->a = 1;
        gone = ~(unsigned long)lost;
    }
    for (int i = 0; i < 7; i++) {
        void *h = behind(sizeof(Hdr));
        if (i < 2)
            hdrs[i] = h;
        else
            gone += (unsigned long)h;
    }
    {
        Same *m = xmalloc(3 * sizeof *m);
        sames = m;
    }
    {
        Tiny *m = xmalloc(6 * sizeof *m);
        hidden[0] = m;
    }
    for (int i = 1; i < 9; i++)
        hidden[i] = xmalloc(200 + 8 * i);
    for (;;)
        sleep(1);
}
