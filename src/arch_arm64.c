/* arm64 (arch.h) */
#include "arch.h"

Arch const Arch_Arm64 = ARCH("arm64",
                             48, /* addresses: libraries, stacks and mappings are up at 0xffff... */
                             16, /* a frame's record: x29 saved, x30 (the return address) */
                             29, /* x29, the frame pointer, in DWARF */
                             31, /* sp */
                             0 /* the record may be anywhere under the canonical address */);
