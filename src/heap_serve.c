/*
 * lopan's remote protocol (lopan docs/remote.md), spoken on stdin and
 * stdout, so a lopan window shows the heap of a program:
 *
 *   lopan ./prog --with heappopotamus   runs `heappopotamus serve`, which starts ./prog (the tap)
 *   lopan 1234 --with heappopotamus     attaches to process 1234 (eBPF; just caps)
 *
 * Each message both ways is `WORD \t SIZE \n` and SIZE bytes; the window
 * asks, this answers `ok` or `no`. `open` names the program, and after the
 * grain its arguments, a field each. Its grain picks the view: `file` groups the
 * chunks by call site, anything else by region of memory.
 *
 * Protocol 3: said in answer to `hello`, the first question, before
 * anything is opened. The answer to `open` says `layout-given boxes-relative`:
 * the map comes with its boxes (each from its parent's corner), so lopan
 * lays nothing out. It lists its own grains,
 * `address`, `site` and `shape`, which the window switches in place (`grain NAME`):
 * an attached program stays attached. `shape` is what the chunk selected when it was
 * chosen reaches (heap_shape.c), by call site.
 *
 * The window asks `refresh` every look, with its flags (`paused`: the map
 * stays as it was when the word first came, until a refresh without it;
 * `halt` beside it: the program stands still for as long)
 * and what it shows when that changed (so only the chunks there are built,
 * and memory is read for them alone; before the first view, the map is
 * its outline); the answer
 * carries what heappopotamus has to tell, for the window's log. Then
 * `index-delta` for what changed, and `files` for the texts it still
 * lacks (most come with the delta), and for a chunk's pages.
 */

#define _GNU_SOURCE
#include "heap_folders.h"
#include "heap_gdb.h"
#include "heap_halts.h"
#include "heap_links.h"
#include "heap_look.h"
#include "heap_memory.h"
#include "heap_running.h"
#include "heap_search.h"
#include "heap_whose.h"

#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define RING (1u << 18) /* events */

/* A program that is held goes on by itself if nobody asks anything for so long: the window's end may not be seen (a connection that
 * hangs). An answer may take longer than that */
#define HALT_ASKED_MS  30000
#define HALT_ANSWER_MS 300000
#define HALT_TRY_MS    1000

typedef struct {
    i32 fd;
    usize at, len;
    u8 buf[1 << 16];
} Wire;

internal b32 wire_fill(Wire *w) {
    if (w->at < w->len)
        return b_true;
    isize n = OS_ReadSome(w->fd, w->buf, sizeof(w->buf));
    if (n <= 0)
        return b_false;
    w->at = 0;
    w->len = (usize)n;
    return b_true;
}

/* Nothing was asked for a moment: what a window asks for one choice of the reader's comes in a row (the map, a page, what stands beside it) */
internal b32 is_quiet(Wire const *w) {
    enum {
        TIMES = 10,
        EACH_MS = 5
    };
    b32 quiet = w->at == w->len;
    for (u32 i = 0; quiet && i <= TIMES; i++) {
        if (i)
            nanosleep(&(struct timespec){ .tv_nsec = EACH_MS * 1000000 }, 0);
        quiet = !OS_ReadWaits(w->fd);
    }
    return quiet;
}

#define WIRE_MAX_MESSAGE GB(1) /* as lopan has it: no message is longer */

internal b32 wire_read(Wire *w, Arena *arena, String8 *word, String8 *body) {
    char head[256];
    usize n = 0;
    for (;;) {
        if (!wire_fill(w))
            return b_false;
        u8 c = w->buf[w->at++];
        if (c == '\n')
            break;
        if (n + 1 >= sizeof(head))
            return b_false;
        head[n++] = (char)c;
    }
    String8 line = Str8(head, n);
    String8 got_word = Str8Eat(&line, '\t');
    /* a size that is no number, or more than any message is (a peer gone wrong, or not lopan at all): the
     * talk is over, as at the end of input, and no room is asked for it */
    u64 size = 0;
    for (usize i = 0; i < line.size; i++) {
        if (line.str[i] < '0' || line.str[i] > '9')
            return b_false;
        if (size <= WIRE_MAX_MESSAGE) /* past it, it stays past it: a longer number is not counted on */
            size = size * 10 + (u64)(line.str[i] - '0');
    }
    if (size > WIRE_MAX_MESSAGE) {
        OS_EPrintF("heappopotamus: a message of %llu bytes is more than is taken (%llu): the talk ends\n",
                   (unsigned long long)size, (unsigned long long)WIRE_MAX_MESSAGE);
        return b_false;
    }
    u8 *bytes = PushArrayNoZero(arena, u8, size + 1);
    u64 have = 0;
    while (have < size) {
        if (!wire_fill(w))
            return b_false;
        usize take = (usize)Min((u64)(w->len - w->at), size - have);
        MemCopy(bytes + have, w->buf + w->at, take);
        w->at += take;
        have += take;
    }
    bytes[size] = 0;
    *word = Str8Copy(arena, got_word);
    *body = Str8(bytes, size);
    return b_true;
}

internal void wire_write(String8 word, String8 body) {
    char head[256];
    int n = snprintf(head, sizeof(head), "%.*s\t%llu\n", Str8Expand(word), (unsigned long long)body.size);
    OS_WriteAll(OS_STDOUT, Str8(head, n));
    OS_WriteAll(OS_STDOUT, body);
}

/* a number with a fraction; fields() leaves a NUL after each field, so strtod can read it */
internal f64 to_f64(String8 s) {
    return s.size ? strtod((char const *)s.str, 0) : 0;
}

/* the fields of a body, unescaped */
internal void fields(Arena *arena, String8 body, String8 *f, u32 count) {
    for (u32 i = 0; i < count; i++)
        f[i] = Str8Unescape(arena, Str8Eat(&body, '\t'));
}

/* ---- index-delta: each node's records, as one number ---- */

/* the node a record belongs to (as written): n a b l the one they name, e r their source */
internal String8 record_owner(String8 line) {
    String8 tag = Str8Eat(&line, '\t');
    if (tag.size != 1)
        return Str8(0, 0);
    if (tag.str[0] == 'e' || tag.str[0] == 'r')
        Str8Eat(&line, '\t');
    return Str8Eat(&line, '\t');
}

/* nodes by id, each with a hash of its records, and one of them less its box (`b`): a node
 * whose records changed in its box alone was moved, not changed. Open addressing */
typedef struct {
    Arena *arena;
    String8 *keys;
    u64 *vals, *content;
    u32 cap, count;
} Owners;

#define FNV_START 1469598103934665603ull

/* where a key is, or is to be */
internal u32 owners_slot(Owners const *t, String8 key) {
    u32 mask = t->cap - 1, at = (u32)Str8Hash(key) & mask;
    while (t->keys[at].str && !Str8Match(t->keys[at], key))
        at = (at + 1) & mask;
    return at;
}

internal void owners_room(Owners *t, u32 cap) {
    Owners old = *t;
    t->cap = cap;
    t->keys = PushArray(t->arena, String8, cap);
    t->vals = PushArrayNoZero(t->arena, u64, cap);
    t->content = PushArrayNoZero(t->arena, u64, cap);
    for (u32 i = 0; i < old.cap; i++)
        if (old.keys[i].str) {
            u32 at = owners_slot(t, old.keys[i]);
            t->keys[at] = old.keys[i];
            t->vals[at] = old.vals[i];
            t->content[at] = old.content[i];
        }
}

internal u64 *owners_at(Owners *t, String8 key, b32 make) {
    if (!t->cap)
        return 0;
    u32 at = owners_slot(t, key);
    if (t->keys[at].str)
        return &t->vals[at];
    if (!make)
        return 0;
    if ((t->count + 1) * 10ull > t->cap * 7ull) {
        owners_room(t, t->cap * 2);
        at = owners_slot(t, key);
    }
    t->keys[at] = Str8Copy(t->arena, key); /* (the index they are from is gone before they are) */
    t->vals[at] = FNV_START;
    t->content[at] = FNV_START;
    t->count++;
    return &t->vals[at];
}

/* the owners of an index */
internal Owners owners_of(Arena *arena, String8 index) {
    Owners t = { .arena = arena };
    u32 nodes = 0;
    for (String8 rest = index; rest.size;)
        nodes += Str8HasPrefix(Str8Eat(&rest, '\n'), Str8Lit("n\t"));
    u32 cap = 64;
    while (cap * 7ull < (nodes + 1) * 10ull)
        cap *= 2;
    owners_room(&t, cap);
    for (String8 rest = index; rest.size;) {
        String8 line = Str8Eat(&rest, '\n');
        String8 owner = record_owner(line);
        if (!owner.size)
            continue;
        u64 *h = owners_at(&t, owner, b_true);
        u64 *c = &t.content[h - t.vals];
        /* (nor is what is offered there, or a sign at a line, a change of the node) */
        b32 box = line.str[0] == 'b' || Str8HasPrefix(line, Str8Lit("a\t.\toffer:")) ||
                  Str8HasPrefix(line, Str8Lit("a\t.\tmark:"));
        for (usize i = 0; i < line.size; i++) {
            *h = (*h ^ line.str[i]) * 1099511628211ull;
            if (!box)
                *c = (*c ^ line.str[i]) * 1099511628211ull;
        }
        *h = (*h ^ '\n') * 1099511628211ull;
    }
    return t;
}

internal int mark_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    return Str8Cmp(*(String8 const *)a, *(String8 const *)b);
}

typedef struct {
    Arena *arena;
    Proc *proc;
    Model *model;
    Bpf *bpf;     /* attached (heap:PID): the probes */
    Watch *watch; /* who looks at the program */
    Memory *live; /* the program's memory as it is */
    Memory *kept; /* while paused: what was read of it before, as it was */
    Look *look;   /* the last look at the program, or while paused the one at the pause */
    /* the grain `shape`: the map is built of what one chunk reaches in the look, not of all of it */
    b32 shape;
    u64 shape_root;      /* the chunk selected when the grain was chosen; 0: none was */
    u8 shape_sel[1024];  /* else the box selected then, by its id */
    usize shape_sel_len; /* 0: none was */
    u64 *shape_addrs;    /* and the chunks that were under it, by address */
    /* what nothing was found to point to, by site, as last asked (unheld_say) */
    u32 *unheld_chunks;
    u64 *unheld_bytes;
    u32 unheld_sites;
    b32 unheld_partial;
    u64 unheld_swap;
    SiteLink *site_links; /* and which site's chunks point to which other's */
    u32 site_link_count;
    HeldBy *held_by;            /* and to which chunks */
    Copies *copies;             /* and which have the very same content */
    b32 unheld_end;             /* it was asked after the program had ended */
    u64 unheld_at, unheld_cost; /* when it was asked last, and how long it took (ms) */
    u32 execs;                  /* Proc_Execs at the last look */
    u64 another_at;             /* when it was found to be another program (ms), until that is told (another_say) */
    b32 another_chosen;         /* somebody had begun with the map of the one before */
    u32 shape_addr_count;
    Look *shaped; /* what it reaches in `shaped_of` (kept by it), found once for each look */
    Look *shaped_of;
    Map *map;
    ViewKind view;
    /* all texts of the program's memory (TAB_TEXTS), read a little at a time while somebody looks: the last that was read to
     * its end, the one that is being read, and the places of the text one stands on */
    struct {
        HeapSearch *done, *at_work, *places;
        u64 begun_ms, ended_ms, asked_ms;
        u64 places_of; /* its hash; 0: none */
    } texts;
    /* What was typed last into the window's search, and what of it was looked for in the program's memory (TAB_FOUND): the
     * second follows the first once the program's own box is asked for it. Neither is written down anywhere, nor in an id */
    struct {
        u8 typed[256], word[256];
        u32 typed_len, len;
        u64 typed_ms, begun_ms, ended_ms, asked_ms;
        FoundPart parts[FOUND_PARTS];
        FoundPart next[FOUND_PARTS]; /* the same, read anew (again) */
        b32 again, any_case, held;
    } found;
    Whose *whose; /* whose the texts and the places are that were found; 0: nothing was looked for yet */
    struct {      /* what was selected when another grain was chosen, and its chunks then: stands until the next is */
        u8 id[1024];
        u32 id_len;
        MapLit is;
    } lit;
    b32 types_chosen; /* by type because its runtime can say it, not because somebody asked for it */
    b32 types_wanted; /* asked for by type, and nothing in the program can say it: by call site until something can */
    b32 types_elsewhere; /* that is as its memory was another allocator's (Source_Elsewhere) */
    b32 types_seen;      /* the map was by type at the last look: it stays so */
    b32 unchosen;    /* nobody asked for a grain since it was opened: another program in its place is looked at anew */
    b32 settled;     /* and it stays as it is: somebody stands on a box of it, or its runtime can never say its types */
    b32 view_unsaid; /* no grain was asked for: by site, unless the first chunks seen have no site to go by */
    u64 built_version, built_ms;
    b32 built;
    /* what the window shows (wants-view): before it says, nothing but the outline */
    Visible vis;
    u8 sel[1024];  /* vis.sel's bytes */
    u8 read[1024]; /* and vis.read's */
    b32 view_new;  /* a view came that shows other chunks: say so at the next `changed` */
    /* news (says): what is to be told in the window's log, until it asks */
    Out news;
    u64 lost_told;    /* events lost, as last told */
    b32 paused;       /* the window paused (Space): the map as it was then, the view still followed */
    Halt *halt;       /* the program is held for it (0: it runs on) */
    b32 halt_tried;   /* that was tried in this pause: once */
    b32 halt_told;    /* what is to be told of it is, in the pause */
    u8 halt_not[256]; /* and why it isn't held, or no more */
    Halts *halts;     /* what it is to be halted at by itself; 0: it has no tap that could */
    b32 met_halt;     /* one of these was met: it stands, by the tap, until the window has paused and goes on */
    b32 met_paused;   /* the window has */
    b32 met_in_gdb;   /* gdb had the program already */
    u32 met_tid;      /* by this thread */
    b32 untapped;     /* it became another program (exec) that the tap isn't in: nothing of it can be waited for */
    b32 lines_have;   /* the program's code has lines: it can be halted at one. Found of these files (Code_FilesMark) */
    u64 lines_of;
    u64 signs;        /* what was said of offers and signs at lines last, as a number (signs_say) */
    b32 window_halts; /* it knows of halts (`can-halt` in its first refresh) */
    u64 met_ms;
    WhenMet met;
    u8 met_why[256], met_at[512]; /* a sentence, and the box */
    b32 met_tried;                /* that was done, and what came of it is: */
    u8 met_not[256];              /* why its threads couldn't be held, if so */
    Halt *met_held;               /* all its threads, taken by the model's thread as soon as it stood (met_hold) */
    i32 gdb;                      /* the user's gdb has the program (heap_gdb.h), as last told; 0: none has */
    b32 moved;                    /* and as it was later than that: only pages were kept of then (look_whole) */
    u8 moved_to[16];              /* the grain chosen at that moment, in the menu's words */
    b32 moved_late;               /* it had ended by then: nothing to be read of it */
    b32 kinds_told;               /* what each kind of change means here, told (once, after open) */
    b32 marks_told;               /* what changed in the map as it is now, told: asked again, nothing did */
    u64 rate_events, rate_ms;     /* events taken and when, at the last stats: events a second since */
    b32 ended_told;               /* the program's end, told */
    b32 end_read;                 /* and that it is being read by type: it is told when that is through */
    b32 ended_still;              /* it has ended, and its other threads were stopped, for good */
    b32 ended_tried;              /* that was tried */
    /* index-delta: what the window was sent last */
    Arena *owners_arena;
    Owners owners;
    u64 version; /* 0: nothing sent */
} Session;

