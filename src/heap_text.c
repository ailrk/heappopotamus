/*
 * A chunk's text on the map: its head, its bytes and pointers, what changed in it since the look before, and how many lines it has,
 * known or guessed.
 */

#include "heap_build.h"

#include <stdio.h>

/* ---- the text of a chunk ---- */

typedef struct {
    u64 off, target;
    i64 to; /* the chunk */
} Ptr;

internal int ptr_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    i64 x = ((Ptr const *)a)->to, y = ((Ptr const *)b)->to;
    return x < y ? -1 : x > y;
}

void Text_HeadLine(Arena *arena, TextOut *t, Chunk const *c, String8 site) {
    String8 site_shown = Str8PrefixUtf8(site, 28);
    String8 born =
        c->born_ns == BORN_BEFORE ? Str8Lit("born before") : Str8F(arena, "born %.3fs", (f64)c->born_ns / 1e9);
    String8 head = Str8F(arena, "%.*s  %.*s  %.*s  0x%llx", Str8Expand(site_shown),
                         Str8Expand(Map_SizeText(arena, c->size)), Str8Expand(born), (unsigned long long)c->addr);
    t->line++;
    OutStr(&t->text, head);
    OutStr(&t->text, Str8Lit("\n"));
    Text_Paint(t, 1, (u32)site_shown.size, Paint_Keyword);
    usize addr_at = Str8FindByteRev(head, ' ') + 1;
    Text_Paint(t, (u32)addr_at + 1, (u32)(head.size - addr_at), Paint_Number);
}

/* The chunk's lines into t (t->line moves on), its mentions and edges; its node's id is `id`. A box
 * sized for more lines than it has (`fill`: its runtime's most) is filled: more of its bytes, then more
 * of its pointers, as much as was read and fits */
