/* The user's programs that run now: see heap_running.h */

#define _GNU_SOURCE
#include "heap_running.h"

#include "heap.h"
#include "heap_rt.h"

#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define NAME_MOST   60
#define FOLDER_MOST 24
#define PARENTS     64 /* a program further down than this isn't looked at */
#define ALIKE_MOST  3  /* of one file, run in one folder: a browser has dozens */

typedef struct {
    i32 pid;
    BootTicks started;
    String8 file, in; /* what it runs, and where */
    u64 bytes;        /* in memory, and shared with no file or other program */
    b32 built;        /* the user may write where its file is */
    b32 taken;
} Candidate;

/* where a link of /proc leads; empty: it may not be asked, or (a kernel's thread) there is none */
internal String8 link_of(Arena *arena, i32 pid, char const *name) {
    usize room = KB(4);
    u8 *is = PushArrayNoZero(arena, u8, room);
    ssize_t n = readlink(Str8CStr(arena, Str8F(arena, "/proc/%d/%s", pid, name)), (char *)is, room);
    String8 path = Str8(is, n > 0 ? (usize)n : 0), gone = Str8Lit(" (deleted)");
    /* (built again since it was started) */
    return path.size > gone.size && Str8Match(Str8Skip(path, path.size - gone.size), gone)
               ? Str8Prefix(path, path.size - gone.size)
               : path;
}

/* every letter can be seen, and none turns the writing: no control characters, and none of U+00AD, 061C, 200B-200F, 2028-202E, 2060-206F,
 * FEFF. Bytes that are no UTF-8 can't be seen either */
internal b32 is_plain(String8 s) {
    for (usize i = 0; i < s.size;) {
        u32 c = s.str[i++], more = c < 0x80                ? 0
                                   : c >= 0xc2 && c < 0xe0 ? 1
                                   : c >= 0xe0 && c < 0xf0 ? 2
                                   : c >= 0xf0 && c < 0xf5 ? 3
                                                           : 4;
        if (more == 4 || i + more > s.size)
            return b_false;
        c = more ? c & (0x3f >> more) : c;
        for (; more; more--, i++) {
            if ((s.str[i] & 0xc0) != 0x80)
                return b_false;
            c = c << 6 | (s.str[i] & 0x3f);
        }
        if (c < 0x20 || (c >= 0x7f && c < 0xa0) || c == 0xad || c == 0x61c || (c >= 0x200b && c <= 0x200f) ||
            (c >= 0x2028 && c <= 0x202e) || (c >= 0x2060 && c <= 0x206f) || c == 0xfeff)
            return b_false;
    }
    return b_true;
}

/* the memory that no file and no other program has a share in */
internal u64 own_bytes(Arena *arena, i32 pid) {
    /* SIZE RESIDENT SHARED ..., in pages */
    String8 line = Proc_FileText(arena, Str8F(arena, "/proc/%d/statm", pid));
    Str8Eat(&line, ' ');
    u64 resident = Str8ToU64(Str8Eat(&line, ' '), 10), shared = Str8ToU64(Str8Eat(&line, ' '), 10);
    return (resident - Min(shared, resident)) * (u64)sysconf(_SC_PAGESIZE);
}

/* it is a heappopotamus, or one has started it: it is on a map already, or serves one */
internal b32 is_taken(Arena *arena, i32 pid) {
    for (u32 up = 0; pid > 1; up++) {
        ProcStat st;
        if (up == PARENTS || Str8Match(Str8PathBase(link_of(arena, pid, "exe")), Str8Lit("heappopotamus")) ||
            !Proc_StatRead(Str8CStr(arena, Str8F(arena, "%d", pid)), &st))
            return b_true;
        pid = st.parent;
    }
    return b_false;
}

internal b32 runs_this(Arena *arena, i32 pid) {
    i32 at = getpid();
    ProcStat st;
    for (u32 up = 0; up < PARENTS && at > 1 && at != pid; up++)
        at = Proc_StatRead(Str8CStr(arena, Str8F(arena, "%d", at)), &st) ? st.parent : 0;
    return at == pid;
}