/* the source's own grains (the answer to `open` lists them, the one met first before the others): by
 * call site, as who allocated the memory says most at first sight; `file` too, as a window that does
 * not know them asks for the call sites */
#define GRAINS "site address shape"

/* May its heap be said by type? The window has the list of grains from the answer to `open` alone. A script is mostly a
 * wrapper, though, which gets things ready and then starts the program in its place: its runtime isn't there yet then, and
 * by type is offered before anybody can say it. Until somebody can, the map is by call site (types_wanted) */
internal b32 types_offered(Session *s) {
    ArenaTemp t = ScratchGet(0, 0);
    if (Watch_SaysTypes(s->watch) || Source_Debug(s->proc, Proc_Maps(s->proc, t.arena))) {
        ScratchRelease(t);
        return b_true;
    }
    FILE *f = fopen(Str8CStr(t.arena, Proc_Program(s->proc)), "rb");
    b32 script = f && fgetc(f) == '#' && fgetc(f) == '!';
    if (f)
        fclose(f);
    ScratchRelease(t);
    return script;
}

internal ViewKind view_of(String8 grain) {
    if (Str8Match(grain, Str8Lit("type")))
        return View_Type;
    return Str8Match(grain, Str8Lit("address")) ? View_Address : View_Site;
}

/* no grain asked for (lopan's own default, or none): heappopotamus's to choose, at the first look that
 * has chunks */
internal b32 grain_unsaid(String8 grain) {
    return !Str8Match(grain, Str8Lit("address")) && !Str8Match(grain, Str8Lit("site")) &&
           !Str8Match(grain, Str8Lit("file")) && !Str8Match(grain, Str8Lit("shape")) &&
           !Str8Match(grain, Str8Lit("type"));
}

/* the grain chosen: `shape` is by site, of what is selected now: a chunk; or a box of the map, its
 * chunks as the map has them now (a call site's box is that site, whatever chunks it comes to have).
 * Nothing selected, or the program: every structure there is, so the grain is never an empty map */
internal void shape_choose(Session *s, String8 grain) {
    Look_Release(s->shaped);
    s->shaped = s->shaped_of = 0;
    s->shape = Str8Match(grain, Str8Lit("shape"));
    s->shape_root = s->shape && Str8HasPrefix(s->vis.sel, Str8Lit("0x")) ? Str8ToU64(Str8Skip(s->vis.sel, 2), 16) : 0;
    s->shape_sel_len = 0;
    free(s->shape_addrs);
    s->shape_addrs = 0;
    s->shape_addr_count = 0;
    if (s->shape && !s->shape_root && s->vis.sel.size && !Str8Match(s->vis.sel, Str8Lit("."))) {
        s->shape_sel_len = s->vis.sel.size;
        MemCopy(s->shape_sel, s->vis.sel.str, s->shape_sel_len);
        if (s->map && s->built) {
            ArenaTemp t = ScratchGet(0, 0);
            u32 count = 0;
            u64 *addrs = Map_Under(s->map, t.arena, s->vis.sel, &count);
            if (count) {
                s->shape_addrs = (u64 *)malloc((usize)count * sizeof(u64));
                MemCopy(s->shape_addrs, addrs, (usize)count * sizeof(u64));
                s->shape_addr_count = count;
            }
            ScratchRelease(t);
        }
    }
}

/* what the shape is of, in the look as it is: the chunk selected then; else the call site whose box
 * was; else the chunks that were under the box selected (a bucket, a region); else all there are */
internal ShapeFrom shape_from(Session *s) {
    ShapeFrom from = { .chunk = s->shape_root };
    String8 sel = Str8(s->shape_sel, s->shape_sel_len);
    if (from.chunk)
        return from;
    for (u32 i = 0; i < s->look->site_count && Str8HasPrefix(sel, Str8Lit("site-")); i++)
        if (Str8Match(s->look->sites[i].name, Str8Skip(sel, 5))) {
            from.site = s->look->sites[i].name;
            return from;
        }
    from.addrs = s->shape_addrs;
    from.count = s->shape_addr_count;
    from.all = !from.count;
    return from;
}

/* What nothing was found to point to, of each call site (heap_held.c), said on the look just taken. It
 * takes the whole heap read (half a second for a million chunks), so it is not asked at every look: only
 * when twenty times what the last asking took has passed since, and once it has ended. Between two askings the last one's is
 * said, with how old it is. The program is not stopped for it */
internal void unheld_say(Session *s) {
    Look *look = s->look;
    u64 now = OS_NowMs();
    b32 ends = look->held && !s->unheld_end;
    b32 asked = ends || !s->unheld_at || now - s->unheld_at >= 20 * Max(s->unheld_cost, 1ull);
    s->unheld_end = look->held;
    if (asked) {
        ArenaTemp t = ScratchGet(0, 0);
        b32 all_read = b_true;
        u64 in_swap = 0;
        SiteLink *links;
        u32 link_count;
        HeldBy_Release(s->held_by);
        Copies_Release(s->copies);
        u8 *held = Look_Held(t.arena, look, s->live, &all_read, &in_swap, &links, &link_count, &s->held_by, &s->copies);
        free(s->site_links);
        s->site_links = (SiteLink *)malloc(((usize)link_count + 1) * sizeof(SiteLink));
        MemCopy(s->site_links, links, (usize)link_count * sizeof(SiteLink));
        s->site_link_count = link_count;
        free(s->unheld_chunks);
        free(s->unheld_bytes);
        s->unheld_sites = look->site_count;
        s->unheld_chunks = (u32 *)calloc(look->site_count + 1, sizeof(u32));
        s->unheld_bytes = (u64 *)calloc(look->site_count + 1, sizeof(u64));
        s->unheld_partial = !all_read;
        s->unheld_swap = in_swap;
        for (u32 i = 0; i < look->count; i++) {
            /* (not of a runtime that walks its own heap: what nothing points to there is garbage it has
             * not collected yet, or a frame of a stack) */
            Runtime const *rt = look->chunks[i].allocator ? Look_RuntimeOf(look, look->chunks[i].allocator) : 0;
            if (held[i] || (rt && rt->walk))
                continue;
            s->unheld_chunks[look->site[i]]++;
            s->unheld_bytes[look->site[i]] += look->chunks[i].size;
        }
        ScratchRelease(t);
        s->unheld_at = OS_NowMs();
        s->unheld_cost = s->unheld_at - now;
    }
    if (!s->unheld_chunks)
        return;
    look->unheld_chunks = PushArray(look->arena, u32, look->site_count + 1);
    look->unheld_bytes = PushArray(look->arena, u64, look->site_count + 1);
    MemCopy(look->unheld_chunks, s->unheld_chunks, (usize)Min(s->unheld_sites, look->site_count) * sizeof(u32));
    MemCopy(look->unheld_bytes, s->unheld_bytes, (usize)Min(s->unheld_sites, look->site_count) * sizeof(u64));
    look->unheld_partial = s->unheld_partial;
    look->unheld_swap = s->unheld_swap;
    look->site_links = PushArrayNoZero(look->arena, SiteLink, s->site_link_count + 1);
    MemCopy(look->site_links, s->site_links, (usize)s->site_link_count * sizeof(SiteLink));
    look->site_link_count = s->site_link_count;
    look->held_by = HeldBy_Keep(s->held_by);
    look->copies = Copies_Keep(s->copies);
    look->unheld_age_ms = asked ? 0 : now - s->unheld_at;
}

internal u8 lower(u8 c) {
    return c >= 'A' && c <= 'Z' ? (u8)(c + 32) : c;
}

internal b32 is_hex_digit(u8 c) {
    return (c >= '0' && c <= '9') || (lower(c) >= 'a' && lower(c) <= 'f');
}

/* b is in a, letters' case aside */
internal b32 holds_text(String8 a, String8 b) {
    for (usize i = 0; i + b.size <= a.size; i++) {
        usize k = 0;
        while (k < b.size && lower(a.str[i + k]) == lower(b.str[k]))
            k++;
        if (k == b.size)
            return b_true;
    }
    return b_false;
}

internal void find_say(Out *o, u32 *said, u32 max, String8 id, String8 name, String8 kind, String8 where) {
    if ((*said)++ >= max)
        return; /* (counted all the same: there are more) */
    OutStr(o, Str8Lit("\n"));
    OutField(o, id);
    OutStr(o, Str8Lit("\t"));
    OutField(o, name);
    OutF(o, "\t%.*s\t", Str8Expand(kind));
    OutField(o, where);
}

/* two pairs of hexadecimal digits or more, a space between: bytes */
internal b32 word_of_bytes(String8 word) {
    for (usize i = 0; i < word.size; i++)
        if (i % 3 == 2 ? word.str[i] != ' ' : !is_hex_digit(word.str[i]))
            return b_false;
    return word.size >= 5 && word.size % 3 == 2;
}

/* an address of the program's, as people write it: with 0x, or only its digits if they are as many as such have */
internal b32 word_of_address(String8 word, Mappings maps) {
    b32 plain = !Str8HasPrefix(word, Str8Lit("0x")) && !Str8HasPrefix(word, Str8Lit("0X"));
    String8 hex = plain ? word : Str8Skip(word, 2);
    if (hex.size < (plain ? 8 : 4) || hex.size > 16)
        return b_false;
    for (usize i = 0; i < hex.size; i++)
        if (!is_hex_digit(hex.str[i]))
            return b_false;
    return Maps_Find(maps, Str8ToU64(hex, 16)) != 0;
}

/* somebody typed that into the search: can it be looked for? */
internal b32 found_typed(Session *s, String8 words) {
    if (!Map_TextsPages(s->map) || words.size < 2 || words.size > sizeof(s->found.typed))
        return b_false;
    if (!Str8Match(words, Str8(s->found.typed, s->found.typed_len))) {
        MemCopy(s->found.typed, words.str, words.size);
        s->found.typed_len = (u32)words.size;
        s->found.typed_ms = OS_NowMs();
    }
    if (!Map_FoundPages(s->map)) {
        Map_SetFoundPages(s->map, 1);
        s->version = 0;       /* (the tab is there from now on) */
        s->view_new = b_true; /* (also of a program that does nothing) */
    }
    return b_true;
}

/* find MAX WORDS (lopan's search, for what is not on the map): MORE, then ID NAME KIND WHERE a line,
 * the best first. From the look the map was built of, so by the grain shown: in a shape, what the shape
 * has. What is typed is an address (with 0x or without): the chunk at it; the chunk it is inside, which
 * is what an address from a crash or a debugger mostly is; chunks whose address ends so. And a name: the
 * call sites, or the regions, whose name has it. Nothing is asked of the program for it, but where the look has only a runtime's
 * pages (Look.pages): then for an address its objects are read as they are now, and in a pause that is said */
internal void serve_find(Session *s, Arena *arena, u32 max, String8 words, Out *o) {
    Look *look = s->look, *whole = 0;
    words = Str8Trim(words);
    usize more_at = OutString(o).size;
    OutStr(o, Str8Lit("0"));
    u32 said = 0;
    if (!look || !words.size || !max)
        return;
    /* the last of the rows is for the word itself, wherever it stands in the program's memory: it is there whatever else is,
     * and a window takes no more rows than it asked for */
    b32 in_memory = found_typed(s, words);
    max -= in_memory;
    String8 hex =
        Str8HasPrefix(words, Str8Lit("0x")) || Str8HasPrefix(words, Str8Lit("0X")) ? Str8Skip(words, 2) : words;
    b32 is_hex = hex.size > 0 && hex.size <= 16;
    for (usize i = 0; i < hex.size && is_hex; i++)
        is_hex = is_hex_digit(hex.str[i]);
    if (is_hex && look->pages) /* (by type a look has no objects of the runtime's: one that has, for this question) */
        look = whole = Look_Take(s->watch, b_false);
    char const *now = whole && s->paused ? " (as the program is now)" : "";
    if (is_hex) {
        u64 addr = Str8ToU64(hex, 16), mask = hex.size == 16 ? ~0ull : (1ull << (4 * hex.size)) - 1;
        i64 at = Look_ChunkAt(look->chunks, look->count, addr);
        if (at >= 0) {
            Chunk const *c = &look->chunks[at];
            String8 site = look->sites[look->site[at]].name, size = Map_SizeText(arena, c->size);
            String8 where = c->addr == addr
                                ? Str8F(arena, "%.*s, %.*s%s", Str8Expand(site), Str8Expand(size), now)
                                : Str8F(arena, "0x%llx is inside it, at +%llu: %.*s, %.*s%s", (unsigned long long)addr,
                                        (unsigned long long)(addr - c->addr), Str8Expand(site), Str8Expand(size), now);
            find_say(o, &said, max, Str8F(arena, "0x%llx", (unsigned long long)c->addr), site, Str8Lit("chunk"), where);
        }
        /* by its end: 5d280 for 0x55555555d280 (at least three digits: fewer would be a chunk in a few) */
        for (u32 i = 0; i < look->count && hex.size >= 3 && hex.size < 16; i++) {
            Chunk const *c = &look->chunks[i];
            if ((c->addr & mask) != addr || (i64)i == at)
                continue;
            String8 site = look->sites[look->site[i]].name;
            find_say(o, &said, max, Str8F(arena, "0x%llx", (unsigned long long)c->addr), site, Str8Lit("chunk"),
                     Str8F(arena, "%.*s, %.*s%s", Str8Expand(site), Str8Expand(Map_SizeText(arena, c->size)), now));
        }
    }
    /* the boxes under the program's, by the first part of their name (the rest is their size and count) */
    String8 *ids, *names, *kinds;
    u32 tops = Map_Tops(s->map, arena, &ids, &names, &kinds);
    for (u32 i = 0; i < tops; i++) {
        usize cut = Str8FindSubstr(names[i], Str8Lit("  "));
        String8 name = cut == STR8_NOT_FOUND ? names[i] : Str8Prefix(names[i], cut);
        if (holds_text(name, words))
            find_say(o, &said, max, ids[i], name, kinds[i],
                     cut == STR8_NOT_FOUND ? Str8(0, 0) : Str8Trim(Str8Skip(names[i], cut)));
    }
    if (said > max)
        OutString(o).str[more_at] = '1';
    /* The id is the program's own box and not one with the word in it: a window writes down where its reader was, and what one
     * looks for may be a secret */
    u32 last = 0;
    if (in_memory)
        find_say(o, &last, 1, Str8Lit("."), Str8F(arena, "\"%.*s\" in all of its memory", Str8Expand(words)),
                 Str8Lit("search"),
                 word_of_address(words, look->maps) ? Str8Lit("o shows who holds it")
                 : word_of_bytes(words)             ? Str8Lit("o shows each place, as text and as bytes")
                                                    : Str8Lit("o shows each place"));
    Look_Release(whole);
}

