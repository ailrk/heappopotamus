/*
 * Runtimes heappopotamus knows from the inside: what a spec's `describe`
 * names. Each may
 *
 *   walk      list the chunks it keeps itself, as they are now (GHC's block
 *             groups, from the block descriptors at the start of each
 *             megablock): read each look, in place of what events said
 *   describe  say what each chunk shown is (a Python object's type, a GHC
 *             block group's generation and the closures in it)
 *   mapping   name a mapping of its own (Go's heap arenas)
 *   fields    say what each field of a page of a chunk is (lopan's cursor)
 *
 * They are plugins, one each (runtimes/NAME.c, built as NAME.so), loaded
 * the first time a program's spec names one (`describe NAME`): the rest of
 * heappopotamus knows none by name, only what its Runtime says, and a
 * runtime of yours is a .so in ~/.config/heappopotamus/runtimes/.
 *
 * All of it is read from the program's memory (process_vm_readv) while it
 * runs: what is read may be half-written, so everything is checked as it
 * goes, and what does not look right is left unsaid.
 */

#define _GNU_SOURCE
#include "heap_lang.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ---- the runtimes: plugins, each loaded the first time its allocator is asked for ---- */

global pthread_mutex_t g_rt_lock = PTHREAD_MUTEX_INITIALIZER;
global Runtime const *g_rt_of[64];
global u8 g_rt_done[64]; /* looked for (g_rt_of then set, or 0 if none): read without the lock */
global Arena *g_rt_arena;
global String8 g_rt_problems;

internal String8 rt_dir_list(Arena *arena) {
    String8 out = Str8Lit("");
    char const *env = getenv("HEAPPOPOTAMUS_RUNTIMES");
    if (env && env[0])
        for (String8 rest = Str8C(env); rest.size;) {
            usize colon = Str8FindByte(rest, ':');
            String8 dir = colon == STR8_NOT_FOUND ? rest : Str8Prefix(rest, colon);
            rest = colon == STR8_NOT_FOUND ? Str8(0, 0) : Str8Skip(rest, colon + 1);
            if (dir.size)
                out = Str8F(arena, "%.*s%.*s\n", Str8Expand(out), Str8Expand(dir));
        }
    out = Str8F(arena, "%.*s%.*s/heappopotamus/runtimes\n", Str8Expand(out),
                Str8Expand(OS_UserDir(arena, OS_Dir_Config)));
    char self[4096];
    ssize_t got = readlink("/proc/self/exe", self, sizeof(self) - 1);
    if (got > 0) {
        String8 dir = Str8PathDir(Str8Copy(arena, Str8((u8 *)self, (usize)got)));
        out = Str8F(arena, "%.*s%.*s/runtimes\n%.*s/../lib/heappopotamus/runtimes\n", Str8Expand(out), Str8Expand(dir),
                    Str8Expand(dir));
    }
    return out;
}

String8 Runtime_Dirs(Arena *arena) {
    return rt_dir_list(arena);
}

String8 Runtime_Find(Arena *arena, String8 name) {
    if (!name.size)
        return Str8(0, 0);
    if (Str8FindByte(name, '/') != STR8_NOT_FOUND) { /* a path, as a spec gave it (~/ is the home) */
        if (name.size > 1 && name.str[0] == '~' && name.str[1] == '/') {
            char const *home = getenv("HOME");
            name = Str8F(arena, "%s%.*s", home ? home : "", Str8Expand(Str8Skip(name, 1)));
        }
        return OS_StatPath(name).kind != OS_Kind_None ? name : Str8(0, 0);
    }
    for (String8 rest = rt_dir_list(arena); rest.size;) {
        usize nl = Str8FindByte(rest, '\n');
        String8 path = Str8F(arena, "%.*s/%.*s.so", Str8Expand(Str8Prefix(rest, nl)), Str8Expand(name));
        rest = Str8Skip(rest, nl + 1);
        if (OS_StatPath(path).kind != OS_Kind_None)
            return path;
    }
    return Str8(0, 0);
}

internal void rt_problem(String8 name, String8 what) {
    g_rt_problems =
        Str8F(g_rt_arena, "%.*sruntime %.*s: %.*s\n", Str8Expand(g_rt_problems), Str8Expand(name), Str8Expand(what));
}

