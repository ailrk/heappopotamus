/* arm64, for the probes (heap_bpf.bpf.c, compiled for the BPF machine, with no functions to call): what
 * arch_arm64.c is to the rest. The build puts one machine's in (justfile, `bpf`) */
#pragma once

/* who called the function, on its entry: its return address, in x30 (nothing is on the stack yet: read from
 * there, as on x86-64, it was whatever lay there, and every call site was wrong) */
#define ARCH_CALLER(ctx, to) ((to) = PT_REGS_RET(ctx))
