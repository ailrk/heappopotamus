/* x86-64, for the tap (tap.c, which lives in another program and links nothing of ours): what arch_x86_64.c is to
 * the rest. The build puts one machine's in (justfile, `tap`) */
#pragma once
#include "base_types.h"

/* a stack that backtrace can't walk, by other means: there is none known here (arch_arm64.tap.h) */
internal u32 wide_stack(u64 at, u64 *frames, u32 cap) {
    (void)at, (void)frames, (void)cap;
    return 0;
}
