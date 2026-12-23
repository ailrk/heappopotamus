/*
 * lopan's remote protocol (lopan docs/remote.md), spoken on stdin and
 * stdout, so a lopan window shows the heap of a program:
 *
 *   remote.heap        env
 *   remote.heap.lopan  heappopotamus
 *
 *   lopan heap:./prog          runs `env heappopotamus serve`, which starts ./prog
 *
 * Each message both ways is `WORD \t SIZE \n` and SIZE bytes; the window
 * asks, this answers `ok` or `no`. The program given to `open` is split at
 * spaces into its arguments. Its grain picks the view: `file` groups the
 * chunks by call site, anything else by region of memory.
 *
 * The answer to `open` says `layout-given no-frontends`: the map comes with
 * its boxes, so lopan lays nothing out, and no language frontends are
 * missing, there being no files of a language to read.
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

/* the fields of a body, unescaped */
internal void fields(Arena *arena, String8 body, String8 *f, u32 count) {
    for (u32 i = 0; i < count; i++)
        f[i] = Str8Unescape(arena, Str8Eat(&body, '\t'));
}

typedef struct {
    Arena *arena;
    Proc *proc;
    Model *model;
    Map *map;
    ViewKind view;
    u64 built_version, built_ms;
    b32 built;
} Session;

internal void session_close(Session *s) {
    Model_Stop(s->model);
    Proc_Stop(s->proc);
    if (s->map)
        Map_Release(s->map);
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
    /* a number would be a running program: not yet */
    b32 digits = what.size > 0;
    for (usize i = 0; i < what.size; i++)
        digits = digits && what.str[i] >= '0' && what.str[i] <= '9';
    if (digits) {
        *error = Str8Lit("looking at a program already running is not done yet: give heappopotamus a program to "
                         "start (heap:./prog)");
        return b_false;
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
    s->model = Model_Start(s->proc);
    s->map = Map_Make();
    /* let it get going, so the first map is not empty: until its allocations pause, a second at most */
    u64 last = ~0ull;
    for (u32 quiet = 0, i = 0; quiet < 3 && i < 20; i++) {
        struct timespec ts = { 0, 50 * 1000000 };
        nanosleep(&ts, 0);
        u64 v = Model_Stats(s->model).version;
        quiet = v == last ? quiet + 1 : 0;
        last = v;
    }
    s->view = Str8Match(grain, Str8Lit("file")) ? View_Site : View_Address;
    return b_true;
}

/* rebuilt if anything could have changed; true if the map did */
internal b32 session_refresh(Session *s) {
    ModelStats st = Model_Stats(s->model);
    b32 changed = Map_Build(s->map, s->proc, s->model, s->view);
    s->built = b_true;
    s->built_version = st.version;
    s->built_ms = OS_NowMs();
    return changed;
}

/* something new: events came, or a second has passed while it runs (memory written in place shows only so) */
internal b32 session_changed(Session *s) {
    if (!s->built)
        return b_true;
    ModelStats st = Model_Stats(s->model);
    if (st.version != s->built_version)
        return b_true;
    return Proc_Alive(s->proc) && !Proc_Held(s->proc) && OS_NowMs() - s->built_ms >= 1000;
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
        OutF(o, "\t%u\t0\t\tlayout-given no-frontends", PROTOCOL);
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
        /* refresh: CHANGED MS PARSED */
        b32 changed = session_refresh(s);
        OutF(o, "%u\t%llu\t%u", changed ? 1 : 0, (unsigned long long)Map_LastMs(s->map), Map_Chunks(s->map));
    } else if (Str8Match(word, Str8Lit("index"))) {
        if (!s->built)
            session_refresh(s);
        OutStr(o, Map_Index(s->map));
    } else if (Str8Match(word, Str8Lit("text"))) {
        fields(arena, body, f, 1);
        OutStr(o, Map_Text(s->map, f[0]));
    } else if (Str8Match(word, Str8Lit("paint"))) {
        fields(arena, body, f, 1);
        OutStr(o, Map_Paint(s->map, f[0]));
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
    Wire *in = PushStruct(arena, Wire);
    in->fd = OS_STDIN;
    for (;;) {
        ArenaTemp t = ScratchGet(&arena, 1);
        String8 word, body;
        if (!wire_read(in, t.arena, &word, &body) || Str8Match(word, Str8Lit("quit"))) {
            ScratchRelease(t);
            break;
        }
        Out o = OutMake();
        String8 answer = serve_one(s, t.arena, word, body, &o);
        wire_write(answer, OutString(&o));
        OutRelease(&o);
        ScratchRelease(t);
    }
    session_close(s);
    ArenaRelease(arena);
}
