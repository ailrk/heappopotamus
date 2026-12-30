/*
 * What the map says of each box beside its size: what gained bytes and kept them, copies, how tight its chunks lie, what the reader
 * chose or looked for; and the tabs a box has.
 */

#include "heap_build.h"
#include "heap_code.h"

#include <stdlib.h>

/* ---- the layers ---- */

/* the middle one of n numbers (v is put in disorder) */
internal u64 middle_of(u64 *v, u32 n) {
    u32 lo = 0, hi = n - 1, want = n / 2;
    while (lo < hi) {
        u64 pivot = v[lo + (hi - lo) / 2];
        u32 i = lo, j = hi;
        while (i <= j) {
            while (v[i] < pivot)
                i++;
            while (v[j] > pivot)
                j--;
            if (i <= j) {
                u64 swap = v[i];
                v[i] = v[j];
                v[j] = swap;
                i++;
                if (!j)
                    break;
                j--;
            }
        }
        if (want <= j)
            hi = j;
        else if (want >= i)
            lo = i;
        else
            break;
    }
    return v[want];
}

/* the first `digits` digits of a number and noughts after. A tint goes by the rank of a value among the
 * different values there are: with few different ones, a site of 60 KB and one of 2 MB are far apart,
 * where among a thousand buckets' exact sizes they would be the two darkest and look the same. And a
 * value that creeps does not change at every look */
u64 Map_Rounded(u64 v, u32 digits) {
    u64 unit = 1, top = digits == 1 ? 10 : 100;
    while (v / unit >= top)
        unit *= 10;
    return v / unit * unit;
}

internal GrowRow *grow_row(Map *map, u64 key, b32 make) {
    /* (looked for from where the last one was found: they are asked for in the order they came) */
    for (u32 i = 0; i < map->grow_count; i++) {
        u32 at = (map->grow_next + i) % map->grow_count;
        if (map->grow[at].key == key) {
            map->grow_next = at + 1;
            return &map->grow[at];
        }
    }
    if (!make || map->grow_count >= 4096)
        return 0; /* (thousands of regions: those past them have no growth told) */
    if (map->grow_count == map->grow_cap) {
        u32 cap = map->grow_cap ? map->grow_cap * 2 : 64;
        GrowRow *more = PushArray(map->keep, GrowRow, cap);
        if (map->grow_count)
            MemCopy(more, map->grow, (usize)map->grow_count * sizeof(GrowRow));
        map->grow = more;
        map->grow_cap = cap;
    }
    GrowRow *row = &map->grow[map->grow_count++];
    MemZero(row, sizeof(*row));
    row->key = key;
    return row;
}

GrowNow Grow_Begin(Map *map, u64 serial) {
    /* (one look built again, as in a pause, is said as at the moment it was first built: its values are
     * of then, and the clock going on changes none of them) */
    b32 fresh = serial + 1 != map->grow_serial;
    u64 now = fresh || !map->grow_now ? Map_Clock() : map->grow_now;
    if (fresh)
        map->grow_now = now;
    b32 tick = fresh && (!map->grow_ticks || now - map->grow_ms[map->grow_ticks - 1] >= GROW_STEP);
    if (tick) {
        if (map->grow_ticks == GROW_TICKS) {
            MemMove(map->grow_ms, map->grow_ms + 1, (GROW_TICKS - 1) * sizeof(u64));
            for (u32 i = 0; i < map->grow_count; i++) {
                MemMove(map->grow[i].low, map->grow[i].low + 1, (GROW_TICKS - 1) * sizeof(u64));
                MemMove(map->grow[i].high, map->grow[i].high + 1, (GROW_TICKS - 1) * sizeof(u64));
            }
            map->grow_ticks--;
        }
        for (u32 i = 0; i < map->grow_count; i++)
            map->grow[i].low[map->grow_ticks] = map->grow[i].high[map->grow_ticks] = 0;
        map->grow_ms[map->grow_ticks++] = now;
    }
    if (fresh)
        map->grow_serial = serial + 1;
    /* over how long: from the oldest moment kept; under one step of it, nothing is known yet */
    u64 over_ms = map->grow_ticks ? now - map->grow_ms[0] : 0;
    return (GrowNow){ fresh && map->grow_ticks, tick, over_ms >= GROW_STEP, over_ms };
}

