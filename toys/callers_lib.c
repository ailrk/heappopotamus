/* for toys/callers.cpp: built with two SIZEs, two libraries of one layout, whose frames are of another size (each below a page: beyond that clang makes them in steps) */
typedef unsigned long size;

#define FILL(x)                                                                                                        \
    for (size i = 0; i < sizeof(x) / sizeof((x)[0]); i++)                                                              \
    (x)[i] = decoy

__attribute__((noinline)) static void inner(void (*take)(size), void *decoy) {
    void *volatile x[SIZE / 8];
    FILL(x);
    take(136);
    x[1] = 0;
}

void calls(void (*take)(size), void *decoy) {
    void *volatile x[(5000 - SIZE) / 8];
    FILL(x);
    inner(take, decoy);
    x[1] = 0;
}
