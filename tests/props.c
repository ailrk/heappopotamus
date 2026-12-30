/*
 * props.c: what must hold of the map whatever was seen (tests/prop.h runs each with many seeds).
 *
 * No program is looked at: a Look is made up (chunks in a heap, a few sites, two mappings), its memory is
 * bytes worked out from the address, and the map is built of them as it is of the real thing. A world is
 * a series of such Looks, chunks born and freed between them, the view moved at random.
 *
 *   just props                      all of them
 *   PROP_SEED=7 PROP_SIZE=3 dist/props   one case again
 */
#define _GNU_SOURCE
#include "arch.h"
#include "heap_copies.h"
#include "heap_elf.h"
#include "heap_look.h"
#include "heap_memory.h"
#include "heap_rt.h"
#include "heap_running.h"
#include "heap_same.h"
#include "heap_when.h"

#include <elf.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>
#include <zstd.h>

#include "prop.h"

#define HEAP_LO 0x555555500000ull
#define SITES   9 /* world_look names them */

/* ---- a made-up world ---- */

typedef struct {
    Chunk chunks[4096]; /* by address */
    u32 count;
    u64 clock;        /* born_ns of the next one */
    u8 written[4096]; /* a number in each chunk's bytes: changed, the chunk was written */
} World;

internal void world_add(World *w, Rng *r) {
    if (w->count >= ArrayCount(w->chunks))
        return;
    u64 size = 16 + 16 * rng_below(r, 12) + (rng_chance(r, 5) ? 4096 * rng_between(r, 1, 40) : 0);
    /* after a chunk picked at random, if it fits before the next; else at the end */
    u32 at = w->count ? rng_below(r, w->count) : 0;
    u64 addr =
        w->count ? w->chunks[at].addr + AlignUpPow2(w->chunks[at].size, 16) + 16 * rng_below(r, 4) : HEAP_LO + 16;
    if (w->count && at + 1 < w->count && addr + size > w->chunks[at + 1].addr) {
        at = w->count - 1;
        addr = w->chunks[at].addr + AlignUpPow2(w->chunks[at].size, 16) + 16 * rng_below(r, 4);
    }
    u32 to = w->count ? at + 1 : 0;
    MemMove(&w->chunks[to + 1], &w->chunks[to], (usize)(w->count - to) * sizeof(Chunk));
    MemMove(&w->written[to + 1], &w->written[to], (usize)(w->count - to));
    w->chunks[to] = (Chunk){ addr, size, w->clock++ * 1000, rng_below(r, SITES), 0, 0, 0 };
    w->written[to] = 0;
    w->count++;
}

internal void world_free(World *w, Rng *r) {
    if (!w->count)
        return;
    u32 at = rng_below(r, w->count);
    MemMove(&w->chunks[at], &w->chunks[at + 1], (usize)(w->count - at - 1) * sizeof(Chunk));
    MemMove(&w->written[at], &w->written[at + 1], (usize)(w->count - at - 1));
    w->count--;
}

/* some born, some freed, some written: `added` if any was born */
internal void world_step(World *w, Rng *r, u32 size, b32 *added) {
    u32 births = rng_below(r, 2 + size * 4), frees = rng_below(r, 1 + size * 2), writes = rng_below(r, 3);
    *added = b_false;
    for (u32 i = 0; i < frees; i++)
        world_free(w, r);
    for (u32 i = 0; i < births; i++) {
        u32 before = w->count;
        world_add(w, r);
        *added = *added || w->count > before;
    }
    for (u32 i = 0; i < writes && w->count; i++)
        w->written[rng_below(r, w->count)]++;
}

/* the world as a Look: the caller's, to release */
internal Look *world_look(World const *w) {
    Arena *arena = ArenaAlloc(GB(1));
    Look *look = PushStruct(arena, Look);
    look->arena = arena;
    look->refs = 1;
    look->name = Str8Lit("made-up");
    look->pid = 1;
    look->alive = b_true;
    look->count = w->count;
    look->chunks = PushArrayNoZero(arena, Chunk, w->count + 1);
    MemCopy(look->chunks, w->chunks, (usize)w->count * sizeof(Chunk));
    look->site = PushArrayNoZero(arena, u32, w->count + 1);
    for (u32 i = 0; i < w->count; i++) {
        look->site[i] = w->chunks[i].stack;
        look->stats.live_bytes += w->chunks[i].size;
    }
    look->stats.live = w->count;
    /* some of them with what a record must not be broken by: lopan's own separators, and text past ASCII */
    char const *names[] = { "main",      "list_push",   "tree_insert", "a name with\ttab", "read_file",
                            "new\nline", "back\\slash", "sl/ash#one",  "na\xc3\xafve" };
    look->site_count = ArrayCount(names);
    look->sites = PushArray(arena, Site, look->site_count);
    for (u32 i = 0; i < look->site_count; i++)
        look->sites[i].name = Str8C(names[i]);
    u64 end = w->count ? w->chunks[w->count - 1].addr + w->chunks[w->count - 1].size : HEAP_LO + 4096;
    look->maps.count = 2;
    look->maps.maps = PushArray(arena, Mapping, 3);
    look->maps.maps[0] = (Mapping){ HEAP_LO, AlignUpPow2(end, 4096), 0, Str8Lit("[heap]"), 1, 1, 0, 0, 0 };
    look->maps.maps[1] = (Mapping){ 0x7ffff7000000ull, 0x7ffff7100000ull, 0, Str8Lit("/lib/libc.so.6"), 1, 0, 1, 0, 0 };
    look->seen = PushArray(arena, MappingSeen, 3);
    return look;
}

/* the world's memory: each chunk's bytes are its address and how often it was written, again and again;
 * but its first words point to other chunks (to their starts, and into one), as a list's or a tree's do */
typedef struct {
    Memory memory;
    World const *world;
} Given;

internal void given_read(Memory *mem, u64 const *addr, u8 *const *dst, u32 const *len, u32 *got, b32 *late, u32 count) {
    World const *w = ((Given *)mem)->world;
    for (u32 i = 0; i < count; i++) {
        i64 at = Look_ChunkAt(w->chunks, w->count, addr[i]);
        u64 word = addr[i] ^ ((u64)(at >= 0 ? w->written[at] : 0) << 40);
        for (u32 k = 0; k < len[i]; k++)
            dst[i][k] = (u8)(word >> (8 * (k % 8)));
        for (u32 p = 0; at >= 0 && w->count > 1 && p < 3 && 8 * (p + 1) <= len[i]; p++) {
            Chunk const *to = &w->chunks[((u64)at * 7 + 3 + p * 11) % w->count];
            u64 points = to->addr + (p == 2 ? Min(to->size - 1, (u64)8) : 0);
            MemCopy(dst[i] + 8 * p, &points, 8);
        }
        got[i] = len[i];
        late[i] = b_false;
    }
}

internal void given_release(Memory *mem) {
    Unused(mem);
}

/* ---- the index, read back ---- */

typedef struct {
    String8 id, parent;
    f64 x, y, w, h;
    u32 boxes; /* how many `b` records it has */
} Seen;

typedef struct {
    Seen *nodes;
    u32 count;
} Index;

internal f64 number(String8 s) {
    char buf[64];
    usize n = Min(s.size, sizeof(buf) - 1);
    MemCopy(buf, s.str, n);
    buf[n] = 0;
    return atof(buf);
}

internal i64 index_find(Index const *ix, String8 id) {
    for (u32 i = 0; i < ix->count; i++)
        if (Str8Match(ix->nodes[i].id, id))
            return i;
    return -1;
}

/* the nodes and their boxes; false (and why) if a box is of no node, or a line cannot be read */
internal b32 index_read(Arena *arena, String8 text, Index *ix, Why *why) {
    u32 lines = 1;
    for (usize i = 0; i < text.size; i++)
        lines += text.str[i] == '\n';
    ix->nodes = PushArray(arena, Seen, lines);
    ix->count = 0;
    for (String8 rest = text, line = Str8Eat(&rest, '\n'); line.size || rest.size; line = Str8Eat(&rest, '\n')) {
        String8 f[16];
        u32 nf = 0;
        for (String8 l = line; nf < 16 && (l.size || nf == 0); nf++)
            f[nf] = Str8Eat(&l, '\t');
        /* a name with a tab or a newline in it, not escaped, would be a field or a line too many */
        u32 want = Str8Match(f[0], Str8Lit("n")) ? 8 : Str8Match(f[0], Str8Lit("b")) ? 9 : nf;
        b32 known = f[0].size == 1 || Str8Match(f[0], Str8Lit("lopan"));
        if (nf != want || !known) {
            WHY(why, "a record that is none (%u fields): `%.*s`", nf, (int)Min(line.size, (usize)160), line.str);
            return b_false;
        }
        if (nf >= 3 && Str8Match(f[0], Str8Lit("n"))) {
            ix->nodes[ix->count++] = (Seen){ .id = f[1], .parent = f[2] };
        } else if (nf >= 6 && Str8Match(f[0], Str8Lit("b"))) {
            i64 at = index_find(ix, f[1]);
            if (at < 0) {
                WHY(why, "a box of no node: %.*s", Str8Expand(f[1]));
                return b_false;
            }
            Seen *s = &ix->nodes[at];
            s->x = number(f[2]), s->y = number(f[3]), s->w = number(f[4]), s->h = number(f[5]);
            s->boxes++;
        }
    }
    return b_true;
}

/* every node one box, inside its parent's, and no two of a parent's over each other */
internal b32 boxes_hold(Index const *ix, Why *why) {
    for (u32 i = 0; i < ix->count; i++) {
        Seen const *s = &ix->nodes[i];
        if (s->boxes != 1) {
            WHY(why, "%.*s has %u boxes", Str8Expand(s->id), s->boxes);
            return b_false;
        }
        if (s->w <= 0 || s->h <= 0) {
            WHY(why, "%.*s is %.2f by %.2f", Str8Expand(s->id), s->w, s->h);
            return b_false;
        }
        i64 pi = s->parent.size ? index_find(ix, s->parent) : -1;
        if (s->parent.size && pi < 0) {
            WHY(why, "%.*s has a parent that is no node: %.*s", Str8Expand(s->id), Str8Expand(s->parent));
            return b_false;
        }
        if (pi < 0)
            continue;
        Seen const *p = &ix->nodes[pi]; /* boxes are from their parent's corner */
        if (s->x < -0.01 || s->y < -0.01 || s->x + s->w > p->w + 0.01 || s->y + s->h > p->h + 0.01) {
            WHY(why, "%.*s (%.2f %.2f, %.2f by %.2f) is not inside %.*s (%.2f by %.2f)", Str8Expand(s->id), s->x, s->y,
                s->w, s->h, Str8Expand(p->id), p->w, p->h);
            return b_false;
        }
        for (u32 j = i + 1; j < ix->count; j++) {
            Seen const *o = &ix->nodes[j];
            if (!Str8Match(o->parent, s->parent))
                continue;
            if (s->x < o->x + o->w - 0.01 && o->x < s->x + s->w - 0.01 && s->y < o->y + o->h - 0.01 &&
                o->y < s->y + s->h - 0.01) {
                WHY(why, "%.*s and %.*s are over each other in %.*s", Str8Expand(s->id), Str8Expand(o->id),
                    Str8Expand(p->id));
                return b_false;
            }
        }
    }
    return b_true;
}

/* ---- the properties ---- */

/* a view, and often a chunk selected in it (its id in `sel`, which is the caller's to keep): what the
 * selected chunk points to is then shown too, wherever it is */
internal Visible view_random(Rng *r, World const *w, char sel[32]) {
    f64 x = rng_below(r, 3000), y = rng_below(r, 3000), span = 200 + rng_below(r, 20000);
    f64 scales[] = { 0.02, 0.2, 1, 2, 8 };
    sel[0] = 0;
    if (w->count && rng_chance(r, 60))
        snprintf(sel, 32, "0x%llx", (unsigned long long)w->chunks[rng_below(r, w->count)].addr);
    return (Visible){ x, y, x + span, y + span, scales[rng_below(r, ArrayCount(scales))], 150, Str8C(sel), { 0 } };
}

internal ViewKind grain_random(Rng *r) {
    return rng_chance(r, 50) ? View_Site : View_Address;
}

