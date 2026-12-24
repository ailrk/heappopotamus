#define _GNU_SOURCE
#include "heap.h"

#include <stdio.h>

/* ================================================================== */
/* helpers: programs of the user's (a spec's `helper`)                 */
/* ================================================================== */

/*
 * Run on a thread of their own, every few seconds, the pid their last
 * argument; what they printed last is kept, and read by the map at each
 * build (so one slow or stuck makes the map no slower). Started by exec,
 * they have none of heappopotamus's privileges: file capabilities are not
 * passed on.
 */

#include <pthread.h>
#include <time.h>
#include <unistd.h>

#define HELPER_EVERY_MS 3000

struct Helper {
    Arena *arena; /* its own: the arguments */
    String8 *argv;
    u32 argc;
    pthread_t thread;
    pthread_mutex_t lock;
    b32 stop;
    Arena *out_arena[2]; /* what it printed last, in one of two arenas, the other being refilled */
    String8 out;
    u32 cur;
    u64 runs;
};

internal void *helper_main(void *arg) {
    Helper *h = (Helper *)arg;
    while (!__atomic_load_n(&h->stop, __ATOMIC_ACQUIRE)) {
        u32 next = h->cur ^ 1;
        ArenaClear(h->out_arena[next]);
        i32 code = 0;
        String8 out = OS_RunCapture(h->out_arena[next], h->argv, h->argc, &code);
        pthread_mutex_lock(&h->lock);
        h->out = out;
        h->cur = next;
        h->runs++;
        pthread_mutex_unlock(&h->lock);
        for (u32 i = 0; i < HELPER_EVERY_MS / 50 && !__atomic_load_n(&h->stop, __ATOMIC_ACQUIRE); i++) {
            struct timespec ts = { 0, 50 * 1000000 };
            nanosleep(&ts, 0);
        }
    }
    return 0;
}

Helper *Helper_Start(Allocator const *a, i32 pid) {
    if (!a->helper_argc)
        return 0;
    Arena *arena = ArenaAlloc(MB(1));
    Helper *h = PushStruct(arena, Helper);
    h->arena = arena;
    h->argv = PushArrayNoZero(arena, String8, a->helper_argc + 1);
    for (u32 i = 0; i < a->helper_argc; i++)
        h->argv[i] = Str8Copy(arena, a->helper[i]);
    /* a name without a path: one of heappopotamus's own helpers, beside it (helpers/ in the source,
     * libexec/heappopotamus/ installed); else as the shell finds it */
    if (Str8FindByte(h->argv[0], '/') == STR8_NOT_FOUND) {
        char self[4096];
        ssize_t got = readlink("/proc/self/exe", self, sizeof(self) - 1);
        String8 dir = Str8PathDir(Str8Copy(arena, Str8(self, got > 0 ? (usize)got : 0)));
        String8 tries[3] = {
            Str8F(arena, "%.*s/../helpers/%.*s", Str8Expand(dir), Str8Expand(h->argv[0])),
            Str8F(arena, "%.*s/helpers/%.*s", Str8Expand(dir), Str8Expand(h->argv[0])),
            Str8F(arena, "%.*s/../libexec/heappopotamus/%.*s", Str8Expand(dir), Str8Expand(h->argv[0])),
        };
        for (u32 i = 0; i < ArrayCount(tries); i++)
            if (OS_StatPath(tries[i]).kind == OS_Kind_File) {
                h->argv[0] = tries[i];
                break;
            }
    }
    h->argv[a->helper_argc] = Str8F(arena, "%d", pid);
    h->argc = a->helper_argc + 1;
    h->out_arena[0] = ArenaAlloc(GB(1));
    h->out_arena[1] = ArenaAlloc(GB(1));
    pthread_mutex_init(&h->lock, 0);
    pthread_create(&h->thread, 0, helper_main, h);
    return h;
}

void Helper_WaitFirst(Helper *h, u64 ms) {
    for (u64 waited = 0; h && waited < ms; waited += 10) {
        pthread_mutex_lock(&h->lock);
        u64 runs = h->runs;
        pthread_mutex_unlock(&h->lock);
        if (runs)
            return;
        struct timespec ts = { 0, 10 * 1000000 };
        nanosleep(&ts, 0);
    }
}

void Helper_Stop(Helper *h) {
    if (!h)
        return;
    __atomic_store_n(&h->stop, b_true, __ATOMIC_RELEASE);
    pthread_join(h->thread, 0);
    pthread_mutex_destroy(&h->lock);
    ArenaRelease(h->out_arena[0]);
    ArenaRelease(h->out_arena[1]);
    ArenaRelease(h->arena);
}

/* an address: hex, with or without 0x */
internal u64 hex_of(String8 s) {
    return Str8ToU64(Str8HasPrefix(s, Str8Lit("0x")) ? Str8Skip(s, 2) : s, 16);
}

HelperSays Helper_Says(Helper *h, Arena *arena) {
    HelperSays says = { 0 };
    if (!h)
        return says;
    pthread_mutex_lock(&h->lock);
    String8 out = Str8Copy(arena, h->out);
    pthread_mutex_unlock(&h->lock);
    u32 lines = 0;
    for (usize i = 0; i < out.size; i++)
        lines += out.str[i] == '\n';
    says.regions = PushArrayNoZero(arena, HelperRegion, lines + 1);
    says.chunks = PushArrayNoZero(arena, HelperChunk, lines + 1);
    says.stats = PushArrayNoZero(arena, String8, lines + 1);
    while (out.size) {
        String8 raw = Str8Eat(&out, '\n');
        if (Str8HasPrefix(raw, Str8Lit("stat\t"))) {
            says.stats[says.stat_count++] = raw; /* a row for lopan's stats panel, as it is */
            continue;
        }
        String8 line = Str8Trim(raw);
        String8 kind = Str8Eat(&line, ' ');
        String8 a = Str8Eat(&line, ' '), b = Str8Eat(&line, ' ');
        String8 name = Str8Trim(line);
        if (!a.size || !b.size)
            continue;
        if (Str8Match(kind, Str8Lit("region")))
            says.regions[says.region_count++] = (HelperRegion){ hex_of(a), hex_of(b), name };
        else if (Str8Match(kind, Str8Lit("chunk")))
            says.chunks[says.chunk_count++] = (HelperChunk){ hex_of(a), Str8ToU64(b, 10), name };
    }
    return says;
}