/* what a plugin exports: it begins with its ABI and the size of the structs it was built with. 0, and why, if it won't load */
internal void const *plugin_open(Arena *arena, String8 name, String8 path, char const *symbol, u32 abi, u32 size) {
    /* its own symbols first (RTLD_LOCAL): two plugins' helpers of one name stay apart */
    void *so = dlopen((char const *)Str8F(arena, "%.*s", Str8Expand(path)).str, RTLD_NOW | RTLD_LOCAL);
    u32 const *plug = so ? dlsym(so, symbol) : 0;
    if (!so)
        rt_problem(name, Str8C(dlerror()));
    else if (!plug)
        rt_problem(name, Str8F(arena, "%.*s exports no %s", Str8Expand(path), symbol));
    else if (plug[0] != abi || plug[1] != size || !*(void *const *)(plug + 2))
        rt_problem(name,
                   Str8F(arena, "%.*s was built for another heappopotamus (ABI %u, this one's %u): build it again",
                         Str8Expand(path), plug[0], abi));
    else
        return plug;
    if (so)
        dlclose(so);
    return 0;
}

/* the plugin of a runtime named so, loaded (with the lock held); 0, and why, if it will not load */
internal Runtime const *rt_load(String8 name) {
    if (!g_rt_arena)
        g_rt_arena = ArenaAlloc(MB(1));
    ArenaTemp t = ScratchGet(0, 0);
    Runtime const *rt = 0;
    String8 path = Runtime_Find(t.arena, name);
    if (!path.size) {
        rt_problem(name, Str8Lit("no plugin (NAME.so) in the runtime directories (heappopotamus runtimes)"));
        ScratchRelease(t);
        return 0;
    }
    RuntimePlugin const *plug =
        plugin_open(t.arena, name, path, "heappopotamus_runtime", HEAP_RUNTIME_ABI, HEAP_RUNTIME_SIZES);
    rt = plug ? plug->runtime : 0;
    ScratchRelease(t);
    return rt; /* a plugin loaded stays: its Runtime and what it keeps are used until the end */
}

typedef struct {
    String8 name, path;
} PluginFile;

internal int by_name(void const *a, void const *b, void *ctx) {
    (void)ctx;
    return Str8Cmp(((PluginFile const *)a)->name, ((PluginFile const *)b)->name);
}

/* the languages' plugins, NAME.so in lang/ in the runtimes' folders, by name; of two with one name the first folder's */
internal u32 language_files(Arena *arena, PluginFile *files, u32 most) {
    u32 count = 0;
    for (String8 rest = rt_dir_list(arena); rest.size;) {
        usize nl = Str8FindByte(rest, '\n');
        String8 dir = Str8F(arena, "%.*s/lang", Str8Expand(Str8Prefix(rest, nl)));
        rest = Str8Skip(rest, nl + 1);
        OS_DirEntries in = OS_DirListKinds(arena, dir);
        for (u32 i = 0; i < in.count && count < most; i++) {
            String8 file = in.names[i], end = Str8Lit(".so");
            if (file.size <= end.size || !Str8Match(Str8Skip(file, file.size - end.size), end))
                continue;
            String8 name = Str8Prefix(file, file.size - end.size);
            u32 at = 0;
            while (at < count && !Str8Match(files[at].name, name))
                at++;
            if (at == count)
                files[count++] = (PluginFile){ name, Str8PathJoin(arena, dir, file) };
        }
    }
    Sort(files, count, sizeof(PluginFile), by_name, 0);
    return count;
}

/* two that claim one number, or the rest: the first has it, and that is said */
internal void languages_disagree(Arena *arena, Language const *const *all, u32 count) {
    for (u32 b = 1; b < count; b++)
        for (u32 a = 0; a < b; a++) {
            String8 name = Str8C(all[b]->name);
            if (all[a]->others && all[b]->others)
                rt_problem(
                    name, Str8F(arena, "%s takes the languages that nobody claims, too, and goes first", all[a]->name));
            for (u32 k = 0; k < ArrayCount(all[b]->units) && all[b]->units[k]; k++)
                for (u32 i = 0; i < ArrayCount(all[a]->units) && all[a]->units[i]; i++)
                    if (all[a]->units[i] == all[b]->units[k])
                        rt_problem(name, Str8F(arena, "%s claims language 0x%x, too, and goes first", all[a]->name,
                                               all[b]->units[k]));
        }
}

/* loaded, in the order they are asked: by name, and the one that takes the rest last, as what another's functions say of a chunk
 * goes before. files[i] is where out[i] is from. A plugin loaded stays */