/* a world of some looks, the map built of each at a random view: the boxes always hold */
internal b32 prop_boxes(Rng *r, u32 size, Why *why) {
    World *w = (World *)calloc(1, sizeof(World));
    Given given = { { given_read, given_release, 0 }, w };
    Map *map = Map_Make();
    Map_SetRelative(map, b_true);
    ViewKind grain = grain_random(r);
    b32 ok = b_true;
    for (u32 step = 0; step < 2 + size && ok; step++) {
        b32 added;
        world_step(w, r, size, &added);
        Look *look = world_look(w);
        char sel[32];
        Visible vis = view_random(r, w, sel);
        Map_Build(map, look, &given.memory, grain, rng_chance(r, 20) ? 0 : &vis);
        ArenaTemp t = ScratchGet(0, 0);
        Index ix;
        ok = index_read(t.arena, Map_Index(map), &ix, why) && boxes_hold(&ix, why);
        if (ok && Map_Chunks(map) != w->count) {
            WHY(why, "the map has %u chunks, the world %u", Map_Chunks(map), w->count);
            ok = b_false;
        }
        /* a chunk selected: it is a node, and so is every chunk it points to, to be gone to in one step */
        i64 at = sel[0] ? Look_ChunkAt(w->chunks, w->count, strtoull(sel + 2, 0, 16)) : -1;
        for (u32 p = 0; ok && at >= 0 && w->count > 1 && p < 3 && 8 * (p + 1) <= w->chunks[at].size; p++) {
            Chunk const *to = &w->chunks[((u64)at * 7 + 3 + p * 11) % w->count]; /* as given_read has it */
            String8 id = Str8F(t.arena, "0x%llx", (unsigned long long)to->addr);
            if (index_find(&ix, id) < 0 || index_find(&ix, Str8C(sel)) < 0) {
                WHY(why, "%s is selected and points to %.*s, which is no node (or it is none itself)", sel,
                    Str8Expand(id));
                ok = b_false;
            }
        }
        ScratchRelease(t);
        Look_Release(look);
    }
    Map_Release(map);
    free(w);
    return ok;
}

/* the addresses a bucket's id says it is of (KEY/LO+SPAN, in hex); false if it is no bucket's */
internal b32 id_range(String8 id, u64 *lo, u64 *span) {
    usize plus = Str8FindByteRev(id, '+'), slash = Str8FindByteRev(id, '/');
    if (plus == STR8_NOT_FOUND || slash == STR8_NOT_FOUND || slash > plus)
        return b_false;
    *lo = Str8ToU64(Str8Substr(id, slash + 1, plus), 16);
    *span = Str8ToU64(Str8Skip(id, plus + 1), 16);
    return *span != 0;
}

/* the chunks of a bucket of this world: of its addresses, and by call site of the site `of` */
internal u32 world_in(World const *w, u64 lo, u64 span, ViewKind grain, u32 of) {
    u32 n = 0;
    for (u32 i = 0; i < w->count; i++)
        n += w->chunks[i].addr - lo < span && (grain == View_Address || w->chunks[i].stack == of);
    return n;
}

/* A program that goes on allocating and freeing, and a reader who has a bucket selected, or a chunk in it, or its
 * page open: that bucket is on the map for as long as there is a chunk in it. And one that nobody holds is not cut
 * for a chunk or two more: it is there while it has more than a new one may have, up to twice that */
internal b32 prop_steady(Rng *r, u32 size, Why *why) {
    World *w = (World *)calloc(1, sizeof(World));
    Given given = { { given_read, given_release, 0 }, w };
    Map *map = Map_Make();
    Map_SetRelative(map, b_true);
    ViewKind grain = grain_random(r);
    b32 added, ok = b_true;
    ArenaTemp t = ScratchGet(0, 0);
    for (u32 i = 0; i < 3; i++)
        world_step(w, r, size + 2, &added);
    while (!w->count)
        world_step(w, r, size + 2, &added);
    Visible vis = { 0, 0, 3000, 3000, 0.2, 150, { 0 }, { 0 } };
    Look *look = world_look(w);
    Map_Build(map, look, &given.memory, grain, &vis);
    Look_Release(look);

    /* the bucket of some chunk, held in one of three ways */
    Chunk held = w->chunks[rng_below(r, w->count)];
    String8 chunk_id = Str8F(t.arena, "0x%llx", (unsigned long long)held.addr), bucket = Str8(0, 0);
    Index ix;
    ok = index_read(t.arena, Str8Copy(t.arena, Map_Index(map)), &ix, why);
    u64 lo = 0, span = 0;
    for (u32 i = 0; i < ix.count && ok && !bucket.size; i++) {
        String8 id = Str8Unescape(t.arena, ix.nodes[i].id);
        u32 under = 0;
        u64 *addrs = id_range(id, &lo, &span) ? Map_Under(map, t.arena, id, &under) : 0;
        for (u32 k = 0; k < under; k++)
            if (addrs[k] == held.addr)
                bucket = id;
    }
    u32 way = rng_below(r, 3);
    vis.sel = way == 0 ? bucket : way == 1 ? chunk_id : Str8(0, 0);
    vis.read = way == 2 ? bucket : Str8(0, 0);

    for (u32 step = 0; step < 4 + size * 2 && ok; step++) {
        String8 before = Str8Copy(t.arena, Map_Index(map));
        world_step(w, r, size + 2, &added);
        look = world_look(w);
        Map_Build(map, look, &given.memory, grain, &vis);
        Look_Release(look);
        Index was;
        ok = index_read(t.arena, before, &was, why) &&
             index_read(t.arena, Str8Copy(t.arena, Map_Index(map)), &ix, why) && boxes_hold(&ix, why);
        id_range(bucket, &lo, &span);
        u32 left = world_in(w, lo, span, grain, held.stack);
        if (!left)
            break; /* all of it is freed: there is nothing to hold */
        b32 chunk_there = Look_ChunkAt(w->chunks, w->count, held.addr) >= 0;
        if (ok && left && (way != 1 || chunk_there) && index_find(&ix, Str8Unescape(t.arena, bucket)) < 0) {
            b32 there = b_false;
            for (u32 i = 0; i < ix.count && !there; i++)
                there = Str8Match(Str8Unescape(t.arena, ix.nodes[i].id), bucket);
            if (!there) {
                WHY(why, "step %u: %.*s is held (%s) and has %u chunks, and went", step, Str8Expand(bucket),
                    way == 0   ? "selected"
                    : way == 1 ? "a chunk of it is"
                               : "read",
                    left);
                ok = b_false;
            }
        }
        if (way == 1 && !chunk_there)
            break; /* nothing holds it any more */
        for (u32 i = 0; i < was.count && ok && grain == View_Address; i++) {
            u64 its_lo, its_span;
            if (!id_range(was.nodes[i].id, &its_lo, &its_span))
                continue;
            u32 now = world_in(w, its_lo, its_span, grain, 0);
            if (now > 32 && now <= 64 && index_find(&ix, was.nodes[i].id) < 0) {
                WHY(why, "step %u: %.*s has %u chunks, and was cut", step, Str8Expand(was.nodes[i].id), now);
                ok = b_false;
            }
        }
    }
    ScratchRelease(t);
    Map_Release(map);
    free(w);
    return ok;
}

/* the same things seen again and again, at the same view: the map comes to rest, and from then on it is
 * the same to the byte, with nothing in it called a change */
internal b32 prop_still(Rng *r, u32 size, Why *why) {
    World *w = (World *)calloc(1, sizeof(World));
    Given given = { { given_read, given_release, 0 }, w };
    Map *map = Map_Make();
    Map_SetRelative(map, b_true);
    ViewKind grain = grain_random(r);
    b32 added, ok = b_true;
    for (u32 i = 0; i < 1 + size; i++)
        world_step(w, r, size, &added);
    char sel[32];
    Visible vis = view_random(r, w, sel);
    Look *first = world_look(w), *again = world_look(w), *third = world_look(w);
    Map_Build(map, first, &given.memory, grain, &vis);
    /* buckets open a few a build, and one opening may push another out of sight, which then closes:
     * the map comes to rest in a few builds, and must (one that never does flickers before the reader) */
    u32 settling = 0;
    while (settling < 32 && (Map_Build(map, again, &given.memory, grain, &vis) || Map_Pending(map)))
        settling++;
    if (settling == 32) {
        WHY(why, "nothing changes and the map is another at every one of %u builds", settling);
        Look_Release(first), Look_Release(again), Look_Release(third);
        Map_Release(map);
        free(w);
        return b_false;
    }
    ArenaTemp t = ScratchGet(0, 0);
    String8 before = Str8Copy(t.arena, Map_Index(map));
    Map_Build(map, third, &given.memory, grain, &vis);
    String8 after = Map_Index(map);
    if (!Str8Match(before, after)) {
        usize at = 0;
        while (at < before.size && at < after.size && before.str[at] == after.str[at])
            at++;
        usize from = at;
        while (from && before.str[from - 1] != '\n')
            from--;
        String8 was = Str8Skip(before, from), is = Str8Skip(after, from);
        was = Str8Eat(&was, '\n'), is = Str8Eat(&is, '\n');
        WHY(why, "nothing changed and the map did: `%.*s` is now `%.*s`", (int)Min(was.size, (usize)200), was.str,
            (int)Min(is.size, (usize)200), is.str);
        ok = b_false;
    }
    Index ix;
    if (ok && index_read(t.arena, after, &ix, why))
        for (u32 i = 0; i < ix.count && ok; i++)
            if (Map_Kind(map, ix.nodes[i].id).size) {
                WHY(why, "nothing changed and %.*s is called %.*s", Str8Expand(ix.nodes[i].id),
                    Str8Expand(Map_Kind(map, ix.nodes[i].id)));
                ok = b_false;
            }
    ScratchRelease(t);
    Look_Release(first);
    Look_Release(again);
    Look_Release(third);
    Map_Release(map);
    free(w);
    return ok;
}

/* a pause: the look of before it built again and again, the view moving, while the world goes on. No
 * node is called a change, the chunks are those of the pause, and their bytes are as they were then
 * where they were read then. The pause over, chunks born meanwhile are told as a change */
internal b32 prop_pause(Rng *r, u32 size, Why *why) {
    World *w = (World *)calloc(1, sizeof(World));
    Given given = { { given_read, given_release, 0 }, w };
    Map *map = Map_Make();
    Map_SetRelative(map, b_true);
    ViewKind grain = grain_random(r);
    b32 added, born = b_false, ok = b_true;
    for (u32 i = 0; i < 1 + size; i++)
        world_step(w, r, size, &added);
    char sel[32];
    Visible vis = view_random(r, w, sel);
    Look *paused = world_look(w);
    Map_Build(map, paused, &given.memory, grain, &vis);
    u32 at_pause = w->count;
    const u64 *addr;
    u8 *const *bytes;
    const u32 *got;
    u32 reads = Map_Reads(map, &addr, &bytes, &got);
    Memory *kept = Memory_Kept(&given.memory, addr, bytes, got, reads);
    /* what was read then, to compare with what the kept memory says later */
    ArenaTemp t = ScratchGet(0, 0);
    u64 *then_addr = PushArrayNoZero(t.arena, u64, reads + 1);
    u8 **then = PushArrayNoZero(t.arena, u8 *, reads + 1);
    u32 *then_got = PushArrayNoZero(t.arena, u32, reads + 1);
    for (u32 i = 0; i < reads; i++) {
        then_addr[i] = addr[i];
        then_got[i] = got[i];
        then[i] = PushArrayNoZero(t.arena, u8, got[i] + 1);
        MemCopy(then[i], bytes[i], got[i]);
    }
    for (u32 step = 0; step < 1 + size && ok; step++) {
        world_step(w, r, size, &added); /* the program goes on */
        born = born || added;
        vis = view_random(r, w, sel);
        Map_Build(map, paused, kept, grain, &vis);
        if (Map_Chunks(map) != at_pause) {
            WHY(why, "paused with %u chunks, the map has %u", at_pause, Map_Chunks(map));
            ok = b_false;
        }
        Index ix;
        ok = ok && index_read(t.arena, Map_Index(map), &ix, why) && boxes_hold(&ix, why);
        for (u32 i = 0; ok && i < ix.count; i++)
            if (Map_Kind(map, ix.nodes[i].id).size) {
                WHY(why, "paused, and %.*s is called %.*s", Str8Expand(ix.nodes[i].id),
                    Str8Expand(Map_Kind(map, ix.nodes[i].id)));
                ok = b_false;
            }
    }
    for (u32 i = 0; i < reads && ok; i++) {
        u8 *now = PushArrayNoZero(t.arena, u8, then_got[i] + 1);
        u32 had = 0;
        b32 late = b_false;
        kept->read(kept, &then_addr[i], &now, &then_got[i], &had, &late, 1);
        if (had != then_got[i] || late || !MemMatch(now, then[i], had)) {
            WHY(why, "the bytes at %llx kept for the pause are not what was read before it",
                (unsigned long long)then_addr[i]);
            ok = b_false;
        }
    }
    Memory_Release(kept);
    Look *resumed = world_look(w);
    Visible all = { 0, 0, 1e9, 1e9, 0.02, 150, Str8(0, 0), { 0 } };
    Map_Build(map, resumed, &given.memory, grain, &all);
    if (ok && Map_Chunks(map) != w->count) {
        WHY(why, "resumed with %u chunks in the world, the map has %u", w->count, Map_Chunks(map));
        ok = b_false;
    }
    if (ok && born && !Map_Kind(map, Str8Lit(".")).size) {
        WHY(why, "chunks were born in the pause, and resumed the program is not called changed");
        ok = b_false;
    }
    ScratchRelease(t);
    Look_Release(paused);
    Look_Release(resumed);
    Map_Release(map);
    free(w);
    return ok;
}

