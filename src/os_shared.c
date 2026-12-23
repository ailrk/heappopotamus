/* What the OS layers have in common: os_posix.c and os_windows.c include
 * this after their own headers. They give it sys_read and sys_write, the
 * system's read and write on a file descriptor. */

/* ---- errors ---- */

void OS_Die(String8 msg) {
    OS_WriteAll(OS_STDERR, Str8Lit("fatal: "));
    OS_WriteAll(OS_STDERR, msg);
    OS_WriteAll(OS_STDERR, Str8Lit("\n"));
    _exit(128);
}

void OS_EPrintF(char const *fmt, ...) {
    char buf[8192];
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    OS_WriteAll(OS_STDERR, Str8(buf, Clamp(0, n, (int)sizeof(buf) - 1)));
}

void OS_DieF(char const *fmt, ...) {
    char buf[4096];
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    OS_Die(Str8(buf, Clamp(0, n, (int)sizeof(buf) - 1)));
}

/* ---- reading a pipe ---- */

/* What fd has now, read onto the end of the arena (which then holds it):
 * how many bytes, 0 at its end, below 0 on an error (EINTR: ask again). */
internal isize read_onto(Arena *arena, i32 fd) {
    u8 *buf = (u8 *)ArenaPushAligned(arena, 65536, 1);
    isize n = sys_read(fd, buf, 65536);
    ArenaPopTo(arena, ArenaPos(arena) - 65536 + (n > 0 ? (usize)n : 0));
    return n;
}

/* the arena must not be pushed by anyone else meanwhile: the result grows in place */
String8 OS_ReadAll(Arena *arena, i32 fd) {
    u8 *base = (u8 *)ArenaPushAligned(arena, 0, 1);
    usize got = 0;
    for (;;) {
        isize n = read_onto(arena, fd);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        got += (usize)n;
    }
    *(u8 *)ArenaPushAligned(arena, 1, 1) = 0;
    return Str8(base, got);
}

isize OS_ReadSome(i32 fd, void *buf, usize cap) {
    for (;;) {
        isize n = sys_read(fd, buf, Min(cap, (usize)1 << 30));
        if (n < 0 && errno == EINTR)
            continue;
        return n;
    }
}

b32 OS_ProcAsk(OS_Proc *proc, Arena *arena, String8 input, String8 end, String8 *answer) {
    *answer = Str8(0, 0);
    if (!proc->pid)
        return b_false;
    usize sent = 0;
    while (sent < input.size) {
        isize n = sys_write(proc->in, input.str + sent, Min(input.size - sent, (usize)1 << 30));
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return b_false;
        sent += (usize)n;
    }
    u8 *base = (u8 *)ArenaPushAligned(arena, 0, 1);
    usize got = 0;
    for (;;) {
        isize n = read_onto(arena, proc->out);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return b_false;
        got += (usize)n;
        /* the last line is `end` alone */
        if (got >= end.size + 1 && base[got - 1] == '\n' && MemMatch(base + got - 1 - end.size, end.str, end.size) &&
            (got == end.size + 1 || base[got - 2 - end.size] == '\n')) {
            *answer = Str8(base, got - 1 - end.size);
            return b_true;
        }
    }
}

/* ---- where things are kept ---- */

internal u8 g_user_dir[3][1024];
internal usize g_user_dir_len[3];

void OS_SetUserDir(OS_DirKind kind, String8 path) {
    if ((u32)kind > 2 || path.size >= sizeof(g_user_dir[0]))
        return;
    /* ~ is the home directory, as it would be in a shell */
    usize n = 0;
    if (path.size && path.str[0] == '~' && (path.size == 1 || path.str[1] == '/' || OS_IS_SEP(path.str[1]))) {
        String8 home = OS_Env("HOME");
        if (home.size + path.size < sizeof(g_user_dir[0])) {
            MemCopy(g_user_dir[kind], home.str, home.size);
            n = home.size;
            path = Str8Skip(path, 1);
        }
    }
    MemCopy(g_user_dir[kind] + n, path.str, path.size);
    g_user_dir_len[kind] = n + path.size;
    for (usize i = 0; i < g_user_dir_len[kind]; i++)
        if (OS_IS_SEP(g_user_dir[kind][i]))
            g_user_dir[kind][i] = '/';
}

/* the directory the user chose (a setting), else the one $XDG_..._HOME names; empty if neither */
internal String8 user_dir_chosen(Arena *arena, OS_DirKind kind) {
    if ((u32)kind <= 2 && g_user_dir_len[kind] && OS_IsAbsolute(Str8(g_user_dir[kind], g_user_dir_len[kind])))
        return Str8Copy(arena, Str8(g_user_dir[kind], g_user_dir_len[kind]));
    String8 set = OS_Env(kind == OS_Dir_Cache   ? "XDG_CACHE_HOME"
                         : kind == OS_Dir_State ? "XDG_STATE_HOME"
                                                : "XDG_CONFIG_HOME");
    return OS_IsAbsolute(set) ? Str8Copy(arena, set) : Str8(0, 0);
}

/* ---- watching ---- */

/* Is a change to `name` (in a directory named .git, or not) a change to the
 * project? Not a name starting with a dot (an editor's swap file), nor
 * "4913" (vim checks it can write a directory by making it); in .git only
 * index and HEAD are. */
internal b32 change_counts(b32 in_git, String8 name) {
    if (in_git)
        return Str8Match(name, Str8Lit("index")) || Str8Match(name, Str8Lit("HEAD"));
    return !(name.size && name.str[0] == '.') && !Str8Match(name, Str8Lit("4913"));
}

/* the directories asked to be watched, sorted, so a change's directory is found among them quickly */
internal int cmp_dir(void const *a, void const *b, void *ctx) {
    (void)ctx;
    return Str8Cmp(*(String8 const *)a, *(String8 const *)b);
}
internal void dirs_sort(String8 *dirs, u32 count) {
    Sort(dirs, count, sizeof(String8), cmp_dir, 0);
}

internal b32 dirs_have(String8 const *dirs, u32 count, String8 dir) {
    u32 lo = 0, hi = count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        int c = Str8Cmp(dirs[mid], dir);
        if (c == 0)
            return b_true;
        if (c < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return b_false;
}