/* a line for the window's log: news */
internal void say(Session *s, String8 place, String8 text) {
    OutStr(&s->news, Str8Lit("say\t"));
    OutField(&s->news, place);
    OutStr(&s->news, Str8Lit("\t"));
    OutField(&s->news, text);
    OutStr(&s->news, Str8Lit("\n"));
}

internal void news_out(Session *s, Out *o) {
    String8 news = OutString(&s->news);
    if (!news.size)
        return;
    OutStr(o, news);
    OutRelease(&s->news);
    s->news = OutMake();
}

/* ---- all texts of its memory ---- */

#define TEXTS_STEP    200  /* ms at one asking: the window waits for it */
#define TEXTS_FRESH   5000 /* what was read stands for so long at least, */
#define TEXTS_TIMES   10   /* and for so many times as long as it took: then it is read anew, if somebody looks */
#define TEXTS_WATCHED 5000 /* nobody asked for so long: nobody looks */

internal void texts_drop(Session *s) {
    if (s->texts.done)
        Search_Release(s->texts.done);
    if (s->texts.at_work)
        Search_Release(s->texts.at_work);
    if (s->texts.places)
        Search_Release(s->texts.places);
    MemZero(&s->texts, sizeof(s->texts));
}

/* whose a place is, by the look there is now */
internal Whose *whose_now(Session *s) {
    if (!s->whose)
        s->whose = Whose_Make();
    /* (of a program attached to, what malloc had given out before is in no chunk either; nor is what it gave out unseen, which
     * shows when that is freed) */
    Whose_Look(s->whose, s->look, s->proc, !s->bpf && !s->look->stats.unknown_frees);
    return s->whose;
}

/* reads on, if there is something to read. True: there is more to say than before */
internal b32 texts_step(Session *s) {
    whose_now(s);
    if (s->texts.places && !Search_Now(s->texts.places).ended) {
        Search_Step(s->texts.places, TEXTS_STEP);
        return b_true;
    }
    if (!s->texts.at_work)
        return b_false;
    if (Search_Step(s->texts.at_work, TEXTS_STEP)) {
        if (s->texts.done && Search_Now(s->texts.at_work).gone) { /* what was read before it ended is worth more */
            Search_Release(s->texts.at_work);
            s->texts.at_work = 0;
            return b_false;
        }
        if (s->texts.done)
            Search_Release(s->texts.done);
        s->texts.done = s->texts.at_work;
        s->texts.at_work = 0;
        s->texts.ended_ms = OS_NowMs();
        u32 pages =
            (u32)Min((Search_Now(s->texts.done).texts + TEXTS_ROWS - 1) / TEXTS_ROWS, (u64)SEARCH_LISTED / TEXTS_ROWS);
        if (pages != Map_TextsPages(s->map)) {
            Map_SetTextsPages(s->map, Max(pages, 1u));
            s->version = 0;       /* (the tab says how many pages it has) */
            s->view_new = b_true; /* (also of a program that does nothing) */
        }
    }
    return b_true;
}

/* the search to show; 0: none can be begun, and *wrong says why */
internal HeapSearch *texts_shown(Session *s, String8 *wrong) {
    u64 now = OS_NowMs();
    u64 stands = Max((u64)TEXTS_FRESH, TEXTS_TIMES * (s->texts.ended_ms - s->texts.begun_ms));
    if (!s->texts.at_work && (!s->texts.done || (s->look->alive && now - s->texts.ended_ms > stands))) {
        s->texts.begun_ms = now;
        s->texts.at_work =
            Search_Begin(s->live, s->look->maps,
                         (SearchAsk){ .kind = Search_AllTexts, .whose = Whose_At, .whose_of = whose_now(s) }, wrong);
    }
    s->texts.asked_ms = now;
    if (!s->texts.done)
        texts_step(s);
    return s->texts.done ? s->texts.done : s->texts.at_work;
}

internal b32 texts_page(Session *s, Arena *arena, u64 k, b32 panel, String8 key, String8 *text, String8 *spans) {
    String8 wrong = Str8(0, 0);
    /* (between a new level and the next look there is no map to say of a place what is there) */
    HeapSearch *shown = s->built && Map_TextsPages(s->map) && s->look ? texts_shown(s, &wrong) : 0;
    if (!shown) {
        *text = wrong;
        *spans = Str8(0, 0);
        return wrong.size != 0;
    }
    if (!panel)
        return Map_Texts(s->map, shown, whose_now(s), arena, k, text, spans);
    SearchText of;
    if (!Map_TextOf(shown, arena, k, key, &of))
        return b_false;
    if (s->texts.places_of != of.hash || !s->texts.places) {
        if (s->texts.places)
            Search_Release(s->texts.places);
        s->texts.places =
            Search_Begin(s->live, s->look->maps, (SearchAsk){ .kind = Search_SameText, .same = of }, &wrong);
        s->texts.places_of = of.hash;
        if (s->texts.places)
            texts_step(s);
    }
    return Map_TextPanel(s->map, s->proc, &of, s->texts.places, whose_now(s), arena, text, spans);
}

/* ---- a word in its memory ---- */

#define FOUND_QUIET 700 /* ms: who still types isn't asking yet */

internal void parts_release(FoundPart *parts) {
    for (u32 i = 0; i < FOUND_PARTS; i++) {
        if (parts[i].search)
            Search_Release(parts[i].search);
        free(parts[i].order);
        parts[i] = (FoundPart){ 0 };
    }
}

internal void found_drop(Session *s) {
    parts_release(s->found.parts);
    parts_release(s->found.next);
    MemZero(&s->found, sizeof(s->found));
}

internal FoundWord found_word(Session *s) {
    FoundWord of = { .word = Str8(s->found.word, s->found.len),
                     .any_case = s->found.any_case,
                     .held = s->found.held,
                     .whose = whose_now(s) };
    MemCopy(of.parts, s->found.parts, sizeof(of.parts));
    return of;
}

internal void found_pages(Session *s) {
    FoundWord of = found_word(s);
    u32 pages = Map_FoundCount(&of);
    if (pages != Map_FoundPages(s->map)) {
        Map_SetFoundPages(s->map, pages);
        s->version = 0;       /* (the tab says how many pages it has) */
        s->view_new = b_true; /* (also of a program that does nothing) */
    }
}

/* the first that isn't through; 0: all are */
internal FoundPart *parts_unread(FoundPart *parts) {
    for (u32 i = 0; i < FOUND_PARTS; i++)
        if (parts[i].search && !Search_Now(parts[i].search).ended)
            return &parts[i];
    return 0;
}

/* reads on. True: there is more to say than before */
internal b32 found_step(Session *s) {
    FoundPart *of = parts_unread(s->found.parts);
    b32 again = !of && s->found.again;
    if (again)
        of = parts_unread(s->found.next);
    if (!of)
        return b_false;
    /* (by address while it is read, so that a row stays where it is; once in order when it is through) */
    if (Search_Step(of->search, TEXTS_STEP))
        Map_FoundOrder(of, whose_now(s));
    s->found.ended_ms = OS_NowMs();
    if (again) {
        if (parts_unread(s->found.next))
            return b_false;
        /* what was read anew stands in the place of the older now, all at once. Of a program that has ended there is
         * nothing to read, and what was found before is worth more */
        b32 gone = b_false;
        for (u32 i = 0; i < FOUND_PARTS; i++)
            gone = gone || (s->found.next[i].search && Search_Now(s->found.next[i].search).gone);
        s->found.again = b_false;
        if (gone) {
            parts_release(s->found.next);
            return b_false;
        }
        parts_release(s->found.parts);
        MemCopy(s->found.parts, s->found.next, sizeof(s->found.parts));
        MemZero(s->found.next, sizeof(s->found.next));
    }
    found_pages(s);
    return b_true;
}

internal void found_begin(Session *s, FoundPart *parts) {
    String8 word = Str8(s->found.word, s->found.len), none;
    Mappings maps = s->look->maps;
    ArenaTemp t = ScratchGet(0, 0);
    s->found.held = word_of_address(word, maps);
    String8 number = s->found.held && lower(word.str[1]) != 'x' ? Str8F(t.arena, "0x%.*s", Str8Expand(word)) : word;
    parts[Found_Number].search =
        Search_Begin(s->live, maps,
                     (SearchAsk){ .kind = Search_Number, .what = number, .widths = s->found.held ? 8 : 4 | 8 }, &none);
    parts[Found_Text].search = Search_Begin(
        s->live, maps, (SearchAsk){ .kind = Search_Text, .what = word, .any_case = s->found.any_case }, &none);
    if (word_of_bytes(word))
        parts[Found_Bytes].search =
            Search_Begin(s->live, maps, (SearchAsk){ .kind = Search_Bytes, .what = word }, &none);
    s->found.begun_ms = s->found.ended_ms = OS_NowMs();
    ScratchRelease(t);
}

internal b32 found_page(Session *s, Arena *arena, u64 k, b32 panel, String8 key, String8 *text, String8 *spans) {
    if (!s->built || !Map_FoundPages(s->map) || !s->look)
        return b_false; /* (between a new level and the next look there is no map to say of a place what is there) */
    u64 now = OS_NowMs();
    s->found.asked_ms = now;
    String8 typed = Str8(s->found.typed, s->found.typed_len);
    b32 other = !Str8Match(typed, Str8(s->found.word, s->found.len)) &&
                (!s->found.len || now - s->found.typed_ms > FOUND_QUIET);
    u64 stands = Max((u64)TEXTS_FRESH, TEXTS_TIMES * (s->found.ended_ms - Min(s->found.ended_ms, s->found.begun_ms)));
    if (other) {
        parts_release(s->found.parts);
        parts_release(s->found.next);
        s->found.again = b_false;
        MemCopy(s->found.word, typed.str, typed.size);
        s->found.len = (u32)typed.size;
        s->found.any_case = b_true; /* (somebody who types a capital means it) */
        b32 letters = b_false;
        for (usize i = 0; i < typed.size; i++) {
            s->found.any_case = s->found.any_case && !(typed.str[i] >= 'A' && typed.str[i] <= 'Z');
            letters = letters || (typed.str[i] >= 'a' && typed.str[i] <= 'z') || typed.str[i] >= 0x80;
        }
        s->found.any_case = s->found.any_case && letters;
        found_begin(s, s->found.parts);
        found_step(s);
    } else if (!parts_unread(s->found.parts) && !s->found.again && s->look->alive && now - s->found.ended_ms > stands) {
        /* read anew now and then, as the program goes on: beside what there is, which stands until then */
        s->found.again = b_true;
        found_begin(s, s->found.next);
    }
    FoundWord of = found_word(s);
    return panel ? Map_FoundPanel(s->map, s->proc, &of, arena, k, key, text, spans)
                 : Map_Found(s->map, s->proc, &of, arena, k, text, spans);
}

/* another grain is chosen, with `id` selected: what that is, is marked in the new one. Asked of the map as it was cut */
internal void lit_choose(Session *s, String8 id) {
    ArenaTemp t = ScratchGet(0, 0);
    MapLit is = s->map && s->built ? Map_Chosen(s->map, s->proc, t.arena, id) : (MapLit){ 0 };
    /* (nothing selected since: the id is of a cut further back, and stands for what it did) */
    if (is.count || !Str8Match(id, Str8(s->lit.id, s->lit.id_len))) {
        free(s->lit.is.addrs);
        s->lit.is = (MapLit){ 0 };
        s->lit.id_len = id.size <= sizeof(s->lit.id) ? (u32)id.size : 0;
        MemCopy(s->lit.id, id.str, s->lit.id_len);
        if (is.count) {
            usize size = (usize)is.count * sizeof(u64);
            s->lit.is.addrs = (u64 *)malloc(size * 2);
            s->lit.is.borns = s->lit.is.addrs + is.count;
            s->lit.is.count = is.count;
            MemCopy(s->lit.is.addrs, is.addrs, size);
            MemCopy(s->lit.is.borns, is.borns, size);
        }
    }
    ScratchRelease(t);
    if (s->map)
        Map_SetLit(s->map, s->lit.is);
}

/* The program goes on */
internal void halt_end(Session *s) {
    Halt_End(s->halt);
    s->halt = 0;
}

internal void halt_why(Session *s, String8 why) {
    usize n = Min(why.size, sizeof(s->halt_not) - 1);
    MemCopy(s->halt_not, why.str, n);
    s->halt_not[n] = 0;
}

/* Is it held? Not any more if nobody asked for so long: said from there on, until the pause is over */
internal b32 halt_holds(Session *s) {
    if (s->halt && !Halt_Holding(s->halt)) {
        b32 asked = Halt_WasAsked(s->halt), given = Halt_WasGiven(s->halt);
        halt_end(s);
        halt_why(s, given   ? Str8Lit("the program was handed to gdb")
                    : asked ? Str8Lit("the program goes on, as it was asked to")
                            : Str8Lit("the program went on by itself: it wasn't asked about for 30 s"));
    }
    return s->halt != 0;
}

/* every thread of it is held; is there another process in its memory, which isn't? */
internal void halt_shared(Session *s, Arena *arena) {
    String8 name;
    i32 pid = s->halt ? Halt_Sharer(s->halt, arena, &name) : 0;
    if (pid) {
        s->halt_told = b_true;
        say(s, Str8(0, 0),
            Str8F(arena,
                  "**%.*s (pid %d) has the same memory and isn't halted**: what it writes there changes while you look",
                  Str8Expand(name), pid));
    }
}

/* The program is held, and all that it did so far is taken. As in stand_still, one that is caught while it tells what it did is let go
 * for a moment, and held again */
internal void halt_begin(Session *s, Arena *arena) {
    s->halt_tried = b_true;
    s->halt_not[0] = 0;
    if (Proc_Held(s->proc) || !Proc_Alive(s->proc)) {
        halt_why(s, Str8Lit("the program has ended"));
        return;
    }
    u64 until = OS_NowMs() + HALT_TRY_MS;
    do {
        String8 error = Str8(0, 0);
        s->halt = Halt_Begin(Proc_Pid(s->proc), 0, !Proc_Attached(s->proc), HALT_ANSWER_MS, arena, &error);
        if (!s->halt) {
            halt_why(s, error);
            return;
        }
        if (s->bpf)
            Bpf_Drain(s->bpf);
        if (s->bpf || Model_Settle(s->model)) {
            Halt_GiveTo(s->halt, Gdb_Next(s->proc, 0));
            Halt_Watch(s->halt, OS_STDIN); /* (this answer may be long) */
            halt_shared(s, arena);
            return;
        }
        halt_end(s);
        struct timespec ts = { 0, 1000000 };
        nanosleep(&ts, 0);
    } while (OS_NowMs() < until);
    halt_why(s, Str8Lit("each time it was stopped a thread stood in the middle of malloc"));
}