/* ---- a shape ---- */

/* memory in which few chunks point anywhere: one in three points to none, the others to one or two, at
 * a word of their own choosing (links_to says which, for the memory and for the test alike) */
internal u32 links_to(World const *w, u32 at, u32 *to, u32 *word) {
    u32 n = 0;
    Chunk const *c = &w->chunks[at];
    u32 seed = (u32)(c->addr >> 4) * 2654435761u;
    for (u32 p = 0; p < 2 && w->count > 1; p++) {
        if (seed % 3 <= p) /* 0: none; 1: one; 2: two */
            break;
        u32 t = (seed >> (8 + 4 * p)) % w->count, k = (seed >> (4 + 9 * p)) % (u32)(Min(c->size, 4096ull) / 8);
        if (t == at || (n && word[0] == k))
            continue;
        to[n] = t;
        word[n++] = k;
    }
    return n;
}

internal void sparse_read(Memory *mem, u64 const *addr, u8 *const *dst, u32 const *len, u32 *got, b32 *late,
                          u32 count) {
    World const *w = ((Given *)mem)->world;
    for (u32 i = 0; i < count; i++) {
        MemSet(dst[i], 0x11, len[i]);
        i64 at = Look_ChunkAt(w->chunks, w->count, addr[i]);
        u32 to[2], word[2], n = at >= 0 && addr[i] == w->chunks[at].addr ? links_to(w, (u32)at, to, word) : 0;
        for (u32 p = 0; p < n; p++) {
            /* to its start, or into it */
            u64 points = w->chunks[to[p]].addr + (p ? Min(w->chunks[to[p]].size - 1, (u64)8) : 0);
            if (8 * (word[p] + 1) <= len[i])
                MemCopy(dst[i] + 8 * word[p], &points, 8);
        }
        got[i] = len[i];
        late[i] = b_false;
    }
}

/* leads the shape's link to another page than its pointer is on? */
internal b32 link_far(Look const *shape, u32 i) {
    u64 page = (u64)sysconf(_SC_PAGESIZE);
    u64 at = shape->chunks[shape->link_from[i]].addr + shape->link_off[i], to = shape->chunks[shape->link_to[i]].addr;
    return at / page != to / page;
}

/* what a chunk reaches is the chunks to be had by following its links and theirs, those and no other,
 * by address, each with its own site; and the map of them holds as any map does */
internal b32 prop_shape(Rng *r, u32 size, Why *why) {
    World *w = (World *)calloc(1, sizeof(World));
    Given given = { { sparse_read, given_release, 0 }, w };
    b32 ok = b_true, added;
    for (u32 step = 0; step < 2 + size; step++)
        world_step(w, r, size, &added);
    if (!w->count) {
        free(w);
        return b_true;
    }
    u32 root = rng_below(r, w->count);
    /* worked out from the links themselves, again and again until nothing more is found */
    u8 *in = (u8 *)calloc(w->count, 1);
    in[root] = 1;
    /* first back: those of its site that lead to it */
    for (b32 more = b_true; more;) {
        more = b_false;
        for (u32 i = 0; i < w->count; i++) {
            u32 to[2], word[2],
                n = !in[i] && w->chunks[i].stack == w->chunks[root].stack ? links_to(w, i, to, word) : 0;
            for (u32 p = 0; p < n; p++)
                if (in[to[p]] && w->chunks[to[p]].stack == w->chunks[root].stack)
                    in[i] = 1, more = b_true;
        }
    }
    for (b32 more = b_true; more;) {
        more = b_false;
        for (u32 i = 0; i < w->count; i++) {
            u32 to[2], word[2], n = in[i] ? links_to(w, i, to, word) : 0;
            for (u32 p = 0; p < n; p++)
                if (!in[to[p]])
                    in[to[p]] = 1, more = b_true;
        }
    }
    Look *look = world_look(w);
    /* asked by an address inside it, as a pointer may be */
    Look *shape =
        Shape_Look(look, &given.memory, (ShapeFrom){ .chunk = w->chunks[root].addr + (rng_chance(r, 30) ? 8 : 0) });
    u32 k = 0;
    u64 bytes = 0;
    for (u32 i = 0; i < w->count && ok; i++) {
        if (!in[i])
            continue;
        if (k >= shape->count || shape->chunks[k].addr != w->chunks[i].addr) {
            WHY(why, "%llx is reached from %llx and is not in its shape (%u chunks)",
                (unsigned long long)w->chunks[i].addr, (unsigned long long)w->chunks[root].addr, shape->count);
            ok = b_false;
        } else if (shape->site[k] != look->site[i]) {
            WHY(why, "%llx has site %u in the shape, %u in the look", (unsigned long long)w->chunks[i].addr,
                shape->site[k], look->site[i]);
            ok = b_false;
        }
        bytes += w->chunks[i].size;
        k++;
    }
    if (ok && (k != shape->count || bytes != shape->stats.live_bytes)) {
        WHY(why, "%u chunks of %llu bytes are reached, the shape has %u of %llu", k, (unsigned long long)bytes,
            shape->count, (unsigned long long)shape->stats.live_bytes);
        ok = b_false;
    }
    if (ok) {
        Map *map = Map_Make();
        Map_SetRelative(map, b_true);
        char sel[32];
        Visible vis = view_random(r, w, sel);
        b32 whole = rng_chance(r, 30);
        Map_Build(map, shape, &given.memory, View_Site, whole ? 0 : &vis);
        ArenaTemp t = ScratchGet(0, 0);
        Index ix;
        ok = index_read(t.arena, Map_Index(map), &ix, why) && boxes_hold(&ix, why);
        /* its links are said between nodes of the map, never from one to itself; with every chunk shown,
         * chunk to chunk, as many of each kind as the shape has (those of a kind between the same two counted once) */
        static char const *const kind[2] = { "e\tto the same page\t", "e\tto another page\t" };
        u32 said[2] = { 0 }, has[2] = { 0 };
        for (String8 rest = Map_Index(map); rest.size && ok;) {
            String8 line = Str8Eat(&rest, '\n');
            b32 far = Str8HasPrefix(line, Str8C(kind[1]));
            if (!far && !Str8HasPrefix(line, Str8C(kind[0])))
                continue;
            String8 f = Str8Skip(line, Str8C(kind[far]).size), from = Str8Eat(&f, '\t'), to = Str8Eat(&f, '\t');
            said[far]++;
            if (Str8Match(from, to) || index_find(&ix, from) < 0 || index_find(&ix, to) < 0) {
                WHY(why, "a link of the shape is said from %.*s to %.*s", Str8Expand(from), Str8Expand(to));
                ok = b_false;
            }
        }
        for (u32 i = 0; i < shape->link_count; i++) {
            b32 again = shape->link_from[i] == shape->link_to[i], far = link_far(shape, i);
            for (u32 j = 0; j < i && !again; j++)
                again = shape->link_from[j] == shape->link_from[i] && shape->link_to[j] == shape->link_to[i] &&
                        link_far(shape, j) == far;
            has[far] += !again;
        }
        if (ok && whole && (said[0] != has[0] || said[1] != has[1])) {
            WHY(why,
                "the shape has %u links to the same page and %u to another, the map of all its chunks says %u and %u",
                has[0], has[1], said[0], said[1]);
            ok = b_false;
        }
        if (ok && Map_Chunks(map) != shape->count) {
            WHY(why, "the shape has %u chunks, its map %u", shape->count, Map_Chunks(map));
            ok = b_false;
        }
        ScratchRelease(t);
        Map_Release(map);
    }
    Look_Release(shape);
    Look_Release(look);
    free(in);
    free(w);
    return ok;
}

/* ---- a shape's name ---- */

/* is `part` somewhere in `s`? */
internal b32 has(String8 s, char const *part) {
    usize n = strlen(part);
    for (usize i = 0; i + n <= s.size; i++)
        if (!memcmp(s.str + i, part, n))
            return b_true;
    return b_false;
}

/* nodes of one size from one site, each six words: a structure whose true shape is known */
typedef struct {
    Memory memory;
    u64 base;
    u32 n;
    u64 (*words)[6];
} Nodes;

#define NODE_STEP 64

internal void nodes_read(Memory *mem, u64 const *addr, u8 *const *dst, u32 const *len, u32 *got, b32 *late, u32 count) {
    Nodes *nd = (Nodes *)mem;
    for (u32 i = 0; i < count; i++) {
        u64 at = (addr[i] - nd->base) / NODE_STEP;
        MemSet(dst[i], 0, len[i]);
        if (addr[i] >= nd->base && at < nd->n)
            MemCopy(dst[i], nd->words[at], Min(len[i], 48u));
        got[i] = len[i];
        late[i] = b_false;
    }
}

internal u64 node_addr(Nodes const *nd, u32 i) {
    return nd->base + (u64)i * NODE_STEP;
}

/* how deep a binary tree is under `i` (its children in the words l and r) */
internal u32 tree_deep(Nodes const *nd, u32 i, u32 l, u32 r) {
    u32 deep = 0;
    for (u32 side = 0; side < 2; side++) {
        u64 to = nd->words[i][side ? r : l];
        if (to)
            deep = Max(deep, tree_deep(nd, (u32)((to - nd->base) / NODE_STEP), l, r));
    }
    return deep + 1;
}

/* A structure made at random, of a shape that is known, and any of its chunks chosen: the shape is
 * named for what it is. Chains, rings, lists linked both ways, binary trees without and with a parent
 * (some with a bit set in the parent's address, as a red-black tree keeps its colour), trees of a first
 * child and siblings with a parent; and a skip list, which is none of the shapes there are words for,
 * and must be given none */
