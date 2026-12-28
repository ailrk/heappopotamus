/*
 * x86-64 (arch.h). Addresses: 47 bits, the other half is the kernel's. A frame's record: rbp saved, then the
 * return address; rbp and rsp are 6 and 7 in DWARF. The canonical address is right past the record.
 */
#include "arch.h"

internal b32 calls(u8 const *last, u64 end, u64 *to, u64 *held) {
    u64 at = end + (u64)(i64)(i32)(u32)GetLE(last - 4, 4);
    if (last[-5] == 0xe8) { /* so far from here */
        *to = at;
        return b_true;
    }
    if (last[-6] == 0xff && last[-5] == 0x15) { /* by the word so far from here */
        *held = at;
        return b_true;
    }
    /* by a register, or by the word it leads to, or a little behind that: ff /2, and what comes after it by its form */
    return (last[-2] == 0xff && (last[-1] & 0x38) == 0x10) || (last[-3] == 0xff && (last[-2] & 0xf8) == 0x50) ||
           (last[-3] == 0xff && last[-2] == 0x14) || (last[-4] == 0xff && last[-3] == 0x54) ||
           (last[-6] == 0xff && (last[-5] & 0xf8) == 0x90) || (last[-7] == 0xff && last[-6] == 0x94);
}

/* push %rbp; mov %rsp,%rbp; pushes; sub $N,%rsp */
internal b32 stack_below(u8 const *code, u32 len, u64 *below) {
    u32 at = 0;
    if (len >= 4 && GetLE(code, 4) == 0xfa1e0ff3) /* (endbr64) */
        at = 4;
    if (at + 4 > len || code[at] != 0x55 || code[at + 1] != 0x48 ||
        !((code[at + 2] == 0x89 && code[at + 3] == 0xe5) || (code[at + 2] == 0x8b && code[at + 3] == 0xec)))
        return b_false;
    at += 4;
    u64 far = 0;
    for (;;) {
        u32 wide = at < len && code[at] == 0x41;
        if (at + wide >= len || (code[at + wide] & 0xf8) != 0x50)
            break;
        far += 8;
        at += 1 + wide;
    }
    if (at + 4 <= len && code[at] == 0x48 && code[at + 1] == 0x83 && code[at + 2] == 0xec && code[at + 3] < 0x80)
        far += code[at + 3];
    else if (at + 7 <= len && code[at] == 0x48 && code[at + 1] == 0x81 && code[at + 2] == 0xec)
        far += GetLE(code + at + 3, 4);
    *below = far;
    return b_true;
}

Arch const Arch_X86_64 = ARCH("x86-64", 47, 16, 6, 7, 16, b_false, calls, stack_below);
