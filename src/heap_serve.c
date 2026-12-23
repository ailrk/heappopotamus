/*
 * lopan's remote protocol (lopan docs/remote.md), spoken on stdin and
 * stdout, so a lopan window shows the heap of a program:
 *
 *   remote.heap        env
 *   remote.heap.lopan  heappopotamus
 *
 *   lopan heap:./prog          runs `env heappopotamus serve`, which starts ./prog (the tap)
 *   lopan heap:1234            attaches to process 1234 (eBPF; just caps)
 *
 * Each message both ways is `WORD \t SIZE \n` and SIZE bytes; the window
 * asks, this answers `ok` or `no`. The program given to `open` is split at
 * spaces into its arguments. Its grain picks the view: `file` groups the
 * chunks by call site, anything else by region of memory.
 *
 * The answer to `open` says `layout-given no-frontends boxes-relative
 * wants-view`: the map comes with its boxes (each from its parent's
 * corner), so lopan lays nothing out; no language frontends are missing,
 * there being no files of a language to read; and the window says what it
 * shows (`view`), so only the chunks there are built, and memory is read
 * for them alone. Before the first view, the map is its outline. It also
 * says `says` (the window asks for `news`: what heappopotamus has to tell,
 * as lines in the window's log) and `one-look`: a look for changes is one
 * `refresh`, the view as its body when it changed, the news after its
 * answer. It lists its own grains, `address` and
 * `site`, which the window switches in place (`grain NAME`): an attached
 * program stays attached.
 */

#define _GNU_SOURCE
#include "heap.h"

#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define PROTOCOL 1
#define RING     (1u << 18) /* events */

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
    u64 size = Str8ToU64(line, 10);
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
    String8 *keys;
    u64 *vals, *content;
    u32 cap;
} Owners;

#define FNV_START 1469598103934665603ull

internal u64 *owners_at(Owners *t, String8 key, b32 make) {
    if (!t->cap)
        return 0;
    u32 mask = t->cap - 1;
    for (u32 at = (u32)Str8Hash(key) & mask;; at = (at + 1) & mask) {
        if (!t->keys[at].str) {
            if (!make)
                return 0;
            t->keys[at] = key; /* points into the index it was made from, kept as long as the table */
            t->vals[at] = FNV_START;
            t->content[at] = FNV_START;
            return &t->vals[at];
        }
        if (Str8Match(t->keys[at], key))
            return &t->vals[at];
    }
}

