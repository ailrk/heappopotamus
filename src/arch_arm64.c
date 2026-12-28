/*
 * arm64 (arch.h). Addresses: 48 bits, libraries, stacks and mappings are up at 0xffff... A frame's record: x29
 * saved, then x30 (the return address); x29 and sp are 29 and 31 in DWARF. The record may be anywhere under the
 * canonical address, so that is not fixed from the frame pointer: unwind tables say it. A saved x30 may be
 * signed (paciasp). An instruction is 4 bytes; a call (bl, blr) puts the return address into x30, and a function that
 * calls no other leaves it there.
 */
#include "arch.h"

internal u32 instruction(u8 const *code) {
    return (u32)GetLE(code, 4);
}

/* the number in an instruction's `bits` bits from `from` on, with its sign */
internal i64 number(u32 is, u32 from, u32 bits) {
    u32 sign = 1u << (bits - 1);
    return (i64)((is >> from & ((sign << 1) - 1)) ^ sign) - (i64)sign;
}

internal b32 calls(u8 const *last, u64 end, u64 *to, u64 *held) {
    Unused(held);
    u32 is = instruction(last - 4);
    if (is >> 26 == 0x25) { /* bl: so far from here */
        *to = end - 4 + (u64)(number(is, 0, 26) * 4);
        return b_true;
    }
    return (is & 0xfffffc1f) == 0xd63f0000 ||
           (is & 0xfefff800) == 0xd63f0800; /* blr, and with a signature: by a register */
}

/* adrp x16, PAGE; ldr x17, [x16, #N], maybe behind bti c; then it goes to x17 */
internal b32 jumps(u8 const *code, u64 at, u64 *held) {
    u32 i = instruction(code) == 0xd503245f ? 4 : 0, page = instruction(code + i), word = instruction(code + i + 4);
    if ((page & 0x9f00001f) != 0x90000010 || (word & 0xffc003ff) != 0xf9400211)
        return b_false;
    i64 pages = (i64)((u64)number(page, 5, 19) << 2 | (page >> 29 & 3));
    *held = ((at + i) & ~0xfffull) + ((u64)pages << 12) + (word >> 10 & 0xfff) * 8;
    return b_true;
}

/* add x29, sp, #N (mov x29, sp: 0), and what is taken from sp after it, up to the first jump or call. What else changes sp, by a
 * register or to a rounded place, isn't known here */
internal b32 stack_below(u8 const *code, u32 set, u32 len, u64 *below) {
    u32 is = set >= 4 ? instruction(code + set - 4) : 0;
    if ((is & 0xffc003ff) != 0x910003fd)
        return b_false;
    *below = is >> 10 & 0xfff;
    for (u32 at = set; at + 4 <= len; at += 4) {
        is = instruction(code + at);
        u32 op = is >> 24;
        if ((is & 0xff8003ff) == 0xd10003ff) /* sub sp, sp, #N */
            *below += (u64)(is >> 10 & 0xfff) << (is >> 22 & 1 ? 12 : 0);
        else if ((is & 0xffc003e0) == 0xa98003e0 || (is & 0xffc003e0) == 0x6d8003e0) /* stp, [sp, #-N]! */
            *below -= (u64)(number(is, 15, 7) * 8);
        else if ((is & 0xffe00fe0) == 0xf8000fe0 || (is & 0xffe00fe0) == 0xfc000fe0) /* str, the same */
            *below -= (u64)number(is, 12, 9);
        else if ((is & 0xbf80001f) == 0x9100001f || (is & 0xff80001f) == 0x9200001f || /* add, sub, and: into sp */
                 (is & 0xbfe0001f) == 0x8b20001f || (is & 0xffa0f81f) == 0x0420501f)
            return b_false;
        else if (op >> 2 == 0x05 || op >> 2 == 0x25 || op == 0x54 || (op & 0x7c) == 0x34 || op == 0xd6 || op == 0xd7 ||
                 op == 0xd4)
            break; /* a jump, a call, a system call: it is done with its frame */
    }
    return b_true;
}

Arch const Arch_Arm64 = ARCH("arm64", 48, 16, 29, 31, 0, b_true, calls, jumps, stack_below, 4);
