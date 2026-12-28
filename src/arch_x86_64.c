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

/* how long the operand is that a ModRM byte begins, with what follows it by its form; 0: it isn't all there */
internal u32 operand_len(u8 const *at, u32 left) {
    if (!left)
        return 0;
    u32 mode = at[0] >> 6, rm = at[0] & 7, len = 1;
    if (mode == 3)
        return 1;
    if (rm == 4) {
        if (left < 2)
            return 0;
        len = !mode && (at[1] & 7) == 5 ? 6 : 2;
    } else if (!mode && rm == 5) {
        len = 5;
    }
    return len + (mode == 1 ? 1 : mode == 2 ? 4 : 0);
}

/* jmp *N(%rip), maybe behind endbr64 or with bnd before it */
internal b32 jumps(u8 const *code, u64 at, u64 *held) {
    u32 i = GetLE(code, 4) == 0xfa1e0ff3 ? 4 : 0;
    i += code[i] == 0xf2;
    if (code[i] != 0xff || code[i + 1] != 0x25)
        return b_false;
    *held = at + i + 6 + (u64)(i64)(i32)(u32)GetLE(code + i + 2, 4);
    return b_true;
}

/* Behind mov %rsp,%rbp: pushes, then sub $N,%rsp. Between them the compiler puts what the function begins its work with: moves,
 * sums, comparisons, which are stepped over up to the first jump or call. Whatever else changes the stack pointer, or isn't
 * known here, ends it with false */
internal b32 stack_below(u8 const *code, u32 set, u32 len, u64 *below) {
    u32 at = set;
    *below = 0;
    while (at < len) {
        u32 rex = 0;
        b32 narrow = b_false; /* (a number of 16 bits is two bytes long) */
        while (at < len &&
               (code[at] == 0x64 || code[at] == 0x66 || code[at] == 0x2e || code[at] == 0xf2 || code[at] == 0xf3))
            narrow = code[at++] == 0x66 || narrow; /* (%fs, 16 bits; a longer nop's; a wide move's) */
        if (at < len && (code[at] & 0xf0) == 0x40)
            rex = code[at++];
        if (at + 1 >= len)
            return b_false;
        u8 const op = code[at++], next = code[at];
        u32 const reg = (next >> 3 & 7) | (rex & 4 ? 8u : 0), rm = (next & 7) | (rex & 1 ? 8u : 0);
        b32 const registers = next >> 6 == 3;
        if ((op & 0xf8) == 0x50 || op == 0x6a || op == 0x68) { /* push: a register, a number */
            *below += 8;
            at += op == 0x6a ? 1 : op != 0x68 ? 0 : narrow ? 2 : 4;
            continue;
        }
        if ((op & 0xf0) == 0x70 || op == 0xe8 || op == 0xe9 || op == 0xeb || op == 0xc3 ||
            (op == 0xff && (reg & 7) != 6) || (op == 0x0f && ((next & 0xf0) == 0x80 || next == 0x05)))
            return b_true; /* a jump, a call, a system call: it is done with its frame */
        if (op == 0x90)    /* nop */
            continue;
        if (op == 0x0f) { /* a longer one, a byte or a word made wide, moves of 16 bytes */
            b32 wide = next == 0xb6 || next == 0xb7 || next == 0xbe || next == 0xbf;
            u32 its = at + 2 <= len ? operand_len(code + at + 1, len - at - 1) : 0;
            if (!its || (wide && (code[at + 1] >> 3 & 7) == 4 && !(rex & 4)) ||
                !(wide || next == 0x1f || next == 0x10 || next == 0x11 || next == 0x28 || next == 0x29 ||
                  next == 0x6f || next == 0x7f || next == 0x57 || next == 0xef || next == 0x16 || next == 0xd6))
                return b_false;
            at += 1 + its;
            continue;
        }
        if ((op & 0xf8) == 0xb8) { /* a number into a register */
            at += rex & 8 ? 8 : narrow ? 2 : 4;
            continue;
        }
        if ((op == 0x83 || op == 0x81) && registers && rm == 4) {
            u32 wide = op == 0x83 ? 1 : 4;
            if (reg != 5 || at + 1 + wide > len || code[at + wide] >= 0x80)
                return b_false;
            *below += GetLE(code + at + 1, wide);
            return b_true;
        }
        u32 more = operand_len(code + at, len - at);
        b32 into_rm = op == 0x89 || op == 0x88 || op == 0x31 || op == 0x01 || op == 0x29 || op == 0x21 || op == 0x09,
            into_reg = op == 0x8b || op == 0x8a || op == 0x63 || op == 0x8d || op == 0x33 || op == 0x03 || op == 0x2b ||
                       op == 0x23 || op == 0x0b;
        if (!more || (registers && into_rm && rm == 4) || (into_reg && reg == 4))
            return b_false;
        if (op == 0xff) { /* push: a word in memory */
            *below += 8;
            at += more;
        } else if (into_rm || into_reg || op == 0x85 || op == 0x84 || op == 0x39 || op == 0x3b || op == 0x38 ||
                   op == 0x3a)
            at += more;
        else if (op == 0x83 || op == 0x80 || (op == 0xf6 && !(next & 0x38)) || op == 0xc1 || op == 0xc6)
            at += more + 1;
        else if ((op == 0x81 || op == 0xc7) && !(at > 1 && code[at - 2] == 0x66))
            at += more + 4;
        else
            return b_false;
    }
    return b_false;
}

Arch const Arch_X86_64 = ARCH("x86-64", 47, 16, 6, 7, 16, b_false, calls, jumps, stack_below, 0);
