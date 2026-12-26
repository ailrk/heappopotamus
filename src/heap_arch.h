/*
 * What differs by the machine heappopotamus runs on (x86-64, arm64), all of it here: nothing else in src/
 * or runtimes/ asks which machine it is. (The probes are compiled for the BPF machine and read the
 * program's registers through libbpf's own names for them, heap_bpf.bpf.c; base_hash.c is lopan's.)
 *
 * It is about a thread's stack: how a function's frame is found and what its debug info's places mean.
 *
 *   ARCH_FRAMES         frames can be followed by their frame pointers here (0: not known how)
 *   ARCH_FRAME_RECORD   the bytes of a frame's record, at its frame pointer: its caller's frame pointer,
 *                       saved, then the address it returns to. The same on both; where the record is in
 *                       the frame is not (x86-64: at its top, its variables under it; arm64: where the
 *                       compiler puts it, GCC at the bottom, clang at the top)
 *   ARCH_DW_FP, _SP     the frame pointer's and the stack pointer's numbers in debug info (DWARF)
 *   ARCH_CFA_FROM_FP    debug info's "canonical frame address" (the stack pointer before the call) from
 *                       the frame pointer, where that is fixed: on x86-64 it is past the record. On arm64
 *                       it is not (the record may be anywhere under it): ARCH_CFA_KNOWN is 0, and a
 *                       variable said from it is not read
 *   ARCH_ADDR_TOP       a program's addresses are under this. 47 bits of them on x86-64; 48 on arm64, where
 *                       libraries, stacks and mappings are up at 0xffff... : a word that is not may be told
 *                       from a pointer by it. (Written as 47 bits in two runtimes, it lost all of PHP's and
 *                       .NET's heap on arm64: tests/arch.sh sees that nothing of this is written elsewhere)
 */
#pragma once

#if defined(__x86_64__)
#define ARCH_NAME         "x86-64"
#define ARCH_FRAMES       1
#define ARCH_FRAME_RECORD 16
#define ARCH_DW_FP        6 /* rbp */
#define ARCH_DW_SP        7 /* rsp */
#define ARCH_CFA_KNOWN    1
#define ARCH_CFA_FROM_FP  16
#define ARCH_ADDR_TOP     (1ull << 47)
#elif defined(__aarch64__)
#define ARCH_NAME         "arm64"
#define ARCH_FRAMES       1
#define ARCH_FRAME_RECORD 16
#define ARCH_DW_FP        29 /* x29 */
#define ARCH_DW_SP        31 /* sp */
#define ARCH_CFA_KNOWN    0
#define ARCH_CFA_FROM_FP  0
#define ARCH_ADDR_TOP     (1ull << 48)
#else
#define ARCH_NAME         "this machine"
#define ARCH_FRAMES       0
#define ARCH_FRAME_RECORD 16
#define ARCH_DW_FP        0
#define ARCH_DW_SP        0
#define ARCH_CFA_KNOWN    0
#define ARCH_CFA_FROM_FP  0
#define ARCH_ADDR_TOP     (1ull << 48)
#endif

/* DWARF's operations on a register by its number: "in register N", "at register N and an offset" */
#define ARCH_DW_OP_REG(n)  (0x50 + (n))
#define ARCH_DW_OP_BREG(n) (0x70 + (n))