internal b32 prop_names(Rng *r, u32 size, Why *why) {
    Nodes nd = { { nodes_read, given_release, 0 }, HEAP_LO + 64, 0, 0 };
    u32 n = nd.n = 8 + rng_below(r, 8 + size * 12);
    nd.words = calloc(n, sizeof(*nd.words));
    /* which words the links are in: four of the six, in an order of their own */
    u32 slot[6] = { 0, 1, 2, 3, 4, 5 };
    for (u32 i = 5; i > 0; i--) {
        u32 j = rng_below(r, i + 1), swap = slot[i];
        slot[i] = slot[j];
        slot[j] = swap;
    }
    u32 a = slot[0], b = slot[1], c = slot[2], kind = rng_below(r, 8);
    u32 *parent = calloc(n, sizeof(u32));
    char want[160] = "", want_too[64] = "";
    b32 none = b_false, two_sided = b_false, dense = b_false;
    if (kind <= 2) {
        /* a chain, a ring, a list linked both ways: in an order of their own in memory */
        u32 *seq = calloc(n, sizeof(u32));
        for (u32 i = 0; i < n; i++) {
            u32 j = rng_below(r, i + 1);
            seq[i] = seq[j];
            seq[j] = i;
        }
        for (u32 i = 0; i + 1 < n; i++) {
            nd.words[seq[i]][a] = node_addr(&nd, seq[i + 1]);
            if (kind == 2)
                nd.words[seq[i + 1]][b] = node_addr(&nd, seq[i]);
        }
        if (kind == 1)
            nd.words[seq[n - 1]][a] = node_addr(&nd, seq[0]);
        if (kind == 0)
            snprintf(want, sizeof(want), "a chain of %u by +%u", n, 8 * a);
        else if (kind == 1)
            snprintf(want, sizeof(want), "a ring of %u by +%u", n, 8 * a);
        else
            snprintf(want, sizeof(want), "a chain of %u by +%u, back by +%u", n, 8 * Min(a, b), 8 * Max(a, b));
        free(seq);
    } else if (kind <= 4) {
        /* a binary tree: each node under one before it, on a side that is free */
        for (u32 i = 1; i < n; i++)
            for (;;) {
                u32 p = rng_below(r, i), side = rng_below(r, 2) ? b : a;
                if (nd.words[p][side])
                    continue;
                nd.words[p][side] = node_addr(&nd, i);
                parent[i] = p;
                break;
            }
        for (u32 i = 0; i < n; i++)
            two_sided = two_sided || (nd.words[i][a] && nd.words[i][b]);
        for (u32 i = 1; i < n && kind == 4; i++)
            nd.words[i][c] = node_addr(&nd, parent[i]) | (rng_chance(r, 30) ? 1 : 0);
        snprintf(want, sizeof(want), "a tree of %u by +%u, +%u, %u deep", n, 8 * Min(a, b), 8 * Max(a, b),
                 tree_deep(&nd, 0, a, b));
        if (kind == 4)
            snprintf(want + strlen(want), sizeof(want) - strlen(want), ", back by +%u", 8 * c);
    } else if (kind == 5) {
        /* a tree of any width: a first child, the next sibling, the parent */
        u32 *last = calloc(n, sizeof(u32)); /* each node's last child + 1 */
        for (u32 i = 1; i < n; i++) {
            u32 p = rng_below(r, i);
            if (last[p]) {
                nd.words[last[p] - 1][b] = node_addr(&nd, i);
                two_sided = b_true;
            } else {
                nd.words[p][a] = node_addr(&nd, i);
            }
            last[p] = i + 1;
            nd.words[i][c] = node_addr(&nd, p);
        }
        for (u32 i = 0; i < n; i++)
            two_sided = two_sided && b_true;
        snprintf(want, sizeof(want), "a tree of %u by +%u, +%u, ", n, 8 * Min(a, b), 8 * Max(a, b));
        snprintf(want_too, sizeof(want_too), ", back by +%u", 8 * c);
        free(last);
    } else if (kind == 7) {
        /* every word of every node an address of another: more links than are kept of a site */
        for (u32 i = 0; i < n; i++)
            for (u32 k = 0; k < 6; k++)
                nd.words[i][k] = node_addr(&nd, (i + 1 + k) % n);
        dense = b_true;
    } else {
        /* a skip list: each to the next, every other one also to the one after the next */
        for (u32 i = 0; i + 1 < n; i++)
            nd.words[i][a] = node_addr(&nd, i + 1);
        for (u32 i = 0; i + 2 < n; i += 2)
            nd.words[i][b] = node_addr(&nd, i + 2);
        none = b_true;
    }
    free(parent);

    Arena *arena = ArenaAlloc(GB(1));
    Look *look = PushStruct(arena, Look);
    look->arena = arena;
    look->refs = 1;
    look->name = Str8Lit("made-up");
    look->pid = 1;
    look->alive = b_true;
    look->count = n;
    look->chunks = PushArray(arena, Chunk, n + 1);
    look->site = PushArray(arena, u32, n + 1);
    for (u32 i = 0; i < n; i++) {
        look->chunks[i] = (Chunk){ node_addr(&nd, i), 48, i * 1000, 1, 0, 0, 0 };
        look->site[i] = 1;
    }
    look->site_count = 2;
    look->sites = PushArray(arena, Site, 2);
    look->sites[0].name = Str8Lit("main");
    look->sites[1].name = Str8Lit("node_new");
    look->maps.count = 1;
    look->maps.maps = PushArray(arena, Mapping, 2);
    look->maps.maps[0] = (Mapping){
        HEAP_LO, HEAP_LO + AlignUpPow2((u64)n * NODE_STEP + 4096, 4096), 0, Str8Lit("[heap]"), 1, 1, 0, 0, 0
    };
    look->seen = PushArray(arena, MappingSeen, 2);

    Look *shape = Shape_Look(look, &nd.memory, (ShapeFrom){ .chunk = node_addr(&nd, rng_below(r, n)) });
    String8 says = shape->site_note ? shape->site_note[1] : Str8(0, 0);
    b32 ok = b_true;
    if (shape->count != n) {
        WHY(why, "kind %u of %u chunks: the shape has %u", kind, n, shape->count);
        ok = b_false;
    } else if (dense) {
        /* said, not passed over: what is told of where it begins may be wrong */
        if (!has(shape->note, "too many links to follow")) {
            WHY(why, "%u chunks each pointing to six of their own: the map says only '%.*s'", n,
                Str8Expand(shape->note));
            ok = b_false;
        }
    } else if (none) {
        /* no name it does not have: what is seen, and that some are reached more than once */
        if (has(says, "a chain") || has(says, "a tree") || !has(says, "more than once")) {
            WHY(why, "a skip list of %u is said to be: %.*s", n, Str8Expand(says));
            ok = b_false;
        }
    } else if ((kind == 3 || kind == 4 || kind == 5) && !two_sided) {
        /* no node with both a left and a right (a first child and a sibling): a chain, truly */
    } else if (!Str8HasPrefix(says, Str8C(want)) || (kind != 5 && says.size != strlen(want)) ||
               (want_too[0] && !has(says, want_too))) {
        WHY(why, "kind %u: it is '%s%s', and is said to be '%.*s'", kind, want, want_too, Str8Expand(says));
        ok = b_false;
    }
    Look_Release(shape);
    Look_Release(look);
    free(nd.words);
    return ok;
}

/* ---- a file of a program's (heap_elf.c) ---- */

#define ELF_SECTIONS 6

/* a small ELF file: a section `.plain`, one `.packed` with zlib or zstd, one of no bytes in it, their names, and symbols that borrow
 * these: a function, a variable, one without a name; and a segment */
internal String8 elf_make(Arena *arena, String8 plain, u64 plain_at, b32 zstd) {
    static char const names[] = "\0.plain\0.packed\0.nobits\0.names\0.symtab";
    static Elf64_Sym const syms[] = { { 0 },
                                      { .st_name = 1, .st_info = STT_FUNC, .st_value = 16, .st_size = 4 },
                                      { .st_name = 8, .st_info = STT_OBJECT, .st_value = 32 },
                                      { .st_info = STT_FUNC, .st_value = 48 } };
    Elf64_Phdr ph = { .p_type = PT_LOAD, .p_vaddr = plain_at, .p_memsz = plain.size };
    uLongf packed = Max(compressBound(plain.size), ZSTD_compressBound(plain.size));
    u8 *z = PushArrayNoZero(arena, u8, sizeof(Elf64_Chdr) + packed);
    if (zstd)
        packed = ZSTD_compress(z + sizeof(Elf64_Chdr), packed, plain.str, plain.size, 1);
    else
        compress(z + sizeof(Elf64_Chdr), &packed, plain.str, plain.size);
    Elf64_Chdr ch = { .ch_type = zstd ? ELFCOMPRESS_ZSTD : ELFCOMPRESS_ZLIB, .ch_size = plain.size, .ch_addralign = 1 };
    MemCopy(z, &ch, sizeof(ch));
    u64 zsize = sizeof(ch) + packed, at = sizeof(Elf64_Ehdr);
    Elf64_Shdr sh[ELF_SECTIONS] = {
        { 0 },
        { .sh_name = 1, .sh_type = SHT_PROGBITS, .sh_addr = plain_at, .sh_offset = at, .sh_size = plain.size },
        { .sh_name = 8,
          .sh_type = SHT_PROGBITS,
          .sh_flags = SHF_COMPRESSED,
          .sh_offset = at + plain.size,
          .sh_size = zsize },
        { .sh_name = 16, .sh_type = SHT_NOBITS, .sh_offset = at, .sh_size = 1000 },
        { .sh_name = 24, .sh_type = SHT_STRTAB, .sh_offset = at + plain.size + zsize, .sh_size = sizeof(names) },
        { .sh_name = 31, .sh_type = SHT_SYMTAB, .sh_link = 4, .sh_size = sizeof(syms) },
    };
    sh[5].sh_offset = sh[4].sh_offset + sizeof(names);
    u64 segment = sh[5].sh_offset + sizeof(syms), table = (segment + sizeof(ph) + 7) & ~7ull;
    Elf64_Ehdr eh = { .e_phoff = segment, .e_phnum = 1, .e_shoff = table, .e_shnum = ELF_SECTIONS, .e_shstrndx = 4 };
    MemCopy(eh.e_ident, ELFMAG, SELFMAG);
    eh.e_ident[EI_CLASS] = ELFCLASS64;
    u8 *file = PushArray(arena, u8, table + sizeof(sh));
    MemCopy(file, &eh, sizeof(eh));
    if (plain.size)
        MemCopy(file + sh[1].sh_offset, plain.str, plain.size);
    MemCopy(file + sh[2].sh_offset, z, zsize);
    MemCopy(file + sh[4].sh_offset, names, sizeof(names));
    MemCopy(file + sh[5].sh_offset, syms, sizeof(syms));
    MemCopy(file + segment, &ph, sizeof(ph));
    MemCopy(file + table, sh, sizeof(sh));
    return Str8(file, table + sizeof(sh));
}

/* A sound file's sections are found whole. One cut short or with wild numbers in it says nothing, or what is in it: it is
 * read out of a program that may be anything. So does one that is cut short or written over while it is open, as a
 * program built anew is */
internal b32 prop_elf(Rng *r, u32 size, Why *why) {
    ArenaTemp t = ScratchGet(0, 0);
    String8 plain = Str8(PushArray(t.arena, u8, size * 50 + 1), rng_below(r, size * 50 + 1));
    for (usize i = 0; i < plain.size; i++)
        plain.str[i] = (u8)rng_below(r, 9);
    String8 bytes = elf_make(t.arena, plain, 0x4000, rng_chance(r, 50));
    b32 sound = rng_chance(r, 20);
    if (!sound) {
        for (u32 hurts = rng_between(r, 1, 3); hurts-- && bytes.size > sizeof(Elf64_Ehdr);) {
            u64 wild[] = {
                0, ~0ull, ~0ull - rng_below(r, 100), bytes.size, bytes.size - rng_below(r, 70), rng_next(r)
            };
            u64 v = wild[rng_below(r, ArrayCount(wild))];
            /* the header, or the table at the end */
            u64 from = rng_chance(r, 40) ? 0 : bytes.size - Min(bytes.size, ELF_SECTIONS * sizeof(Elf64_Shdr));
            u64 at = from + 8 + rng_below(r, 40) * 4;
            if (rng_chance(r, 30))
                bytes.size -= rng_below(r, (u32)bytes.size);
            else if (at + 8 <= bytes.size)
                MemCopy(bytes.str + at, &v, rng_chance(r, 50) ? 8 : 4);
        }
    }
    int fd = memfd_create("elf", MFD_CLOEXEC);
    b32 ok = fd >= 0 && write(fd, bytes.str, bytes.size) == (isize)bytes.size && !lseek(fd, 0, SEEK_SET);
    if (!ok)
        WHY(why, "no file to read");
    ElfFile file = Elf_Open(t.arena, fd);
    if (!sound && file.there && rng_chance(r, 50)) {
        u64 at = rng_below(r, (u32)bytes.size), wild = rng_next(r);
        if (rng_chance(r, 50) ? ftruncate(fd, (off_t)at) : pwrite(fd, &wild, sizeof(wild), (off_t)at) < 0)
            ok = b_false;
    }
    char const *names[] = { ".plain", ".packed", ".nobits", ".names", ".plai", "", ".none" };
    for (u32 i = 0; i < ArrayCount(names) && ok; i++) {
        String8 got = Elf_Section(t.arena, &file, names[i]);
        u64 at = Elf_SectionAddress(&file, names[i]);
        u32 sum = 0; /* (each byte of it can be read: the sanitizers, or a fault, say it if not) */
        for (usize k = 0; k < got.size; k++)
            sum += got.str[k];
        b32 right = i < 2 ? Str8Match(got, plain) && at == (i ? 0 : 0x4000) : i == 3 ? got.size == 39 : !got.size;
        if (sound && !right) {
            WHY(why, "a sound file: %s has %llu bytes (sum %u) at 0x%llx, of %llu", names[i],
                (unsigned long long)got.size, sum, (unsigned long long)at, (unsigned long long)plain.size);
            ok = b_false;
        }
    }
    u32 found = 0, segments, letters = 0;
    for (ElfSymbols it = Elf_Symbols(&file, rng_chance(r, 50)); Elf_NextSymbol(&it); found++)
        for (usize k = 0; k < it.name.size; k++)
            letters += it.name.str[k] != 0;
    Elf64_Phdr const *ph = Elf_Segments(t.arena, &file, &segments);
    if (sound && ok && (found != 2 || letters != 13 || segments != 1 || ph[0].p_vaddr != 0x4000)) {
        WHY(why, "a sound file: %u symbols (%u letters), %u segments", found, letters, segments);
        ok = b_false;
    }
    Elf_Close(&file);
    ScratchRelease(t);
    return ok;
}