/* ---- halted at something that happened (heap_halts.h) ---- */

/* It stands in the tap: its threads that allocate nothing are held, too. By the model's thread, in the same millisecond: the window
 * asks the next time in 800 */
internal void met_hold(void *of) {
    Session *s = of;
    Arena *arena = ArenaAlloc(MB(1));
    Halt *held = 0;
    /* (attached to, its call waits for 20 ms at most, and with thousands of threads it takes longer to have them all) */
    u32 first = 0;
    /* (in the tap its thread says who it is as soon as it runs again; held before that it never could. It is needed for gdb, too) */
    for (u32 i = 0; Model_Halted(s->model, 0, &first) && !first && i < 50; i++) {
        struct timespec ts = { 0, 100000 };
        nanosleep(&ts, 0);
    }
    String8 error = Str8(0, 0);
    /* (It may have been let go a moment ago, and not every thread yet. A thread that can't be stopped takes a second at each try, and
     * meanwhile nobody reads what the program tells: that once) */
    for (u64 begun = OS_NowMs(); !held && OS_NowMs() - begun < 100;) {
        held = Halt_Begin(Proc_Pid(s->proc), (i32)first, !Proc_Attached(s->proc), HALT_ASKED_MS, arena, &error);
        struct timespec ts = { 0, 5000000 };
        if (!held)
            nanosleep(&ts, 0);
    }
    /* (not to be held, by gdb say: whoever allocates stands all the same) */
    s->met_held = held;
    snprintf((char *)s->met_not, sizeof(s->met_not), "%.*s", Str8Expand(error));
    __atomic_store_n(&s->met_tried, b_true, __ATOMIC_RELEASE);
    ArenaRelease(arena);
}

/* a program was opened, and its map made: it can be halted, if the model can let its calls wait */
internal void met_begin(Session *s) {
    if (!Model_CanHalt(s->model))
        return;
    s->halts = Halts_Make();
    Map_SetHalts(s->map, b_true);
    Model_OnHalt(s->model, met_hold, s);
}

/* what the model's thread holds is ours from now on; it is on its way as soon as the program stands, and takes a second at most */
internal Halt *met_taken(Session *s) {
    for (u32 i = 0; i < 20000 && !__atomic_load_n(&s->met_tried, __ATOMIC_ACQUIRE); i++) {
        struct timespec ts = { 0, 100000 };
        nanosleep(&ts, 0);
    }
    Halt *held = s->met_held;
    s->met_held = 0;
    __atomic_store_n(&s->met_tried, b_false, __ATOMIC_RELEASE);
    return held;
}

/* the threads are about to go on by themselves: then the tap's word, too */
internal void met_left(void *of) {
    Session *s = of;
    Model_GoOn(s->model, s->met.nth);
}

/* it goes on: first the tap's word, then the threads */
internal void met_end(Session *s) {
    if (!s->met_halt)
        return;
    s->met_halt = s->met_paused = b_false;
    Model_GoOn(s->model, s->met.nth);
    halt_end(s);
}

/* a block that the user may go to with gdb: what type it is of. box: the one it is shown in or was met by, a type's says it */
internal void block_speaks(Session *s, Arena *arena, u64 addr, String8 box) {
    String8 type =
        Str8HasPrefix(box, Str8Lit("type/")) ? Str8Skip(box, 5) : Map_ChunkType(s->map, s->proc, arena, addr);
    /* (behind it: where it is declared) */
    Gdb_Speaks(s->proc, addr, Str8Prefix(type, Min(type.size, Str8FindByte(type, '/'))));
}

/* the user's gdb has come, or gone */
internal void gdb_see(Session *s) {
    i32 has = s->proc ? Gdb_Inside(s->proc) : 0;
    if (has && !s->gdb)
        say(s, Str8Lit("."),
            Str8Lit("**gdb has the program.** The map goes on beside it (Space, if it is paused), and so does the "
                    "program when "
                    "gdb ends"));
    else if (!has && s->gdb && Proc_Alive(s->proc))
        say(s, Str8Lit("."), Str8Lit("gdb has gone, and the program goes on"));
    s->halt_told = s->halt_told || has != s->gdb; /* (in a pause, too) */
    s->gdb = has;
}

/* has it been halted since the last question? *of a sentence and a place, and it is for us to let it go on */
internal void met_see(Session *s, Arena *arena) {
    WhenMet now;
    b32 stands = s->halts && Model_Halted(s->model, &now, 0);
    /* (it went on by itself, as nobody asked or in the middle of an answer: then what held it ends, too. It may stand anew by now) */
    if (s->met_halt && (!stands || now.nth != s->met.nth))
        met_end(s);
    if (!stands || s->met_halt)
        return;
    s->met_halt = b_true;
    s->met_paused = b_false;
    s->met_in_gdb = s->gdb != 0;
    s->met_ms = OS_NowMs();
    Halt *held = met_taken(s);
    s->met = now;
    if (s->halt) /* (a pause holds it already: then it couldn't, and is none) */
        Halt_End(held);
    else
        s->halt = held;
    if (s->halt) {
        u32 tid = 0;
        Model_Halted(s->model, 0, &tid);
        Halt_OnLeave(s->halt, met_left, s);
        Halt_GiveTo(s->halt, Gdb_Next(s->proc, (i32)tid));
    }
    /* (nobody asked for so long that it went on by itself, before we were told of its end) */
    if (s->bpf && s->halt && !Halt_Holding(s->halt)) {
        met_end(s);
        String8 block = now.kind == When_Freed ? Halts_Unset(s->halts, now.tag, arena) : Str8(0, 0);
        if (block.size)
            say(s, Str8Lit("."),
                Str8F(arena,
                      "the program stood still as the block at %.*s was about to be freed, but nobody asked for %u s: "
                      "it runs on",
                      Str8Expand(block), HALT_ASKED_MS / 1000));
        return;
    }
    String8 why, place;
    Halts_Met(s->halts, &s->met, arena, &why, &place);
    if (!s->halt && s->bpf) { /* (nothing of ours is in the program that it could stand in) */
        met_end(s);
        Halts_Unset(s->halts, s->met.tag, arena); /* (each try holds the others for up to a second) */
        Halts_Arm(s->halts, s->look, s->proc);
        say(s, place,
            Str8F(arena, "%.*s, but the program couldn't be halted there: %s. It isn't waited for any more",
                  Str8Expand(why), (char const *)s->met_not));
        return;
    }
    halt_shared(s, arena);
    Model_Halted(s->model, 0, &s->met_tid);
    if (s->look) {
        s->met.stack = Halts_Calls(s->look, s->proc, &s->met.stack);
        s->met.before = Halts_Calls(s->look, s->proc, &s->met.before);
    }
    block_speaks(s, arena, s->met.addr, place);
    snprintf((char *)s->met_why, sizeof(s->met_why), "%.*s", Str8Expand(why));
    snprintf((char *)s->met_at, sizeof(s->met_at), "%.*s", Str8Expand(place));
    s->built_ms = 0; /* (the map is to be of this moment) */
    if (!s->window_halts)
        say(s, place,
            Str8F(arena,
                  "**the program stands still**: %.*s. Press Space, wait a second, and press it again: then it runs on",
                  Str8Expand(why)));
}

/* What it can be halted at by its lines, and where it is or stands: attributes of the root (lopan's `offer` and `mark`), which come and go
 * with no change of the map. Only where it can be done */
internal String8 signs_say(Session *s, Arena *arena) {
    Out o = OutMake();
    /* (which files the code is of is asked again when others are mapped) */
    String8 const *unused;
    b32 can = s->halts && s->look && s->look->alive && !s->look->held && !s->untapped;
    u64 files = can ? Code_FilesMark(s->look, Types_FilesNamed(s->map, &unused)) : 0;
    if (files && files != s->lines_of) {
        s->lines_have = Code_AsksMalloc(s->look, Code_Memory(s->look, s->proc));
        s->lines_of = files;
    }
    if (files && s->lines_have) {
        OutStr(&o, Str8Lit("a\t.\toffer:halt\tfile\\tHalt when this line allocates\\t!halt\n"
                           "a\t.\toffer:unhalt\tfile\\tDon't halt here any more\\thalt\n"));
        HaltMark *marks;
        u32 count = Halts_Marks(s->halts, arena, &marks);
        for (u32 i = 0; i < count; i++) {
            Out value = OutMake();
            OutStr(&value, Str8Lit("halt\thalts here\t"));
            Links_LinesSay(&value,
                           &(CodeLines){ marks[i].at.file, marks[i].at.line0, marks[i].at.line0, marks[i].at.name });
            OutF(&o, "a\t.\tmark:halt-%u\t", marks[i].name);
            OutField(&o, OutString(&value));
            OutStr(&o, Str8Lit("\n"));
            OutRelease(&value);
        }
        CodePlace at;
        CodeLines of;
        b32 lines = Halts_LinesMet(s->halts, &s->met, &of);
        /* (gdb steps on from where it took over, and we don't see where to) */
        if (s->met_halt && (!s->gdb || s->met_in_gdb) &&
            Code_Nearest(s->look, s->proc, &s->met.stack, lines ? &of : 0, arena, &at)) {
            Out value = OutMake();
            if (s->met_in_gdb)
                OutF(&value, "here\tthread %u waits: press Space in the heap's map\t", s->met_tid);
            else if (s->met.kind == When_Freed || s->met.kind == When_FreedTwice)
                OutF(&value, "here\tstands here: thread %u frees\t", s->met_tid);
            else
                OutF(&value, "here\tstands here: thread %u allocates %llu bytes\t", s->met_tid,
                     (unsigned long long)s->met.size);
            Links_LinesSay(&value, &(CodeLines){ at.file, at.line, at.line, at.name });
            OutStr(&o, Str8Lit("a\t.\tmark:here\t"));
            OutField(&o, OutString(&value));
            OutStr(&o, Str8Lit("\n"));
            OutRelease(&value);
        }
    }
    String8 said = Str8Copy(arena, OutString(&o));
    OutRelease(&o);
    return said;
}

/* `do WORD` and an address: what was offered. A person picked it: DONE MESSAGE */
internal void serve_do(Session *s, Arena *arena, String8 body, Out *o) {
    String8 word = Str8Trim(Str8Eat(&body, '\n')), message = Str8(0, 0);
    CodeLines at;
    b32 done = b_false, halt = Str8Match(word, Str8Lit("halt"));
    if (!halt && !Str8Match(word, Str8Lit("unhalt")))
        message = Str8Lit("heappopotamus doesn't offer that");
    else if (!s->halts || !s->look || !s->look->alive || s->look->held || s->untapped)
        message = Str8Lit("there is no program that could be halted");
    else if (!Links_Lines(arena, Str8Eat(&body, '\n'), &at))
        message = Str8Lit("that is no line of a file");
    else {
        done = halt ? Halts_At(s->halts, s->look, s->proc, arena, &at, &message)
                    : Halts_NotAt(s->halts, arena, &at, &message);
        Halts_Arm(s->halts, s->look, s->proc);
    }
    OutF(o, "%u\t", done);
    OutField(o, message);
}

/* what was waited for, and over before the program could be halted */
internal void met_missed(Session *s, Arena *arena) {
    WhenMet gone;
    while (s->halts && Model_Missed(s->model, &gone)) {
        if (gone.kind == When_FreedTwice) {
            say(s, Str8Lit("."), Map_FreedTwice(s->look, s->proc, &gone, arena));
            continue;
        }
        if (gone.kind == When_Allocated || gone.kind == When_AllocatedAt) {
            String8 why, place;
            Halts_Met(s->halts, &gone, arena, &why, &place);
            say(s, place,
                Str8F(
                    arena,
                    "one was missed: the machine was too busy to halt the program in time. It is waited for on (%.*s)",
                    Str8Expand(place.size > 1 ? place : why)));
            continue;
        }
        String8 block = Halts_Unset(s->halts, gone.tag, arena);
        if (block.size)
            say(s, Str8Lit("."),
                Str8F(arena,
                      "the block at %.*s was freed before the program could be halted. It isn't waited for any more",
                      Str8Expand(block)));
    }
}

/* the end of a refresh's first line: that it stands, why and where */
internal void met_out(Session *s, Out *o) {
    OutStr(o, Str8Lit("\thalted\t"));
    OutField(o, Str8C((char const *)s->met_why));
    OutStr(o, Str8Lit("\t"));
    OutField(o, Str8C((char const *)s->met_at));
}

internal b32 met_page(Session *s, Arena *arena, String8 id, u64 k, String8 *text, String8 *spans) {
    if (!s->halts || k != 1 || !s->look || !Halts_For(id))
        return b_false;
    u32 count;
    HaltRow *rows = Halts_Rows(s->halts, s->look, s->proc, arena, id, &count);
    b32 here = s->met_halt && (Str8Match(id, Str8Lit(".")) || Str8Match(id, Str8C((char const *)s->met_at)));
    String8 gdb = Str8(0, 0);
    if (here) {
        block_speaks(s, arena, s->met.addr, Str8C((char const *)s->met_at)); /* (it is on the map by now) */
        gdb = Gdb_Command(arena, s->proc, 0);
    } else if (Str8HasPrefix(id, Str8Lit("0x")) && !s->met_halt) {
        u64 addr = Str8ToU64(Str8Skip(id, 2), 16);
        block_speaks(s, arena, addr, id);
        gdb = Gdb_Command(arena, s->proc, addr);
    }
    Map_HaltPage(s->map, s->proc, arena, rows, count, here ? Str8C((char const *)s->met_why) : Str8(0, 0),
                 &s->met.stack, s->met.freed_before ? &s->met.before : 0, gdb, text, spans);
    return b_true;
}

