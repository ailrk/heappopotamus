#include "base_arena.h"
#include "os.h"

#define ARENA_HEADER  64
#define SCRATCH_COUNT 2
#ifndef SCRATCH_RESERVE
#define SCRATCH_RESERVE GB(8) /* reserved, not used: the system backs only what is touched */
#endif

global __thread Arena *g_scratch[SCRATCH_COUNT];

/* committed in steps of at least this, so that it is asked for rarely */
#define ARENA_COMMIT_STEP MB(1)

Arena *ArenaAlloc(usize cap) {
    usize total = ARENA_HEADER + cap;
    u8 *mem = (u8 *)OS_MemReserve(total);
    usize first = Min(total, (usize)KB(64));
    OS_MemCommit(mem, first);
    Arena *arena = (Arena *)mem;
    arena->base = mem + ARENA_HEADER;
    arena->pos = 0;
    arena->peak = 0;
    arena->cap = cap;
    arena->committed = first;
    return arena;
}

internal void arena_commit(Arena *arena) {
    usize total = ARENA_HEADER + arena->cap;
    usize want = AlignUpPow2(ARENA_HEADER + arena->pos, (usize)KB(64));
    if (want < arena->committed + ARENA_COMMIT_STEP)
        want = arena->committed + ARENA_COMMIT_STEP;
    if (want > total)
        want = total;
    OS_MemCommit((u8 *)arena + arena->committed, want - arena->committed);
    arena->committed = want;
}

void ArenaRelease(Arena *arena) {
    OS_MemRelease(arena, ARENA_HEADER + arena->cap);
}

void *ArenaPushAligned(Arena *arena, usize size, usize align) {
    usize start = AlignUpPow2(arena->pos, align);
    if (Unlikely(start + size > arena->cap)) {
        OS_Die(Str8Lit("arena out of reserve"));
    }
    arena->pos = start + size;
    if (arena->pos > arena->peak)
        arena->peak = arena->pos;
    if (Unlikely(ARENA_HEADER + arena->pos > arena->committed))
        arena_commit(arena);
    return arena->base + start;
}

b32 ArenaFits(Arena const *arena, usize size) {
    usize at = AlignUpPow2(arena->pos, (usize)8);
    return at <= arena->cap && size <= arena->cap - at;
}

void *ArenaPush(Arena *arena, usize size) {
    return ArenaPushAligned(arena, size, 8);
}

void *ArenaPushZero(Arena *arena, usize size) {
    void *mem = ArenaPush(arena, size);
    MemZero(mem, size);
    return mem;
}

/* Memory an arena held for a while and no longer does goes back to the
 * system, so a program that stays open is as big as what it holds now,
 * not as the most it ever held (a refresh of a big project uses a lot for
 * a moment). Small amounts stay: they are used again at once. */
#define ARENA_GIVE_BACK MB(4)

/* offsets from the start of the block (header included), which is page
 * aligned: the system takes pages back only from a page's first byte */
internal void arena_give_back(Arena *arena) {
    if (arena->peak < arena->pos + ARENA_GIVE_BACK)
        return;
    usize total = ARENA_HEADER + arena->cap;
    usize from = AlignUpPow2(ARENA_HEADER + arena->pos, (usize)KB(64)),
          to = AlignUpPow2(ARENA_HEADER + arena->peak, (usize)KB(64));
    if (to > total)
        to = total;
    if (to > from) {
        OS_MemDecommit((u8 *)arena + from, to - from);
        if (arena->committed > from)
            arena->committed = from;
    }
    arena->peak = arena->pos;
}

void ArenaPopTo(Arena *arena, usize pos) {
    Assert(pos <= arena->pos);
    arena->pos = pos;
    arena_give_back(arena);
}

void ArenaClear(Arena *arena) {
    arena->pos = 0;
    arena_give_back(arena);
}

usize ArenaPos(Arena *arena) {
    return arena->pos;
}

ArenaTemp ArenaTempBegin(Arena *arena) {
    ArenaTemp t = { arena, arena->pos };
    return t;
}

void ArenaTempEnd(ArenaTemp temp) {
    ArenaPopTo(temp.arena, temp.pos);
}

void ScratchThreadFree(void) {
    for (u32 i = 0; i < SCRATCH_COUNT; i++) {
        if (g_scratch[i]) {
            ArenaRelease(g_scratch[i]);
            g_scratch[i] = 0;
        }
    }
}

ArenaTemp ScratchGet(Arena **conflict, u32 count) {
    if (!g_scratch[0]) {
        for (u32 i = 0; i < SCRATCH_COUNT; i++) {
            g_scratch[i] = ArenaAlloc(SCRATCH_RESERVE);
        }
    }
    for (u32 i = 0; i < SCRATCH_COUNT; i++) {
        b32 blocked = b_false;
        for (u32 j = 0; j < count; j++) {
            if (conflict[j] == g_scratch[i]) {
                blocked = b_true;
                break;
            }
        }
        if (!blocked)
            return ArenaTempBegin(g_scratch[i]);
    }
    Assert(!"no free scratch arena");
    return ArenaTempBegin(g_scratch[0]);
}