/* the time a chain's shape takes, the best of three: n nodes each pointing to the next */
internal f64 chain_ms(u32 n) {
    Nodes nd = { { nodes_read, given_release, 0 }, HEAP_LO + 64, n, 0 };
    nd.words = calloc(n, sizeof(*nd.words));
    for (u32 i = 0; i + 1 < n; i++)
        nd.words[i][0] = node_addr(&nd, i + 1);
    Arena *arena = ArenaAlloc(GB(1));
    Look *look = PushStruct(arena, Look);
    look->arena = arena;
    look->refs = 1;
    look->name = Str8Lit("made-up");
    look->alive = b_true;
    look->count = n;
    look->chunks = PushArray(arena, Chunk, n + 1);
    look->site = PushArray(arena, u32, n + 1);
    for (u32 i = 0; i < n; i++) {
        look->chunks[i] = (Chunk){ node_addr(&nd, i), 48, i, 1, 0, 0, 0 };
        look->site[i] = 1;
    }
    look->site_count = 2;
    look->sites = PushArray(arena, Site, 2);
    look->sites[0].name = Str8Lit("main");
    look->sites[1].name = Str8Lit("node_new");
    look->maps.maps = PushArray(arena, Mapping, 1);
    look->seen = PushArray(arena, MappingSeen, 1);
    f64 best = 1e30;
    for (u32 run = 0; run < 3; run++) {
        struct timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        Look *shape = Shape_Look(look, &nd.memory, (ShapeFrom){ .chunk = node_addr(&nd, 0) });
        clock_gettime(CLOCK_MONOTONIC, &t1);
        if (shape->count != n)
            best = -1;
        Look_Release(shape);
        f64 ms = (f64)(t1.tv_sec - t0.tv_sec) * 1e3 + (f64)(t1.tv_nsec - t0.tv_nsec) / 1e6;
        best = best < 0 ? best : Min(best, ms);
    }
    Look_Release(look);
    free(nd.words);
    return best;
}

/* twice the chain, about twice the time: a step of the walk that goes with the square of the length (it
 * had one: each chunk went the whole way to its structure's first) makes it four times */
internal b32 shape_is_linear(void) {
    f64 once = chain_ms(40000), twice = chain_ms(80000);
    b32 ok = once > 0 && twice > 0 && twice < once * 3 + 20;
    printf("%s  shape: twice the chain takes about twice the time (40,000: %.0f ms, 80,000: %.0f ms)\n",
           ok ? "ok  " : "FAIL", once, twice);
    return ok;
}

/* running MOST: the programs that could be attached to, NAME SAYS PID STARTED (tests/could_open.py) */
internal void running(u32 most) {
    Arena *arena = ArenaAlloc(GB(1));
    RunningProgram *now = PushArray(arena, RunningProgram, most);
    u32 count = Running_List(arena, most, now);
    for (u32 i = 0; i < count; i++)
        printf("%.*s\t%.*s\t%d\t%llu\n", Str8Expand(now[i].name), Str8Expand(now[i].says), now[i].pid,
               (unsigned long long)now[i].started);
    ArenaRelease(arena);
}

/* golden: one small made-up world, said whole at each grain, far out and with every chunk shown. Not
 * what is right (the properties say that), but that nothing changed which was not meant to: compared
 * with tests/golden/ by `just test`, written again by `just golden`, and the difference read */
internal void golden(void) {
    World *w = (World *)calloc(1, sizeof(World));
    Given given = { { given_read, given_release, 0 }, w };
    Rng r = { 2026 };
    b32 added;
    for (u32 i = 0; i < 6; i++)
        world_step(w, &r, 1, &added);
    char const *names[] = { "address", "site" };
    for (u32 g = 0; g < 2; g++) {
        Map *map = Map_Make();
        Map_SetRelative(map, b_true);
        Look *look = world_look(w);
        /* chunks as big as each other are copies here, those of 16 bytes are zeros, and one could not be read */
        ArenaTemp t = ScratchGet(0, 0);
        look->chunks[2].born_ns = BORN_BEFORE;
        CopyCount count = Copies_Begin(t.arena, look->chunks, look->count);
        for (u32 i = 0; i < look->count; i++) {
            u8 *bytes = PushArray(t.arena, u8, look->chunks[i].size);
            bytes[0] = look->chunks[i].size != 16;
            Copies_Add(&count, i, bytes, look->chunks[i].size);
        }
        Copies_Not(&count, 0);
        look->copies = Copies_End(&count);
        ScratchRelease(t);
        Visible far = { 0, 0, 1e6, 1e6, 0.02, 150, Str8(0, 0), { 0 } };
        Map_Build(map, look, &given.memory, g ? View_Site : View_Address, &far);
        printf("==== by %s, far out\n%.*s", names[g], Str8Expand(Map_Index(map)));
        Map_Build(map, look, &given.memory, g ? View_Site : View_Address, 0);
        printf("==== by %s, every chunk shown\n%.*s", names[g], Str8Expand(Map_Index(map)));
        Look_Release(look);
        Map_Release(map);
    }
    free(w);
}

/* An allocator over another (Rust's over malloc, a spec's `over another`): both report a chunk, it is there once, as the lower
 * one's, and gone once. One whose lower one nobody reports is there as its own. As others are, one not over another takes a
 * chunk of the one below for its own (a runtime's, of memory from malloc) */
internal b32 over_another(void) {
    u32 rust = 0, glib = 0;
    for (u32 i = 1; i < Alloc_Count(); i++) {
        if (Str8Match(Alloc_Get(i)->name, Str8Lit("rust")))
            rust = i;
        if (Str8Match(Alloc_Get(i)->name, Str8Lit("glib")))
            glib = i;
    }
    Model *m = Model_Make(0);
#define EVENT(kind_, by_, addr_, size_) { .kind = (kind_) | (by_) << 8, .addr = (addr_), .size = (size_), .time_ns = 5 }
    TapEvent both[] = { EVENT(Tap_Alloc, 0, 0x1000, 64),    EVENT(Tap_Alloc, rust, 0x1000, 60),
                        EVENT(Tap_Alloc, 0, 0x2000, 32),    EVENT(Tap_Alloc, rust, 0x2000, 32),
                        EVENT(Tap_Free, rust, 0x2000, 0),   EVENT(Tap_Free, 0, 0x2000, 0),
                        EVENT(Tap_Alloc, rust, 0x3000, 16), EVENT(Tap_Alloc, 0, 0x4000, 100),
                        EVENT(Tap_Alloc, glib, 0x4000, 50) };
#undef EVENT
    Model_Feed(m, both, ArrayCount(both), 0);
    ModelStats st = Model_Stats(m);
    Chunk one = Model_At(m, 0x1000), gone = Model_At(m, 0x2000), own = Model_At(m, 0x3000), taken = Model_At(m, 0x4000);
    b32 ok = rust && glib && st.live == 3 && !st.unknown_frees && one.size == 64 && !one.allocator && !gone.size &&
             own.allocator == rust && taken.allocator == glib;
    printf("%s  over: a chunk that an allocator and the one below it report is there once, as the lower one's\n",
           ok ? "ok" : "FAILED");
    Model_Stop(m);
    return ok;
}

internal b32 can_wait(void *ctx, TapAsk const *what, b32 freed_twice) {
    (void)ctx, (void)what, (void)freed_twice;
    return b_true;
}

/* one malloc (size) or free (0); does the program stand after it? Then it goes on. waits: the thread whose call waits; 0: it
 * is over */
internal b32 halts_in(Model *m, u64 addr, u64 size, u64 time_ns, i32 waits) {
    TapEvent e = { .kind = size ? Tap_Alloc : Tap_Free,
                   .addr = addr,
                   .size = size,
                   .time_ns = time_ns,
                   .nframes = 1,
                   .frames = { 0x1000 } };
    Model_Feed(m, &e, 1, waits);
    u32 by = 0;
    b32 stands = Model_Halted(m, 0, &by) && by == (u32)waits;
    Model_GoOn(m, 0);
    return stands;
}

/* Attached to: a call that was over before anybody could wait for it halts nothing, and uses nothing up. The limit is told of at
 * the next call that waits; a block that is gone isn't waited for any more, whoever has its address now */
internal b32 halts_too_late(void) {
    CallPath path = { .nframes = 1, .frames = { 0x1000 } };
    b32 ok = b_true;
    WhenMet gone = { 0 };
    Model *m = Model_Make(0);
    Model_AskedBy(m, can_wait, 0);
    halts_in(m, 0x1000, 32, 1, 0);
    halts_in(m, 0x2000, 32, 2, 0);
    Model_HaltWhen(m, &(WhenCond){ .kind = When_MoreLive, .most = 2, .paths = &path, .path_count = 1 }, 1);
    ok = ok && !halts_in(m, 0x3000, 32, 3, 0) && !halts_in(m, 0x3000, 0, 4, 9);
    ok = ok && halts_in(m, 0x4000, 32, 5, 9) && !halts_in(m, 0x4000, 0, 6, 9) && !halts_in(m, 0x4000, 32, 7, 9);
    /* freed in a call that was over */
    WhenCond freed = { .kind = When_Freed, .tag = 7, .addr = 0x1000, .born_ns = 1 };
    Model_HaltWhen(m, &freed, 1);
    ok = ok && !Model_Missed(m, &gone) && !halts_in(m, 0x1000, 0, 8, 0) && Model_Missed(m, &gone) && gone.tag == 7;
    ok = ok && !Model_Missed(m, &gone) && !halts_in(m, 0x1000, 64, 9, 9) && !halts_in(m, 0x1000, 0, 10, 9);
    /* gone, and its address another's, before it was asked for */
    halts_in(m, 0x1000, 64, 11, 0);
    Model_HaltWhen(m, &freed, 1);
    ok = ok && Model_Missed(m, &gone) && !halts_in(m, 0x1000, 0, 12, 9);
    /* and as it should be */
    freed = (WhenCond){ .kind = When_Freed, .addr = 0x2000, .born_ns = 2 };
    Model_HaltWhen(m, &freed, 1);
    ok = ok && halts_in(m, 0x2000, 0, 13, 9) && !Model_Missed(m, &gone);
    printf("%s  halts: a call that was over halts nothing, uses no limit up, and its block isn't taken for the next "
           "one there\n",
           ok ? "ok" : "FAILED");
    Model_Stop(m);
    return ok;
}

/* the state letter of a process; ?: it is gone */
internal char state_of(pid_t pid) {
    char path[64], buf[256];
    snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
    FILE *f = fopen(path, "r");
    usize got = f ? fread(buf, 1, sizeof buf - 1, f) : 0;
    if (f)
        fclose(f);
    buf[got] = 0;
    char *close = strrchr(buf, ')');
    return close && close[1] ? close[2] : '?';
}

/* A program that stands still for heappopotamus runs again when heappopotamus lets it go, is ended or is killed; and its
 * parent, as a shell is that has it in front, is never told that it stopped: it would put it in the background */