internal void chunk_text(Arena *arena, TextOut *t, Chunk const *chunks, u32 n, ChunkInfo *info, Shown *shown_of,
                         TNode *nodes, u32 ci, String8 site, u32 fill) {
    Chunk const *c = &chunks[ci];
    Shown *in = &shown_of[info[ci].shown - 1];
    String8 id = nodes[info[ci].node].id;
    ArenaTemp tmp = ScratchGet(&arena, 1);

    /* the header: site, size, when, where (what it is first, if its runtime says) */
    Described *d = &in->desc;
    /* read after a pause began (the program has gone on since): said on its first line, which adds no
     * line, so the box keeps its size as it opens */
    if (in->late)
        site = Str8F(tmp.arena, "%.*s (read in the pause)", Str8Expand(site));
    if (d->kind.size) {
        String8 kind = Str8PrefixUtf8(d->kind, 40);
        /* found by walking its runtime, no call site: what the runtime says it is, alone */
        b32 found = Look_Walked(site);
        String8 rest = found ? Str8Skip(site, Str8FindByte(site, ')') + 1) : site;
        String8 both = Str8F(tmp.arena, "%.*s%s%.*s", Str8Expand(kind), found ? "" : "  ", Str8Expand(rest));
        Text_HeadLine(tmp.arena, t, c, both);
    } else {
        Text_HeadLine(tmp.arena, t, c, site);
    }
    for (String8 rest = d->lines; rest.size;) {
        String8 line = Str8Eat(&rest, '\n');
        line = Str8PrefixUtf8(line, CHUNK_COLS);
        t->line++;
        OutStr(&t->text, line);
        OutStr(&t->text, Str8Lit("\n"));
        if (line.size && line.str[0] == '+')
            Text_Paint(t, 1, 5, Paint_Comment);
        else
            Text_Paint(t, 1, (u32)line.size, Paint_Comment);
    }

    /* the pointers in it */
    u32 words = in->got / 8;
    Ptr *ptrs = PushArrayNoZero(tmp.arena, Ptr, words + 1);
    u32 nptr = 0;
    for (u32 w = 0; w < words; w++) {
        u64 v = GetLE(in->bytes + w * 8, 8);
        if (v < chunks[0].addr || !Refs_May(in->refs.bits ? &in->refs : 0, 0, w * 8))
            continue;
        i64 to = Look_ChunkAt(chunks, n, v);
        if (to < 0 || (u32)to == ci)
            continue;
        ptrs[nptr++] = (Ptr){ (u64)w * 8, v, to };
    }

    /* how much is shown: the first bytes and pointers, and in a box with room for more, more */
    u32 shown = d->no_bytes ? 0 : Min(in->got, (u32)Min(c->size, (u64)HEX_BYTES));
    u32 ptr_lines = Min(nptr, (u32)PTR_LINES);
    if (fill) {
        u32 has = 1;
        for (String8 rest = d->lines; rest.size; has++)
            Str8Eat(&rest, '\n');
        has += (c->size && !in->got) + (shown + 15) / 16 + (c->size > shown && in->got && !d->no_bytes) + ptr_lines +
               (nptr > ptr_lines);
        u32 spare = fill > has ? fill - has : 0;
        u32 readable = d->no_bytes ? 0 : (u32)Min((u64)in->got, c->size);
        u32 more_rows = (readable - shown + 15) / 16, more_ptrs = nptr - ptr_lines;
        u32 to_ptrs = Min(more_ptrs, spare / 2);
        u32 to_rows = Min(more_rows, spare - to_ptrs);
        to_ptrs = Min(more_ptrs, spare - to_rows);
        shown = Min(readable, shown + to_rows * 16);
        ptr_lines += to_ptrs;
    }
    u8 *is_ptr = PushArray(tmp.arena, u8, shown / 8 + 1);
    for (u32 k = 0; k < nptr && ptrs[k].off < shown; k++)
        is_ptr[ptrs[k].off / 8] = 1;
    /* offsets as wide as the last shown needs (3 digits at least): the rows' columns move with it */
    u32 ow = 3;
    while (ow < 8 && shown > (1u << (4 * ow)))
        ow++;
    u32 hex0 = ow + 3, asc0 = ow + 53;

    /* the first bytes */
    if (c->size && !in->got) {
        t->line++;
        OutStr(&t->text, Str8Lit("(not readable)\n"));
        Text_Paint(t, 1, 14, Paint_Comment);
    }
    for (u32 off = 0; off < shown; off += 16) {
        char line[CHUNK_COLS + 16];
        MemSet(line, ' ', sizeof(line));
        snprintf(line, ow + 2, "+%0*x", (int)ow, off);
        line[ow + 1] = ' ';
        u32 row = Min(16u, shown - off);
        t->line++;
        for (u32 k = 0; k < row; k++) {
            u8 byte = in->bytes[off + k];
            u32 col = hex0 + k * 3 + (k >= 8);
            char hex[3];
            snprintf(hex, 3, "%02x", byte);
            line[col] = hex[0];
            line[col + 1] = hex[1];
            line[asc0 + k] = (byte >= 32 && byte < 127) ? (char)byte : '.';
        }
        u32 len = asc0 + row;
        OutStr(&t->text, Str8(line, len));
        OutStr(&t->text, Str8Lit("\n"));
        Text_Paint(t, 1, ow + 1, Paint_Comment);
        for (u32 k = 0; k < row; k++) {
            u32 col = hex0 + k * 3 + (k >= 8) + 1;
            if (is_ptr[(off + k) / 8])
                Text_Paint(t, col, 2, Paint_Type);
            else if (in->bytes[off + k] == 0)
                Text_Paint(t, col, 2, Paint_Comment);
        }
        Text_Paint(t, asc0 + 1, row, Paint_String);
    }
    if (c->size > shown && in->got && !d->no_bytes) {
        String8 more = Str8F(tmp.arena, "... %llu more bytes", (unsigned long long)(c->size - shown));
        t->line++;
        OutStr(&t->text, more);
        OutStr(&t->text, Str8Lit("\n"));
        Text_Paint(t, 1, (u32)more.size, Paint_Comment);
    }

    /* a line for each of the first pointers: the address is a mention of the chunk it points to */
    for (u32 k = 0; k < ptr_lines; k++) {
        Ptr *pt = &ptrs[k];
        Chunk const *to = &chunks[pt->to];
        String8 addr = Str8F(tmp.arena, "0x%llx", (unsigned long long)pt->target);
        String8 where = pt->target == to->addr
                            ? Str8Lit("")
                            : Str8F(tmp.arena, " (+%llu)", (unsigned long long)(pt->target - to->addr));
        String8 off = Str8F(tmp.arena, "+%03llx -> ", (unsigned long long)pt->off);
        String8 line = Str8F(tmp.arena, "%.*s%.*s%.*s", Str8Expand(off), Str8Expand(addr), Str8Expand(where));
        t->line++;
        OutStr(&t->text, line);
        OutStr(&t->text, Str8Lit("\n"));
        Text_Paint(t, 1, (u32)off.size - 4, Paint_Comment);
        String8 dst = nodes[info[pt->to].node].id;
        OutStr(&t->refs, Str8Lit("r\tuse\t"));
        OutField(&t->refs, id);
        OutF(&t->refs, "\t%u\t%u\t", t->line, (u32)off.size + 1);
        OutField(&t->refs, addr);
        OutStr(&t->refs, Str8Lit("\t"));
        OutField(&t->refs, dst);
        OutStr(&t->refs, Str8Lit("\tg\n"));
    }
    if (nptr > ptr_lines) {
        String8 more = Str8F(tmp.arena, "... %u more pointers", nptr - ptr_lines);
        t->line++;
        OutStr(&t->text, more);
        OutStr(&t->text, Str8Lit("\n"));
        Text_Paint(t, 1, (u32)more.size, Paint_Comment);
    }

    /* the edges: one per chunk pointed to, with how many times */
    Sort(ptrs, nptr, sizeof(Ptr), ptr_cmp, 0);
    for (u32 k = 0; k < nptr;) {
        u32 same = k;
        while (same < nptr && ptrs[same].to == ptrs[k].to)
            same++;
        OutStr(&t->edges, Str8Lit("e\tuse\t"));
        OutField(&t->edges, id);
        OutStr(&t->edges, Str8Lit("\t"));
        OutField(&t->edges, nodes[info[ptrs[k].to].node].id);
        OutF(&t->edges, "\t%u\tscan\n", same - k);
        k = same;
    }
    ScratchRelease(tmp);
}

