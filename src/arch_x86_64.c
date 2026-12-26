/* x86-64 (arch.h) */
#include "arch.h"

Arch const Arch_X86_64 = ARCH("x86-64",
                              47, /* addresses: the other half is the kernel's */
                              16, /* a frame's record: rbp saved, the return address */
                              6,  /* rbp in DWARF */
                              7,  /* rsp */
                              16 /* the canonical address is right past the record */);
