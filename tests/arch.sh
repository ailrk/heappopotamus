#!/bin/sh
# arch.sh [DIR]: what differs by the machine is in src/heap_arch.h and nowhere else in src/ or runtimes/: no
# other file asks which machine it is, or writes an address's limit as a number (47 bits was one: right on
# x86-64, wrong on arm64). Let through, as heap_arch.h says: base_hash.c (lopan's), heap_bpf.bpf.c (compiled
# for the BPF machine). Prints each line that does; exits 1 if any
cd "${1:-.}" || exit 2
asks='__(x86_64|amd64|i386|aarch64|arm|arm64|riscv)[a-z0-9_]*__|__TARGET_ARCH'
limit='1(u|ul|ull|U|UL|ULL)? *<< *4[78]([^0-9]|$)|0x0*7f{10,}([^0-9a-fA-F]|$)|0x0*f{12}(u|U|l|L|[^0-9a-fA-F]|$)'
found=$(grep -nE "$asks|$limit" src/*.c src/*.h runtimes/*.c | grep -vE '^src/(heap_arch\.h|base_hash\.c|heap_bpf\.bpf\.c):')
[ -z "$found" ] || { echo "$found"; exit 1; }