internal void session_close(Session *s) {
    if (s->halts)
        Model_OnHalt(s->model, 0, 0);
    met_end(s);
    Halts_Release(s->halts);
    s->halts = 0;
    halt_end(s);        /* (before anybody waits for the program) */
    Bpf_Detach(s->bpf); /* first: its thread feeds the model */
    s->bpf = 0;
    Model_Stop(s->model);
    /* (its thread may have held the program just now, and nobody has taken that over) */
    Halt_End(s->met_held);
    s->met_held = 0;
    s->met_tried = b_false;
    Proc_Stop(s->proc);
    if (s->map)
        Map_Release(s->map);
    Look_Release(s->shaped);
    s->shaped = s->shaped_of = 0;
    free(s->unheld_chunks);
    free(s->unheld_bytes);
    free(s->site_links);
    HeldBy_Release(s->held_by);
    Copies_Release(s->copies);
    s->held_by = 0;
    s->copies = 0;
    s->site_links = 0;
    s->site_link_count = 0;
    s->unheld_chunks = 0;
    s->unheld_bytes = 0;
    s->unheld_at = s->unheld_cost = 0;
    s->execs = 0;
    s->another_at = 0;
    texts_drop(s);
    found_drop(s);
    if (s->whose)
        Whose_Release(s->whose);
    s->whose = 0;
    free(s->lit.is.addrs);
    MemZero(&s->lit, sizeof(s->lit));
    free(s->shape_addrs); /* the chunks a shape was chosen of: the last choice's, kept until the next */
    s->shape_addrs = 0;
    s->shape_addr_count = 0;
    Look_Release(s->look);
    Memory_Release(s->kept);
    Memory_Release(s->live);
    if (s->watch)
        Watch_Release(s->watch);
    s->kept = s->live = 0;
    s->look = 0;
    s->watch = 0;
    if (s->owners_arena)
        ArenaRelease(s->owners_arena);
    s->owners_arena = 0;
    MemZero(&s->owners, sizeof(s->owners));
    s->version = 0; /* another program: the next index is whole */
    s->lost_told = 0;
    s->unheld_end = b_false;
    s->ended_told = s->end_read = s->ended_still = s->ended_tried = b_false;
    s->kinds_told = b_false;
    MemZero(&s->vis, sizeof(s->vis));
    s->view_new = b_false;
    s->model = 0;
    s->proc = 0;
    s->map = 0;
    s->built = b_false;
}

/* where the program's output goes: heappopotamus/NAME.log in the user's state directory */
internal String8 log_path(Arena *arena, String8 program) {
    String8 dir = OS_UserDir(arena, OS_Dir_State);
    if (!dir.size)
        return Str8(0, 0);
    dir = Str8PathJoin(arena, dir, Str8Lit("heappopotamus"));
    OS_MakeDirs(dir);
    return Str8PathJoin(arena, dir, Str8F(arena, "%.*s.log", Str8Expand(Str8PathBase(program))));
}

#define PLACES_MOST 20
#define STARTED     Str8Lit("--started")

/* what could be opened now, a line each: NAME SAYS OPENS PLACE [ARG...]. None without the rights to attach: rows that can only fail */
internal void places_text(Arena *arena, u32 most, Out *o) {
    RunningProgram now[PLACES_MOST];
    u32 count = Bpf_Privileged() ? Running_List(arena, Min(most, PLACES_MOST), now) : 0;
    for (u32 i = 0; i < count; i++) {
        OutField(o, now[i].name);
        OutStr(o, Str8Lit("\t"));
        OutField(o, now[i].says);
        OutF(o, "\tattaches\t%d\t%.*s\t%llu\n", now[i].pid, Str8Expand(STARTED), (unsigned long long)now[i].started);
    }
}

internal b32 session_open(Session *s, String8 what, String8 grain, String8 const *args, u32 nargs, Arena *arena,
                          String8 *error) {
    session_close(s);
    /* a number: a program already running, attached to with eBPF; else a program to start with the tap */
    b32 digits = what.size > 0;
    for (usize i = 0; i < what.size; i++)
        digits = digits && what.str[i] >= '0' && what.str[i] <= '9';
    if (digits) {
        /* (as the new tab's rows have it, places_text) */
        BootTicks started = 0;
        if (nargs && Str8Match(args[0], STARTED)) {
            started = nargs == 2 ? Str8ToU64(args[1], 10) : 0;
            if (!started) {
                *error = Str8Lit(
                    "--started wants when the process began, in ticks since the machine did, and nothing after it");
                return b_false;
            }
        }
        s->proc = Proc_Attach((i32)Str8ToU64(what, 10), started, s->arena, error);
        if (!s->proc)
            return b_false;
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        s->model = Model_Make((u64)now.tv_sec * 1000000000ull + (u64)now.tv_nsec);
        WalkStats walked;
        s->bpf = Bpf_Begin(s->proc, s->model, s->arena, 0, &walked, error);
        if (!s->bpf) {
            String8 why = *error;
            session_close(s);
            *error = why;
            return b_false;
        }
        ArenaTemp t = ScratchGet(0, 0);
        String8 swap = Str8(0, 0);
        if (walked.back_from_swap)
            swap = Str8F(t.arena, ". %.*s of its heap was in swap and came back for that",
                         Str8Expand(Map_SizeText(t.arena, walked.back_from_swap)));
        if (walked.left_in_swap >= KB(128)) /* (malloc maps none on its own that is smaller, unless it is told to) */
            swap = Str8F(t.arena, "%.*s. %.*s was left in swap: big blocks in it may be missing on the map",
                         Str8Expand(swap), Str8Expand(Map_SizeText(t.arena, walked.left_in_swap)));
        /* found by walking: malloc's heap. A program with no malloc to tap (Go) has its own, which each look reads */
        Runtime const *bare = 0;
        if (!walked.chunks) {
            u32 count = 0;
            String8 *files = Proc_MappedFiles(s->proc, t.arena, &count);
            bare = Runtime_NoMalloc(Alloc_Detect(files, count));
        }
        String8 had =
            Str8F(t.arena,
                  ": malloc's heap had **%u chunks** from before, found by walking it (%u heaps, %u kept aside "
                  "by malloc and left out, %u big ones mapped on their own). From now on each allocation "
                  "comes with where it was made",
                  walked.chunks, walked.heaps, walked.cached, walked.mmapped);
        if (bare)
            had = Str8F(t.arena, ", a %s program: %s", bare->language, bare->no_malloc);
        say(s, Str8(0, 0),
            Str8F(t.arena, "attached to %.*s (pid %d)%.*s. It stood still while it was walked%.*s",
                  Str8Expand(Proc_Name(s->proc)), Proc_Pid(s->proc), Str8Expand(had), Str8Expand(swap)));
        ScratchRelease(t);
        s->map = Map_Make();
        met_begin(s);
        s->watch = Watch_Make(s->proc, s->model);
        s->live = Memory_Live(s->proc);
        Map_SetRelative(s->map, b_true);
        s->view = view_of(grain);
        s->view_unsaid = s->unchosen = grain_unsaid(grain);
        shape_choose(s, grain);
        return b_true;
    }
    /* the program, whole (a path may have spaces), and its arguments as they came, each whole */
    String8 *argv = PushArray(arena, String8, nargs + 1);
    u32 argc = 0;
    if (what.size)
        argv[argc++] = what;
    for (u32 i = 0; argc && i < nargs; i++)
        argv[argc++] = args[i];
    if (!argc) {
        *error = Str8Lit("no program to start");
        return b_false;
    }
    String8 log = log_path(arena, argv[0]);
    /* an allocator only probes see (a spec's): started with them, if heappopotamus may; else the tap */
    u64 wants = Bpf_WantsProbes(argv[0], arena);
    if (wants && Bpf_Privileged()) {
        s->bpf = Bpf_Start(argv, argc, log, s->arena, &s->proc, &s->model, error);
        if (!s->bpf)
            return b_false;
        String8 which = Bpf_Summary(s->bpf, arena);
        say(s, Str8(0, 0),
            Str8F(arena, "started %.*s (pid %d) with probes on glibc's malloc%s%.*s; what it prints goes to `%.*s`",
                  Str8Expand(Proc_Name(s->proc)), Proc_Pid(s->proc), which.size ? " and " : "", Str8Expand(which),
                  Str8Expand(log)));
    } else {
        s->proc = Proc_Start(argv, argc, Tap_Path(arena), log, RING, s->arena, error);
        if (!s->proc)
            return b_false;
        say(s, Str8(0, 0),
            Str8F(arena, "started %.*s (pid %d) with the tap; what it prints goes to `%.*s`",
                  Str8Expand(Proc_Name(s->proc)), Proc_Pid(s->proc), Str8Expand(log)));
        if (wants >> 1)
            say(s, Str8Lit("."),
                Str8F(arena,
                      "%.*s uses %.*s, which heappopotamus sees only with probes, and putting them in needs "
                      "privileges: run `just caps`. Until then the map has what goes through glibc's malloc alone",
                      Str8Expand(Proc_Name(s->proc)), Str8Expand(Alloc_Names(wants, arena))));
        s->model = Model_Start(s->proc);
    }
    s->map = Map_Make();
    s->watch = Watch_Make(s->proc, s->model);
    s->live = Memory_Live(s->proc);
    Map_SetRelative(s->map, b_true);
    met_begin(s);
    /* let it get going, so the first map is not empty: until its allocations pause, a second at most */
    u64 last = ~0ull;
    for (u32 quiet = 0, i = 0; quiet < 3 && i < 20; i++) {
        struct timespec ts = { 0, 50 * 1000000 };
        nanosleep(&ts, 0);
        u64 v = Model_Stats(s->model).version;
        quiet = v == last ? quiet + 1 : 0;
        last = v;
    }
    String8 trouble = Runtime_TapTrouble(s->proc, arena);
    if (trouble.size)
        say(s, Str8Lit("."), trouble);
    s->view = view_of(grain);
    s->view_unsaid = s->unchosen = grain_unsaid(grain);
    shape_choose(s, grain);
    return b_true;
}

/* It is another program now (exec): told once it is known whether the tap has come along, which takes the new one's loader a
 * moment. If it has, only whoever had begun with the map of the one before need know: for others a wrapper has done its work */
internal void another_say(Session *s) {
    enum {
        LOADED = 500, /* ms, until the tap's file is there */
        BEGUN = 30000 /* and until it has begun: a library's own beginning may take long */
    };
    if (!s->another_at)
        return;
    TapState tap = Proc_Tapped(s->proc);
    b32 along = tap == Tap_There;
    if (!along && Proc_Alive(s->proc) && OS_NowMs() - s->another_at < (tap == Tap_Coming ? BEGUN : LOADED))
        return;
    s->another_at = 0;
    if (along && s->another_chosen)
        say(s, Str8Lit("."),
            Str8Lit("the program started another in its place (exec): the map is that one's from here on"));
    s->untapped = !along && !s->bpf;
    if (s->untapped)
        say(s, Str8Lit("."),
            Str8Lit("the program started another in its place (exec), and what that one gets from malloc is not seen: "
                    "heappopotamus isn't sure to get into it unharmed (it is linked statically, say, or runs with more "
                    "rights than you). What a language's runtime keeps is read as before. To see more, attach to it "
                    "while it runs"));
}

/* The program is stopped, and all that it did so far is taken. A thread that stands in the middle of telling what it did would keep
 * all that came after from being read: they are let go for a moment then, and stopped again. false: it couldn't be, and runs */
internal b32 stand_still(Session *s) {
    for (u32 i = 0; i < 50 && Proc_Pause(s->proc); i++) {
        if (Model_Settle(s->model))
            return b_true;
        Proc_Resume(s->proc);
        struct timespec ts = { 0, 1000000 };
        nanosleep(&ts, 0);
    }
    return b_false;
}

/* It started another program in its place (exec) since the last look: the chunks known are the first one's and are dropped (a page's
 * ids from before are refused where they are written, heap_page_write.c). The tap goes along if it can; what a runtime keeps is read in
 * any case */
internal void exec_seen(Session *s) {
    u32 execs = Proc_Execs(s->proc);
    if (execs == s->execs)
        return;
    s->execs = execs;
    texts_drop(s); /* they were the other's */
    if (s->halts && Halts_Another(s->halts))
        say(s, Str8Lit("."),
            Str8Lit("another program runs in its place: what the one before was to be halted at isn't waited for any "
                    "more"));
    s->another_chosen = !s->unchosen;
    s->types_seen = b_false;
    if (s->unchosen) { /* what was chosen for the first one: a wrapper has no runtime, what it starts may */
        s->view_unsaid = b_true;
        s->types_chosen = s->settled = b_false;
        s->types_wanted = b_false;
        s->view = View_Site;
        s->version = 0;
    }
    s->another_at = OS_NowMs();
}

/* A look with a runtime's pages for chunks shows the map by type, and no other: each object then, by a new look. In a pause, too, as
 * the pages say nothing of where each object was. True if one was taken: a pause is of that moment from there on (moment_kept) */
internal b32 look_whole(Session *s) {
    if (!s->look || !s->look->pages || (s->view == View_Type && !s->shape))
        return b_false;
    if (s->paused) {
        s->moved_late = !Proc_Held(s->proc) && !Proc_Alive(s->proc);
        exec_seen(s);
    }
    b32 still = s->look->still;
    Look_Release(s->look);
    s->look = Look_Take(s->watch, b_false);
    s->look->still = still;
    unheld_say(s);
    return b_true;
}

/* what the map was built of, kept for the rest of the pause: the bytes with the look they belong to */
internal void moment_kept(Session *s) {
    const u64 *addr;
    u8 *const *bytes;
    const u32 *got;
    u32 count = Map_Reads(s->map, &addr, &bytes, &got);
    Memory_Release(s->kept);
    s->kept = Memory_Kept(s->live, addr, bytes, got, count);
}

/* the pause's new moment, said for as long as it is shown (about: the program runs on while it is read, as at any look) */
internal String8 moved_said(Session *s, Arena *arena) {
    if (s->moved_late)
        return Str8Lit("**paused**, and the program has ended since: by type only its pages were kept, so its objects "
                       "can't be read any more");
    return Str8F(arena, "**paused**, about as the program was when you changed to %s: by type only its pages were kept",
                 (char const *)s->moved_to);
}