/* the owners of an index (its text copied into `arena`, which the table's keys point into) */
internal Owners owners_of(Arena *arena, String8 index) {
    Owners t = { 0 };
    u32 lines = 0;
    for (usize i = 0; i < index.size; i++)
        lines += index.str[i] == '\n';
    t.cap = 64;
    while (t.cap < lines * 2 + 16)
        t.cap *= 2;
    t.keys = PushArray(arena, String8, t.cap);
    t.vals = PushArrayNoZero(arena, u64, t.cap);
    t.content = PushArrayNoZero(arena, u64, t.cap);
    String8 text = Str8Copy(arena, index);
    for (String8 rest = text; rest.size;) {
        String8 line = Str8Eat(&rest, '\n');
        String8 owner = record_owner(line);
        if (!owner.size)
            continue;
        u64 *h = owners_at(&t, owner, b_true);
        u64 *c = &t.content[h - t.vals];
        b32 box = line.str[0] == 'b';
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
    Bpf *bpf; /* attached (heap:PID): the probes */
    Map *map;
    ViewKind view;
    u64 built_version, built_ms;
    b32 built;
    /* what the window shows (wants-view): before it says, nothing but the outline */
    Visible vis;
    u8 sel[1024]; /* vis.sel's bytes */
    b32 view_new; /* a view came that shows other chunks: say so at the next `changed` */
    /* news (says): what is to be told in the window's log, until it asks */
    Out news;
    b32 asks_news;  /* the window asks `news` itself: refresh leaves it out (one-look puts it in refresh's answer) */
    u64 lost_told;  /* events lost, as last told */
    b32 ended_told; /* the program's end, told */
    /* index-delta: what the window was sent last */
    Arena *owners_arena;
    Owners owners;
    u64 version; /* 0: nothing sent */
} Session;

/* the source's own grains (the answer to `open` lists them): `file` too, as a window that does
 * not know them asks for the call sites */
#define GRAINS "address site"
internal ViewKind view_of(String8 grain) {
    return Str8Match(grain, Str8Lit("site")) || Str8Match(grain, Str8Lit("file")) ? View_Site : View_Address;
}

/* a line for the window's log: news */
internal void say(Session *s, String8 place, String8 text) {
    OutStr(&s->news, Str8Lit("say\t"));
    OutField(&s->news, place);
    OutStr(&s->news, Str8Lit("\t"));
    OutField(&s->news, text);
    OutStr(&s->news, Str8Lit("\n"));
}

internal void session_close(Session *s) {
    Bpf_Detach(s->bpf); /* first: its thread feeds the model */
    s->bpf = 0;
    Model_Stop(s->model);
    Proc_Stop(s->proc);
    if (s->map)
        Map_Release(s->map);
    if (s->owners_arena)
        ArenaRelease(s->owners_arena);
    s->owners_arena = 0;
    MemZero(&s->owners, sizeof(s->owners));
    s->version = 0; /* another program: the next index is whole */
    s->lost_told = 0;
    s->ended_told = b_false;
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

internal b32 session_open(Session *s, String8 what, String8 grain, Arena *arena, String8 *error) {
    session_close(s);
    /* a number: a program already running, attached to with eBPF; else a program to start with the tap */
    b32 digits = what.size > 0;
    for (usize i = 0; i < what.size; i++)
        digits = digits && what.str[i] >= '0' && what.str[i] <= '9';
    if (digits) {
        s->proc = Proc_Attach((i32)Str8ToU64(what, 10), s->arena, error);
        if (!s->proc)
            return b_false;
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        s->model = Model_Make((u64)now.tv_sec * 1000000000ull + (u64)now.tv_nsec);
        WalkStats walked;
        s->bpf = Bpf_Begin(s->proc, s->model, s->arena, &walked, error);
        if (!s->bpf) {
            String8 why = *error;
            session_close(s);
            *error = why;
            return b_false;
        }
        ArenaTemp t = ScratchGet(0, 0);
        say(s, Str8(0, 0),
            Str8F(
                t.arena,
                "attached to %.*s (pid %d): its heap had **%u chunks** from before, found by walking it (%u heaps, %u "
                "kept aside by malloc and left out, %u big ones mapped on their own). From now on each "
                "allocation comes with where it was made",
                Str8Expand(Proc_Name(s->proc)), Proc_Pid(s->proc), walked.chunks, walked.heaps, walked.cached,
                walked.mmapped));
        ScratchRelease(t);
        s->map = Map_Make();
        Map_SetRelative(s->map, b_true);
        s->view = view_of(grain);
        return b_true;
    }
    String8 argv[64];
    u32 argc = 0;
    String8 rest = what;
    while (rest.size && argc < ArrayCount(argv)) {
        String8 word = Str8Eat(&rest, ' ');
        if (word.size)
            argv[argc++] = word;
    }
    String8 log = log_path(arena, argc ? argv[0] : Str8Lit("program"));
    s->proc = Proc_Start(argv, argc, Tap_Path(arena), log, RING, s->arena, error);
    if (!s->proc)
        return b_false;
    say(s, Str8(0, 0),
        Str8F(arena, "started %.*s (pid %d) with the tap; what it prints goes to `%.*s`",
              Str8Expand(Proc_Name(s->proc)), Proc_Pid(s->proc), Str8Expand(log)));
    s->model = Model_Start(s->proc);
    s->map = Map_Make();
    Map_SetRelative(s->map, b_true);
    /* let it get going, so the first map is not empty: until its allocations pause, a second at most */
    u64 last = ~0ull;
    for (u32 quiet = 0, i = 0; quiet < 3 && i < 20; i++) {
        struct timespec ts = { 0, 50 * 1000000 };
        nanosleep(&ts, 0);
        u64 v = Model_Stats(s->model).version;
        quiet = v == last ? quiet + 1 : 0;
        last = v;
    }
    String8 trouble = Proc_TapTrouble(s->proc, arena);
    if (trouble.size)
        say(s, Str8Lit("."), trouble);
    s->view = view_of(grain);
    return b_true;
}

/* rebuilt if anything could have changed; true if the map did */
internal b32 session_refresh(Session *s) {
    ModelStats st = Model_Stats(s->model);
    b32 changed = Map_Build(s->map, s->proc, s->model, s->view, &s->vis);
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
    if (!s->ended_told && (Proc_Held(s->proc) || !Proc_Alive(s->proc))) {
        say(s, Str8Lit("."),
            Proc_Held(s->proc) ? Str8Lit("the program has ended and waits, its memory as it left it: what is still on "
                                         "the map was never freed")
                               : Str8Lit("the program is gone: the map is as it last was"));
        s->ended_told = b_true;
    }
    ScratchRelease(t);
    s->built = b_true;
    s->built_version = st.version;
    s->built_ms = OS_NowMs();
    return changed;
}

/* something new: events came, or a second has passed while it runs (memory written in place shows only so) */
internal b32 session_changed(Session *s) {
    if (!s->built || s->view_new || Map_Pending(s->map))
        return b_true;
    ModelStats st = Model_Stats(s->model);
    if (st.version != s->built_version)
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

/* index-delta HAVE: the index whole (`full V`), or what changed since HAVE (`delta HAVE V`):
 * the nodes whose records changed or are new (`node ID`), those gone (`drop ID`), then the
 * records of the changed ones (lopan docs/remote.md, "Only what changed") */
internal void serve_index_delta(Session *s, String8 have, Out *o) {
    if (!s->built)
        session_refresh(s);
    String8 index = Map_Index(s->map);
    Arena *next = ArenaAlloc(GB(4));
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
            b32 quiet = moved || Map_InSight(s->map, now.keys[i]);
            mark[marks++] = Str8F(t.arena, "%s\t%.*s", quiet ? "shown" : "node", Str8Expand(now.keys[i]));
        }
        for (u32 i = 0; i < s->owners.cap; i++)
            if (s->owners.keys[i].str && !owners_at(&now, s->owners.keys[i], b_false))
                mark[marks++] = Str8F(t.arena, "%s\t%.*s", Map_InSight(s->map, s->owners.keys[i]) ? "hidden" : "drop",
                                      Str8Expand(s->owners.keys[i]));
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
            if (!was || *was != *owners_at(&now, owner, b_false)) {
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
}

internal String8 serve_one(Session *s, Arena *arena, String8 word, String8 body, Out *o) {
    String8 f[2];
    if (Str8Match(word, Str8Lit("open"))) {
        /* open WHAT GRAIN: ok ROOT NAME PROTOCOL FRONTENDS MISSING FLAGS */
        fields(arena, body, f, 2);
        String8 error;
        if (!session_open(s, f[0], f[1], arena, &error)) {
            OutStr(o, error);
            return Str8Lit("no");
        }
        /* the root is what was asked for, the program and its arguments: lopan opens
         * it again with that (another grain is another connection) */
        OutField(o, f[0]);
        OutStr(o, Str8Lit("\t"));
        OutField(o, Str8F(arena, "%.*s (pid %d)", Str8Expand(Proc_Name(s->proc)), Proc_Pid(s->proc)));
        OutF(o, "\t%u\t0\t\tlayout-given no-frontends boxes-relative wants-view says one-look\t" GRAINS, PROTOCOL);
        return Str8Lit("ok");
    }
    if (!s->proc) {
        OutStr(o, Str8Lit("no program open (ask `open` first)"));
        return Str8Lit("no");
    }
    if (Str8Match(word, Str8Lit("changed"))) {
        OutStr(o, session_changed(s) ? Str8Lit("1") : Str8Lit("0"));
    } else if (Str8Match(word, Str8Lit("touch"))) {
        s->built_ms = 0;
    } else if (Str8Match(word, Str8Lit("refresh"))) {
        /* refresh [VIEW]: CHANGED MS PARSED (the chunks whose memory was read: those shown). One-look
         * asks it every look, the view with it when that changed: built only when something may have
         * changed, and the news after the answer, a line each */
        if (Str8Trim(body).size)
            take_view(s, arena, body);
        b32 changed = session_changed(s) && session_refresh(s);
        OutF(o, "%u\t%llu\t%u", changed ? 1 : 0, (unsigned long long)Map_LastMs(s->map), Map_Promoted(s->map));
        String8 news = OutString(&s->news);
        if (!s->asks_news && news.size) {
            OutStr(o, Str8Lit("\n"));
            OutStr(o, news);
            OutRelease(&s->news);
            s->news = OutMake();
        }
    } else if (Str8Match(word, Str8Lit("index"))) {
        if (!s->built)
            session_refresh(s);
        OutStr(o, Map_Index(s->map));
    } else if (Str8Match(word, Str8Lit("view"))) {
        b32 other = take_view(s, arena, body);
        OutStr(o, other ? Str8Lit("1") : Str8Lit("0"));
    } else if (Str8Match(word, Str8Lit("grain"))) {
        /* grain NAME: in place, the program and all that was learned of it kept; the next index whole */
        fields(arena, body, f, 1);
        s->view = view_of(f[0]);
        s->built = b_false;
        s->version = 0;
    } else if (Str8Match(word, Str8Lit("news"))) {
        s->asks_news = b_true;
        OutStr(o, OutString(&s->news));
        OutRelease(&s->news);
        s->news = OutMake();
    } else if (Str8Match(word, Str8Lit("index-delta"))) {
        serve_index_delta(s, Str8Trim(body), o);
    } else if (Str8Match(word, Str8Lit("text"))) {
        fields(arena, body, f, 1);
        OutStr(o, Map_Text(s->map, f[0]));
    } else if (Str8Match(word, Str8Lit("paint"))) {
        fields(arena, body, f, 1);
        OutStr(o, Map_Paint(s->map, f[0]));
    } else if (Str8Match(word, Str8Lit("file"))) {
        /* file ID: text, paint and hunks in one round trip: their sizes on a line, then each */
        fields(arena, body, f, 1);
        String8 text = Map_Text(s->map, f[0]), paint = Map_Paint(s->map, f[0]), hunks = Map_Hunks(s->map, f[0]);
        OutF(o, "%llu %llu %llu\n", (unsigned long long)text.size, (unsigned long long)paint.size,
             (unsigned long long)hunks.size);
        OutStr(o, text);
        OutStr(o, paint);
        OutStr(o, hunks);
    } else if (Str8Match(word, Str8Lit("hunks"))) {
        fields(arena, body, f, 1);
        OutStr(o, Map_Hunks(s->map, f[0]));
    } else if (Str8Match(word, Str8Lit("edit"))) {
        /* DONE UNDO MESSAGE NOW */
        OutStr(o, Str8Lit("0\t\theappopotamus does not change the program's memory\t"));
    } else {
        OutF(o, "heappopotamus does not know `%.*s` (protocol %u)", Str8Expand(word), PROTOCOL);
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
        if (!wire_read(in, t.arena, &word, &body) || Str8Match(word, Str8Lit("quit"))) {
            ScratchRelease(t);
            break;
        }
        u64 asked_ms = OS_NowMs();
        Out o = OutMake();
        String8 answer = serve_one(s, t.arena, word, body, &o);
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