internal int memo_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = ((Memo const *)a)->addr, y = ((Memo const *)b)->addr;
    return x < y ? -1 : x > y;
}

Memo *Text_MemoFind(Build *b, u64 addr) {
    u32 lo = SortedFrom(b->memos, b->memo_count, addr, addr);
    return lo < b->memo_count && b->memos[lo].addr == addr ? &b->memos[lo] : 0;
}

/* line i (0-based) of a text; empty past its end */
internal String8 line_of(String8 text, u32 i) {
    for (u32 k = 0; k < i && text.size; k++)
        Str8Eat(&text, '\n');
    usize nl = Str8FindByte(text, '\n');
    return nl == STR8_NOT_FOUND ? text : Str8Prefix(text, nl);
}

internal u32 line_count(String8 text) {
    u32 n = 0;
    for (usize i = 0; i < text.size; i++)
        n += text.str[i] == '\n';
    return n;
}

/* what changed in a chunk lately, as hunks of its bucket's lines: line by line when it has as many lines as before */
internal void chunk_hunks(Out *o, Memo *memo, u32 line0, u64 now) {
    if (!memo || now - memo->changed_ms > CHANGE_KEEP)
        return;
    u32 n_new = line_count(memo->text), n_old = line_count(memo->prev);
    if (!memo->prev.size) {
        OutF(o, "%u\t%u\t0\t\n", line0, line0 + n_new - 1); /* new */
        return;
    }
    if (n_new != n_old) {
        OutF(o, "%u\t%u\t0\t", line0, line0 + n_new - 1);
        OutField(o, memo->prev);
        OutStr(o, Str8Lit("\n"));
        return;
    }
    for (u32 i = 0; i < n_new; i++) {
        String8 a = line_of(memo->text, i), b = line_of(memo->prev, i);
        if (Str8Match(a, b))
            continue;
        OutF(o, "%u\t%u\t0\t", line0 + i, line0 + i);
        OutField(o, b);
        OutStr(o, Str8Lit("\n"));
    }
}

u32 Text_LinesGuessed(Chunk const *c) {
    u64 shown = Min(c->size, (u64)HEX_BYTES);
    /* pointers: about one in two words is (a guess on the high side: a box a little smaller than
     * guessed keeps its place, one bigger moves its neighbours) */
    u64 words = Min(c->size, (u64)SCAN_MAX) / 8, ptrs = (words + 1) / 2;
    u32 ptr_lines = (u32)Min(ptrs, (u64)PTR_LINES) + (ptrs > PTR_LINES ? 1 : 0);
    return 1 + (u32)((shown + 15) / 16) + (c->size > HEX_BYTES ? 1 : 0) + ptr_lines;
}

/* ---- how many lines a chunk's text has: as last made, else as its runtime guesses, else from its size ---- */

