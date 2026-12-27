/*
 * arm64 (arch.h). Addresses: 48 bits, libraries, stacks and mappings are up at 0xffff... A frame's record: x29
 * saved, then x30 (the return address); x29 and sp are 29 and 31 in DWARF. The record may be anywhere under the
 * canonical address, so that is not fixed from the frame pointer: unwind tables say it. A saved x30 may be
 * signed (paciasp). Go asks for its heap from 0x4000000000.
 */
#include "arch.h"

Arch const Arch_Arm64 = ARCH("arm64", 48, 16, 29, 31, 0, b_true, 0x4000000000);