void Grow_Hold(Map *map, GrowNow const *now, u64 key, u64 bytes) {
    GrowRow *row = now->fresh ? grow_row(map, key, b_true) : 0;
    if (!row)
        return;
    u32 at = map->grow_ticks - 1;
    row->low[at] = now->tick ? bytes : Min(row->low[at], bytes);
    row->high[at] = now->tick ? bytes : Max(row->high[at], bytes);
}

u64 Grow_Gained(Map *map, u64 key) {
    GrowRow *row = grow_row(map, key, b_false);
    if (!row)
        return 0;
    u32 ends = Min(3u, (map->grow_ticks + 1) / 2);
    u64 was = ~0ull, is = ~0ull, fall = 0, top = 0;
    for (u32 k = 0; k < map->grow_ticks; k++) {
        if (k < ends)
            was = Min(was, row->low[k]);
        if (k + ends >= map->grow_ticks)
            is = Min(is, row->low[k]);
        /* (from the most of a step before to the least of this one: within one step it is not
         * known which came first, and a step up would be taken for a fall) */
        if (top > row->low[k])
            fall = Max(fall, top - row->low[k]);
        top = Max(top, row->high[k]);
    }
    /* and a four-hundredth of what it holds, or 64 KB, at the least: less is a chunk or two more in a
     * site of hundreds, and among few values a little is shaded as much (a hundredth hid a site of
     * 5,000 chunks that takes one more every second) */
    return is > was && is - was > fall && ((is - was) * 400 >= is || is - was >= KB(64)) ? is - was : 0;
}

String8 Layers_WhatItIs(TNode const *nd) {
    switch (nd->kind) {
    case N_Root:
        return Str8Lit("program");
    case N_Group:
        if (Str8Match(nd->id, Str8Lit("site-" SITE_STACKS)))
            return Str8Lit("stacks");
        if (Str8Match(nd->id, Str8Lit("site-(found)")))
            return Str8Lit("chunks"); /* who allocated them is not known */
        return Str8HasPrefix(nd->id, Str8Lit("site-")) ? Str8Lit("call site") : Str8Lit("region");
    case N_Bucket:
        return Str8Lit("block");
    case N_Mapping:
        return Str8Lit("mapping");
    default:
        return Str8(0, 0);
    }
}

u8 *Map_LitChunks(Map const *map, Arena *arena, Look const *look) {
    u8 *is = map->lit.count ? PushArray(arena, u8, look->count + 1) : 0;
    /* (both by address: once through) */
    for (u32 i = 0, at = 0; is && i < look->count && at < map->lit.count; i++) {
        while (at < map->lit.count && map->lit.addrs[at] < look->chunks[i].addr)
            at++;
        is[i] = at < map->lit.count && map->lit.addrs[at] == look->chunks[i].addr &&
                map->lit.borns[at] == look->chunks[i].born_ns;
    }
    return is;
}

void Lit_Say(Out *o, String8 id, u64 lit, u64 bytes) {
    if (!lit || !bytes)
        return;
    OutStr(o, Str8Lit("a\t"));
    OutField(o, id);
    OutF(o, "\tlit\t%.4g\n", Clamp(0.001, (f64)lit / (f64)bytes, 1.0));
}

void Map_RootTabs(Map const *map, Out *o) {
    if (!map->texts_pages)
        return;
    OutStr(o, Str8Lit("a\t.\ttabs\t"));
    if (map->found_pages) /* (first: who has just looked for something opens on it) */
        OutF(o, TAB_FOUND "\\t%u\\t\\tpanel parts\\n", map->found_pages);
    OutF(o, TAB_TEXTS "\\t%u\\t\\tpanel parts%s\n", map->texts_pages,
         map->halts ? "\\n" TAB_HALT "\\t1\\t\\ttint" : "");
}

void Map_RootPaths(Map const *map, Out *o, Look const *look) {
    String8 const *named;
    u64 mark = Code_FilesMark(look, Types_FilesNamed(map, &named));
    if (mark)
        OutF(o, "a\t.\tpaths\t%llx\n", (unsigned long long)mark);
}

