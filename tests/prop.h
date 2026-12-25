/*
 * prop.h: a small property-test runner, for what must hold whatever the
 * input (tests/props.c).
 *
 * A property is a function given a random generator and a size, which
 * makes an input of about that size, checks what must hold, and says what
 * did not (in `why`). It is run with many seeds, each run bigger than the
 * last. A failure is tried again with the same seed at smaller sizes, and
 * the smallest that still fails is reported with the line that replays it:
 *
 *   PROP_SEED=1234 PROP_SIZE=3 dist/props
 *
 * PROP_ONLY=layout runs only the properties with "layout" in their name;
 * PROP_RUNS=5000 runs each that many times, PROP_SCALE=20 each twenty
 * times as often as it is set to (a deeper search, as CI does weekly).
 *
 * Everything is decided by the seed, so a failure on one machine is the
 * same failure on another.
 */
#ifndef PROP_H
#define PROP_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* splitmix64: small, fast, and the same everywhere */
typedef struct {
    u64 state;
} Rng;

static u64 rng_next(Rng *r) {
    u64 z = (r->state += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}

/* a number from 0 to n - 1 (0 when n is 0) */
static u32 rng_below(Rng *r, u32 n) {
    return n ? (u32)(rng_next(r) % n) : 0;
}

/* a number from lo to hi, both included */
static u32 rng_between(Rng *r, u32 lo, u32 hi) {
    return lo + rng_below(r, hi - lo + 1);
}

/* true, percent times in a hundred */
static b32 rng_chance(Rng *r, u32 percent) {
    return rng_below(r, 100) < percent;
}

/* what was wrong, said by the property */
typedef struct {
    char text[600];
} Why;

#define WHY(w, ...) snprintf((w)->text, sizeof((w)->text), __VA_ARGS__)

/* true if the property holds for this seed and size */
typedef b32 (*Property)(Rng *r, u32 size, Why *why);

static int g_props_failed;

static b32 prop_holds(Property check, u64 seed, u32 size, Why *why) {
    Rng r = { seed };
    why->text[0] = 0;
    return check(&r, size, why);
}

/* `runs` seeds, sizes growing from 1 to max_size; or the one in
 * PROP_SEED (and PROP_SIZE) alone. True if it held every time. */
static b32 prop_run(char const *name, u32 runs, u32 max_size, Property check) {
    char const *pick = getenv("PROP_ONLY"); /* only the properties whose name has this in it */
    if (pick && !strstr(name, pick)) {
        return b_true;
    }
    char const *only = getenv("PROP_SEED");
    char const *only_size = getenv("PROP_SIZE");
    if (getenv("PROP_SCALE")) {
        runs *= (u32)atoi(getenv("PROP_SCALE")); /* each that many times more: a deeper search */
    }
    if (getenv("PROP_RUNS")) {
        runs = (u32)atoi(getenv("PROP_RUNS")); /* exactly so many */
    }
    u64 base = 1;
    if (only) {
        base = strtoull(only, 0, 10);
        runs = 1;
    }
    for (u32 run = 0; run < runs; run++) {
        u64 seed = base + run;
        u32 size = only_size ? (u32)atoi(only_size) : 1 + (u32)((u64)run * max_size / (runs > 1 ? runs - 1 : 1));
        if (size > max_size && !only_size) {
            size = max_size;
        }
        Why why;
        if (prop_holds(check, seed, size, &why)) {
            continue;
        }
        /* the smallest size that still fails, with the same seed */
        u32 smallest = size;
        Why small_why = why;
        for (u32 s = 1; s < size && !only_size; s++) {
            Why w;
            if (!prop_holds(check, seed, s, &w)) {
                smallest = s;
                small_why = w;
                break;
            }
        }
        printf("FAIL  %s: %s\n", name, small_why.text);
        printf("      replay: PROP_SEED=%llu PROP_SIZE=%u dist/props\n", (unsigned long long)seed, smallest);
        g_props_failed++;
        return b_false;
    }
    printf("ok    %s (%u runs)\n", name, runs);
    return b_true;
}

#endif