/* rebuilt if anything could have changed; true if the map did */
internal b32 session_refresh(Session *s) {
    ModelStats st = Model_Stats(s->model);
    /* a look at the program as it is; paused, the look the pause began at, whatever the view shows of it */
    if (!s->paused || !s->look) {
        exec_seen(s);
        another_say(s);
        Look_Release(s->look);
        b32 by_type = s->view == View_Type && !s->view_unsaid && !s->shape;
        s->look = Look_Take(s->watch, by_type);
        if (s->look->held && s->look->alive && !s->ended_tried) {
            /* Only the thread that ended it waits: the others would run on, and what they get would be taken for what it left.
             * They stand from here on, as they would have ended then */
            s->ended_tried = b_true;
            s->ended_still = stand_still(s);
            Look_Release(s->look);
            s->look = Look_Take(s->watch, by_type);
        }
        s->look->still = s->ended_still;
        unheld_say(s);
    }
    /* By site says most at first sight: who allocated what. But chunks found by walking (a program
     * attached to, a runtime's own heap) have no site, and by site would be one box of them all: by
     * address then, and said so. Chosen once, at the first look that has chunks; but for a runtime that comes after them
     * (the JVM's library does), as long as nobody has begun with the map as it is */
    s->settled = s->settled || (s->vis.sel.size && !Str8Match(s->vis.sel, Str8Lit(".")));
    b32 late = s->unchosen && !s->view_unsaid && !s->settled && s->view != View_Type;
    b32 by_debug = s->view_unsaid && s->look->count && !Source_Untyped(s->look) && Source_Debug(s->proc, s->look->maps);
    /* (asked anew at each look: a program may begin with another allocator and use malloc later) */
    ArenaTemp why = ScratchGet(0, 0);
    String8 elsewhere = Str8(0, 0);
    if (by_debug || s->types_wanted || (s->view == View_Type && !s->types_seen))
        elsewhere = Source_Elsewhere(s->look, why.arena);
    if (by_debug && elsewhere.size) { /* as if by type had been asked for: by call site below, and why */
        by_debug = s->view_unsaid = b_false;
        s->view = View_Type;
    }
    if (((s->view_unsaid || late) && Look_TypesOf(s->look, 0)) || by_debug) {
        /* a runtime allocates for the whole program: which types there are says more */
        if (late)
            say(s, Str8Lit("."),
                Str8Lit("shown **by type** now: its language's runtime has been loaded (g: the other ways)"));
        s->view_unsaid = b_false;
        s->view = View_Type;
        s->types_chosen = b_true;
        s->types_wanted = b_false;
        s->version = 0;
    }
    if (s->view_unsaid && s->look->count) {
        u32 found = 0;
        for (u32 i = 0; i < s->look->count; i++)
            found += Look_Walked(s->look->sites[s->look->site[i]].name);
        s->view_unsaid = b_false;
        if ((u64)found * 2 > s->look->count) {
            s->view = View_Address;
            s->version = 0;
            say(s, Str8Lit("."),
                Str8Lit("shown **by address**: most of its chunks were there before heappopotamus "
                        "looked, or are a runtime's own, so who allocated them is not known (g: by "
                        "call site, for those that are)"));
        }
    }
    /* asked for by type (as the reader had it last time), and there is nobody to say the types: an empty map says nothing */
    b32 has = b_true;
    if (s->look->count && (s->types_wanted || (s->view == View_Type && !s->types_chosen)))
        has = Source_Has(s->look, s->proc) || (!s->look->alive && Map_TypesRead(s->map)); /* (gone: as it last was) */
    if (s->view == View_Type && !s->types_chosen && s->look->count && (!has || elsewhere.size)) {
        s->types_wanted = b_true;
        s->types_elsewhere = has;
        s->view = View_Site;
        s->version = 0;
        ArenaTemp t = ScratchGet(0, 0);
        String8 child;
        i32 pid = Proc_Child(s->proc, t.arena, &child);
        if (!s->look->maps.count)
            say(s, Str8Lit("."),
                Str8Lit("shown **by call site**: it had ended before its memory could be read by type"));
        else if (has)
            say(s, Str8Lit("."), Str8F(t.arena, "shown **by call site**: %.*s", Str8Expand(elsewhere)));
        else
            say(s, Str8Lit("."),
                Str8F(t.arena,
                      "shown **by call site**: by type needs a language's runtime that is read by type, or a program "
                      "built "
                      "with debug info (cc -g), and this one has neither%.*s",
                      Str8Expand(
                          pid ? Str8F(t.arena,
                                      ". It runs %.*s (pid %d) as its child, and only the program opened is followed: "
                                      "open that one itself",
                                      Str8Expand(child), pid)
                              : Str8(0, 0))));
        ScratchRelease(t);
    } else if (s->types_wanted && s->look->count && has && !elsewhere.size) {
        s->types_wanted = b_false; /* (a runtime is loaded a moment after the start) */
        /* (nobody asked for it, and somebody has begun with the map as it is) */
        if (!s->unchosen || !s->settled) {
            say(s, Str8Lit("."),
                s->types_elsewhere
                    ? Str8Lit("shown **by type** now: it has memory of the C library's malloc (g: the other ways)")
                    : Str8Lit("shown **by type** now: its language's runtime has been loaded"));
            s->view = View_Type;
            s->version = 0;
        }
    }
    s->types_seen = s->view == View_Type;
    ScratchRelease(why);
    if (!Map_TextsPages(s->map))
        Map_SetTextsPages(s->map, 1);
    b32 anew = look_whole(s) && s->paused;
    Memory *memory = s->paused && !anew ? s->kept : s->live;
    Look *look = s->look;
    if (s->shape) {
        if (s->shaped_of != s->look) {
            Look_Release(s->shaped);
            s->shaped = Shape_Look(s->look, memory, shape_from(s));
            s->shaped_of = s->look;
        }
        look = s->shaped;
    }
    b32 changed = Map_Build(s->map, look, memory, s->view, &s->vis);
    /* a runtime that never will say this program's types: by call site then, unless it was asked for by its name */
    if (s->view == View_Type && s->types_chosen && Map_TypesNever(s->map).size) {
        s->types_chosen = b_false;
        s->settled = b_true;
        say(s, Str8Lit("."),
            Str8F(s->arena, "%.*s: shown **by call site** (g: the other ways)", Str8Expand(Map_TypesNever(s->map))));
        s->view = View_Site;
        s->version = 0;
        Map_Forget(s->map);
        if (look_whole(s) && s->paused) {
            anew = b_true;
            memory = s->live;
        }
        look = s->look; /* (by type there was no shape) */
        changed = Map_Build(s->map, look, memory, s->view, &s->vis) || changed;
    }
    if (anew) {
        moment_kept(s);
        s->moved = b_true;
        snprintf((char *)s->moved_to, sizeof(s->moved_to), "%s",
                 s->shape                  ? "a shape"
                 : s->view == View_Address ? "by address"
                                           : "by call site");
        ArenaTemp t = ScratchGet(0, 0);
        say(s, Str8Lit("."), moved_said(s, t.arena));
        ScratchRelease(t);
    }
    s->marks_told = b_false;
    s->view_new = b_false;
    ArenaTemp t = ScratchGet(0, 0);
    if (s->bpf) {
        u64 lost = Bpf_Lost(s->bpf);
        if (lost > s->lost_told) {
            say(s, Str8(0, 0),
                Str8F(t.arena,
                      "%llu events lost (the probes' ring was full): chunks may be missing or stale until "
                      "it is reopened",
                      (unsigned long long)(lost - s->lost_told)));
            s->lost_told = lost;
        }
    }
    MapEnd end = Map_TypesEnd(s->map);
    b32 gone = !Proc_Alive(s->proc);
    /* (one that ended in a pause, or while the look was taken: its threads aren't stopped yet, and it is told when they are) */
    if (!s->ended_told && (gone || s->ended_tried)) {
        say(s, Str8Lit("."),
            gone ? Str8Lit("the program is gone: the map is as it last was")
            : !s->ended_still
                ? Str8Lit("the program has ended and waits, but some of its threads could not be stopped: "
                          "they run on, and what they do is on the map, too")
            : end == MapEnd_Reading
                ? Str8Lit("the program has ended and waits, its memory as it left it, which is read "
                          "by type once more now. You can close the map meanwhile")
            : end == MapEnd_Kept ? Str8Lit("the program has ended and waits. By type the map is as it was read last "
                                           "while the program ran: a language may clear its memory up as it ends")
                                 : Str8Lit("the program has ended and waits, its memory as it left it: what is "
                                           "still on the map was never freed"));
        s->ended_told = b_true;
        s->end_read = end == MapEnd_Reading;
    } else if (s->end_read && end != MapEnd_Reading && end != MapEnd_None) {
        s->end_read = b_false;
        say(s, Str8Lit("."),
            end == MapEnd_Read ? Str8Lit("its end is read: what is still on the map was never freed")
                               : Str8Lit("its end could not be read by type: the map is as it was read last while the "
                                         "program ran"));
    }
    ScratchRelease(t);
    s->built = b_true;
    /* paused, it was built of the pause's copy: the model's events since are still to be shown */
    if (!s->paused)
        s->built_version = st.version;
    s->built_ms = OS_NowMs();
    return changed;
}

/* something new: events came, or a second has passed while it runs (memory written in place shows only so) */
internal b32 session_changed(Session *s) {
    if (!s->built || s->view_new || Map_Pending(s->map) || Map_TypesEnd(s->map) == MapEnd_Reading ||
        Proc_Execs(s->proc) != s->execs)
        return b_true;
    ModelStats st = Model_Stats(s->model);
    if (st.version != s->built_version)
        return b_true;
    /* its end is news too, though it made no event on its way out: told once, by the look after it */
    if (!s->ended_told && (Proc_Held(s->proc) || !Proc_Alive(s->proc)))
        return b_true;
    return Proc_Alive(s->proc) && !Proc_Held(s->proc) && OS_NowMs() - s->built_ms >= 1000;
}

/* view X0 Y0 X1 Y1 SCALE SEL OPEN, as `view` or a one-look `refresh` brings it: true if it shows
 * other chunks than the map has now */
internal b32 take_view(Session *s, Arena *arena, String8 body) {
    String8 v[7];
    fields(arena, body, v, 7);
    s->vis.open = to_f64(v[6]); /* OPEN: the window's own threshold (0 from a window that does not send it) */
    s->vis.x0 = to_f64(v[0]);
    s->vis.y0 = to_f64(v[1]);
    s->vis.x1 = to_f64(v[2]);
    s->vis.y1 = to_f64(v[3]);
    s->vis.scale = to_f64(v[4]);
    usize n = Min(v[5].size, sizeof(s->sel));
    MemCopy(s->sel, v[5].str, n);
    s->vis.sel = Str8(s->sel, n);
    b32 other = !s->built || Map_ViewChanges(s->map, &s->vis);
    s->view_new = s->view_new || other;
    return other;
}

/* a size, short: "412 MB" */
internal String8 bytes_short(Arena *arena, u64 n) {
    if (n < 10 * 1024)
        return Str8F(arena, "%llu B", (unsigned long long)n);
    if (n < 10 * 1024 * 1024)
        return Str8F(arena, "%llu KB", (unsigned long long)(n / 1024));
    if (n < 10ull * 1024 * 1024 * 1024)
        return Str8F(arena, "%llu MB", (unsigned long long)(n / (1024 * 1024)));
    return Str8F(arena, "%llu GB", (unsigned long long)(n >> 30));
}

internal void stat_row(Out *o, String8 group, String8 name, String8 value, f64 fill, String8 place, String8 tip) {
    OutStr(o, Str8Lit("stat\t"));
    OutField(o, group);
    OutStr(o, Str8Lit("\t"));
    OutField(o, name);
    OutStr(o, Str8Lit("\t"));
    OutField(o, value);
    OutStr(o, Str8Lit("\t"));
    if (fill >= 0)
        OutF(o, "%.3f", Clamp(0.0, fill, 1.0));
    OutStr(o, Str8Lit("\t"));
    OutField(o, place);
    OutStr(o, Str8Lit("\t"));
    OutField(o, tip);
    OutStr(o, Str8Lit("\n"));
}

/* what each kind of change means on heappopotamus's map: the window's legend says it on hover */
internal void kinds_of(Out *o) {
    static char const *kinds[][2] = {
        { "new", "born since the last look: allocated, or freed and given out again at the same address; a "
                 "box: chunks came into it" },
        { "removed", "a box some chunks went from: freed (the chunks themselves are gone from the map)" },
        { "written", "bytes changed in place: the same chunks, other contents (zoom in: the bars beside the "
                     "lines say which)" },
        { "busy", "filled and emptied, nothing new: a runtime reusing its memory in place, as a collector's "
                  "nursery" },
        { "grew", "a region or the program got bigger by 5% or more since the last look" },
        { "shrank", "a region or the program got smaller by 5% or more since the last look" },
    };
    for (u32 i = 0; i < ArrayCount(kinds); i++) {
        OutStr(o, Str8Lit("kind\t"));
        OutStr(o, Str8C(kinds[i][0]));
        OutStr(o, Str8Lit("\t"));
        OutField(o, Str8C(kinds[i][1]));
        OutStr(o, Str8Lit("\n"));
    }
}

/* the window's stats panel (lopan's `stat` lines, after refresh's answer): the heap as a whole, and its
 * biggest regions with each one's share of it (a chart of it over the last minute), a click away */
internal void stats_of(Session *s, Arena *arena, Out *o) {
    u32 count = 0;
    u64 live = 0;
    MapRegion const *rg = Map_Regions(s->map, &count, &live);
    ModelStats st = Model_Stats(s->model);
    u64 now = OS_NowMs();
    f64 rate =
        s->rate_ms && now > s->rate_ms ? (f64)(st.events - s->rate_events) * 1000.0 / (f64)(now - s->rate_ms) : 0;
    s->rate_events = st.events;
    s->rate_ms = now;
    String8 heap = Str8Lit("heap");
    if (s->moved)
        stat_row(o, heap, Str8Lit("paused"), Str8F(arena, "at %s", (char const *)s->moved_to), -1, Str8Lit("."),
                 moved_said(s, arena));
    stat_row(o, heap, Str8Lit("live"), bytes_short(arena, live), -1, Str8Lit("."),
             s->look->pages
                 ? Str8F(arena,
                         "%llu bytes: allocated and not freed yet, and the pages of a runtime's heap, full or not",
                         (unsigned long long)live)
                 : Str8F(arena,
                         "%llu bytes in %u chunks: allocated and not freed yet (or found by walking a runtime's heap)",
                         (unsigned long long)live, Map_Chunks(s->map)));
    if (!s->look->pages) /* (else some of them are pages) */
        stat_row(o, heap, Str8Lit("chunks"), Str8F(arena, "%u", Map_Chunks(s->map)), -1, Str8(0, 0), Str8(0, 0));
    if (!s->paused) /* (the events go on in a pause, and are not of the moment shown) */
        stat_row(o, heap, Str8Lit("events/s"),
                 rate >= 10000 ? Str8F(arena, "%.0fk", rate / 1000) : Str8F(arena, "%.0f", rate), -1, Str8(0, 0),
                 Str8F(arena, "allocations and frees a second, since the last look; %llu in all",
                       (unsigned long long)st.events));
    if (s->bpf)
        stat_row(o, heap, Str8Lit("lost"), Str8F(arena, "%llu", (unsigned long long)Bpf_Lost(s->bpf)), -1, Str8(0, 0),
                 Str8Lit("events the probes' ring had no room for"));
    /* by type: what all of its memory is made of */
    u32 part_count = 0;
    u64 resident = 0;
    MapRegion const *parts = Map_Parts(s->map, &part_count, &resident);
    for (u32 i = 0; i < part_count; i++)
        stat_row(o, Str8Lit("memory"), parts[i].name, bytes_short(arena, parts[i].bytes),
                 resident ? (f64)parts[i].bytes / (f64)resident : 0, parts[i].id,
                 Str8F(arena, "%llu bytes: the line is its share of the %.*s the program has in memory",
                       (unsigned long long)parts[i].bytes, Str8Expand(bytes_short(arena, resident))));
    /* what the runtimes' helpers say (the JVM's heap and classes), after heappopotamus's own */
    u32 hn = 0;
    String8 const *hs = Map_HelperStats(s->map, &hn);
    String8 by = s->view == View_Type   ? Str8Lit("by type")
                 : s->view == View_Site ? Str8Lit("by call site")
                                        : Str8Lit("by region");
    String8 old = Map_TypesOld(s->map);
    if (old.size)
        stat_row(o, by, Str8Lit("as it was"), old, -1, Str8Lit("."),
                 Str8Lit("by type a big heap is read only now and then: so old is what the map shows"));
    /* (objects are weighed against all on the map: `live` is malloc's, and a runtime's heap may be no part of it) */
    b32 objects = Map_OfObjects(s->map);
    u64 whole = objects ? 0 : live;
    for (u32 i = 0; objects && i < count; i++)
        whole += rg[i].bytes;
    for (u32 i = 0; i < count && i < 6; i++)
        stat_row(o, by, rg[i].short_name, bytes_short(arena, rg[i].bytes), whole ? (f64)rg[i].bytes / (f64)whole : 0,
                 rg[i].id,
                 Str8F(arena, "%.*s\n%u %s, %llu bytes: the line is its share of %s", Str8Expand(rg[i].name),
                       rg[i].chunks, objects ? "objects" : "chunks", (unsigned long long)rg[i].bytes,
                       objects ? "what is on the map" : "the heap"));
    for (u32 i = 0; i < hn; i++) {
        OutStr(o, hs[i]);
        OutStr(o, Str8Lit("\n"));
    }
}