void Layers_PagesSay(Out *o, String8 id, u64 bytes, u32 chunks, b32 halts) {
    unsigned long long pages = (bytes + PAGE_BYTES - 1) / PAGE_BYTES;
    OutStr(o, Str8Lit("a\t"));
    OutField(o, id);
    OutF(o, "\tpages\t%llu\n", pages);
    /* a tab's NAME PAGES SAYS FLAGS, escaped once more as one field */
    OutStr(o, Str8Lit("a\t"));
    OutField(o, id);
    OutF(o, "\ttabs\t" TAB_BYTES "\\t%llu\\t\\tpanel tint parts aside", pages);
    if (chunks)
        OutF(o, "\\n" TAB_VALUES "\\t%u\\t\\tpanel tint parts", (chunks + VALUES_ROWS - 1) / VALUES_ROWS);
    if (halts)
        OutStr(o, Str8Lit("\\n" TAB_HALT "\\t1\\t\\ttint"));
    OutStr(o, Str8Lit("\n"));
}

/* `a ID LAYER VALUE` */
void Layer_Value(Out *o, String8 id, char const *layer, u64 value) {
    OutStr(o, Str8Lit("a\t"));
    OutField(o, id);
    OutF(o, "\t%s\t%llu\n", layer, (unsigned long long)value);
}

#define DOTS_BLOCKS 1000 /* a site of more blocks: how tight they are and what is a copy each says only from near */

/* of some chunks: how many are copies of another one, zeros, or could not be counted (heap_copies.c) */
typedef struct {
    u32 count, copies, zeros, not_counted, before; /* before: they were there before heappopotamus looked */
    u64 bytes, copy_bytes, zero_bytes;
} CopySums;

internal CopySums copies_sum(Look const *look, u8 const *copy_of, u32 const *of, u32 count) {
    CopySums s = { .count = count };
    for (u32 k = 0; k < count; k++) {
        Chunk const *c = &look->chunks[of[k]];
        u8 is = copy_of[of[k]];
        s.bytes += c->size;
        s.copies += is == COPY_YES;
        s.copy_bytes += is == COPY_YES ? c->size : 0;
        s.zeros += is == COPY_ZERO;
        s.zero_bytes += is == COPY_ZERO ? c->size : 0;
        s.not_counted += is == COPY_NOT;
        s.before += c->born_ns == BORN_BEFORE && !c->allocator;
    }
    return s;
}

/* of a hundred of their bytes, those of copies: 1 for the least, and 100 for all of them alone */
internal u64 copies_share(CopySums s) {
    u64 share = (s.copy_bytes * 100 + s.bytes / 2) / Max(s.bytes, 1ull);
    return s.copy_bytes == s.bytes ? 100 : Clamp(1ull, share, 99ull);
}

/* On a site's card. Of chunks that were there before, malloc's size is known and not what was asked for: what stands behind a
 * text there keeps two that say the same from being alike */
internal String8 copies_say(Arena *arena, Look const *look, CopySums s) {
    if (!s.copies && s.zeros < 2)
        return Str8(0, 0);
    ArenaTemp t = ScratchGet(&arena, 1);
    Out o = OutMake();
    if (s.copies && s.count == 1)
        OutStr(&o, Str8Lit("A copy of another chunk"));
    else if (s.copies == s.count)
        OutF(&o, "All of its %.*s chunks are copies of another: %.*s", Str8Expand(Types_Number(t.arena, s.count)),
             Str8Expand(Map_SizeText(t.arena, s.bytes)));
    else if (s.copies)
        OutF(&o, "%.*s of its %.*s chunks %s of another: %.*s of %.*s, %llu %%",
             Str8Expand(Types_Number(t.arena, s.copies)), Str8Expand(Types_Number(t.arena, s.count)),
             s.copies == 1 ? "is a copy" : "are copies", Str8Expand(Map_SizeText(t.arena, s.copy_bytes)),
             Str8Expand(Map_SizeText(t.arena, s.bytes)), (unsigned long long)copies_share(s));
    if (s.zeros > 1 && s.zeros == s.count)
        OutF(&o, "All of its %.*s chunks are zeros: %.*s", Str8Expand(Types_Number(t.arena, s.zeros)),
             Str8Expand(Map_SizeText(t.arena, s.zero_bytes)));
    else if (s.zeros > 1)
        OutF(&o, "%s%.*s%s all zeros: %.*s", s.copies ? "; " : "", Str8Expand(Types_Number(t.arena, s.zeros)),
             s.copies ? " are" : " of its chunks are", Str8Expand(Map_SizeText(t.arena, s.zero_bytes)));
    if (look->unheld_age_ms >= 2000)
        OutF(&o, ", %llu s ago", (unsigned long long)(look->unheld_age_ms / 1000));
    OutStr(&o, Str8Lit("."));
    if (s.before)
        OutStr(&o,
               Str8Lit(" There may be more: what was there before heappopotamus looked is known only as big as malloc "
                       "made it."));
    if (s.not_counted)
        OutF(&o, " %.*s could not be counted.", Str8Expand(Types_Number(t.arena, s.not_counted)));
    String8 says = Str8Copy(arena, OutString(&o));
    OutRelease(&o);
    ScratchRelease(t);
    return says;
}