internal b32 candidate_read(Arena *arena, i32 pid, Candidate *out) {
    struct stat its;
    /* (one that may not be looked into, as what keeps keys, is root's here) */
    if (stat(Str8CStr(arena, Str8F(arena, "/proc/%d", pid)), &its) != 0 || its.st_uid != getuid())
        return b_false;
    ProcStat st;
    String8 file = link_of(arena, pid, "exe"), name = Str8PathBase(file);
    if (!name.size || name.str[0] == '-' || !is_plain(name) ||
        !Proc_StatRead(Str8CStr(arena, Str8F(arena, "%d", pid)), &st) || st.state == 'Z' || runs_this(arena, pid) ||
        is_taken(arena, pid))
        return b_false;
    *out = (Candidate){ .pid = pid, .started = st.started, .file = file, .in = link_of(arena, pid, "cwd") };
    out->bytes = own_bytes(arena, pid);
    out->built = access(Str8CStr(arena, Str8PathDir(file)), W_OK) == 0;
    return b_true;
}

/* how long: 40 s, 5 min, 3 h, 12 days */
internal String8 since_text(Arena *arena, BootTicks started) {
    struct timespec now;
    clock_gettime(CLOCK_BOOTTIME, &now);
    u64 began = started / (u64)sysconf(_SC_CLK_TCK), s = (u64)now.tv_sec - Min(began, (u64)now.tv_sec);
    u64 minutes = s / 60, hours = minutes / 60;
    if (hours >= 48)
        return Str8F(arena, "%llu days", (unsigned long long)(hours / 24));
    return hours     ? Str8F(arena, "%llu h", (unsigned long long)hours)
           : minutes ? Str8F(arena, "%llu min", (unsigned long long)minutes)
                     : Str8F(arena, "%llu s", (unsigned long long)s);
}

internal RunningProgram program_of(Arena *arena, Candidate const *c, String8 home) {
    /* (the home itself and the root say nothing) */
    String8 folder = Str8Match(c->in, home) ? Str8(0, 0) : Str8PathBase(c->in), in = Str8(0, 0);
    if (folder.size && is_plain(folder)) {
        String8 cut = Str8PrefixUtf8(folder, FOLDER_MOST);
        in = Str8F(arena, "in %.*s%s, ", Str8Expand(cut), cut.size < folder.size ? "…" : "");
    }
    return (RunningProgram){ .name = Str8PrefixUtf8(Str8PathBase(c->file), NAME_MOST),
                             .says = Str8F(arena, "%.*sruns for %.*s, %.*s", Str8Expand(in),
                                           Str8Expand(since_text(arena, c->started)),
                                           Str8Expand(Rt_SizeText(arena, c->bytes))),
                             .pid = c->pid,
                             .started = c->started };
}

internal b32 is_before(Candidate const *a, Candidate const *b) {
    return a->built != b->built ? a->built : a->bytes > b->bytes;
}

u32 Running_List(Arena *arena, u32 most, RunningProgram *out) {
    String8 home = OS_RealPath(arena, OS_Env("HOME"));
    OS_DirEntries all = OS_DirListKinds(arena, Str8Lit("/proc"));
    Candidate *some = PushArrayNoZero(arena, Candidate, all.count + 1);
    u32 n = 0, count = 0;
    for (u32 i = 0; i < all.count; i++)
        if (all.names[i].str[0] >= '1' && all.names[i].str[0] <= '9')
            n += candidate_read(arena, (i32)Str8ToU64(all.names[i], 10), &some[n]);
    while (count < most) {
        Candidate *best = 0;
        for (u32 i = 0; i < n; i++)
            if (!some[i].taken && (!best || is_before(&some[i], best)))
                best = &some[i];
        if (!best)
            break;
        u32 alike = 0;
        for (u32 i = 0; i < n; i++)
            alike += some[i].taken && Str8Match(some[i].file, best->file) && Str8Match(some[i].in, best->in);
        best->taken = b_true;
        if (alike < ALIKE_MOST)
            out[count++] = program_of(arena, best, home);
    }
    return count;
}
