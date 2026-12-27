/* x86-64, for the probes (heap_bpf.bpf.c, compiled for the BPF machine, with no functions to call): what
 * arch_x86_64.c is to the rest. The build puts one machine's in (justfile, `bpf`) */
#pragma once

/* who called the function, on its entry: its return address, at the stack's top */
#define ARCH_CALLER(ctx, to) bpf_probe_read_user(&(to), sizeof(to), (void *)PT_REGS_SP(ctx))
