/*
 * What differs by the machine a program runs on (x86-64, arm64), asked here and nowhere else: nothing in
 * src/ or runtimes/ asks which machine it is, or writes one's numbers (tests/arch.sh).
 *
 * Each machine is a file of its own, arch_x86_64.c and arch_arm64.c, that fills in one `Arch`. All of them
 * are compiled on every machine, so what one answers can be tried on another (tests/props.c). Arch_Here is
 * the one heappopotamus runs on, which is the looked-at program's too: arch.c, the only #if on a machine.
 *
 * Another machine: a file with its Arch, a line in arch.c and in the justfile. ARCH takes every answer by its
 * place, so one left out does not compile.
 */
#pragma once

#include "base_types.h"

typedef struct {
    char const *name;
    /* the bits of an address of a program's: every one is under 1 << this */
    u32 addr_bits;
    /* A thread's stack. A frame's record, at its frame pointer: its caller's frame pointer, saved, then the
     * address it returns to; its bytes (0: frames cannot be followed here). Where the record is in the frame
     * is not the same: on x86-64 at its top, its variables under it; on arm64 where the compiler puts it, GCC
     * at the bottom, clang at the top */
    u32 frame_record;
    /* the frame pointer's and the stack pointer's numbers in debug info (DWARF) */
    u32 dwarf_fp, dwarf_sp;
    /* debug info's "canonical frame address" (the stack pointer before the call), from the frame pointer: this
     * much above it; 0 where that is not fixed (then the program's unwind tables say it: Dwarf_FrameBase) */
    u32 cfa_from_fp;
    /* A return address saved on a stack may be signed (arm64's pointer authentication: a signature in the bits
     * over an address's): b_true, those bits are not the address's */
    b32 signed_returns;
    /* the call that ends just before `last` (a pointer behind it), at the address `end`: where it leads, or, if it says
     * that by a word in memory, where that word is (`held`); neither: by a register. false: it is no call. 0: not
     * read on this machine */
    b32 (*calls)(u8 const *last, u64 end, u64 *to, u64 *held);
    /* where the jump at `code` (ARCH_JUMP_MOST bytes, at the address `at`) leads, by the word at *held: the linker's
     * tables have one for each function of another file. false: it is none. 0: not read on this machine */
    b32 (*jumps)(u8 const *code, u64 at, u64 *held);
    /* how far under its frame pointer a function puts its stack pointer, by its instructions: code[set] is behind the one that
     * set the frame pointer; what it pushes for a call comes to that. false: they are others than usual. 0: not read on
     * this machine */
    b32 (*stack_below)(u8 const *code, u32 set, u32 len, u64 *below);
    /* A call puts the return address into a register, and not on the stack: a function that calls no other may keep it there,
     * and then the stack doesn't say who called it. So long is an instruction, by which its callers are looked for; 0: a call
     * puts it on the stack */
    u32 link_step;
} Arch;

#define ARCH(name_, addr_bits_, frame_record_, dwarf_fp_, dwarf_sp_, cfa_from_fp_, signed_returns_, calls_, jumps_,    \
             below_, link_step_)                                                                                       \
    { .name = (name_),                                                                                                 \
      .addr_bits = (addr_bits_),                                                                                       \
      .frame_record = (frame_record_),                                                                                 \
      .dwarf_fp = (dwarf_fp_),                                                                                         \
      .dwarf_sp = (dwarf_sp_),                                                                                         \
      .cfa_from_fp = (cfa_from_fp_),                                                                                   \
      .signed_returns = (signed_returns_),                                                                             \
      .calls = (calls_),                                                                                               \
      .jumps = (jumps_),                                                                                               \
      .stack_below = (below_),                                                                                         \
      .link_step = (link_step_) }

extern Arch const Arch_X86_64, Arch_Arm64;

Arch const *Arch_Here(void);

/* could the word be an address: it is under where a program's end (a small number is too: that is the
 * asker's to tell) */
b32 Arch_IsAddress(Arch const *a, u64 word);
/* a frame's canonical address, from its frame pointer; false where the machine does not fix it */
b32 Arch_FrameBase(Arch const *a, u64 fp, u64 *cfa);
/* debug info's operation for "in register N", if that is the frame pointer's */
b32 Arch_IsFpRegister(Arch const *a, u8 dwarf_op);
/* a return address as it was saved on a stack, without its signature if the machine may put one in */
u64 Arch_ReturnAddress(Arch const *a, u64 saved);
/* Does the code before a return address call something, and what? `code`: the ARCH_CALL_MOST bytes that end at the address `end`;
 * *to and *held as in Arch.calls, else 0 */
#define ARCH_CALL_MOST 8
b32 Arch_Calls(Arch const *a, u8 const *code, u64 end, u64 *to, u64 *held);
/* Arch.jumps */
#define ARCH_JUMP_MOST 16
b32 Arch_Jumps(Arch const *a, u8 const *code, u64 at, u64 *held);
/* Arch.stack_below: at most so many bytes are looked at, behind the ARCH_SET_MOST that set the frame pointer */
#define ARCH_BEGINNING_MOST 96
#define ARCH_SET_MOST       4
b32 Arch_StackBelow(Arch const *a, u8 const *code, u32 set, u32 len, u64 *below);
/* the bytes of a page of memory here, asked of the system: 4 KB, on arm64 16 or 64 KB too. (Not a runtime's own
 * pages, nor the map's: those are what they are) */
u64 Arch_PageSize(void);
