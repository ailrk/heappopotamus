/* From the map into gdb: see heap_gdb.h */

#define _GNU_SOURCE
#include "heap_gdb.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/capability.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "heap_gdb_gdb.h" /* dist/: heap_gdb.gdb (just bpf) */

#define LET_IN_MS 5000 /* so long a program may take to its next malloc or free */
#define STEP_MS   5
#define CALM      4 /* so many steps in a row nobody is to hold it, before gdb is started */

internal void wait_ms(u32 ms) {
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000 };
    nanosleep(&ts, 0);
}

/* ---- for who serves the map ---- */

/* The stop that the program was left with is taken away, by one of those who might. (It is said after it is sent: who finds nothing here
 * and goes leaves it to Gdb_Inside) */
internal void stop_take(TapRing *r, i32 pid) {
    if (__atomic_exchange_n(&r->left, 0, __ATOMIC_ACQ_REL))
        kill(pid, SIGCONT);
}

/* (a file of /proc says that it is empty: read until its end) */
internal String8 proc_text(Arena *arena, String8 path) {
    int fd = open(Str8CStr(arena, path), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return Str8(0, 0);
    String8 text = OS_ReadAll(arena, fd);
    close(fd);
    return text;
}

internal String8 status_field(String8 status, String8 name) {
    usize at = Str8FindSubstr(status, name);
    if (at == STR8_NOT_FOUND)
        return Str8(0, 0);
    String8 rest = Str8Skip(status, at + name.size);
    return Str8Trim(Str8Eat(&rest, '\n'));
}

typedef struct {
    u32 threads, traced; /* those that have ended don't count */
    i32 tracer;          /* who has one of them */
} Threads;

internal Threads threads_of(i32 pid) {
    Threads all = { 0 };
    ArenaTemp t = ScratchGet(0, 0);
    OS_DirEntries tasks = OS_DirListKinds(t.arena, Str8F(t.arena, "/proc/%d/task", pid));
    for (u32 i = 0; i < tasks.count; i++) {
        String8 status =
            proc_text(t.arena, Str8F(t.arena, "/proc/%d/task/%.*s/status", pid, Str8Expand(tasks.names[i])));
        String8 state = status_field(status, Str8Lit("\nState:"));
        if (!state.size || state.str[0] == 'Z' || state.str[0] == 'X')
            continue;
        i32 tracer = (i32)Str8ToU64(status_field(status, Str8Lit("\nTracerPid:")), 10);
        all.threads++;
        all.traced += tracer != 0;
        all.tracer = tracer ? tracer : all.tracer;
    }
    ScratchRelease(t);
    return all;
}

i32 Gdb_Inside(Proc *p) {
    TapRing *r = Proc_Ring(p);
    if (!r)
        return 0;
    i32 inside = (i32)__atomic_load_n(&r->inside, __ATOMIC_ACQUIRE);
    i32 who = inside ? inside : (i32)__atomic_load_n(&r->wants_in, __ATOMIC_ACQUIRE);
    if (who && (kill(who, 0) == 0 || errno != ESRCH))
        return inside;
    if ((!who && !__atomic_load_n(&r->left, __ATOMIC_ACQUIRE)) || !Proc_Alive(p))
        return 0;
    /* The command has gone, killed or before the stop came. gdb may have outlived it. (A thread of our own holds it at times, too) */
    i32 tracer = threads_of(Proc_Pid(p)).tracer;
    if (tracer && tracer != getpid() && syscall(SYS_tgkill, getpid(), tracer, 0) != 0)
        return tracer;
    if (who)
        Tap_Gone(r, (u32)who);
    if (!__atomic_load_n(&r->wants_in, __ATOMIC_ACQUIRE))
        stop_take(r, Proc_Pid(p));
    return 0;
}

internal b32 next_wanted(void *of) {
    return Tap_Wanted(of);
}

internal b32 next_let_in(void *of) {
    TapRing *r = of;
    u32 said = __atomic_load_n(&r->let_in, __ATOMIC_ACQUIRE);
    return said && (said == TAP_REFUSED || said == __atomic_load_n(&r->wants_in, __ATOMIC_ACQUIRE));
}

internal void next_left(void *of) {
    TapRing *r = of;
    __atomic_store_n(&r->left, 1, __ATOMIC_RELEASE);
}

HaltNext Gdb_Next(Proc *p, i32 tid) {
    TapRing *r = Proc_Ring(p);
    return r ? (HaltNext){ next_wanted, next_let_in, next_left, r, tid } : (HaltNext){ 0 };
}

void Gdb_Speaks(Proc *p, u64 addr, String8 type) {
    TapRing *r = Proc_Ring(p);
    if (!r)
        return;
    TapBlock *b = &r->block;
    __atomic_store_n(&b->addr, 0, __ATOMIC_SEQ_CST);
    b32 fits = type.size < sizeof(b->type); /* (a part of a name is another's) */
    MemZero(b->type, sizeof(b->type));
    if (fits)
        MemCopy(b->type, type.str, type.size);
    __atomic_store_n(&b->addr, addr, __ATOMIC_SEQ_CST);
}

/* heappopotamus as the user's shell knows it: by its name, if that leads to this very file */
internal String8 own_name(Arena *arena) {
    String8 name = Str8Lit("heappopotamus"), exe = OS_ExePath(arena), found = OS_FindProgram(arena, name);
    struct stat a, b;
    if (found.size && stat(Str8CStr(arena, found), &a) == 0 && stat(Str8CStr(arena, exe), &b) == 0 &&
        a.st_dev == b.st_dev && a.st_ino == b.st_ino)
        return name;
    b32 plain = b_true;
    for (usize i = 0; i < exe.size && plain; i++) {
        u8 c = exe.str[i];
        plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || strchr("/._-+", c);
    }
    if (plain)
        return exe;
    Out o = OutMake();
    OutStr(&o, Str8Lit("'"));
    for (usize i = 0; i < exe.size; i++)
        OutStr(&o, exe.str[i] == '\'' ? Str8Lit("'\\''") : Str8(&exe.str[i], 1));
    OutStr(&o, Str8Lit("'"));
    String8 quoted = Str8Copy(arena, OutString(&o));
    OutRelease(&o);
    return quoted;
}

String8 Gdb_Command(Arena *arena, Proc *p, u64 addr) {
    if (!Proc_Ring(p))
        return Str8(0, 0);
    String8 command = Str8F(arena, "%.*s gdb %d", Str8Expand(own_name(arena)), Proc_Pid(p));
    return addr ? Str8F(arena, "%.*s 0x%llx", Str8Expand(command), (unsigned long long)addr) : command;
}

/* ---- the command ---- */

/* the program's ring: its tap keeps it open. 0: it has none, or it isn't ours to read (*exists says whether there is such a program) */
internal TapRing *ring_of(Arena *arena, i32 pid, b32 *exists) {
    String8 dir = Str8F(arena, "/proc/%d/fd", pid);
    *exists = threads_of(pid).threads > 0;
    OS_DirEntries fds = OS_DirListKinds(arena, dir);
    for (u32 i = 0; i < fds.count; i++) {
        char *path = Str8CStr(arena, Str8F(arena, "%.*s/%.*s", Str8Expand(dir), Str8Expand(fds.names[i]))), name[64];
        ssize_t n = readlink(path, name, sizeof(name));
        if (n <= 0 || !Str8HasPrefix(Str8((u8 *)name, (usize)n), Str8Lit("/memfd:heappopotamus-ring")))
            continue;
        int fd = open(path, O_RDWR | O_CLOEXEC);
        struct stat st;
        TapRing head;
        void *mem = MAP_FAILED;
        if (fd >= 0 && fstat(fd, &st) == 0 && pread(fd, &head, sizeof(head), 0) == (ssize_t)sizeof(head) &&
            head.magic == TAP_MAGIC && head.version == TAP_VERSION && head.pid == (u32)pid && head.cap &&
            !(head.cap & (head.cap - 1)) && head.cap <= (u64)st.st_size / sizeof(TapEvent) &&
            TAP_RING_BYTES(head.cap) <= (u64)st.st_size)
            mem = mmap(0, TAP_RING_BYTES(head.cap), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (fd >= 0)
            close(fd);
        if (mem != MAP_FAILED)
            return mem;
    }
    return 0;
}

/* May gdb attach to any program of the user's, without being let in? (What counts is what a program we start has: the rights that
 * `just caps` gives are this file's, and stay with it) */
internal b32 may_attach(Arena *arena, u32 *scope) {
    *scope = (u32)Str8ToU64(Str8Trim(proc_text(arena, Str8Lit("/proc/sys/kernel/yama/ptrace_scope"))), 10);
    String8 hands_on = geteuid() == 0 ? Str8Lit("\nCapBnd:") : Str8Lit("\nCapAmb:");
    u64 caps = Str8ToU64(status_field(proc_text(arena, Str8Lit("/proc/self/status")), hands_on), 16);
    return !*scope || (*scope < 3 && (caps >> CAP_SYS_PTRACE & 1));
}

/* what gdb does first, as a file that is nowhere (a memfd); -1: it does without */
internal int script_open(void) {
    int fd = memfd_create("heappopotamus-gdb", 0);
    if (fd >= 0 && write(fd, heap_gdb_gdb, heap_gdb_gdb_len) != (ssize_t)heap_gdb_gdb_len) {
        close(fd);
        return -1;
    }
    return fd;
}

/* It wants in, until it may and nobody holds the program. false, with *why: it can't */
internal b32 let_in(Arena *arena, TapRing *r, i32 pid, b32 may, String8 *why) {
    u32 me = (u32)getpid(), nobody = 0;
    u32 other = __atomic_load_n(&r->wants_in, __ATOMIC_ACQUIRE);
    if (other && kill((pid_t)other, 0) != 0 && errno == ESRCH) /* (left behind) */
        Tap_Gone(r, other);
    if (!__atomic_compare_exchange_n(&r->wants_in, &nobody, me, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        *why = Str8F(arena, "another gdb has it already (heappopotamus gdb, pid %u)", nobody);
        return b_false;
    }
    u64 until = OS_NowMs() + LET_IN_MS;
    u32 calm = 0;
    Threads all = { 0 };
    u32 said = 0;
    while (OS_NowMs() < until) {
        all = threads_of(pid);
        said = __atomic_load_n(&r->let_in, __ATOMIC_ACQUIRE);
        if (!all.threads) {
            *why = Str8Lit("the program has ended");
            break;
        }
        if (said == TAP_REFUSED && !may) {
            *why = Str8Lit("the system doesn't let the program say who may attach to it. As root (sudo) it works");
            break;
        }
        calm = (may || said == me) && !all.traced ? calm + 1 : 0;
        if (calm == CALM)
            return b_true;
        wait_ms(STEP_MS);
    }
    Tap_Gone(r, me);
    stop_take(r, pid);
    if (why->size)
        return b_false;
    if (all.traced && (may || said == me))
        *why = Str8F(arena, "%.*s (pid %d) holds it already",
                     Str8Expand(Str8Trim(proc_text(arena, Str8F(arena, "/proc/%d/comm", all.tracer)))), all.tracer);
    else
        *why = Str8F(arena,
                     "it hasn't allocated or freed anything for %u s, and only then can it let gdb in. Try again "
                     "when it does, or as root (sudo)",
                     LET_IN_MS / 1000);
    return b_false;
}

/* gdb runs, in this terminal, and has the program as soon as it has every thread of it: then whoever stood for it goes on. Its status */
internal int gdb_runs(TapRing *r, i32 pid, char *gdb, char *const *args) {
    /* (what is typed is for gdb: Ctrl-C reaches us, too. And if the terminal is closed there is still something to do after it) */
    signal(SIGINT, SIG_IGN);
    signal(SIGQUIT, SIG_IGN);
    signal(SIGHUP, SIG_IGN);
    signal(SIGTERM, SIG_IGN);
    pid_t child = fork();
    if (child == 0) {
        signal(SIGINT, SIG_DFL);
        signal(SIGQUIT, SIG_DFL);
        signal(SIGHUP, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        execv(gdb, args);
        _exit(127);
    }
    int status = 127 << 8;
    if (child < 0)
        return status;
    b32 inside = b_false;
    while (!inside && waitpid(child, &status, WNOHANG) == 0) {
        Threads all = threads_of(pid);
        inside = all.threads && all.traced == all.threads;
        if (!inside)
            wait_ms(STEP_MS);
    }
    if (inside) {
        __atomic_store_n(&r->inside, (u32)getpid(), __ATOMIC_RELEASE);
        /* (halted, and not held by heappopotamus: the word that it goes on would come only with the window's next Space) */
        __atomic_store_n(&r->halt, 0, __ATOMIC_RELEASE);
        while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
        }
    }
    return status;
}

int Gdb_Run(String8 pid_text, String8 address) {
    Arena *arena = ArenaAlloc(MB(16));
    i32 pid = (i32)Str8ToU64(pid_text, 10);
    u64 addr = Str8HasPrefix(address, Str8Lit("0x")) ? Str8ToU64(Str8Skip(address, 2), 16) : 0;
    if (pid <= 0 || (address.size && !addr)) {
        OS_EPrintF("usage: heappopotamus gdb PID [0xADDRESS]\n");
        return 2;
    }
    String8 gdb = OS_FindProgram(arena, Str8Lit("gdb"));
    if (!gdb.size) {
        OS_EPrintF("heappopotamus: there is no gdb in your PATH\n");
        return 1;
    }
    b32 exists;
    TapRing *r = ring_of(arena, pid, &exists);
    if (!r) {
        OS_EPrintF(
            exists
                ? "heappopotamus: %d isn't a program that you opened with this heappopotamus, or it isn't yours. For "
                  "others there is gdb itself: gdb -p %d\n"
                : "heappopotamus: there is no program %d\n",
            pid, pid);
        return 1;
    }
    u32 scope;
    b32 may = may_attach(arena, &scope);
    if (!may && scope > 1) {
        OS_EPrintF("heappopotamus: this system lets nobody but root attach to a program "
                   "(/proc/sys/kernel/yama/ptrace_scope is %u)\n",
                   scope);
        return 1;
    }

    /* what it is halted at, before it is let go of */
    u32 tid = 0;
    if (__atomic_load_n(&r->halt, __ATOMIC_ACQUIRE)) {
        u64 at = __atomic_load_n(&r->halt_at, __ATOMIC_ACQUIRE);
        tid = __atomic_load_n(&r->halt_tid, __ATOMIC_ACQUIRE);
        if (!addr && at)
            addr = r->ev[(at - 1) & (r->cap - 1)].addr;
    }
    char type[sizeof(r->block.type)] = { 0 };
    if (addr && __atomic_load_n(&r->block.addr, __ATOMIC_ACQUIRE) == addr)
        MemCopy(type, r->block.type, sizeof(type) - 1);

    String8 why = Str8(0, 0);
    if (!let_in(arena, r, pid, may, &why)) {
        OS_EPrintF("heappopotamus: gdb can't have it: %.*s\n", Str8Expand(why));
        return 1;
    }
    b32 stopped = __atomic_load_n(&r->left, __ATOMIC_ACQUIRE) != 0;
    /* (its type is a name out of the program: it goes to gdb as a value, and never as a part of a command) */
    setenv("HEAPPOPOTAMUS_THREAD", (char *)Str8F(arena, "%u", tid).str, 1);
    setenv("HEAPPOPOTAMUS_BLOCK", (char *)Str8F(arena, "%llx", (unsigned long long)addr).str, 1);
    setenv("HEAPPOPOTAMUS_TYPE", type, 1);
    char *args[16] = { "gdb", "-q", "-p", Str8CStr(arena, Str8F(arena, "%d", pid)) };
    u32 n = 4;
    if (stopped) { /* (the stop that it was left with isn't one to be told of, nor to be met) */
        args[n++] = "-ex";
        args[n++] = "handle SIGSTOP nostop noprint nopass";
    }
    if (addr) {
        args[n++] = "-ex";
        args[n++] =
            Str8CStr(arena, Str8F(arena, "with language c -- set $block = (void *) 0x%llx", (unsigned long long)addr));
    }
    int script = script_open();
    if (script >= 0) {
        args[n++] = "-x";
        args[n++] = Str8CStr(arena, Str8F(arena, "/proc/self/fd/%d", script));
    }
    int status = gdb_runs(r, pid, Str8CStr(arena, gdb), args);
    Tap_Gone(r, (u32)getpid());
    stop_take(r, pid);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}
