/* arm64, for the probes (heap_bpf.bpf.c, compiled for the BPF machine, with no functions to call): what
 * arch_arm64.c is to the rest. The build puts one machine's in (justfile, `bpf`) */
#pragma once

/* who called the function, on its entry: its return address, in x30 (nothing is on the stack yet: read from
 * there, as on x86-64, it was whatever lay there, and every call site was wrong) */
#define ARCH_CALLER(ctx, to) ((to) = PT_REGS_RET(ctx))

/* the first six arguments of a Go function (ABIInternal): R0 to R5, as C's */
#define ARCH_GO_ARGS(ctx, a)                                                                                           \
    do {                                                                                                               \
        (a)[0] = PT_REGS_PARM1(ctx);                                                                                   \
        (a)[1] = PT_REGS_PARM2(ctx);                                                                                   \
        (a)[2] = PT_REGS_PARM3(ctx);                                                                                   \
        (a)[3] = PT_REGS_PARM4(ctx);                                                                                   \
        (a)[4] = PT_REGS_PARM5(ctx);                                                                                   \
        (a)[5] = PT_REGS_PARM6(ctx);                                                                                   \
    } while (0)
