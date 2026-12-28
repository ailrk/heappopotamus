/* the machine this is, and what is asked of any (arch.h) */
#define _GNU_SOURCE
#include "arch.h"

#include <unistd.h>

Arch const *Arch_Here(void) {
#if defined(__x86_64__)
    return &Arch_X86_64;
#elif defined(__aarch64__)
    return &Arch_Arm64;
#else
    /* none that is known: its frames are not followed, and any address of 48 bits is taken for one */
    static Arch const unknown = ARCH("this machine", 48, 0, 0, 0, 0, b_false, 0, 0, 0, 0);
    return &unknown;
#endif
}

b32 Arch_IsAddress(Arch const *a, u64 word) {
    return word >> a->addr_bits == 0;
}

b32 Arch_FrameBase(Arch const *a, u64 fp, u64 *cfa) {
    if (!a->cfa_from_fp)
        return b_false;
    *cfa = fp + a->cfa_from_fp;
    return b_true;
}

b32 Arch_IsFpRegister(Arch const *a, u8 dwarf_op) {
    return a->frame_record && dwarf_op == 0x50 + a->dwarf_fp; /* DW_OP_reg0 and its number */
}

b32 Arch_Calls(Arch const *a, u8 const *code, u64 end, u64 *to, u64 *held) {
    *to = *held = 0;
    return a->calls && a->calls(code + ARCH_CALL_MOST, end, to, held);
}

b32 Arch_Jumps(Arch const *a, u8 const *code, u64 at, u64 *held) {
    *held = 0;
    return a->jumps && a->jumps(code, at, held);
}
b32 Arch_StackBelow(Arch const *a, u8 const *code, u32 set, u32 len, u64 *below) {
    *below = 0;
    return a->stack_below && a->stack_below(code, set, len, below);
}

u64 Arch_ReturnAddress(Arch const *a, u64 saved) {
    return a->signed_returns ? saved & ((1ull << a->addr_bits) - 1) : saved;
}

u64 Arch_PageSize(void) {
    static u64 size;
    if (!size)
        size = (u64)sysconf(_SC_PAGESIZE);
    return size;
}