internal u32 languages_load(Arena *arena, PluginFile *files, Language const **out, u32 most) {
    pthread_mutex_lock(&g_rt_lock);
    if (!g_rt_arena)
        g_rt_arena = ArenaAlloc(MB(1));
    u32 found = language_files(arena, files, most), count = 0, to = 0;
    Language const **by_file = PushArray(arena, Language const *, most);
    PluginFile *of = PushArray(arena, PluginFile, most);
    for (u32 i = 0; i < found; i++) {
        LanguagePlugin const *plug = plugin_open(arena, files[i].name, files[i].path, "heappopotamus_language",
                                                 HEAP_LANGUAGE_ABI, HEAP_LANGUAGE_SIZES);
        if (!plug)
            continue;
        by_file[count] = plug->language;
        of[count++] = files[i];
    }
    for (u32 others = 0; others < 2; others++)
        for (u32 i = 0; i < count; i++)
            if (!by_file[i]->others == !others) {
                files[to] = of[i];
                out[to++] = by_file[i];
            }
    languages_disagree(arena, out, count);
    pthread_mutex_unlock(&g_rt_lock);
    return count;
}

u32 Runtime_Languages(Language const **out, u32 most) {
    ArenaTemp t = ScratchGet(0, 0);
    u32 count = languages_load(t.arena, PushArray(t.arena, PluginFile, most), out, most);
    ScratchRelease(t);
    return count;
}

String8 Runtime_LanguagesTold(Arena *arena) {
    PluginFile files[LANGUAGES];
    Language const *all[LANGUAGES];
    String8 out = Str8(0, 0);
    u32 count = languages_load(arena, files, all, LANGUAGES - 1);
    for (u32 i = 0; i < count; i++)
        out = Str8F(arena, "%.*s%-8.*s %-8s %.*s\n", Str8Expand(out), Str8Expand(files[i].name), all[i]->name,
                    Str8Expand(files[i].path));
    return out;
}