/* index-delta HAVE: the index whole (`full V`), or what changed since HAVE (`delta HAVE V`):
 * the nodes whose records changed or are new (`node ID`), those gone (`drop ID`), then the
 * records of the changed ones (lopan docs/remote.md, "Only what changed") */
internal int u64_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = *(u64 const *)a, y = *(u64 const *)b;
    return x < y ? -1 : x > y;
}

internal b32 u64_find(u64 const *v, u32 n, u64 key) {
    u32 lo = SortedFromKeys(v, n, key);
    return lo < n && v[lo] == key;
}

internal void serve_index_delta(Session *s, String8 have, Out *o) {
    if (!s->built)
        session_refresh(s);
    Arena *next = ArenaAlloc(GB(4));
    /* (what is offered and the signs at lines are said behind what the map says, and are no part of it) */
    String8 index = Map_Index(s->map), signs = signs_say(s, next);
    s->signs = Str8Hash(signs);
    if (signs.size)
        index = Str8F(next, "%.*s%s%.*s", Str8Expand(index),
                      index.size && index.str[index.size - 1] != '\n' ? "\n" : "", Str8Expand(signs));
    Owners now = owners_of(next, index);

    if (!s->version || !have.size || Str8ToU64(have, 10) != s->version) {
        s->version++;
        OutF(o, "full %llu\n", (unsigned long long)s->version);
        OutStr(o, index);
    } else {
        ArenaTemp t = ScratchGet(&next, 1);
        String8 *mark = PushArrayNoZero(t.arena, String8, now.cap + s->owners.cap + 1);
        u32 marks = 0;
        for (u32 i = 0; i < now.cap; i++) {
            if (!now.keys[i].str)
                continue;
            u64 *was = owners_at(&s->owners, now.keys[i], b_false);
            if (was && *was == now.vals[i])
                continue;
            /* no change to call one (shown): in or out of sight only (a bucket the view opened), or moved */
            b32 moved = was && s->owners.content[was - s->owners.vals] == now.content[i];
            b32 quiet = moved || Map_InSight(s->map, Str8Unescape(t.arena, now.keys[i]));
            String8 kind = quiet ? Str8(0, 0) : Map_Kind(s->map, Str8Unescape(t.arena, now.keys[i]));
            mark[marks++] = kind.size ? Str8F(t.arena, "node\t%.*s\t%.*s", Str8Expand(now.keys[i]), Str8Expand(kind))
                                      : Str8F(t.arena, "node\t%.*s%s", Str8Expand(now.keys[i]), quiet ? "\tshown" : "");
        }
        /* a node with a kind of change and no record changed (busy: filled and emptied again) is lit by
         * its kind. A mark makes the window drop the node's records and take the delta's, so its records
         * go along, unchanged as they are (without them it would lose its box: drawn anywhere) */
        u64 *resend = PushArray(t.arena, u64, now.cap + 1);
        u32 resends = 0;
        for (u32 i = 0; i < now.cap && !s->marks_told; i++) {
            if (!now.keys[i].str)
                continue;
            u64 *was = owners_at(&s->owners, now.keys[i], b_false);
            if (!was || *was != now.vals[i])
                continue;
            String8 kind = Map_Kind(s->map, Str8Unescape(t.arena, now.keys[i]));
            if (kind.size) {
                mark[marks++] = Str8F(t.arena, "node\t%.*s\t%.*s", Str8Expand(now.keys[i]), Str8Expand(kind));
                resend[resends++] = Str8Hash(now.keys[i]);
            }
        }
        Sort(resend, resends, sizeof(u64), u64_cmp, 0);
        for (u32 i = 0; i < s->owners.cap; i++)
            if (s->owners.keys[i].str && !owners_at(&now, s->owners.keys[i], b_false))
                mark[marks++] = Str8F(t.arena, "drop\t%.*s%s", Str8Expand(s->owners.keys[i]),
                                      Map_InSight(s->map, Str8Unescape(t.arena, s->owners.keys[i])) ? "\thidden" : "");
        Sort(mark, marks, sizeof(String8), mark_cmp, 0);
        u64 from = s->version;
        if (marks)
            s->version++;
        OutF(o, "delta %llu %llu\n", (unsigned long long)from, (unsigned long long)s->version);
        for (u32 i = 0; i < marks; i++) {
            OutStr(o, mark[i]);
            OutStr(o, Str8Lit("\n"));
        }
        for (String8 rest = index; rest.size && marks;) {
            String8 line = Str8Eat(&rest, '\n');
            String8 owner = record_owner(line);
            if (!owner.size)
                continue;
            u64 *was = owners_at(&s->owners, owner, b_false);
            b32 again = resends && u64_find(resend, resends, Str8Hash(owner));
            if (!was || *was != *owners_at(&now, owner, b_false) || again) {
                OutStr(o, line);
                OutStr(o, Str8Lit("\n"));
            }
        }
        ScratchRelease(t);
    }
    if (s->owners_arena)
        ArenaRelease(s->owners_arena);
    s->owners_arena = next;
    s->owners = now;
    s->marks_told = b_true;
}

/* a page of a node's bytes, or what is said beside it of a cell: as the program is now */
internal b32 page_made(Session *s, Arena *arena, String8 id, String8 tab, u64 k, b32 panel, String8 key, String8 *text,
                       String8 *spans) {
    /* (held, it is in the pause's own moment; else what is read now is of a later one) */
    b32 later = s->paused && !halt_holds(s);
    b32 known = b_false, values = Str8Match(tab, Str8Lit(TAB_VALUES));
    if (Proc_Execs(s->proc) != s->execs) {
        /* until the next look the map is of the program before: its names over this one's bytes
         * would be wrong */
        known = b_true;
        *text = s->paused ? Str8Lit("The program started another in its place (exec) since the pause began. "
                                    "The map is of the one before until you go on.\n")
                          : Str8Lit("The program started another in its place (exec) since the map was "
                                    "made. It is read again at the next refresh.\n");
        *spans = Str8(0, 0);
    } else if (Str8Match(tab, Str8Lit(TAB_TEXTS)))
        known = Str8Match(id, Str8Lit(".")) && texts_page(s, arena, k, panel, key, text, spans);
    else if (Str8Match(tab, Str8Lit(TAB_HALT)))
        known = !panel && met_page(s, arena, id, k, text, spans);
    else if (Str8Match(tab, Str8Lit(TAB_FOUND)))
        known = Str8Match(id, Str8Lit(".")) && found_page(s, arena, k, panel, key, text, spans);
    else if (!tab.size)
        known = Map_Page(s->map, s->proc, later, arena, id, k, b_false, text, spans);
    else if (Map_OfOne(id) && Str8Match(tab, Str8Lit(TAB_BYTES)))
        known = panel ? Map_ObjectPanel(s->map, s->proc, s->model, later, arena, id, k, key, text, spans)
                      : Map_ObjectBytes(s->map, s->proc, later, arena, id, k, text, spans);
    else if (Map_OfOne(id))
        known = b_false; /* (it has no other) */
    else if ((values || Str8Match(tab, Str8Lit(TAB_BYTES))) && !Map_OfChunks(s->map, arena, id))
        known = panel     ? Map_ObjectPanel(s->map, s->proc, s->model, later, arena, id, k, key, text, spans)
                : !values ? Map_ObjectsBytes(s->map, s->proc, later, arena, id, k, text, spans)
                          : Map_Objects(s->map, s->proc, later, arena, id, k, text, spans);
    else if (Str8Match(tab, Str8Lit(TAB_LINE)))
        known = !panel && Map_LinePage(s->map, arena, id, k, text, spans);
    else if (Str8Match(tab, Str8Lit(TAB_TYPE)))
        known = !panel && Map_TypePage(s->map, s->proc, arena, id, k, text, spans);
    else if (!values && !Str8Match(tab, Str8Lit(TAB_BYTES)))
        known = b_false; /* a tab no node has */
    else if (panel)
        known = Map_Panel(s->map, s->proc, s->model, arena, id, values, k, key, text, spans);
    else if (values)
        known = Map_Values(s->map, s->proc, later, arena, id, k, text, spans);
    else
        known = Map_Page(s->map, s->proc, later, arena, id, k, b_true, text, spans);
    return known;
}

/* the same, all of it of one moment (heap_hold.c): made again until it is, and if it never is, that is said */
internal b32 page_held(Session *s, Arena *arena, String8 id, String8 tab, u64 k, b32 panel, String8 key, String8 *text,
                       String8 *spans) {
    enum {
        ROUNDS = 8,
        HOLD_MS = 100
    };
    /* (the texts, what was found and a line of the program's source are read otherwise) */
    b32 held = !tab.size || Str8Match(tab, Str8Lit(TAB_BYTES)) || Str8Match(tab, Str8Lit(TAB_VALUES));
    if (!held || Proc_Held(s->proc) || Proc_Execs(s->proc) != s->execs || Map_PageMoves(s->map, arena, id))
        return page_made(s, arena, id, tab, k, panel, key, text, spans);
    u64 since = OS_NowMs();
    String8 was = Str8(0, 0);
    b32 known;
    Proc_HoldBegin(s->proc);
    for (u32 round = 0;; round++) {
        known = page_made(s, arena, id, tab, k, panel, key, text, spans);
        HoldIs is = known ? Proc_HoldRound() : Hold_Not;
        /* (two that were made one after the other and say the same: what they say was so between them) */
        if (is == Hold_Not || is == Hold_Still || (round && is == Hold_Moved && Str8Match(*text, was)))
            break;
        /* (what was asked for the first time is in the reading of the next: that one is made in any case) */
        if (round + 1 == ROUNDS || (round > (is == Hold_Beyond) && OS_NowMs() - since >= HOLD_MS)) {
            Map_ChangesMark(arena, was, is == Hold_Beyond, text, spans);
            break;
        }
        was = *text;
        Proc_HoldNext();
    }
    Proc_HoldEnd();
    return known;
}