internal u32 *lines_slot(Map *map, u64 addr, b32 make) {
    if (!map->seen_cap) {
        if (!make)
            return 0;
        map->seen_cap = 1 << 12;
        map->seen_addr = PushArray(map->keep, u64, map->seen_cap);
        map->seen_lines = PushArray(map->keep, u32, map->seen_cap);
    }
    if (make && (map->seen_count + 1) * 2 > map->seen_cap) {
        /* grown: in the map's arena, which only grows (a few MB at most for a large heap) */
        u32 cap = map->seen_cap * 2;
        u64 *addrs = PushArray(map->keep, u64, cap);
        u32 *lines = PushArray(map->keep, u32, cap);
        for (u32 i = 0; i < map->seen_cap; i++) {
            if (!map->seen_addr[i])
                continue;
            u32 k = (u32)((map->seen_addr[i] * 0x9e3779b97f4a7c15ull) >> 32) & (cap - 1);
            while (addrs[k])
                k = (k + 1) & (cap - 1);
            addrs[k] = map->seen_addr[i];
            lines[k] = map->seen_lines[i];
        }
        map->seen_addr = addrs;
        map->seen_lines = lines;
        map->seen_cap = cap;
    }
    u32 mask = map->seen_cap - 1;
    for (u32 k = (u32)((addr * 0x9e3779b97f4a7c15ull) >> 32) & mask;; k = (k + 1) & mask) {
        if (map->seen_addr[k] == addr)
            return &map->seen_lines[k];
        if (!map->seen_addr[k]) {
            if (!make || map->seen_count >= (1u << 22))
                return 0;
            map->seen_addr[k] = addr;
            map->seen_count++;
            return &map->seen_lines[k];
        }
    }
}

internal void lines_keep(Map *map, u64 addr, u32 lines) {
    u32 *slot = lines_slot(map, addr, b_true);
    if (slot)
        *slot = lines;
}

/* the most lines its runtime says such a chunk of its own has (0: it does not say): its box is never smaller,
 * so a block that fills and empties (GHC's nursery) keeps its size and moves nothing */
internal u32 lines_most(Look const *look, Chunk const *c) {
    if (!c->allocator)
        return 0; /* one of malloc's, a runtime's or not: as tall as its text */
    Runtime const *rt = Look_RuntimeOf(look, c->allocator);
    return rt && rt->lines_hint ? rt->lines_hint(c) : 0;
}

u32 Text_LinesKnown(Map *map, Look const *look, Chunk const *c) {
    u32 *slot = lines_slot(map, c->addr, b_false);
    u32 most = lines_most(look, c);
    if (slot && *slot)
        return Max(*slot, most);
    return most ? most : Text_LinesGuessed(c);
}