internal b32 stands_unheard(void) {
    enum {
        Lets_Go,
        By_Term,
        By_Kill,
        Ways
    };
    char held[Ways], after[Ways];
    b32 heard = b_false;
    for (int way = 0; way < Ways; way++) {
        int ready[2], stands[2];
        if (pipe(ready) != 0 || pipe(stands) != 0)
            return b_false;
        pid_t target = fork();
        if (target == 0) {
            prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY); /* (the one who holds it isn't its parent) */
            (void)!write(ready[1], "r", 1);
            for (;;)
                pause();
        }
        char r;
        (void)!read(ready[0], &r, 1);
        pid_t holder = fork();
        if (holder == 0) {
            Arena *arena = ArenaAlloc(MB(8));
            String8 error = { 0 };
            Proc *p = Proc_Attach(target, 0, arena, &error);
            b32 paused = p && Proc_Pause(p);
            (void)!write(stands[1], paused ? "y" : "n", 1);
            struct timespec ts = { 0, 100 * 1000000 };
            nanosleep(&ts, 0);
            if (way == By_Term || way == By_Kill)
                raise(way == By_Term ? SIGTERM : SIGKILL);
            Proc_Resume(p);
            _exit(0);
        }
        (void)!read(stands[0], &r, 1);
        held[way] = r == 'y' ? state_of(target) : 'n';
        int status = 0;
        heard |= waitpid(target, &status, WNOHANG | WUNTRACED | WCONTINUED) != 0;
        waitpid(holder, &status, 0);
        for (u32 i = 0; i < 100 && (after[way] = state_of(target)) != 'S'; i++) {
            struct timespec ts = { 0, 5 * 1000000 }; /* (a moment for the kernel to let go) */
            nanosleep(&ts, 0);
        }
        heard |= waitpid(target, &status, WNOHANG | WUNTRACED | WCONTINUED) != 0;
        kill(target, SIGKILL);
        waitpid(target, 0, 0);
        close(ready[0]), close(ready[1]), close(stands[0]), close(stands[1]);
    }
    b32 ok = !heard;
    for (int way = 0; way < Ways; way++)
        ok = ok && held[way] == 't' && after[way] == 'S';
    printf("%s  pause: a program stands still for us and runs again, let go (%c %c), when we are ended (%c %c) and "
           "when we "
           "are killed (%c %c); its parent hears of no stop (heard: %s)\n",
           ok ? "ok  " : "FAIL", held[0], after[0], held[1], after[1], held[2], after[2], heard ? "yes" : "no");
    return ok;
}

/* a write while a longer pause holds the program (heap_halt.c): it finds it held, and leaves it so */
internal b32 pause_in_pause(void) {
    pid_t target = fork();
    if (target == 0)
        for (;;)
            pause();
    Arena *arena = ArenaAlloc(MB(8));
    String8 error = { 0 };
    Proc *p = Proc_Attach(target, 0, arena, &error);
    Halt *halt = Halt_Begin(target, 0, b_true, 10000, arena, &error);
    b32 paused = halt && Proc_Pause(p);
    char in = state_of(target);
    Proc_Resume(p);
    char still = state_of(target);
    b32 holds = Halt_Holding(halt);
    Halt_End(halt);
    char after = state_of(target);
    for (u32 i = 0; i < 100 && after != 'S'; i++) {
        struct timespec ts = { 0, 5 * 1000000 }; /* (it runs until it waits again) */
        nanosleep(&ts, 0);
        after = state_of(target);
    }
    kill(target, SIGKILL);
    waitpid(target, 0, 0);
    ArenaRelease(arena);
    b32 ok = paused && holds && in == 't' && still == 't' && after == 'S';
    printf("%s  pause: one within a longer pause leaves that as it is (in it: %c, after it: %c, let go: %c)\n",
           ok ? "ok  " : "FAIL", in, still, after);
    return ok;
}

internal void tstp_exits(int sig) {
    Unused(sig);
    _exit(7);
}

/* A stop of the user's (Ctrl-Z) that comes while a program stands still for heappopotamus reaches the
 * program when it is let go, as if we had not been there: a plain one is stopped, one that blocks the
 * signal runs on, one that handles it has its handler run. And with no stop sent it runs. (Found by the
 * tester: left stopped by us instead, the last two never ran again) */
internal b32 stop_is_kept(void) {
    enum {
        Plain_None,
        Plain_Stop,
        Blocks,
        Handles,
        Ways
    };
    char states[Ways] = { 0 };
    int exited[Ways] = { 0 };
    for (int way = 0; way < Ways; way++) {
        int ready[2];
        if (pipe(ready) != 0)
            return b_false;
        pid_t target = fork();
        if (target == 0) {
            if (way == Blocks) {
                sigset_t set;
                sigemptyset(&set);
                sigaddset(&set, SIGTSTP);
                sigprocmask(SIG_BLOCK, &set, 0);
            }
            if (way == Handles)
                signal(SIGTSTP, tstp_exits);
            (void)!write(ready[1], "r", 1);
            for (;;)
                pause();
        }
        char r;
        (void)!read(ready[0], &r, 1);
        close(ready[0]);
        close(ready[1]);
        Arena *arena = ArenaAlloc(MB(8));
        String8 error = { 0 };
        Proc *p = Proc_Attach(target, 0, arena, &error);
        if (p && Proc_Pause(p)) {
            /* (the plain one by SIGSTOP: a SIGTSTP is not obeyed in a process group without a shell
             * over it, which is how tests are often run) */
            if (way != Plain_None)
                kill(target, way == Plain_Stop ? SIGSTOP : SIGTSTP);
            Proc_Resume(p);
        }
        /* (a slow machine takes longer than a moment until the signal has done what it does) */
        int status = 0;
        b32 ended = b_false;
        for (u32 i = 0; i < 40 && !ended && states[way] != "STSx"[way]; i++) {
            struct timespec ts = { 0, 50 * 1000000 };
            nanosleep(&ts, 0);
            ended = waitpid(target, &status, WNOHANG) == target;
            states[way] = !ended ? state_of(target) : WIFEXITED(status) ? 'x' : '?';
        }
        exited[way] = states[way] == 'x' ? WEXITSTATUS(status) : 0;
        if (!ended) {
            kill(target, SIGKILL);
            waitpid(target, 0, 0);
        }
        ArenaRelease(arena);
    }
    b32 ok = states[Plain_None] == 'S' && states[Plain_Stop] == 'T' && states[Blocks] == 'S' &&
             states[Handles] == 'x' && exited[Handles] == 7;
    printf("%s  stop: the user's stop that came while a program stood still for us reaches it after (no stop: %c; "
           "plain: %c; it blocks the signal: %c; it handles it: %c)\n",
           ok ? "ok  " : "FAIL", states[Plain_None], states[Plain_Stop], states[Blocks], states[Handles]);
    return ok;
}

/* Objects by address (Runtime.objects_at): what a runtime leaves alone is empty, whatever lay there before; one that can't say it
 * is asked nothing, and so is nobody for too many at once */
internal u32 g_objects_asked;
internal b32 made_up_objects(Proc *p, Chunk const *chunks, u32 n, Arena *arena, u64 const *addrs, u32 count,
                             Object *out, Field *field_of, ObjectLife *life) {
    Unused(p), Unused(chunks), Unused(n), Unused(arena);
    g_objects_asked++;
    for (u32 i = 0; i < count; i++)
        if (addrs[i] % 2 == 0) {
            out[i] = (Object){ .addr = addrs[i], .key = Str8Lit("Made") };
            field_of[i].name = Str8Lit("age");
            life[i] = Life_Living;
        }
    return addrs[0] != 0; /* (0: it noticed half way that it can't) */
}

internal b32 objects_by_address(void) {
    enum {
        N = RUNTIME_ADDRS + 1
    };
    static u64 addrs[N];
    static Object out[N], none;
    static Field fields[N];
    static ObjectLife life[N];
    for (u32 i = 0; i < N; i++)
        addrs[i] = 0x1000 + i;
    Runtime tells = { .name = "made", .objects_at = made_up_objects }, silent = { .name = "silent" };
    TypeSource s = { .rt = &tells };
    memset(out, 0x5a, sizeof out), memset(fields, 0x5a, sizeof fields), memset(life, 0x5a, sizeof life);
    b32 ok = Source_ObjectsAt(&s, 0, addrs, RUNTIME_ADDRS, out, fields, life) && g_objects_asked == 1;
    for (u32 i = 0; i < RUNTIME_ADDRS; i++) {
        b32 known = i % 2 == 0;
        ok = ok && (known ? Str8Match(out[i].key, Str8Lit("Made")) && life[i] == Life_Living
                          : !memcmp(&out[i], &none, sizeof none) && !fields[i].name.size && life[i] == Life_Unknown);
    }
    b32 most = !Source_ObjectsAt(&s, 0, addrs, N, out, fields, life) && g_objects_asked == 1 && !out[0].key.size;
    addrs[0] = 0;
    most = most && !Source_ObjectsAt(&s, 0, addrs, 4, out, fields, life) && !out[0].key.size && !out[2].key.size &&
           !fields[2].name.size && life[2] == Life_Unknown;
    s.rt = &silent;
    memset(out, 0x5a, sizeof out);
    b32 cant = !Source_ObjectsAt(&s, 0, addrs, 4, out, fields, life) && !out[0].key.size && !out[3].addr;
    printf("%s  objects by address: what isn't known is empty (%s), as with too many at once and where it gives up "
           "half way (%s) and of a runtime "
           "that can't "
           "tell (%s)\n",
           ok && most && cant ? "ok  " : "FAIL", ok ? "yes" : "no", most ? "yes" : "no", cant ? "yes" : "no");
    return ok && most && cant;
}

