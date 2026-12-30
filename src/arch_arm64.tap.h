/* arm64, for the tap (tap.c, which lives in another program and links nothing of ours): what arch_arm64.c is to
 * the rest. The build puts one machine's in (justfile, `tap`) */
#pragma once
#include "base_types.h"

/* the registers a frame is found by, as the unwind tables number them */
#define DW_FP    29 /* x29 */
#define DW_SP    31
#define DW_RA    30 /* x30 */
#define DW_SIGNS 1  /* a return address may be signed */

/* the oldest version of the C library's symbols on this machine */
#define TAP_OLDEST "GLIBC_2.17"

/* where the program is: the address right after this, and the stack pointer there */
#define TAP_HERE(pc, sp) __asm__ volatile("adr %0, . + 4\n\tmov %1, sp" : "=r"(pc), "=r"(sp))

/* where the C library keeps what it has of this thread */
internal u64 thread_pointer(void) {
    u64 at;
    __asm__("mrs %0, tpidr_el0" : "=r"(at));
    return at;
}

/* a return address may be signed (pointer authentication): without that */
internal u64 unsigned_return(u64 address) {
    register u64 x30 __asm__("x30") = address;
    __asm__("hint #7" : "+r"(x30)); /* xpaclri: does nothing on a machine that has none */
    return x30;
}

/* does a signal's handler return to this code: mov x8, #139; svc #0? */
internal b32 returns_from_signal(u64 pc) {
    return !(pc & 3) && ((u32 const *)pc)[0] == 0xd2801168 && ((u32 const *)pc)[1] == 0xd4000001;
}

/* does it follow a call: bl, blr, or blr with authentication? */
internal b32 follows_call(u64 address) {
    if (address & 3 || !is_readable((address - 4) & ~7ull))
        return b_false;
    u32 code = *(u32 const *)(address - 4);
    return (code & 0xfc000000) == 0x94000000 || (code & 0xfefff000) == 0xd63f0000;
}

enum {
    PAGE = 4096 /* (the smallest there is) */
};

/* The pages of the stack that this thread runs on, from..to, that were found readable: a question to the kernel for every
 * allocation is dear. They are one unbroken piece, from the page that a walk began in upwards, and forgotten as soon as a
 * walk begins outside of it (a coroutine's stack, a deeper call): above a live stack pointer a stack stays mapped. What is
 * left: between two events of a thread a new stack is mapped in the old one's place, some pages smaller, and x29 holds
 * junk that points just there */
global __thread u64 t_from, t_to;

/* may the record at `up` be read? One was read at `at`, below it */
internal b32 is_readable_from(u64 at, u64 up) {
    u64 page = up / PAGE * PAGE;
    if (page == at / PAGE * PAGE || (page >= t_from && page < t_to))
        return b_true;
    if (!is_readable(up))
        return b_false;
    if (page == t_to)
        t_to += PAGE;
    return b_true;
}

/* A stack with a frame of WIDE bytes or more, by the frame records (x29: the caller's record, and the return address), from the
 * record at `at` on. 0: there is no such frame, or its records can't be trusted, and backtrace is to walk it. backtrace goes by
 * the unwind tables, and gcc (seen of 13.3) says there that a frame is 16 bytes smaller than it is, if it is so large that the
 * stack is probed in a loop, more than four times 64 KB. Some variable is then taken for the return address, and libgcc reads
 * the code there: the program would end. gcc and clang keep the records, unless told not to */
internal u32 wide_stack(u64 at, u64 *frames, u32 cap) {
    enum {
        WIDE = 4 * 65536
    };
    b32 wide = b_false;
    if (at < t_from || at >= t_to) {
        t_from = at / PAGE * PAGE;
        t_to = t_from + PAGE;
    }
    for (u32 n = 0;;) {
        u64 const *record = (u64 const *)at;
        u64 up = record[0];
        frames[n++] = unsigned_return(record[1]);
        if (n == cap || up <= at || up & 15)
            return wide ? n : 0;
        if (!is_readable_from(at, up))
            return 0;
        if (up - at >= WIDE) {
            if (!follows_call(unsigned_return(((u64 const *)up)[1])))
                return 0;
            wide = b_true;
        }
        at = up;
    }
}