internal String8 serve_one(Session *s, Arena *arena, String8 word, String8 body, Out *o) {
    String8 f[2];
    if (Str8Match(word, Str8Lit("hello"))) {
        /* hello THEIRS: ok PROTOCOL WHO. Asked first, before anything is opened: it starts nothing, and
         * says only which protocol is spoken here and by whom; whether the numbers agree is the window's
         * to judge */
        OutF(o, "%u\theappopotamus " HEAP_VERSION, LOPAN_PROTOCOL);
        return Str8Lit("ok");
    }
    if (Str8Match(word, Str8Lit("places"))) {
        places_text(arena, (u32)Min(Str8ToU64(Str8Trim(body), 10), PLACES_MOST), o);
        return Str8Lit("ok");
    }
    if (Str8Match(word, Str8Lit("open"))) {
        /* open WHAT GRAIN [ARG...]: ok ROOT NAME FLAGS GRAINS MISSING FOLDERS. WHAT is the program (or a pid);
         * each argument for it a field of its own after the grain, whole */
        String8 rest = body;
        u32 tabs = 0, nargs = 0;
        for (usize i = 0; i < body.size; i++)
            tabs += body.str[i] == '\t';
        String8 *args = PushArray(arena, String8, tabs + 1);
        f[0] = Str8Unescape(arena, Str8Eat(&rest, '\t'));
        f[1] = Str8Unescape(arena, Str8Eat(&rest, '\t'));
        while (nargs + 1 < tabs) /* (by the tabs: the last may be empty) */
            args[nargs++] = Str8Unescape(arena, Str8Eat(&rest, '\t'));
        String8 error;
        if (!session_open(s, f[0], f[1], args, nargs, arena, &error)) {
            OutStr(o, error);
            return Str8Lit("no");
        }
        /* the root is the program asked for, alone: lopan opens it again with that and the arguments it
         * was given (another grain is another connection) */
        OutField(o, f[0]);
        OutStr(o, Str8Lit("\t"));
        OutField(o, Str8F(arena, "%.*s (pid %d)", Str8Expand(Proc_Name(s->proc)), Proc_Pid(s->proc)));
        /* the first is the one it opens on if none was asked for. Of one attached to, that is by address: who allocated what
         * was there before isn't known */
        b32 types = types_offered(s), typed = types && !Watch_Untyped(s->watch);
        char const *others = Proc_Attached(s->proc) ? "address site shape" : GRAINS;
        /* (can-halt: `halt` is understood; `:ask`, that it was running before, and others may wait for it) */
        OutF(o, "\tlayout-given boxes-relative in-sight find lit is where can-halt%s\t%s%s%s",
             Proc_Attached(s->proc) ? ":ask" : "", typed ? "type " : "", others, types && !typed ? " type" : "");
        /* and what can't be had, with what would make it possible */
        OutStr(o, types ? Str8Lit("\t") : Str8Lit("\ttype build the program with debug info (cc -g)"));
        String8 folders[FOLDERS_MOST], lines = Str8(0, 0);
        u32 count = Folders_Of(s->proc, Proc_Maps(s->proc, arena), arena, folders);
        for (u32 i = 0; i < count; i++)
            lines = Str8F(arena, "%.*s%s%.*s", Str8Expand(lines), i ? "\n" : "", Str8Expand(folders[i]));
        OutStr(o, Str8Lit("\t"));
        OutField(o, lines);
        return Str8Lit("ok");
    }
    if (!s->proc) {
        OutStr(o, Str8Lit("no program open (ask `open` first)"));
        return Str8Lit("no");
    }
    met_see(s, arena);
    met_missed(s, arena);
    gdb_see(s);
    if (Str8Match(word, Str8Lit("refresh"))) {
        /* refresh [FLAGS \n VIEW]: CHANGED MS PARSED [HALT] (PARSED: the chunks whose memory was read, those shown), then
         * what there is to tell, a line each. Asked every look, the view with it when that changed: built
         * only when something may have changed. An empty body: no flags, the view as last said */
        String8 rest = body, flags = Str8Eat(&rest, '\n'), view = Str8Eat(&rest, '\n');
        if (Str8FindByte(flags, '\t') != STR8_NOT_FOUND) {
            /* a view where the flags go (protocol 2's body): said, not taken for flags and left unread */
            OutStr(o, Str8Lit("refresh's first line is its flags (words, spaces between); the view is its second"));
            return Str8Lit("no");
        }
        b32 paused = b_false, resumed = b_false, halt = b_false;
        for (String8 w = Str8Eat(&flags, ' '); w.size || flags.size; w = Str8Eat(&flags, ' ')) {
            if (Str8Match(w, Str8Lit("paused")))
                paused = b_true;
            else if (Str8Match(w, Str8Lit("halt")))
                halt = b_true;
            else if (Str8Match(w, Str8Lit("can-halt")))
                s->window_halts = b_true;
            else if (Str8Match(w, Str8Lit("all")))
                s->built_ms = 0; /* look at everything this time */
        }
        /* It stands by itself: until the window, which may not know of it yet, has paused and goes on again; or hasn't paused in all
         * the time that a halt lasts unasked */
        if (s->met_halt &&
            (paused ? s->halt && !halt_holds(s) : s->met_paused || OS_NowMs() - s->met_ms > HALT_ASKED_MS))
            met_end(s);
        /* (halted in a pause that held nothing: the pause is of this moment from now on) */
        if (s->met_halt && paused && !s->met_paused && s->paused)
            s->paused = s->moved = b_false;
        s->met_paused = s->met_halt && paused;
        /* (told to pause without `halt` after all, or not at all: it goes on) */
        if ((!paused || !halt) && !s->met_halt)
            halt_end(s);
        if (!paused)
            s->halt_tried = b_false;
        b32 stands = b_false;
        if (paused && !s->paused) {
            /* the map stays as it is now; events go on being taken (nothing queues up). Held, it is looked at anew: the map is of
             * the moment that it stands in */
            if (halt && !s->met_halt)
                halt_begin(s, arena);
            s->halt_tried = s->halt_tried || s->met_halt;
            stands = s->halt != 0 || s->met_halt;
            if (stands)
                s->built_ms = 0;
            if (!s->built || stands)
                session_refresh(s);
            moment_kept(s);
        } else if (!paused && s->paused) {
            /* the program as it is now: this refresh builds it whatever came meanwhile (a program that
             * ended in the pause sends nothing more), says CHANGED 1, and the delta brings all that changed */
            Memory_Release(s->kept);
            s->kept = 0;
            s->moved = b_false;
            s->built_ms = 0;
            resumed = b_true;
        } else if (paused && halt && !s->halt_tried) {
            s->halt_tried = b_true;
            halt_why(s, Str8Lit("the pause began without it"));
        }
        s->paused = paused;
        if (Str8Trim(view).size)
            take_view(s, arena, view);
        if (s->paused) {
            /* paused: built again only for what the view opens or closes, of the map as it was;
             * nothing to tell and no stats until it goes on (what there is waits), but for a moment that is
             * not the pause's own: that is told, and its stats say so for as long as it is shown. And but for who runs on
             * while it is held (halt_shared) */
            b32 sight = (s->view_new || Map_Pending(s->map)) && session_refresh(s);
            OutF(o, "%u\t%llu\t%u", sight || stands ? 1 : 0, (unsigned long long)Map_LastMs(s->map),
                 Map_Promoted(s->map));
            /* asked for, how it stands: `halted`, or why it isn't */
            if (s->met_halt) {
                met_out(s, o);
            } else if (halt) {
                OutStr(o, Str8Lit("\t"));
                OutField(o, halt_holds(s) ? Str8Lit("halted") : Str8C((char const *)s->halt_not));
            }
            b32 moment = s->moved && s->built;
            if (moment || s->halt_told) {
                OutStr(o, Str8Lit("\n"));
                news_out(s, o);
            }
            if (moment)
                stats_of(s, arena, o);
            s->halt_told = b_false;
            return Str8Lit("ok");
        }
        b32 changed = resumed;
        if (resumed || session_changed(s))
            changed = session_refresh(s) || resumed;
        if (s->halts && s->look) {
            String8 news_of = Halts_News(s->halts, arena);
            if (news_of.size)
                say(s, Str8Lit("."), news_of);
            changed = changed || (s->built && Str8Hash(signs_say(s, arena)) != s->signs);
        }
        /* (2: the map is as it was, and what is being read has more to say) */
        b32 more = s->texts.asked_ms && OS_NowMs() - s->texts.asked_ms < TEXTS_WATCHED && texts_step(s);
        more = (s->found.asked_ms && OS_NowMs() - s->found.asked_ms < TEXTS_WATCHED && found_step(s)) || more;
        OutF(o, "%u\t%llu\t%u",
             changed ? 1
             : more  ? 2
                     : 0,
             (unsigned long long)Map_LastMs(s->map), Map_Promoted(s->map));
        if (s->met_halt)
            met_out(s, o);
        else if (s->halts && s->look && s->look->alive)
            Halts_Arm(s->halts, s->look, s->proc);
        String8 news = OutString(&s->news);
        if (news.size || s->built)
            OutStr(o, Str8Lit("\n"));
        news_out(s, o);
        if (s->built)
            stats_of(s, arena, o);
        if (s->built && !s->kinds_told) {
            kinds_of(o);
            s->kinds_told = b_true;
        }
    } else if (Str8Match(word, Str8Lit("grain"))) {
        /* grain NAME [CHOSEN]: in place, the program and all that was learned of it kept; the next index whole. CHOSEN: the id of
         * what is selected in the map as it is, which is marked in the new one (`lit`) */
        fields(arena, body, f, 2);
        lit_choose(s, f[1]);
        s->view = view_of(f[0]);
        s->unchosen = s->view_unsaid = s->types_chosen = s->types_wanted = b_false;
        shape_choose(s, f[0]); /* (it asks the map as it was cut, for what is under the box selected) */
        Map_Forget(s->map);
        s->built = b_false;
        s->version = 0;
    } else if (Str8Match(word, Str8Lit("index-delta"))) {
        serve_index_delta(s, Str8Trim(body), o);
    } else if (Str8Match(word, Str8Lit("find"))) {
        fields(arena, body, f, 2);
        serve_find(s, arena, (u32)Str8ToU64(f[0], 10), f[1], o);
    } else if (Str8Match(word, Str8Lit("is"))) {
        Links_Is(s->map, s->proc, arena, body, o);
    } else if (Str8Match(word, Str8Lit("where"))) {
        Links_Where(s->map, s->proc, arena, body, o);
    } else if (Str8Match(word, Str8Lit("do"))) {
        serve_do(s, arena, body, o);
    } else if (Str8Match(word, Str8Lit("paths"))) {
        Links_Paths(s->map, s->proc, arena, body, o);
    } else if (Str8Match(word, Str8Lit("files"))) {
        /* files: a line each, `ID` (a node's own text, the id escaped as a field), `ID \t K` (page K of its
         * bytes, from 1, read now: its `pages` attribute says how many), `ID \t K \t TAB` (the same, of a tab
         * of the editor's) or `ID \t K \t TAB \t panel \t KEY` (what is said beside it of the cell KEY); for
         * each, in the order asked, `t ID TEXT SPANS HUNKS [K [TAB [panel KEY]]]` (empty if it has none: a summary, a mapping's own text, no such page, or gone). A page's
         * spans carry its bytes' cells and its pointers' links; nothing follows the record */
        String8 rest = body;
        while (rest.size) {
            String8 line = Str8Eat(&rest, '\n'), id = Str8Eat(&line, '\t'), text, spans;
            if (!id.size)
                continue;
            id = Str8Unescape(arena, id); /* escaped as a field, so a tab in an id is not taken for a page */
            /* what is asked for goes back as it came, after the text */
            String8 rest_of = line, number = Str8Eat(&rest_of, '\t');
            String8 tab = Str8Unescape(arena, Str8Eat(&rest_of, '\t')), panel = Str8Eat(&rest_of, '\t');
            /* (after the key a newer lopan says which of its cells it is; it is the same thing here) */
            String8 key = Str8Unescape(arena, Str8Eat(&rest_of, '\t'));
            u64 k = Str8ToU64(number, 10);
            OutStr(o, Str8Lit("t\t"));
            OutField(o, id);
            OutStr(o, Str8Lit("\t"));
            if (line.size) {
                b32 known = page_held(s, arena, id, tab, k, panel.size != 0, key, &text, &spans);
                if (!known)
                    text = spans = Str8(0, 0);
                else if (id.size <= sizeof(s->read)) {
                    /* what is read is not to be cut or joined under the reader (Cut) */
                    MemCopy(s->read, id.str, id.size);
                    s->vis.read = Str8(s->read, id.size);
                }
                OutField(o, text);
                OutStr(o, Str8Lit("\t"));
                OutField(o, spans);
                OutStr(o, Str8Lit("\t\t"));
                OutStr(o, line);
            } else {
                OutField(o, Map_Text(s->map, id));
                OutStr(o, Str8Lit("\t"));
                OutField(o, Map_Paint(s->map, id));
                OutStr(o, Str8Lit("\t"));
                OutField(o, Map_Hunks(s->map, id));
            }
            OutStr(o, Str8Lit("\n"));
        }
    } else if (Str8Match(word, Str8Lit("edit"))) {
        /* edit, `write EDIT <empty> TEXT`: a write to the program's memory, where a page's span said it may
         * be (its EDIT id). Answered DONE UNDO MESSAGE NOW: the undo is the write that puts it back */
        String8 op[4], undo = Str8(0, 0), message;
        fields(arena, body, op, 4);
        b32 done = b_false;
        if (!Str8Match(op[0], Str8Lit("write")))
            message = Str8Lit("heappopotamus writes a page's bytes and fields (`write`), nothing else");
        else if (Halts_IsEdit(op[1])) {
            if (!s->halts || !s->look) {
                message = Str8Lit("only a program that is opened with the tap can be halted so");
            } else {
                done = Halts_Set(s->halts, s->look, arena, op[1], op[3], &undo, &message);
                if (!Halts_Arm(s->halts, s->look, s->proc) && done) {
                    done = b_false;
                    undo = Str8(0, 0);
                    message = Str8Lit("what is freed twice can't be told of this program: the kernel let no probe in "
                                      "where free returns");
                }
            }
        } else if (Map_IsChoice(op[1]))
            /* (what a chunk is read as: nothing is written into the program) */
            done = Map_Choose(s->map, s->proc, arena, op[1], op[3], &undo, &message);
        else {
            /* The program stands still while it is asked and written: its events all taken first, so
             * that the chunk the write is meant for is known to be there still, and stays so until the
             * bytes are in. (Between two looks it may have freed it and got another at its address) */
            b32 stopped = s->bpf ? Proc_Pause(s->proc) : stand_still(s);
            if (s->bpf)
                Bpf_Drain(s->bpf);
            /* (one that would not stop is not written: what is asked of it may be otherwise a moment
             * later. One that is gone has no memory to write, and is told so there) */
            if (stopped || !Proc_Alive(s->proc))
                done = Map_PageWrite(s->map, s->proc, s->model, arena, op[1], op[3], &undo, &message);
            else {
                String8 why = Proc_WhyNotPaused(s->proc);
                message = Str8F(arena, "the program could not be stopped for the write: nothing was written%s%.*s",
                                why.size ? ". " : "", Str8Expand(why));
            }
            if (stopped && !s->ended_still)
                Proc_Resume(s->proc);
        }
        if (done)
            s->built_ms = 0; /* the map again, with what was written */
        OutStr(o, done ? Str8Lit("1\t") : Str8Lit("0\t"));
        OutField(o, undo);
        OutStr(o, Str8Lit("\t"));
        OutField(o, message);
        OutStr(o, Str8Lit("\t"));
    } else {
        OutF(o, "heappopotamus does not know `%.*s` (protocol %u)", Str8Expand(word), LOPAN_PROTOCOL);
        return Str8Lit("no");
    }
    return Str8Lit("ok");
}

void Heap_Serve(void) {
    Arena *arena = ArenaAlloc(GB(1));
    Session *s = PushStruct(arena, Session);
    s->arena = arena;
    s->news = OutMake();
    Wire *in = PushStruct(arena, Wire);
    in->fd = OS_STDIN;
    /* $HEAPPOPOTAMUS_TRACE: a file to write each question to, with what it cost (to see where time goes) */
    String8 trace = OS_Env("HEAPPOPOTAMUS_TRACE");
    u64 start_ms = OS_NowMs(), last_ms = start_ms;
    for (;;) {
        ArenaTemp t = ScratchGet(&arena, 1);
        String8 word, body;
        if (s->proc && s->built && Map_Waits(s->map) && Proc_Execs(s->proc) == s->execs && is_quiet(in))
            Map_Further(s->map, s->proc);
        if (!wire_read(in, t.arena, &word, &body) || Str8Match(word, Str8Lit("quit"))) {
            ScratchRelease(t);
            break;
        }
        u64 asked_ms = OS_NowMs();
        Out o = OutMake();
        /* A window sends its next question ahead of the answer for one thing alone, that the program is to go on: then it goes on
         * in the middle of the answer. (Come with this one it is here already) */
        if (in->at < in->len) {
            met_end(s);
            halt_end(s);
        }
        if (s->halt) {
            Halt_Longer(s->halt, HALT_ANSWER_MS);
            Halt_Watch(s->halt, in->fd);
        }
        if (s->met_halt)
            Model_HaltFor(s->model, HALT_ANSWER_MS);
        String8 answer = serve_one(s, t.arena, word, body, &o);
        if (s->halt) {
            Halt_Watch(s->halt, -1);
            Halt_Longer(s->halt, HALT_ASKED_MS);
        }
        if (s->met_halt)
            Model_HaltFor(s->model, HALT_ASKED_MS);
        wire_write(answer, OutString(&o));
        if (trace.size) {
            u64 done_ms = OS_NowMs();
            /* at (ms since start), idle before it, the question, its body's size, the answer's size, time to
             * answer, and the start of its body */
            String8 what = Str8Prefix(body, Min(body.size, (usize)60));
            for (usize k = 0; k < what.size; k++)
                if (what.str[k] == '\t' || what.str[k] == '\n')
                    what.str[k] = ' ';
            OS_FileAppend(trace,
                          Str8F(t.arena, "%llu\t%llu\t%.*s\t%llu\t%llu\t%llu\t%.*s\n",
                                (unsigned long long)(asked_ms - start_ms), (unsigned long long)(asked_ms - last_ms),
                                Str8Expand(word), (unsigned long long)body.size, (unsigned long long)OutString(&o).size,
                                (unsigned long long)(done_ms - asked_ms), Str8Expand(what)));
            last_ms = done_ms;
        }
        OutRelease(&o);
        ScratchRelease(t);
    }
    session_close(s);
    OutRelease(&s->news);
    ArenaRelease(arena);
}
