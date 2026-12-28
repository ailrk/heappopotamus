/*
 * The program's memory, to whoever makes the map: bytes at an address, asked for many at once. Where they
 * come from is the maker's of a Memory to say, and nobody else's to know: the program as it runs; what was
 * read of it before a pause, for as long as the pause lasts; or bytes a test made up.
 */
#pragma once
#include "heap.h"

struct Memory {
    /* count places at once: up to len[i] bytes at addr[i] into dst[i], got[i] of them had. late[i]: these
     * are not from when the memory was kept (a pause), but read after */
    void (*read)(Memory *mem, u64 const *addr, u8 *const *dst, u32 const *len, u32 *got, b32 *late, u32 count);
    void (*release)(Memory *mem);
    /* the program itself, for a runtime: it describes its chunks by reading on from them as it likes,
     * which no kept memory can answer. 0: there is none, and chunks go undescribed */
    Proc *live;
};

/* the program as it is */
Memory *Memory_Live(Proc *p);
/* a pause: `count` places already read (their bytes copied), answered as they were then. What else is
 * asked for is read from `under` when it first is, said to be late, and answered so from then on */
Memory *Memory_Kept(Memory *under, u64 const *addr, u8 *const *bytes, u32 const *got, u32 count);
void Memory_Release(Memory *mem);
/* As its `read`, but a program attached to stays as it is: what was never touched is told as the zeros it is without being
 * read, and what is in swap is left there; those bytes are zeros too, and *swapped grows by them. pages: of the program; if it
 * doesn't know them all is read. own: it is the program's alone (Maps_Own); elsewhere there may be something where it has no
 * page, and that is read */
void Memory_ReadThere(Memory *mem, Pages *pages, b32 own, u64 const *addr, u8 *const *dst, u32 const *len, u32 *got,
                      b32 *late, u32 count, u64 *swapped);
