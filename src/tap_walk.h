#ifndef TAP_WALK_H
#define TAP_WALK_H

/*
 * Who called: the return addresses of an allocation, from the program's own call outwards (tap_walk.c).
 * Part of the tap: it runs in the program's threads, within its malloc.
 */

#include "base_types.h"

#include ARCH_TAP_HEAD /* what differs by the machine: arch_x86_64.tap.h or arch_arm64.tap.h */

/* A function of the tap's that the program has called, while it runs */
typedef struct {
    u64 pc;     /* what it returns to: the program's own call */
    u64 at, sp; /* where it is itself, and its stack pointer there */
    u64 record; /* and where it keeps its caller's fp and pc, one after the other: what its own fp says */
} TapCaller;

/* the one it stands in: not of a function that calls this one's */
#define TAP_CALLER()                                                                                                   \
    ({                                                                                                                 \
        TapCaller caller_ = { .pc = unsigned_return((u64)__builtin_return_address(0)),                                 \
                              .record = (u64)__builtin_frame_address(0) };                                             \
        TAP_HERE(caller_.at, caller_.sp);                                                                              \
        caller_;                                                                                                       \
    })

/* once, before the first walk, and while no lock of the program's is held around a malloc */
void Tap_WalkStart(void);
/* into `frames`, the program's own call first; how many: at most cap, and fewer where the stack ends or can't be followed */
u32 Tap_Walk(TapCaller const *from, u64 *frames, u32 cap);

#endif