/* What each machine answers (src/arch.h), all of them asked on whichever this is */
internal b32 machines_answer(void) {
    u64 cfa = 0, to, held, below, mmapped_x86 = 0x7ffff7e00000, mmapped_arm = 0xfffff7e00000;
    struct {
        char const *what;
        b32 holds;
    } c[] = {
        { "x86-64: a mapping's address is one", Arch_IsAddress(&Arch_X86_64, mmapped_x86) },
        { "x86-64: arm64's is none", !Arch_IsAddress(&Arch_X86_64, mmapped_arm) },
        { "arm64: a mapping's address is one", Arch_IsAddress(&Arch_Arm64, mmapped_arm) },
        { "arm64: the kernel's is none", !Arch_IsAddress(&Arch_Arm64, 0xffff000000000000) },
        { "x86-64: the canonical address, past the record",
          Arch_FrameBase(&Arch_X86_64, 0x1000, &cfa) && cfa == 0x1010 },
        { "x86-64: a call says where it leads",
          Arch_Calls(&Arch_X86_64, (u8 const[8]){ 0x90, 0x90, 0x90, 0xe8, 0xf0, 0xff, 0xff, 0xff }, 0x2000, &to,
                     &held) &&
              to == 0x1ff0 && !held },
        { "x86-64: or by which word it does",
          Arch_Calls(&Arch_X86_64, (u8 const[8]){ 0x90, 0x90, 0xff, 0x15, 0x10, 0, 0, 0 }, 0x2000, &to, &held) && !to &&
              held == 0x2010 },
        { "x86-64: a call by a register is one",
          Arch_Calls(&Arch_X86_64, (u8 const[8]){ 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0xff, 0xd3 }, 0x2000, &to,
                     &held) &&
              !to && !held },
        { "x86-64: a jump isn't",
          !Arch_Calls(&Arch_X86_64, (u8 const[8]){ 0x90, 0x90, 0x90, 0xe9, 1, 0, 0, 0 }, 0x2000, &to, &held) },
        { "x86-64: a call in the linker's tables says where it leads, by a word",
          Arch_Jumps(&Arch_X86_64, (u8 const[16]){ 0xff, 0x25, 0x10, 0, 0, 0, 0x66 }, 0x2000, &held) &&
              held == 0x2016 },
        { "x86-64: behind endbr64, too",
          Arch_Jumps(&Arch_X86_64, (u8 const[16]){ 0xf3, 0x0f, 0x1e, 0xfa, 0xff, 0x25, 0xf0, 0xff, 0xff, 0xff }, 0x2000,
                     &held) &&
              held == 0x1ffa },
        { "x86-64: a function that begins with something else is none",
          !Arch_Jumps(&Arch_X86_64, (u8 const[16]){ 0x55, 0x48, 0x89, 0xe5 }, 0x2000, &held) },
        { "x86-64: how far a function moves its stack pointer: three pushes and sub $0x20",
          Arch_StackBelow(&Arch_X86_64, (u8 const[]){ 0x41, 0x57, 0x41, 0x56, 0x53, 0x48, 0x83, 0xec, 0x20 }, 0, 9,
                          &below) &&
              below == 0x38 },
        { "x86-64: with other work between them",
          Arch_StackBelow(&Arch_X86_64, (u8 const[]){ 0x41, 0x55, 0x48, 0x63, 0xff, 0x48, 0x83, 0xec, 0x10 }, 0, 9,
                          &below) &&
              below == 0x18 },
        { "x86-64: up to a system call of its own, past a number of 16 bits",
          Arch_StackBelow(&Arch_X86_64, (u8 const[]){ 0x53, 0x66, 0xb8, 0x68, 0x50, 0x0f, 0x05, 0x90 }, 0, 8, &below) &&
              below == 8 },
        { "x86-64: with nothing on the stack, as in glibc's nanosleep",
          Arch_StackBelow(&Arch_X86_64, (u8 const[]){ 0x31, 0xff, 0xe8, 0, 0, 0, 0 }, 0, 7, &below) && !below },
        { "x86-64: behind a nop of ten bytes, and one of 16 bytes moved to the stack",
          Arch_StackBelow(&Arch_X86_64, (u8 const[]){ 0x90, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0,    0,    0,    0,
                                                      0,    0x53, 0xf3, 0x0f, 0x6f, 0x07, 0x48, 0x83, 0xec, 0x10 },
                          0, 20, &below) &&
              below == 0x18 },
        { "x86-64: a stack pointer that is rounded isn't followed",
          !Arch_StackBelow(&Arch_X86_64, (u8 const[]){ 0x48, 0x83, 0xe4, 0xc0, 0x48, 0x83, 0xec, 0x40 }, 0, 8,
                           &below) },
        { "arm64: a call says what it calls, forward and back",
          Arch_Calls(&Arch_Arm64, (u8 const[8]){ 0x84, 0, 0x80, 0xd2, 0x56, 0, 0, 0x94 }, 0x86c, &to, &held) &&
              to == 0x9c0 && !held &&
              Arch_Calls(&Arch_Arm64, (u8 const[8]){ 0x1f, 0x20, 0x03, 0xd5, 0x74, 0xff, 0xff, 0x97 }, 0x9e4, &to,
                         &held) &&
              to == 0x7b0 },
        { "arm64: a call by a register is one, and doesn't say of what",
          Arch_Calls(&Arch_Arm64, (u8 const[8]){ 0, 0, 0, 0, 0x60, 0x02, 0x3f, 0xd6 }, 0x2000, &to, &held) && !to &&
              !held },
        { "arm64: a jump is no call",
          !Arch_Calls(&Arch_Arm64, (u8 const[8]){ 0, 0, 0, 0, 0xff, 0xff, 0xff, 0x17 }, 0x2000, &to, &held) &&
              !Arch_Calls(&Arch_Arm64, (u8 const[8]){ 0, 0, 0, 0, 0xc0, 0x03, 0x5f, 0xd6 }, 0x2000, &to, &held) },
        { "arm64: the linker's jump, by the word that it loads, and behind bti",
          Arch_Jumps(&Arch_Arm64,
                     (u8 const[16]){ 0x10, 0x01, 0, 0x90, 0x11, 0x0e, 0x40, 0xf9, 0x10, 0x62, 0, 0x91, 0x20, 0x02, 0x1f,
                                     0xd6 },
                     0x2010, &held) &&
              held == 0x22018 &&
              Arch_Jumps(&Arch_Arm64,
                         (u8 const[16]){ 0x5f, 0x24, 0x03, 0xd5, 0x10, 0x01, 0, 0x90, 0x11, 0x0e, 0x40, 0xf9, 0x10,
                                         0x62, 0, 0x91 },
                         0x2010, &held) &&
              held == 0x22018 },
        { "arm64: how far a function moves its stack pointer: mov x29, sp and sub 0x20; add x29, sp, 0x10 and no more",
          Arch_StackBelow(&Arch_Arm64, (u8 const[]){ 0xfd, 0x03, 0, 0x91, 0xff, 0x83, 0, 0xd1, 0x56, 0, 0, 0x94 }, 4,
                          12, &below) &&
              below == 0x20 &&
              Arch_StackBelow(&Arch_Arm64, (u8 const[]){ 0xfd, 0x43, 0, 0x91, 0xf3, 0x03, 0, 0x2a, 0x56, 0, 0, 0x94 },
                              4, 12, &below) &&
              below == 0x10 },
        { "arm64: a stack pointer that is rounded isn't followed, nor one without the frame pointer's beginning",
          !Arch_StackBelow(&Arch_Arm64, (u8 const[]){ 0xfd, 0x03, 0, 0x91, 0x3f, 0xe5, 0x7a, 0x92 }, 4, 8, &below) &&
              !Arch_StackBelow(&Arch_Arm64, (u8 const[]){ 0xfd, 0x7b, 0xbf, 0xa9 }, 4, 4, &below) },
        { "arm64: the canonical address is not fixed", !Arch_FrameBase(&Arch_Arm64, 0x1000, &cfa) },
        { "x86-64: rbp is the frame pointer, x29's number is not",
          Arch_IsFpRegister(&Arch_X86_64, 0x56) && !Arch_IsFpRegister(&Arch_X86_64, 0x6d) },
        { "arm64: x29 is, rbp's number is not",
          Arch_IsFpRegister(&Arch_Arm64, 0x6d) && !Arch_IsFpRegister(&Arch_Arm64, 0x56) },
        { "arm64: a signed return address, without its signature",
          Arch_ReturnAddress(&Arch_Arm64, 0x002baaaaaaab1234) == 0xaaaaaaab1234 &&
              Arch_IsAddress(&Arch_Arm64, Arch_ReturnAddress(&Arch_Arm64, 0xffabfffff7e01234)) },
        { "x86-64: a return address as it is", Arch_ReturnAddress(&Arch_X86_64, 0x7ffff7e01234) == 0x7ffff7e01234 },
        { "a page: a power of two, 4 KB at the least",
          Arch_PageSize() >= 4096 && !(Arch_PageSize() & (Arch_PageSize() - 1)) },
        { "this machine is one of them", Arch_Here() == &Arch_X86_64 || Arch_Here() == &Arch_Arm64 },
    };
    b32 ok = b_true;
    for (u32 i = 0; i < ArrayCount(c); i++)
        if (!c[i].holds) {
            printf("FAIL  machines: %s\n", c[i].what);
            ok = b_false;
        }
    if (ok)
        printf("ok    machines: each answers for itself, on whichever this is (%s; %u answers)\n", Arch_Here()->name,
               (u32)ArrayCount(c));
    return ok;
}

/* ---- chunks with the very same content (heap_copies.c) ---- */

/* made-up chunks of few sizes and few contents, handed over in pieces, against every two of them compared */
internal b32 prop_copies(Rng *r, u32 size, Why *why) {
    ArenaTemp t = ScratchGet(0, 0);
    u32 n = rng_below(r, 4 + size * 12);
    Chunk *chunks = PushArray(t.arena, Chunk, n + 1);
    u8 **bytes = PushArray(t.arena, u8 *, n + 1), *not = PushArray(t.arena, u8, n + 1);
    u64 at = HEAP_LO;
    CopyCount c = Copies_Begin(t.arena, chunks, n);
    for (u32 i = 0; i < n; i++) {
        b32 of_signs = rng_chance(r, 30);
        u64 is = of_signs ? 8 * rng_between(r, 1, 3) : rng_chance(r, 10) ? rng_between(r, 60, 70) : rng_below(r, 20);
        chunks[i] =
            (Chunk){ .addr = at, .size = is, .born_ns = rng_chance(r, 20) ? BORN_BEFORE : 1000 + rng_below(r, 50) };
        at += Max(AlignUpPow2(is, 16), 16);
        bytes[i] = PushArray(t.arena, u8, is + 8);
        /* (alike but for one byte, at either end or between: the first contents to be taken for one another) */
        if (is && rng_chance(r, 70))
            bytes[i][rng_below(r, 3) * (is - 1) / 2] = (u8)rng_below(r, 3);
        /* or numbers alike but for their signs, as (x, y) and (x, -y): a sum that mixes poorly takes those for the same */
        for (u64 k = 3, signs = rng_below(r, 64); of_signs && k < is; k += 4, signs >>= 1)
            bytes[i][k] = (u8)(0x3f | (signs & 1) << 7);
        for (u32 k = 0; k < 8; k++)
            bytes[i][is + k] = 0xee; /* what is behind it is no part of it */
        u32 how = rng_below(r, 12);
        if (how == 0) {
            Copies_Not(&c, i);
            not[i] = 1;
        }
        if (how == 1 && is > 8) { /* not all of it came */
            Copies_Add(&c, i, bytes[i], 8);
            not[i] = 2;
            continue;
        }
        for (u64 off = 0; off < is;) {
            u64 piece = how & 1 ? is : 8 * rng_between(r, 1, 4);
            piece = Min(piece, is - off);
            Copies_Add(&c, i, bytes[i] + off, piece);
            off += piece;
        }
    }
    Copies *copies = Copies_End(&c);
    u64 *like;
    b32 ok = b_true;
    u8 *is = Copies_Of(t.arena, copies, chunks, n, &like);
    for (u32 i = 0; i < n && ok; i++) {
        u32 want = COPY_NO;
        u64 want_like = 0;
        b32 zero = chunks[i].size != 0;
        for (u64 k = 0; k < chunks[i].size; k++)
            zero = zero && !bytes[i][k];
        if (not[i])
            want = not[i] == 1 ? COPY_NOT : COPY_NO;
        else if (zero)
            want = COPY_ZERO;
        for (u32 k = 0; k < i && !want && !not[i] && chunks[i].size; k++)
            if (!not[k] && chunks[k].size == chunks[i].size && !memcmp(bytes[k], bytes[i], chunks[i].size)) {
                want = COPY_YES;
                want_like = chunks[k].addr;
            }
        if (is[i] != want || like[i] != want_like) {
            WHY(why, "chunk %u of %llu bytes: told %u like 0x%llx, and it is %u like 0x%llx", i,
                (unsigned long long)chunks[i].size, is[i], (unsigned long long)like[i], want,
                (unsigned long long)want_like);
            ok = b_false;
        }
    }
    /* seen later: some are gone, and at some addresses is another by now */
    u64 latest = 0;
    for (u32 i = 0; i < n; i++)
        latest = chunks[i].born_ns == BORN_BEFORE ? latest : Max(latest, chunks[i].born_ns);
    Chunk *later = PushArray(t.arena, Chunk, n + 1);
    u32 *was = PushArray(t.arena, u32, n + 1), left = 0;
    for (u32 i = 0; i < n; i++) {
        if (rng_chance(r, 30))
            continue;
        was[left] = i;
        later[left] = chunks[i];
        if (rng_chance(r, 30))
            later[left].born_ns = latest + 1;
        left++;
    }
    u8 *then = Copies_Of(t.arena, copies, later, left, 0);
    for (u32 i = 0; i < left && ok; i++) {
        u32 want = later[i].born_ns != BORN_BEFORE && later[i].born_ns > latest ? COPY_NO : is[was[i]];
        if (then[i] != want) {
            WHY(why, "seen later, chunk %u is told as %u, not %u", was[i], then[i], want);
            ok = b_false;
        }
    }
    Copies_Release(copies);
    ScratchRelease(t);
    return ok;
}

/* a made-up program of small chunks and of some bigger than is read at once, each with its bytes; of some not all can be read */
typedef struct {
    Memory memory;
    Chunk const *chunks;
    u32 count;
    u8 *const *bytes;
    u8 const *gone;
} Bytes;

internal void bytes_read(Memory *mem, u64 const *addr, u8 *const *dst, u32 const *len, u32 *got, b32 *late, u32 count) {
    Bytes const *b = (Bytes const *)mem;
    for (u32 i = 0; i < count; i++) {
        i64 at = Look_ChunkAt(b->chunks, b->count, addr[i]);
        got[i] = 0;
        late[i] = b_false;
        if (at < 0)
            continue;
        u64 off = addr[i] - b->chunks[at].addr;
        /* (it goes at its end, which of a big one is another piece than its beginning) */
        got[i] = b->gone[at] && off + len[i] == b->chunks[at].size ? len[i] / 2 : len[i];
        MemCopy(dst[i], b->bytes[at] + off, got[i]);
    }
}