void Text_MakeAll(Map *map, Build *b, Build *prev, TNode *nodes, u32 first, u32 count, ChunkInfo *info, Shown *shown_of,
                  Out *refs_out, Out *edges_out) {
    Arena *arena = b->arena;
    Look const *look = b->look;
    Chunk const *chunks = look->chunks;
    u32 n = look->count;
    u32 const *site = look->site;
    u64 now = Map_Clock();
    b->buckets = PushArray(arena, BuiltBucket, count + 1);
    b->memos = PushArray(arena, Memo, map->out ? 1 : b->promoted + 1);
    Out refs = OutMake(), edges = OutMake();
    for (u32 bi = first; bi < first + count; bi++) {
        TNode *bn = &nodes[bi];
        {
            HashCtx ctx;
            HashBegin(&ctx);
            for (u32 j = 0; j < bn->nmembers; j++) {
                u32 ci = bn->members[j];
                HashUpdate(&ctx, Str8((u8 *)&chunks[ci], sizeof(Chunk)));
                HashUpdate(&ctx, look->sites[site[ci]].name);
            }
            bn->set = HashToHex(arena, HashEnd(&ctx));
        }
        if (!bn->promoted) {
            /* a summary: a line per chunk, made when asked for; its hash, of its chunks */
            BuiltBucket *bk = &b->buckets[b->bucket_count++];
            bk->id = bn->id;
            bk->range = bn->range;
            bk->summary = b_true;
            bk->count = bn->nmembers;
            bk->chunk_of = bn->members;
            bn->hash = bn->set;
            /* no lines: lopan draws it as a box with its name and asks nothing for it. With lines
             * it would draw them as grey bars, and to know their lengths fetch its text: three round
             * trips for every summary on screen, which over a slow link is what makes zooming lag */
            bn->line0 = 0;
            bn->line1 = 0;
            bn->lines = 0;
            continue;
        }
        TextOut t = { 0 };
        t.text = OutMake();
        t.paint = OutMake();
        t.refs = refs;
        t.edges = edges;
        Out hunks = OutMake();
        usize refs_from = ArenaPos(refs.arena);
        for (u32 c = bn->first; c < bn->first + bn->count; c++) {
            TNode *cn = &nodes[c];
            usize text_from = OutString(&t.text).size;
            cn->line0 = t.line + 1;
            Shown *sh = &shown_of[info[cn->chunk].shown - 1];
            sh->where = cn->name;
            chunk_text(arena, &t, chunks, n, info, shown_of, nodes, cn->chunk, cn->name,
                       lines_most(look, &chunks[cn->chunk]));
            if (sh->desc.kind.size)
                cn->name = sh->desc.kind; /* what it is, more than where it was made */
            cn->line1 = t.line;
            cn->lines = cn->line1 - cn->line0 + 1;
            lines_keep(map, chunks[cn->chunk].addr, cn->lines);
            cn->lines = Max(cn->lines, lines_most(look, &chunks[cn->chunk]));
            if (!b->texts)
                cn->line0 = cn->line1 = 0; /* far: a box with its name; its size as if it had its lines */
            String8 text = Str8Skip(OutString(&t.text), text_from);
            cn->hash = Map_HashHex(arena, text);

            /* what it was: kept, and what changed shown for a while */
            Memo *memo =
                &b->memos[map->out ? 0 : b->memo_count++]; /* (written out, there is no next build to keep it for) */
            memo->addr = chunks[cn->chunk].addr;
            memo->text = map->out ? Str8(0, 0) : Str8Copy(arena, text);
            memo->late = sh->late;
            Memo *was = Text_MemoFind(prev, memo->addr);
            if (was && was->late)
                was = 0; /* read during a pause: nothing to compare with */
            if (was && !Str8Match(was->text, memo->text)) {
                memo->prev = Str8Copy(arena, was->text);
                memo->changed_ms = now;
            } else if (was) {
                memo->prev = Str8Copy(arena, was->prev);
                memo->changed_ms = was->changed_ms;
            } else if (prev->made && chunks[cn->chunk].born_ns != BORN_BEFORE &&
                       chunks[cn->chunk].born_ns > prev->latest_born) {
                memo->changed_ms = now; /* new since the last look (not one shown again) */
            }
            if (memo->changed_ms)
                chunk_hunks(&hunks, memo, cn->line0, now);
        }
        refs = t.refs;
        edges = t.edges;
        bn->line0 = b->texts ? 1 : 0;
        bn->line1 = b->texts ? t.line : 0;
        bn->lines = t.line;
        if (!b->texts)
            ArenaPopTo(refs.arena, refs_from); /* mentions are of lines, and far there are none */
        BuiltBucket *bk = &b->buckets[b->bucket_count++];
        bk->id = bn->id;
        bk->range = bn->range;
        bk->hunks = Str8Copy(arena, OutString(&hunks));
        if (!map->out) { /* (else made again when it is written: Text_Again) */
            bk->text = Str8Copy(arena, OutString(&t.text));
            bk->paint = Str8Copy(arena, OutString(&t.paint));
        }
        /* of its text and of what is shown as changed in it: lopan keeps both until the hash
         * changes, so marks that have had their time go when they do */
        {
            HashCtx ctx;
            HashBegin(&ctx);
            HashUpdate(&ctx, OutString(&t.text));
            HashUpdate(&ctx, bk->hunks);
            bn->hash = HashToHex(arena, HashEnd(&ctx));
        }
        OutRelease(&t.text);
        OutRelease(&t.paint);
        OutRelease(&hunks);
    }
    Sort(b->memos, b->memo_count, sizeof(Memo), memo_cmp, 0);
    *refs_out = refs;
    *edges_out = edges;
}

void Text_Again(Build *b, TNode *nodes, u32 bucket, ChunkInfo *info, Shown *shown_of, TextOut *t) {
    ArenaTemp tmp = ScratchGet(&b->arena, 1);
    TNode *bn = &nodes[bucket];
    usize refs = ArenaPos(t->refs.arena), edges = ArenaPos(t->edges.arena);
    ArenaPopTo(t->text.arena, t->text.from);
    ArenaPopTo(t->paint.arena, t->paint.from);
    t->line = 0;
    for (u32 c = bn->first; c < bn->first + bn->count; c++) {
        u32 ci = nodes[c].chunk;
        chunk_text(tmp.arena, t, b->look->chunks, b->look->count, info, shown_of, nodes, ci,
                   shown_of[info[ci].shown - 1].where, lines_most(b->look, &b->look->chunks[ci]));
    }
    ArenaPopTo(t->refs.arena, refs); /* (said already) */
    ArenaPopTo(t->edges.arena, edges);
    ScratchRelease(tmp);
}
