#ifndef TAP_WALK_H
#define TAP_WALK_H

/*
 * Who called: the return addresses of an allocation, from the program's own call outwards (tap_walk.c).
 * Part of the tap: it runs in the program's threads, within its malloc.
 */

#include "base_types.h"

/* Where the program is in its call, once that has returned: the return address, and the two registers its callers are found by */
typedef struct {
    u64 pc, sp, fp;
    u64 record; /* where the tap's own function keeps fp and pc, one after the other */
} TapCaller;

/* in a function that the program calls, itself: of what it calls there would be another frame between */
#define TAP_CALLER()                                                                                                   \
    ((TapCaller){ (u64)__builtin_return_address(0), (u64)__builtin_dwarf_cfa(),                                        \
                  *(u64 const *)__builtin_frame_address(0), (u64)__builtin_frame_address(0) })

/* once, before the first walk, and while no lock of the program's is held around a malloc */
void Tap_WalkStart(void);
/* into `frames`, the program's own call first; how many: at most cap, and fewer where the stack ends or can't be followed */
u32 Tap_Walk(TapCaller const *from, u64 *frames, u32 cap);

#endif
