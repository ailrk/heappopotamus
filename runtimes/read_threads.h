/*
 * Much memory read in little time, for the runtimes whose programs collect while they are read (go.c, jvm.c, dotnet.c).
 */
#pragma once
#include "heap_rt.h"
#include <pthread.h>

/* Proc_ReadMany by several threads, if it is much: a big heap has to be copied, and looked through again, in the time between
 * two collections */
typedef struct {
    Proc *p;
    u64 const *src;
    u8 **dst;
    u32 const *want;
    u32 *got, n;
} ReadSome;

internal void *read_some(void *arg) {
    ReadSome const *r = arg;
    Proc_ReadMany(r->p, r->src, r->dst, r->want, r->got, r->n);
    return 0;
}

internal void read_threads(Proc *p, u64 const *src, u8 **dst, u32 const *want, u32 *got, u32 n) {
    enum {
        THREADS = 6,
        PIECES = 1500, /* so many, or so many bytes, are worth a thread */
        BYTES = KB(512)
    };
    u64 bytes = 0;
    for (u32 i = 0; i < n; i++)
        bytes += want[i];
    u32 parts = (u32)Min(Max((u64)n / PIECES, bytes / BYTES), (u64)THREADS);
    pthread_t threads[THREADS];
    ReadSome each[THREADS];
    b32 begun[THREADS];
    for (u32 k = 0, at = 0; k < parts; k++) {
        /* (as many bytes for each, and as many pieces, half and half) */
        u32 from = at;
        for (u64 some = 0; at < n && (k + 1 == parts || some * 2 * parts < bytes + bytes / Max(n, 1u) * n); at++)
            some += want[at] + bytes / Max(n, 1u);
        each[k] = (ReadSome){ p, src + from, dst + from, want + from, got + from, at - from };
        begun[k] = k && !pthread_create(&threads[k], 0, read_some, &each[k]);
    }
    if (!parts)
        Proc_ReadMany(p, src, dst, want, got, n);
    for (u32 k = 0; k < parts; k++)
        if (!begun[k])
            (void)read_some(&each[k]);
    for (u32 k = 0; k < parts; k++)
        if (begun[k])
            pthread_join(threads[k], 0);
}

/* one long stretch as pieces for that: put behind the `n` there are, which are how many then (READ_PIECE bytes each) */
#define READ_PIECE (1u << 20)
internal u32 read_pieces(u64 from, u8 *to, u64 size, u64 *src, u8 **dst, u32 *want, u32 n) {
    for (u64 at = 0; at < size; at += READ_PIECE, n++) {
        src[n] = from + at;
        dst[n] = to + at;
        want[n] = (u32)Min((u64)READ_PIECE, size - at);
    }
    return n;
}