/* how tight these chunks lie, given by address; *moves: a collector moves some of them */
internal Spread chunks_tight(SpreadUnits units, Look const *look, u32 const *of, u32 count, b32 *moves) {
    SpreadCount c = { 0 };
    u32 asked = 0;
    *moves = b_false;
    for (u32 k = 0; k < count; k++) {
        Chunk const *chunk = &look->chunks[of[k]];
        Spread_Add(&c, units, chunk->addr, chunk->size);
        if (chunk->allocator && chunk->allocator != asked) {
            asked = chunk->allocator;
            Runtime const *rt = Look_RuntimeOf(look, asked);
            *moves = *moves || (rt && rt->moves);
        }
    }
    return Spread_Told(&c, units);
}

/* the steps along a structure that lead to one of these chunks, and how many of them come from another page */
typedef struct {
    u32 all, far;
} Steps;

internal Steps steps_to(SpreadUnits units, Look const *look, u32 const *of, u32 count) {
    Steps s = { 0 };
    for (u32 k = 0; k < count; k++) {
        u32 i = of[k], from = look->from ? look->from[i] : ~0u;
        if (from >= look->count)
            continue;
        s.all++;
        s.far += Spread_Far(units, look->chunks[from].addr + (look->via ? look->via[i] : 0), look->chunks[i].addr);
    }
    return s;
}

internal String8 steps_say(Arena *arena, Steps s) {
    if (s.far)
        return Str8F(arena, "%.*s step%s, %.*s of them to another page.", Str8Expand(Types_Number(arena, s.all)),
                     s.all == 1 ? "" : "s", Str8Expand(Types_Number(arena, s.far)));
    return s.all > 1 ? Str8F(arena, "%.*s steps, none to another page.", Str8Expand(Types_Number(arena, s.all)))
                     : Str8(0, 0);
}

