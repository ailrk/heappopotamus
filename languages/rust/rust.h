#ifndef RUST_H
#define RUST_H

/* What the two files share that know Rust's library: memory.c (its memory), values.c (its values) */

#include "heap_lang.h"

extern __attribute__((visibility("hidden"))) Language const Language_Rust;
/* is a type or a function of Rust's own library? */
b32 Rust_IsLibrary(DwFile const *df, i64 i);
/* where in a Vec or a VecDeque is for how many it has room; false: it has no such member */
b32 Rust_CapAt(DwFile *df, i64 core, u64 *off);

/* (Language: each says there what it answers) */
b32 Rust_IsDropped(DwFile *df, i64 core, u8 const *b, u64 size, u64 *off);
b32 Rust_Short(ShortIn const *in, i64 core, u8 const *b, u64 size, u32 deep, Short *out);
i64 Rust_Around(DwFile *df, i64 core, u64 *off);
b32 Rust_IsTuple(DwFile *df, i64 t, u32 *count);

#endif
