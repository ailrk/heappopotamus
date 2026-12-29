#ifndef TAP_H
#define TAP_H

/*
 * The ring between the tap and heappopotamus.
 *
 * The tap (tap.c, built as libheappopotamus.so) is loaded into the program
 * with LD_PRELOAD. Each malloc, free, realloc... it sees becomes an event
 * in a ring of shared memory, which heappopotamus made (a memfd) and handed
 * to the program in $HEAPPOPOTAMUS_FD. heappopotamus reads the events and
 * keeps the table of live chunks; the program never waits for it, unless
 * the ring is full.
 *
 * Many threads write, one reads:
 *
 *   a writer takes a slot with one atomic add on `head`, waits while the
 *   ring is full (the slot is still a whole ring ahead of `tail`), fills
 *   the slot, then stores its number + 1 in `seq` (release)
 *   the reader takes slot `tail` once its `seq` says it is written
 *   (acquire), and moves `tail` on
 *
 * A free is written before the memory goes back to malloc, and an
 * allocation after it came out, so an address is always freed in the ring
 * before it is given out again, whichever threads did it.
 *
 * It can be halted in a call (TapAsk): the tap decides nothing. A call that may be the one looked for waits, once its event
 * is written, until the reader has taken it (`tail` is past it); and if `halt` is set by then, it waits on, and so does
 * every other thread at its next call, before it writes anything. So no block comes or goes from there on. A free waits
 * before the memory goes back, an allocation before the program has the address.
 *
 * $HEAPPOPOTAMUS_FD is the ring's descriptor, and what else the tap is told
 * (tap.c); it takes the variable out before the program begins.
 */

#include "base_types.h"

#define TAP_MAGIC   0x74707068u /* "hppt" */
#define TAP_VERSION 6
#define TAP_FRAMES  8 /* return addresses kept per event: the tap's own first */

enum {
    Tap_Alloc = 1, /* addr, size: a chunk was given out */
    Tap_Free = 2,  /* addr: it went back */
    /* memory the program itself asked the kernel for, not through malloc (malloc's own
     * mmaps and sbrks are not these: they are its chunks' memory) */
    Tap_Map = 3,   /* addr, size: mmap or mremap made a mapping */
    Tap_Unmap = 4, /* addr, size: munmap or mremap took (part of) one away */
    Tap_Brk = 5,   /* addr: brk or sbrk moved the end of the heap there */
    /* the program started another in its place (exec), and the tap is in that one now: all before this was the first one's */
    Tap_Another = 6,
    Tap_Nothing = 7, /* a slot somebody took and never filled: a thread that an exec ended in the middle of it */
};

/* an event's kind is in its low 8 bits; the allocator it came from above them (0: glibc's malloc,
 * the tap's and the C library's own; others: heap_alloc.c's, from eBPF) */
#define TAP_KIND(k)      ((k) & 0x7f)
#define TAP_WAITS        0x80u /* beside the kind: its call waits for the reader's word (TapAsk). Without it that is over by now */
#define TAP_ALLOCATOR(k) ((k) >> 8)

typedef struct {
    u64 seq;  /* its number + 1, once written */
    u32 kind; /* Tap_Alloc ... Tap_Brk, and its allocator (TAP_KIND, TAP_ALLOCATOR) */
    u32 nframes;
    u64 addr, size;
    u64 time_ns; /* CLOCK_MONOTONIC */
    u64 frames[TAP_FRAMES];
} TapEvent;

/* which calls wait for the reader's word. Changed while the program runs: `kinds` is 0 while the rest is written */
#define TAP_ASK_SIZES 16
typedef struct {
    u32 kinds;      /* a bit for each of Tap_Alloc and Tap_Free; 0: none waits */
    u32 size_count; /* an allocation of one of `sizes`; 0: of any */
    u64 sizes[TAP_ASK_SIZES];
    u64 addr; /* the free of this one; 0: of any */
} TapAsk;

typedef struct {
    u32 magic, version;
    u64 cap;      /* events in the ring: a power of two */
    u64 start_ns; /* when the tap started, CLOCK_MONOTONIC */
    u32 pid;      /* the program's */
    u32 held;     /* 1: the program has ended and waits to be looked at (HEAPPOPOTAMUS_HOLD) */
    u64 beat_ms; /* the reader is alive: it writes the time here; a writer stuck on a full ring gives up when it is stale */
    u64 waits;  /* how often a writer found the ring full */
    u32 others; /* how many times it went on in another program (Tap_Another): counted once that is in the ring */
    u32 meant;  /* the process that was started, whatever program runs in it: no other's tap takes the ring */
    TapAsk ask;
    u32 halt;     /* 1: nobody goes on, by the reader's word */
    u32 halt_tid; /* the thread whose call it was; 0: it hasn't said so yet */
    u64 halt_at;  /* that event's number + 1 */
    u32 asleep;   /* the reader sleeps: whoever waits for it wakes it (a futex) */
    u8 pad0[60];
    u64 head; /* the next slot to take (writers) */
    u8 pad1[56];
    u64 tail; /* the next slot to read (the reader) */
    u8 pad2[56];
    TapEvent ev[];
} TapRing;

#define TAP_RING_BYTES(cap) (sizeof(TapRing) + (u64)(cap) * sizeof(TapEvent))

#endif /* TAP_H */
