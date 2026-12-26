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
     * much above it; 0 where that is not fixed (then a variable placed from it is not read) */
    u32 cfa_from_fp;
} Arch;

#define ARCH(name_, addr_bits_, frame_record_, dwarf_fp_, dwarf_sp_, cfa_from_fp_)                                     \
    { .name = (name_),                                                                                                 \
      .addr_bits = (addr_bits_),                                                                                       \
      .frame_record = (frame_record_),                                                                                 \
      .dwarf_fp = (dwarf_fp_),                                                                                         \
      .dwarf_sp = (dwarf_sp_),                                                                                         \
      .cfa_from_fp = (cfa_from_fp_) }

extern Arch const Arch_X86_64, Arch_Arm64;

Arch const *Arch_Here(void);

/* could the word be an address: it is under where a program's end (a small number is too: that is the
 * asker's to tell) */
b32 Arch_IsAddress(Arch const *a, u64 word);
/* a frame's canonical address, from its frame pointer; false where the machine does not fix it */
b32 Arch_FrameBase(Arch const *a, u64 fp, u64 *cfa);
/* debug info's operation for "in register N", if that is the frame pointer's */
b32 Arch_IsFpRegister(Arch const *a, u8 dwarf_op);