void Layers_Say(Map *map, Build *b, Out *o, TNode const *nodes, u32 node_count, Group const *groups, u32 group_count) {
    Look const *look = b->look;
    Chunk const *chunks = look->chunks;
    u32 n = look->count;
    ArenaTemp t = ScratchGet(0, 0);

    /* The bytes of each site (or region) now: the least and the most of the looks of this step are kept
     * (a step is GROW_STEP long), so a site that goes up and down between two steps is seen to */
    GrowNow now = Grow_Begin(map, look->serial);
    for (u32 i = 1; i < 1 + group_count && now.fresh; i++) {
        Mark *m = Mark_Find(b->marks, b->mark_count, nodes[i].key);
        if (nodes[i].kind != N_Mapping)
            Grow_Hold(map, &now, nodes[i].key, m ? m->bytes : 0);
    }
    /* (a site with no chunk at this look has no node: it held nothing) */
    for (u32 i = 0; i < map->grow_count && now.fresh && !now.tick; i++) {
        b32 here = b_false;
        for (u32 g = 1; g < 1 + group_count && !here; g++)
            here = nodes[g].key == map->grow[i].key;
        if (!here)
            map->grow[i].low[map->grow_ticks - 1] = 0;
    }
    u64 over_ms = now.over_ms;
    b32 known = now.known;
    u64 youngest = 0;
    for (u32 i = 0; i < n; i++)
        if (chunks[i].born_ns != BORN_BEFORE)
            youngest = Max(youngest, chunks[i].born_ns);
    u64 since = youngest > over_ms * 1000000ull ? youngest - over_ms * 1000000ull : 0; /* born from here on: new */

    OutStr(o, Str8Lit("a\t.\tlayer:memory\ttint\n"
                      "a\t.\tlayer-about:memory\tThe bytes each box holds. A box's size says how many chunks, not "
                      "how many bytes.\n"
                      "a\t.\tlayer-low:memory\tfew bytes\n"
                      "a\t.\tlayer-high:memory\tthe most\n"
                      "a\t.\tlayer:age\tfade\n"
                      "a\t.\tlayer-about:age\tWhat has been there longest. It cannot tell a leak from what is kept on "
                      "purpose.\n"
                      "a\t.\tlayer-low:age\tthere longest\n"
                      "a\t.\tlayer-high:age\tjust allocated\n"
                      "a\t.\tlayer:growing\ttint\n"
                      "a\t.\tlayer-low:growing\tgrew a little\n"
                      "a\t.\tlayer-high:growing\tgrew the most\n"));
    OutStr(o, look->reach ? Str8Lit("a\t.\tlayer:spread\ttint\n"
                                    "a\t.\tlayer-about:spread\tOf a hundred steps along a structure, how many lead to "
                                    "another page of memory.\n"
                                    "a\t.\tlayer-low:spread\tfewer lead far\n"
                                    "a\t.\tlayer-high:spread\tmore lead far\n")
                          : Str8Lit(LAYER_SPREAD));
    if (known)
        OutF(o,
             "a\t.\tlayer-about:growing\tWhat gained bytes over the last %llu s and kept them. Inside it, where "
             "the new ones are.\n",
             (unsigned long long)(Min(over_ms, (u64)60000) / GROW_STEP * GROW_STEP / 1000));
    else
        OutStr(o, Str8Lit("a\t.\tlayer-about:growing\tWhat gained bytes and kept them. Not known yet: watched "
                          "for under five seconds.\n"));

    if (look->copies)
        OutStr(o, Str8Lit("a\t.\tlayer:copies\ttint\n"
                          "a\t.\tlayer-about:copies\tOf a hundred bytes, how many are in chunks that are copies of "
                          "another, byte for byte. The first of each content is no copy, "
                          "and chunks of zeros don't count.\n"
                          "a\t.\tlayer-low:copies\tfewer copies\n"
                          "a\t.\tlayer-high:copies\tmore copies\n"));

    /* how many values each layer has, as its `layer-ran` says: of the sites (or regions) alone, not of
     * the buckets and chunks, which come and go with the view: the program's record would change at every
     * move of the window, and in a pause nothing may */
    u32 said_memory = 0, said_age = 0, said_growing = 0, said_spread = 0;
    SpreadUnits units = Spread_Units();
    u64 *births = PushArrayNoZero(t.arena, u64, n + 1);
    u8 const *lit = Map_LitChunks(map, t.arena, look);
    u8 *grew = PushArray(t.arena, u8, node_count + 1); /* by node: it is, or is in, a site that grew */
    u8 const *copy_of = look->copies ? Copies_Of(t.arena, look->copies, chunks, n, 0) : 0;
    u32 said_copies = 0;
    for (u32 i = 0; i < node_count; i++) {
        TNode const *nd = &nodes[i];
        /* (not the program itself: all the map is in its box, and its colour would be all one saw) */
        if (nd->kind == N_Mapping || nd->kind == N_Root || !nd->key)
            continue;
        Mark *m = Mark_Find(b->marks, b->mark_count, nd->key);
        if (m && m->bytes) {
            Layer_Value(o, nd->id, "memory", Map_Rounded(m->bytes, 1));
            said_memory += nd->kind == N_Group;
        }
        /* its chunks: all of them (the program), a site's, a bucket's, or itself */
        u32 const *of = 0;
        u32 count = 0, one = nd->chunk;
        if (nd->kind == N_Group) {
            of = groups[i - 1].chunks;
            count = groups[i - 1].n;
        } else if (nd->kind == N_Bucket) {
            of = nd->members;
            count = nd->nmembers;
        } else {
            of = &one;
            count = 1;
        }
        if (!count)
            continue;
        u64 fresh = 0, lit_bytes = 0, all_bytes = 0;
        for (u32 k = 0; k < count; k++) {
            Chunk const *c = &chunks[of ? of[k] : k];
            /* (a chunk of no bytes is one all the same) */
            all_bytes += Max(c->size, 1ull);
            lit_bytes += lit && lit[of ? of[k] : k] ? Max(c->size, 1ull) : 0;
            births[k] = c->born_ns == BORN_BEFORE ? 0 : 1 + c->born_ns / 1000000000ull;
            if (c->born_ns != BORN_BEFORE && c->born_ns >= since)
                fresh += c->size;
        }
        Lit_Say(o, nd->id, lit_bytes, all_bytes);
        /* (a site of thousands of blocks: from afar each is a dot, and so many values cost a tenth of a look; there a
         * block has its value once it is gone into) */
        b32 dot = nd->kind == N_Bucket && !nd->promoted && nodes[nd->parent].count > DOTS_BLOCKS;
        /* what a site's card says beside its layers' values, in one record; of a block its page says it (there are thousands) */
        b32 card = nd->kind == N_Group;
        String8 lies = Str8(0, 0), same = Str8(0, 0);
        if (copy_of && !dot) {
            CopySums sums = copies_sum(look, copy_of, of, count);
            if (sums.copy_bytes) {
                Layer_Value(o, nd->id, "copies", copies_share(sums));
                said_copies += nd->kind == N_Group;
            }
            if (card)
                same = copies_say(t.arena, look, sums);
        }
        Layer_Value(o, nd->id, "age", middle_of(births, count));
        said_age += nd->kind == N_Group;
        if (count > 1 && !dot) {
            u64 value;
            if (look->reach) {
                Steps s = steps_to(units, look, of, count);
                value = s.all ? Max((u64)s.far * 100 / s.all, 1ull) : 0; /* (a layer's value is never 0) */
                if (card)
                    lies = steps_say(t.arena, s);
            } else {
                b32 moves;
                Spread s = chunks_tight(units, look, of, count, &moves);
                value = Spread_Layer(&s);
                if (card)
                    lies = Types_Tight(t.arena, &s, moves);
            }
            if (value) {
                Layer_Value(o, nd->id, "spread", value);
                said_spread += nd->kind == N_Group;
            }
        }
        if (lies.size || same.size) {
            OutStr(o, Str8Lit("l\t"));
            OutField(o, nd->id);
            OutF(o, "\t%.*s\t", Str8Expand(nd->hash));
            OutField(o, lies.size && same.size ? Str8Cat3(t.arena, lies, Str8Lit(" "), same) : lies.size ? lies : same);
            OutStr(o, Str8Lit("\n"));
        }
        if (!known)
            continue;
        if (nd->kind == N_Group) {
            /* What it gained and did not give back: its least in the first steps against its least in
             * the last (three of each, fifteen seconds; fewer while there are few). And more than it
             * ever fell by in the minute: a site that goes up and down gains between two of its lows
             * only what it loses again, however its swing lies in the minute. (Now against a minute ago
             * called it growing whenever it was up now and had been down then.) Its price: growth
             * smaller than the swing it is under is not seen */
            u64 gained = Grow_Gained(map, nd->key);
            if (gained) {
                Layer_Value(o, nd->id, "growing", Map_Rounded(gained, 1));
                said_growing++;
                grew[i] = 1;
            }
        } else {
            grew[i] = grew[nd->parent];
            if (grew[i] && fresh) {
                Layer_Value(o, nd->id, "growing", Map_Rounded(fresh, 1));
            }
        }
    }
    Map_RootTabs(map, o);
    Map_RootPaths(map, o, look);
    OutF(o,
         "a\t.\tlayer-ran:memory\t%u\na\t.\tlayer-ran:age\t%u\na\t.\tlayer-ran:growing\t%u\na\t.\tlayer-ran:spread\t%"
         "u\n",
         said_memory, said_age, said_growing, said_spread);
    if (copy_of)
        OutF(o, "a\t.\tlayer-ran:copies\t%u\n", said_copies);
    ScratchRelease(t);
}