Runtime const *Runtime_Of(u32 allocator) {
    if (!allocator || allocator >= 64)
        return 0;
    if (__atomic_load_n(&g_rt_done[allocator], __ATOMIC_ACQUIRE))
        return g_rt_of[allocator];
    pthread_mutex_lock(&g_rt_lock);
    if (!g_rt_done[allocator]) {
        String8 name = Alloc_Get(allocator)->describe;
        Runtime const *rt = 0;
        /* a runtime two allocators describe is loaded once */
        for (u32 id = 1; id < 64 && !rt; id++)
            if (g_rt_done[id] && g_rt_of[id] && Str8Match(Alloc_Get(id)->describe, name))
                rt = g_rt_of[id];
        if (!rt && name.size)
            rt = rt_load(name);
        g_rt_of[allocator] = rt;
        __atomic_store_n(&g_rt_done[allocator], 1, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&g_rt_lock);
    return g_rt_of[allocator];
}

String8 Runtime_Problems(void) {
    pthread_mutex_lock(&g_rt_lock);
    String8 out = g_rt_problems;
    pthread_mutex_unlock(&g_rt_lock);
    return out;
}

Runtime const *Runtime_NoMalloc(u64 bits) {
    for (u32 id = 1; id < Alloc_Count() && id < 64; id++) {
        Runtime const *rt = bits >> id & 1 ? Runtime_Of(id) : 0;
        if (rt && rt->no_malloc)
            return rt;
    }
    return 0;
}

String8 Runtime_TapTrouble(Proc *p, Arena *arena) {
    String8 trouble = Proc_TapTrouble(p, arena);
    if (!trouble.size)
        return trouble;
    /* a program of a runtime with no malloc to tap: nothing went wrong, it is so */
    String8 program = Proc_Program(p);
    Runtime const *rt = Runtime_NoMalloc(Alloc_Detect(&program, 1));
    if (rt)
        return Str8F(arena, "%.*s is a %s program: %s", Str8Expand(Proc_Name(p)), rt->language, rt->no_malloc);
    return trouble;
}

/* ---- what they share ---- */

u64 Rt_WordAt(u8 const *bytes, u32 got, u32 off) {
    return off + 8 <= got ? GetLE(bytes + off, 8) : 0;
}

/* n bytes at addr, into the arena; 0 if not all there, or if they are too many for it: n is often the program's word, which may
 * be nonsense */
u8 *Rt_ReadBytes(Proc *p, Arena *arena, u64 addr, u32 n) {
    usize room = (usize)n + 8;
    if (!ArenaFits(arena, room))
        return 0;
    u8 *dst = PushArrayNoZero(arena, u8, room);
    u32 got = 0;
    Proc_ReadMany(p, &addr, &dst, &n, &got, 1);
    return got == n ? dst : 0;
}

u64 Rt_ReadWord(Proc *p, u64 addr, b32 *ok) {
    u8 buf[8];
    u8 *dst = buf;
    u32 n = 8, got = 0;
    Proc_ReadMany(p, &addr, &dst, &n, &got, 1);
    *ok = got == 8;
    return got == 8 ? GetLE(buf, 8) : 0;
}

/* a C string at addr, at most max bytes; empty if not readable */
String8 Rt_ReadCStr(Proc *p, Arena *arena, u64 addr, u32 max) {
    u8 *s = PushArray(arena, u8, max + 1);
    u32 got = 0;
    Proc_ReadMany(p, &addr, &s, &max, &got, 1);
    u32 n = 0;
    while (n < got && s[n] && s[n] >= 32 && s[n] < 127)
        n++;
    return n < got && !s[n] ? Str8(s, n) : Str8(0, 0);
}

RtCache Rt_CacheMake(Arena *arena, u32 cap) {
    RtCache c = { PushArray(arena, u64, cap), PushArray(arena, u64, cap), cap, 0 };
    return c;
}

u64 *Rt_CacheSlot(RtCache *c, u64 key, b32 *found) {
    u32 mask = c->cap - 1;
    for (u32 i = (u32)((key * 0x9e3779b97f4a7c15ull) >> 40) & mask;; i = (i + 1) & mask) {
        if (c->keys[i] == key) {
            *found = b_true;
            return &c->vals[i];
        }
        if (!c->keys[i]) {
            *found = b_false;
            if (c->count * 2 >= c->cap)
                return 0; /* full enough: not kept */
            c->keys[i] = key;
            c->count++;
            return &c->vals[i];
        }
    }
}

void Rt_TallyAdd(RtTally *tally, u32 *count, u32 max, String8 name) {
    u32 k = 0;
    while (k < *count && !Str8Match(tally[k].name, name))
        k++;
    if (k == *count && *count < max)
        tally[(*count)++] = (RtTally){ name, 0 };
    if (k < *count)
        tally[k].count++;
}

void Rt_TallySort(RtTally *tally, u32 count) {
    for (u32 a = 1; a < count; a++)
        for (u32 k = a; k > 0 && tally[k].count > tally[k - 1].count; k--) {
            RtTally sw = tally[k];
            tally[k] = tally[k - 1];
            tally[k - 1] = sw;
        }
}

/* ---- kept per program ---- */

global struct {
    Proc *p;
    i32 pid;
    u32 execs; /* and which program that pid is by now */
    Arena *arena;
    u32 count;
    struct {
        char const *key;
        void *block;
    } items[16];
} g_kept;

internal void kept_for(Proc *p) {
    /* (Not across an exec: what was learned of the program before, its symbols, that it has none, is not this
     * one's. Erlang's `erl` is started through two or three of them, and lost its processes' names) */
    if (g_kept.p == p && g_kept.pid == Proc_Pid(p) && g_kept.execs == Proc_ExecsSeen(p) && g_kept.arena)
        return;
    if (g_kept.arena)
        ArenaRelease(g_kept.arena);
    MemZero(&g_kept, sizeof(g_kept));
    g_kept.p = p;
    g_kept.pid = Proc_Pid(p);
    g_kept.execs = Proc_ExecsSeen(p);
    g_kept.arena = ArenaAlloc(GB(1));
}

void *Rt_Kept(Proc *p, char const *key, usize size, b32 *fresh) {
    kept_for(p);
    for (u32 i = 0; i < g_kept.count; i++)
        if (g_kept.items[i].key == key || !strcmp(g_kept.items[i].key, key)) {
            *fresh = b_false;
            return g_kept.items[i].block;
        }
    *fresh = b_true;
    void *block = PushArray(g_kept.arena, u8, size);
    if (g_kept.count < ArrayCount(g_kept.items)) {
        g_kept.items[g_kept.count].key = key;
        g_kept.items[g_kept.count++].block = block;
    }
    return block;
}

Arena *Rt_KeptArena(Proc *p) {
    kept_for(p);
    return g_kept.arena;
}

void Rt_FieldAdd(RtFields *f, Arena *arena, u64 off, u32 len, String8 note, u64 ref) {
    if (f->count == f->cap) {
        u32 cap = f->cap ? f->cap * 2 : 256;
        ChunkField *items = PushArrayNoZero(arena, ChunkField, cap);
        u64 *refs = PushArrayNoZero(arena, u64, cap);
        MemCopy(items, f->items, f->count * sizeof(ChunkField));
        MemCopy(refs, f->ref, f->count * sizeof(u64));
        f->items = items;
        f->ref = refs;
        f->cap = cap;
    }
    f->items[f->count] = (ChunkField){ off, len, note };
    f->ref[f->count++] = ref;
}

String8 Rt_SizeText(Arena *arena, u64 n) {
    if (n < 10 * 1024)
        return Str8F(arena, "%llu B", (unsigned long long)n);
    if (n < 10 * 1024 * 1024)
        return Str8F(arena, "%llu KB", (unsigned long long)(n / 1024));
    return Str8F(arena, "%llu MB", (unsigned long long)(n / (1024 * 1024)));
}

u64 Rt_MemoryFree(void) {
    i32 fd = open("/proc/meminfo", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    ArenaTemp t = ScratchGet(0, 0);
    String8 all = OS_ReadAll(t.arena, fd), key = Str8Lit("MemAvailable:");
    close(fd);
    usize at = Str8FindSubstr(all, key);
    u64 kb = 0;
    if (at != STR8_NOT_FOUND) {
        String8 rest = Str8Trim(Str8Skip(all, at + key.size));
        for (usize i = 0; i < rest.size && rest.str[i] >= '0' && rest.str[i] <= '9'; i++)
            kb = kb * 10 + (rest.str[i] - '0');
    }
    ScratchRelease(t);
    return kb * 1024;
}

String8 Rt_Real(Arena *arena, f64 v, u32 size) {
    String8 text = size == 4 ? Str8F(arena, "%.9g", v) : Str8F(arena, "%.17g", v);
    if (size == 4) { /* the shortest that is the same float again */
        for (int digits = 6; digits < 9; digits++) {
            String8 less = Str8F(arena, "%.*g", digits, v);
            if ((f32)strtod(Str8CStr(arena, less), 0) == (f32)v) {
                text = less;
                break;
            }
        }
    } else {
        for (int digits = 15; digits < 17; digits++) {
            String8 less = Str8F(arena, "%.*g", digits, v);
            if (strtod(Str8CStr(arena, less), 0) == v) {
                text = less;
                break;
            }
        }
    }
    for (usize k = 0; k < text.size; k++)
        if (text.str[k] == '.' || text.str[k] == 'e' || text.str[k] == 'n' || text.str[k] == 'i')
            return text; /* (inf and nan have none) */
    return Str8F(arena, "%.*s.0", Str8Expand(text));
}

String8 Rt_Text(Arena *arena, u8 const *bytes, u64 len, u64 max) {
    u64 shown = Min(len, max);
    u8 *out = PushArrayNoZero(arena, u8, shown + 4);
    for (u64 i = 0; i < shown; i++)
        out[i] = bytes[i] >= 32 && bytes[i] < 127 && bytes[i] != '"' ? bytes[i] : '.';
    if (shown < len)
        MemCopy(out + shown, "...", 3);
    return Str8(out, shown + (shown < len ? 3 : 0));
}

/* In place as long as nothing else was put into the arena behind it: a list copied at each doubling left all its smaller copies
 * there, as big together as the list. No more than CHUNKS_MOST, though what is read of a program says otherwise */
void Rt_ChunkAdd(RtChunks *chunks, Arena *arena, Chunk chunk) {
    enum {
        CHUNKS_FIRST = 4096,
        CHUNKS_STEP = 1 << 16,
        CHUNKS_MOST = 1 << 26
    };
    if (chunks->count >= CHUNKS_MOST)
        return;
    if (chunks->count == chunks->cap) {
        b32 last = chunks->cap && (u8 *)(chunks->items + chunks->cap) == arena->base + ArenaPos(arena);
        u32 more = !chunks->cap ? CHUNKS_FIRST : last ? Min(chunks->cap, (u32)CHUNKS_STEP) : chunks->cap;
        Chunk *grown = PushArrayNoZero(arena, Chunk, last ? more : chunks->cap + more);
        if (!last) {
            MemCopy(grown, chunks->items, (usize)chunks->count * sizeof(Chunk));
            chunks->items = grown;
        }
        chunks->cap += more;
    }
    chunks->items[chunks->count++] = chunk;
}

internal u64 *left_out(Proc *p) {
    b32 fresh;
    return Rt_Kept(p, "left out", sizeof(u64), &fresh);
}

void Rt_LeftOut(Proc *p, u64 bytes) {
    *left_out(p) += bytes;
}

u64 Rt_LeftOutTaken(Proc *p) {
    u64 *left = left_out(p), bytes = *left;
    *left = 0;
    return bytes;
}

RtStacksCut *Rt_StacksCut(Proc *p) {
    b32 fresh;
    return Rt_Kept(p, "stacks cut", sizeof(RtStacksCut), &fresh);
}

u32 Rt_LowerBound(u64 const *keys, u32 n, u64 key) {
    u32 lo = SortedFromKeys(keys, n, key);
    return lo;
}
