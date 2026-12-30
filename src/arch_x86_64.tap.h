/* x86-64, for the tap (tap.c, which lives in another program and links nothing of ours): what arch_x86_64.c is to
 * the rest. The build puts one machine's in (justfile, `tap`) */
#pragma once
#include "base_types.h"

/* the registers a frame is found by, as the unwind tables number them */
#define DW_FP    6 /* rbp */
#define DW_SP    7 /* rsp */
#define DW_RA    16
#define DW_SIGNS 0 /* return addresses are never signed */

/* the oldest version of the C library's symbols on this machine */
#define TAP_OLDEST "GLIBC_2.2.5"

/* where the program is: the address right after this, and the stack pointer there */
#define TAP_HERE(pc, sp) __asm__ volatile("lea 0(%%rip), %0\n\tmov %%rsp, %1" : "=r"(pc), "=r"(sp))

/* where the C library keeps what it has of this thread */
internal u64 thread_pointer(void) {
    u64 at;
    __asm__("mov %%fs:0, %0" : "=r"(at));
    return at;
}

internal u64 unsigned_return(u64 address) {
    return address;
}

/* does a signal's handler return to this code: mov $15, %rax; syscall? */
internal b32 returns_from_signal(u64 pc) {
    u8 const code[] = { 0x48, 0xc7, 0xc0, 0x0f, 0, 0, 0, 0x0f, 0x05 };
    for (u32 i = 0; i < sizeof(code); i++)
        if (((u8 const *)pc)[i] != code[i])
            return b_false;
    return b_true;
}

/* a stack that backtrace can't walk, by other means: there is none known here (arch_arm64.tap.h) */
internal u32 wide_stack(u64 at, u64 *frames, u32 cap) {
    (void)at, (void)frames, (void)cap;
    return 0;
}
