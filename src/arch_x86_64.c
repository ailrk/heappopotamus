/*
 * x86-64 (arch.h). Addresses: 47 bits, the other half is the kernel's. A frame's record: rbp saved, then the
 * return address; rbp and rsp are 6 and 7 in DWARF. The canonical address is right past the record.
 */
#include "arch.h"

Arch const Arch_X86_64 = ARCH("x86-64", 47, 16, 6, 7, 16, b_false);