/* the same of a heap as it is gone through for who points to whom */
internal b32 prop_copies_read(Rng *r, u32 size, Why *why) {
    ArenaTemp t = ScratchGet(0, 0);
    Look *look = PushStruct(t.arena, Look);
    u32 n = 1 + rng_below(r, 4 + size * 60);
    look->count = n;
    look->chunks = PushArray(t.arena, Chunk, n + 1);
    look->site = PushArray(t.arena, u32, n + 1);
    look->site_count = 1;
    look->sites = PushArray(t.arena, Site, 1);
    u8 **bytes = PushArray(t.arena, u8 *, n + 1), *gone = PushArray(t.arena, u8, n + 1);
    u64 at = HEAP_LO;
    for (u32 i = 0; i < n; i++) {
        u64 is = i < 5              ? rng_between(r, 1, 3) * KB(700) + rng_below(r, 2)
                 : rng_chance(r, 5) ? KB(5)
                                    : rng_between(r, 1, 40);
        look->chunks[i] = (Chunk){ .addr = at, .size = is, .born_ns = i };
        at += AlignUpPow2(is, 16) + 16;
        bytes[i] = PushArray(t.arena, u8, is);
        if (rng_chance(r, 70))
            bytes[i][rng_below(r, 3) * (is - 1) / 2] = (u8)rng_below(r, 3);
        gone[i] = rng_chance(r, 10);
    }
    Bytes b = { .memory = { .read = bytes_read }, .chunks = look->chunks, .count = n, .bytes = bytes, .gone = gone };
    b32 all_read, ok = b_true;
    u64 in_swap;
    SiteLink *links;
    u32 link_count;
    HeldBy *by;
    Copies *copies;
    Look_Held(t.arena, look, &b.memory, &all_read, &in_swap, &links, &link_count, &by, &copies);
    u8 *is = Copies_Of(t.arena, copies, look->chunks, n, 0);
    for (u32 i = 0; i < n && ok; i++) {
        u64 of = look->chunks[i].size;
        u32 want = gone[i] ? COPY_NOT : COPY_ZERO;
        for (u64 k = 0; k < of && want == COPY_ZERO; k++)
            want = bytes[i][k] ? COPY_NO : COPY_ZERO;
        for (u32 k = 0; k < i && want == COPY_NO; k++)
            want = !gone[k] && look->chunks[k].size == of && !memcmp(bytes[k], bytes[i], of) ? COPY_YES : COPY_NO;
        if (is[i] != want) {
            WHY(why, "chunk %u of %llu bytes is told as %u, not %u", i, (unsigned long long)of, is[i], want);
            ok = b_false;
        }
    }
    Copies_Release(copies);
    HeldBy_Release(by);
    ScratchRelease(t);
    return ok;
}

/* ---- a size that the program says, and that is nonsense ---- */

/* So many bytes as an arena has no room for: none, and what was in it stays as it was. Of numbers near 4 GB, too, where so
 * much and a little more is next to nothing in 32 bits. (Its child's memory, which is ours as it was) */
internal b32 sizes_are_bounded(void) {
    static u8 theirs[4096];
    memset(theirs, 0xab, sizeof(theirs));
    pid_t target = fork();
    if (target == 0)
        for (;;)
            pause();
    Arena *arena = ArenaAlloc(GB(1)), *small = ArenaAlloc(KB(64));
    String8 error;
    Proc *p = target > 0 ? Proc_Attach(target, 0, arena, &error) : 0;
    u8 *before = PushArray(small, u8, 64), *right = p ? Rt_ReadBytes(p, small, (u64)(usize)theirs, 4096) : 0;
    b32 ok = right && right[0] == 0xab && right[4095] == 0xab;
    usize pos = ArenaPos(small);
    u32 const sizes[] = { ~0u, ~0u - 6, ~0u - 7, ~0u - 8, 1u << 31, (u32)KB(64) };
    for (u32 i = 0; p && i < ArrayCount(sizes); i++)
        ok = ok && !Rt_ReadBytes(p, small, (u64)(usize)theirs, sizes[i]) && ArenaPos(small) == pos;
    for (u32 i = 0; i < 64; i++)
        ok = ok && !before[i];
    ok = ok && ArenaFits(small, KB(64) - pos) && !ArenaFits(small, KB(64) - pos + 1) && !ArenaFits(small, ~(usize)0);
    Proc_Stop(p);
    if (target > 0) {
        kill(target, SIGKILL);
        waitpid(target, 0, 0);
    }
    ArenaRelease(small);
    ArenaRelease(arena);
    printf(ok ? "ok    sizes: as many bytes as nobody has are not read\n"
              : "FAIL  sizes: a size that is nonsense is not refused, or a good one is\n");
    return ok;
}

/* ---- which object is which (heap_same.c) ---- */

enum {
    PEOPLE = 400
};

/* so many people: a number of their own (or one of a few), one of three towns, an age that some change. From `first` on, in an order of
 * its own */
internal void people(Arena *arena, HeapObject *out, u32 first, u32 look, b32 numbers) {
    for (u32 i = 0; i < PEOPLE; i++) {
        u32 who = first + (i * 7 + look * 13) % PEOPLE;
        ObjectField *f = PushArray(arena, ObjectField, 3);
        f[0].says = Str8F(arena, "%u", numbers ? 5000 + who * 3 : who % 7);
        f[1].says = Str8F(arena, "town %u", who % 3);
        f[2].says = Str8F(arena, "%u", !numbers ? who % 5 : who % 20 ? who % 90 : who % 90 + look);
        out[i] = (HeapObject){ .addr = 0x1000 + i * 32, .when = look, .fields = f, .field_count = 3 };
    }
}

internal b32 same_is_same(void) {
    Arena *arena = ArenaAlloc(GB(1));
    HeapObject *a = PushArray(arena, HeapObject, PEOPLE), *b = PushArray(arena, HeapObject, PEOPLE);
    enum {
        CASES = 10
    };
    char const *what[CASES] = {
        "all known again, moved, a value changed",
        "ten gone, ten come, each told, once the number is known to be fixed",
        "lookalikes: none claimed to be known, none new",
        "no collection between: by its place, whatever it says",
        "nothing moves: ten freed and their places given to ten others, whose numbers are fixed",
        "nothing moves: a place where another number stands now isn't claimed, before it is known to be fixed",
        "nothing moves: what stands in a freed one's place points to the same address, which tells nothing",
        "nothing moves: the new first of a list leads to the same next one as the old first did, and isn't it",
        "nothing moves: a block with another birth is another, and with the same one the same, whatever it says",
        "nothing moves: what is another in all of them at once is no news: each may be the one it was, and that is "
        "said",
    };
    b32 ok = b_true;
    u64 *blocks = PushArray(arena, u64, PEOPLE), *blocks_now = PushArray(arena, u64, PEOPLE);
    SameLearnt learnt = { 0 };
    for (u32 c = 0; c < CASES; c++) {
        b32 numbers = c != 2;
        u32 come = c == 1 ? 10 : 0, wrong = 0, known = 0, fresh = 0, left = 0;
        people(arena, a, 0, 1, numbers);
        people(arena, b, come, c >= 3 ? 1 : 2, numbers);
        if (c >= 4) { /* ten places are others' */
            come = 10, learnt = (SameLearnt){ .columns = 4, .kept = { c == 4 ? 1000 : 0 } };
            for (u32 i = 0; i < PEOPLE; i++) {
                a[i].when = b[i].when = 0;
                if ((i * 7 + 13) % PEOPLE < 10)
                    b[i].fields[0].says = Str8F(arena, "%u", 90000 + i), b[i].fields[1].says = Str8Lit("elsewhere");
                if (c == 6) /* (the buffer of each, which the new one got, too) */
                    a[i].fields[2].says = b[i].fields[2].says = Str8F(arena, "0x5555%08x", i * 5008);
                if (c == 7)
                    a[i].fields[2].says = b[i].fields[2].says = Str8F(arena, "{%u}", i * 3);
                if (c == 9)
                    b[i].fields[0].says = Str8F(arena, "%u", 70000 + i);
                blocks[i] = blocks_now[i] = c == 8 ? 100 + i : 0;
                if (c == 8 && (i * 7 + 13) % PEOPLE < 10)
                    blocks_now[i] = 100 + PEOPLE + i;
                else if (c == 8)
                    b[i].fields[0].says = Str8Lit("counted on");
            }
        }
        if (c == 1) { /* seen where none moved: the numbers stay */
            SameLook same = Same_Look(arena, a, blocks, PEOPLE);
            Same_Tell(arena, &same, &same, &learnt);
        }
        for (u32 i = 0; c == 3 && i < PEOPLE; i++)
            b[i].fields[0].says = Str8Lit("another");
        SameLook before = Same_Look(arena, a, blocks, PEOPLE), now = Same_Look(arena, b, blocks_now, PEOPLE);
        SameSaid said = Same_Tell(arena, &before, &now, &learnt);
        for (u32 i = 0; i < PEOPLE; i++) {
            u32 who_now = (c == 1 ? come : 0) + (i * 7 + (c >= 3 ? 1 : 2) * 13) % PEOPLE;
            if (c >= 4 && who_now < 10) /* (the other one there) */
                who_now += PEOPLE;
            if (said.how[i] == Same_Known) {
                known++;
                wrong += ((u32)said.was[i] * 7 + 13) % PEOPLE != who_now;
            }
            fresh += said.how[i] == Same_New;
            wrong += said.how[i] == Same_New && who_now < PEOPLE;
            left += said.left[i] == 1;
            wrong += said.left[i] == 1 && (i * 7 + 13) % PEOPLE >= come;
        }
        u32 told = c >= 5 && c < 8 ? 0 : come;
        /* (in the list the numbers are learnt to be fixed on the way: from then on the others are new) */
        b32 holds = !wrong && known == (c == 2 ? 0 : PEOPLE - come) && left == fresh &&
                    (c == 7 ? fresh + said.unsure == come : fresh == told) && (c < 5 || c >= 7 || said.unsure == come);
        if (c == 9) {
            holds = said.unsure == PEOPLE;
            for (u32 i = 0; i < PEOPLE; i++)
                holds = holds && said.how[i] == Same_Perhaps && said.was[i] == (i32)i && !said.left[i];
        }
        if (!holds)
            printf("FAIL  same: %s (%u known, %u new, %u gone, %u wrong)\n", what[c], known, fresh, left, wrong);
        ok = ok && holds;
    }
    if (ok)
        printf("ok    same: an object is known again by what it says, or it isn't claimed (%u cases)\n", (u32)CASES);
    ArenaRelease(arena);
    return ok;
}

int main(int argc, char **argv) {
    if (argc > 2 && !strcmp(argv[1], "running")) {
        running((u32)atoi(argv[2]));
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "golden")) {
        golden();
        return 0;
    }
    prop_run("boxes: every node one box, inside its parent's, none over another", 300, 12, prop_boxes);
    prop_run("still: the same seen again comes to rest, the same map and no change", 200, 12, prop_still);
    prop_run("steady: a block held by the reader stays, and none is cut for a chunk more", 300, 12, prop_steady);
    prop_run("pause: the map as it was, its bytes as they were, and the change told after", 200, 10, prop_pause);
    prop_run("shape: what a chunk reaches, those chunks and no other, and their map holds", 300, 12, prop_shape);
    prop_run("names: a structure of a known shape, from any chunk of it, is named for what it is", 400, 12, prop_names);
    prop_run("copies: chunks with the very same content, and those of zeros, as every two compared", 2000, 12,
             prop_copies);
    prop_run("copies: the same, counted as the heap is gone through for who points to whom", 60, 12, prop_copies_read);
    prop_run("elf: a file's sections as they are, and of a broken one nothing that is not in it", 2000, 12, prop_elf);
    if ((!getenv("PROP_ONLY") || strstr("linear", getenv("PROP_ONLY"))) && !shape_is_linear())
        g_props_failed = 1;
    if ((!getenv("PROP_ONLY") || strstr("machines", getenv("PROP_ONLY"))) && !machines_answer())
        g_props_failed = 1;
    if ((!getenv("PROP_ONLY") || strstr("sizes", getenv("PROP_ONLY"))) && !sizes_are_bounded())
        g_props_failed = 1;
    if ((!getenv("PROP_ONLY") || strstr("same", getenv("PROP_ONLY"))) && !same_is_same())
        g_props_failed = 1;
    if ((!getenv("PROP_ONLY") || strstr("over", getenv("PROP_ONLY"))) && !over_another())
        g_props_failed = 1;
    if ((!getenv("PROP_ONLY") || strstr("halts", getenv("PROP_ONLY"))) && !halts_too_late())
        g_props_failed = 1;
    if ((!getenv("PROP_ONLY") || strstr("letgo", getenv("PROP_ONLY"))) && !stands_unheard())
        g_props_failed = 1;
    if ((!getenv("PROP_ONLY") || strstr("stopkept", getenv("PROP_ONLY"))) && !stop_is_kept())
        g_props_failed = 1;
    if ((!getenv("PROP_ONLY") || strstr("objectsat", getenv("PROP_ONLY"))) && !objects_by_address())
        g_props_failed = 1;
    if ((!getenv("PROP_ONLY") || strstr("inpause", getenv("PROP_ONLY"))) && !pause_in_pause())
        g_props_failed = 1;
    return g_props_failed ? 1 : 0;
}
