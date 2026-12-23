#ifndef BASE_HASH_H
#define BASE_HASH_H

#include "base_types.h"
#include "base_string.h"

/* SHA-256 (portable; from gyt, without the hardware backends). */

typedef struct {
    u8 b[32];
} Hash;

typedef struct {
    u32 state[8];
    u64 total;
    u8 buf[64];
    u32 buf_len;
} HashCtx;

void HashBegin(HashCtx *ctx);
void HashUpdate(HashCtx *ctx, String8 data);
Hash HashEnd(HashCtx *ctx);
Hash HashBytes(String8 data);

/* lopan ids hashes are the first 16 bytes, as 32 lowercase hex digits */
#define HASH_HEX_LEN 32
String8 HashToHex(Arena *arena, Hash h);

/* the portable code only (tests compare it with the processor's instructions) */
void HashUsePortable(b32 portable);

#endif /* BASE_HASH_H */
