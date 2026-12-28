/*
 * The program: started with the tap, and read from outside. Linux only:
 * memfd for the ring, /proc for the mappings, process_vm_readv for the
 * memory. heappopotamus starts the program itself, so it is the program's
 * parent and may read it under any ptrace_scope below 2.
 */

#define _GNU_SOURCE
#include "arch.h"
#include "heap.h"
#include "heap_elf.h"
#include "heap_unwind.h"

#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/personality.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/xattr.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* a file's functions, from its symbol table */
typedef struct {
    u64 addr, size;
    String8 name;
} Sym;
typedef struct {
    u64 vaddr, offset, filesz, memsz;
} Load;
typedef struct Module Module;
struct Module {
    Module *next;
    String8 path, base;
    Sym *syms; /* its functions, by address */
    u32 sym_count;
    Sym *objs; /* its variables, by address */
    u32 obj_count;
    u32 *by_name; /* both by name: index + 1 (objs after syms), open addressing; made when first asked */
    u32 by_name_cap;
    b32 fixed; /* loaded where it says (not position-independent) */
    Load *loads;
    u32 load_count;
    UnwindTables *unwind; /* read when first asked for (Proc_Unwind) */
};

struct Proc {
    Arena *arena; /* the modules, the name */
    i32 pid;
    b32 dead;
    b32 attached; /* running before us: not ours to end */
    b32 paused;
    b32 stopped_before; /* it was stopped when Proc_Pause came: not ours to start again */
    u32 execs;          /* times it started another program in its place (exec): the same pid, another memory */
    int mem_fd;         /* /proc/PID/mem, opened once it runs: bound to its memory as it was then (0: not yet) */
    u64 mem_probe;      /* an address mapped then */
    u64 started_at;     /* started by us: when, in ticks since the boot */
    TapRing *ring;
    u64 ring_bytes;
    String8 name;
    String8 program; /* the file started, as found in PATH */
    Module *modules;
    int report_fd;         /* started without the tap, stopped before exec: says if exec failed, once it goes on */
    String8 sym_names[64]; /* symbols' addresses looked up (Proc_SymbolAddress), kept */
    u64 sym_addrs[64];
    u32 sym_count;
};

/* in a child, before its exec: every descriptor above stdin, stdout and stderr closed, but two it is to
 * keep. `end`: the highest there can be, plus one (asked before the fork: the child may not ask) */
internal void close_but(int keep, int keep_too, int end) {
    int lo = Min(keep, keep_too), hi = Max(keep, keep_too);
#if defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 34))
    b32 done = b_true;
    if (lo > 3)
        done = close_range(3, (unsigned)lo - 1, 0) == 0 && done;
    if (hi > lo + 1)
        done = close_range((unsigned)lo + 1, (unsigned)hi - 1, 0) == 0 && done;
    done = close_range((unsigned)hi + 1, ~0u, 0) == 0 && done;
    if (done)
        return; /* (a kernel too old for it: the loop) */
#endif
    for (int f = 3; f < end; f++)
        if (f != lo && f != hi)
            close(f);
}

/* ---- starting it ---- */

String8 Tap_Path(Arena *arena) {
    String8 env = OS_Env("HEAPPOPOTAMUS_TAP");
    if (env.size)
        return Str8Copy(arena, env);
    /* next to this program (dist/), else in ../lib (installed) */
    String8 dir = Str8PathDir(OS_ExePath(arena));
    String8 here = Str8PathJoin(arena, dir, Str8Lit("libheappopotamus.so"));
    if (OS_StatPath(here).kind == OS_Kind_File)
        return here;
    return Str8PathJoin(arena, Str8PathDir(dir), Str8Lit("lib/libheappopotamus.so"));
}

internal u32 proc_execs(Proc *p);
internal void ends_watched(void);

/* ---- ending it, and all that it started ----
 *
 * A script starts the program, and may be gone while the program runs on, in a session of its own even. So
 * heappopotamus asks to be the parent of whatever loses its own below it (PR_SET_CHILD_SUBREAPER), and ends
 * only children of its own: with each that goes, those it had started come up in its place, until none is
 * left. A child's pid is nobody else's until it is waited for, so no stranger is ever met. What is older than
 * the program was there before (whoever became heappopotamus by exec had started it), and is let be: only what
 * such a one starts later and leaves can't be told from the program's. What runs with more rights than ours
 * (sudo) can't be ended. All this is done in a signal's handler too: system calls
 * alone, nothing allocated */

/* the program started, if one is, and when (0: none) */
internal volatile sig_atomic_t g_started_pid;
internal u64 g_started_at;

#define END_ALL_MS 800 /* no longer than this: lopan sends SIGKILL OS_STOP_MS / 2 after its SIGTERM */

typedef struct {
    i32 parent;
    char state;
    u64 started; /* in ticks since the boot */
} ProcStat;

internal b32 stat_read(char const *pid, ProcStat *out) {
    char path[32] = "/proc/", text[1024];
    usize n = strlen(path);
    for (; *pid && n < sizeof(path) - 6; pid++)
        path[n++] = *pid;
    MemCopy(path + n, "/stat", 6);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return b_false;
    ssize_t got = read(fd, text, sizeof(text));
    close(fd);
    if (got <= 0)
        return b_false;
    /* PID (NAME) STATE PARENT ..., the 22nd when it began; a name may have spaces and brackets */
    String8 s = Str8((u8 *)text, (usize)got);
    usize end = Str8FindByteRev(s, ')');
    if (end == STR8_NOT_FOUND || end + 2 >= s.size)
        return b_false;
    s = Str8Skip(s, end + 2);
    MemZero(out, sizeof(*out));
    for (u32 field = 3; s.size && field <= 22; field++) {
        String8 word = Str8Eat(&s, ' ');
        if (field == 3 && word.size)
            out->state = (char)word.str[0];
        else if (field == 4)
            out->parent = (i32)Str8ToU64(word, 10);
        else if (field == 22)
            out->started = Str8ToU64(word, 10);
    }
    return b_true;
}

/* the children of ours that aren't older than `since`, each sent SIGKILL: how many there are, those that ended
 * and weren't waited for yet with them (theirs may have come up after they were looked for) */
internal u32 children_kill(u64 since) {
    struct entry { /* (as getdents64 has it) */
        u64 ino, off;
        unsigned short len;
        unsigned char type;
        char name[];
    };
    _Alignas(8) char some[4096];
    int dir = open("/proc", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir < 0)
        return 0;
    u32 count = 0;
    i32 self = getpid();
    long got;
    while ((got = syscall(SYS_getdents64, dir, some, sizeof(some))) > 0) {
        for (long at = 0; at < got;) {
            struct entry *e = (struct entry *)(void *)(some + at);
            at += e->len;
            ProcStat st;
            if (e->name[0] < '1' || e->name[0] > '9' || !stat_read(e->name, &st) || st.parent != self ||
                st.started < since)
                continue;
            i32 pid = (i32)Str8ToU64(Str8C(e->name), 10);
            count += st.state == 'Z' || kill(pid, SIGKILL) == 0;
        }
    }
    close(dir);
    return count;
}

internal u64 clock_ms(void) { /* (one a signal's handler may ask) */
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64)ts.tv_sec * 1000 + (u64)ts.tv_nsec / 1000000;
}

/* all that was started, ended and waited for. `whose`: __WNOTHREAD for this thread's children alone, as a helper's
 * are waited for by its own (heap_helper.c), and whoever is orphaned becomes the first thread's, where this runs;
 * 0 for every thread's, when heappopotamus itself ends: a signal may come to any of them */
internal void end_all(u64 since, int whose) {
    u64 until = clock_ms() + END_ALL_MS;
    while (children_kill(since) && clock_ms() < until) {
        while (waitpid(-1, 0, WNOHANG | whose) > 0) {
        }
        struct timespec ts = { 0, 1000000 };
        nanosleep(&ts, 0);
    }
}

Proc *Proc_Start(String8 *argv, u32 argc, String8 tap, String8 log, u64 ring_events, Arena *arena, String8 *error) {
    *error = Str8(0, 0);
    if (!argc) {
        *error = Str8Lit("no program to start");
        return 0;
    }
    b32 probed = !tap.size; /* no tap: eBPF's probes, put in while it waits before exec */
    if (!probed && OS_StatPath(tap).kind != OS_Kind_File) {
        *error = Str8F(arena, "the tap is not at %.*s (set HEAPPOPOTAMUS_TAP)", Str8Expand(tap));
        return 0;
    }
    u64 cap = 1;
    while (cap < ring_events)
        cap <<= 1;
    u64 bytes = TAP_RING_BYTES(cap);

    /* the ring: a memfd the program inherits (no close-on-exec) */
    int fd = probed ? memfd_create("heappopotamus-unused", MFD_CLOEXEC) : memfd_create("heappopotamus-ring", 0);
    if (fd < 0 || ftruncate(fd, (off_t)bytes) != 0) {
        *error = Str8F(arena, "no memory for the ring: %s", strerror(errno));
        if (fd >= 0)
            close(fd);
        return 0;
    }
    TapRing *ring = (TapRing *)mmap(0, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (ring == MAP_FAILED) {
        *error = Str8F(arena, "no memory for the ring: %s", strerror(errno));
        close(fd);
        return 0;
    }
    ring->magic = TAP_MAGIC;
    ring->version = TAP_VERSION;
    ring->cap = cap;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    ring->beat_ms = (u64)ts.tv_sec * 1000 + (u64)ts.tv_nsec / 1000000;

    ArenaTemp t = ScratchGet(&arena, 1);
    char **cargv = PushArray(t.arena, char *, argc + 1);
    for (u32 i = 0; i < argc; i++)
        cargv[i] = Str8CStr(t.arena, argv[i]);
    String8 old_preload = OS_Env("LD_PRELOAD");
    char *preload = Str8CStr(
        t.arena, old_preload.size ? Str8F(t.arena, "%.*s:%.*s", Str8Expand(tap), Str8Expand(old_preload)) : tap);
    /* (and whether it waits at its end to be looked at: said with the ring, so that the program has no variable of ours) */
    String8 hold = OS_Env("HEAPPOPOTAMUS_HOLD");
    char *fd_text = Str8CStr(t.arena, Str8F(t.arena, "%d,%d", fd, !hold.size || hold.str[0] == '1'));
    String8 aslr_env = OS_Env("HEAPPOPOTAMUS_ASLR");
    b32 aslr = aslr_env.size && aslr_env.str[0] == '1';
    char *log_c = log.size ? Str8CStr(t.arena, log) : "/dev/null";

    /* a pipe closed on exec: the child writes errno to it if exec fails */
    int report[2];
    if (pipe2(report, O_CLOEXEC) != 0) {
        *error = Str8Lit("no pipe");
        ScratchRelease(t);
        munmap(ring, bytes);
        close(fd);
        return 0;
    }
    /* a child we have already (see end_all) is older than the program by a tick at least, the measure of
     * /proc/PID/stat: `server & exec heappopotamus ...`, as zsh does with the last of a line, unasked */
    if (waitid(P_ALL, 0, &(siginfo_t){ 0 }, WEXITED | WNOHANG | WNOWAIT) == 0) {
        struct timespec tick = { 0, 1000000000 / Max(1, sysconf(_SC_CLK_TCK)) + 1000000 };
        nanosleep(&tick, 0);
    }
    pid_t parent = getpid();
    /* (see end_all. From here on what OS_Spawn starts would be ours too, and end with the map: nothing here calls it) */
    prctl(PR_SET_CHILD_SUBREAPER, 1);
    /* the highest descriptor there can be, plus one: asked here, as the child may not ask */
    long most = sysconf(_SC_OPEN_MAX);
    int fds_end = (int)Clamp(1024, most, 1 << 20);
    pid_t pid = fork();
    if (pid == 0) {
        /* it goes when heappopotamus goes, however that happens (lopan may kill it, not ask it to quit) */
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() != parent)
            _exit(127);
        close(report[0]);
        int in = open("/dev/null", O_RDONLY);
        int out = open(log_c, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (out < 0)
            out = open("/dev/null", O_WRONLY);
        dup2(in, 0);
        dup2(out, 1);
        dup2(out, 2);
        /* The program keeps nothing of ours but what it is meant to have: its three, the ring (the tap
         * maps it), and the pipe that says its exec failed (closed by the exec). Whatever else is open
         * here without close-on-exec (the two just opened; a file a library opened; a pipe to another
         * program, whose reader would wait for ever while this one has its other end) is closed */
        close_but(fd, report[1], fds_end);
        /* As from a terminal: no signal ignored, none held back. Both stay over an exec, and we ignore SIGPIPE, as whoever
         * started us may: a script's endless writer into `head` would never end */
        for (int sig = 1; sig < NSIG; sig++)
            signal(sig, SIG_DFL);
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, 0);
        if (!probed) {
            ring->meant = (u32)getpid();
            setenv("LD_PRELOAD", preload, 1);
            setenv("HEAPPOPOTAMUS_FD", fd_text, 1);
        }
        /* the same addresses every run, as gdb does it: a chunk keeps its id (pins, the place on the map) */
        if (!aslr)
            personality(ADDR_NO_RANDOMIZE);
        if (probed)
            raise(SIGSTOP); /* until the probes are in (Proc_Continue) */
        execvp(cargv[0], cargv);
        int e = errno;
        ssize_t w = write(report[1], &e, sizeof(e));
        Unused(w);
        _exit(127);
    }
    close(report[1]);
    close(fd);
    if (pid < 0) {
        close(report[0]);
        *error = Str8F(arena, "could not start it: %s", strerror(errno));
        ScratchRelease(t);
        munmap(ring, bytes);
        return 0;
    }
    if (probed) {
        int st = 0;
        if (waitpid(pid, &st, WUNTRACED) != pid || !WIFSTOPPED(st)) {
            close(report[0]);
            *error = Str8F(arena, "could not start %.*s", Str8Expand(argv[0]));
            ScratchRelease(t);
            munmap(ring, bytes);
            return 0;
        }
        munmap(ring, bytes);
        ring = 0;
    }
    int e = 0;
    ssize_t got = probed ? 0 : read(report[0], &e, sizeof(e));
    if (!probed)
        close(report[0]);
    if (got == (ssize_t)sizeof(e)) {
        waitpid(pid, 0, 0);
        *error = Str8F(arena, "could not run %.*s: %s", Str8Expand(argv[0]), strerror(e));
        ScratchRelease(t);
        munmap(ring, bytes);
        return 0;
    }
    ProcStat began = { 0 };
    stat_read(Str8CStr(t.arena, Str8F(t.arena, "%d", pid)), &began);
    ScratchRelease(t);
    g_started_at = began.started;
    g_started_pid = began.started ? pid : 0;
    ends_watched();

    Arena *pa = ArenaAlloc(GB(4));
    Proc *p = PushStruct(pa, Proc);
    p->arena = pa;
    p->pid = pid;
    p->started_at = began.started;
    p->ring = ring;
    p->ring_bytes = ring ? bytes : 0;
    p->report_fd = probed ? report[0] : -1;
    p->name = Str8Copy(pa, Str8PathBase(argv[0]));
    String8 found = Str8FindByte(argv[0], '/') == STR8_NOT_FOUND ? OS_FindProgram(arena, argv[0]) : argv[0];
    p->program = Str8Copy(pa, found.size ? found : argv[0]);
    proc_execs(p); /* (its memory noted now: a script that starts the program in its place does so at once) */
    return p;
}

internal String8 proc_file(Arena *arena, String8 path);

b32 Proc_Continue(Proc *p, String8 *error) {
    if (p->report_fd < 0)
        return b_true;
    kill(p->pid, SIGCONT);
    int e = 0;
    ssize_t got = read(p->report_fd, &e, sizeof(e));
    close(p->report_fd);
    p->report_fd = -1;
    if (got == (ssize_t)sizeof(e)) {
        waitpid(p->pid, 0, 0);
        p->dead = b_true;
        *error = Str8F(p->arena, "could not run %.*s: %s", Str8Expand(p->program), strerror(e));
        return b_false;
    }
    /* exec'd: wait until the C library is mapped (the loader has done its work), a second at most */
    for (u32 i = 0; i < 1000; i++) {
        ArenaTemp t = ScratchGet(0, 0);
        String8 maps = proc_file(t.arena, Str8F(t.arena, "/proc/%d/maps", p->pid));
        b32 ready = Str8FindSubstr(maps, Str8Lit("/libc.so")) != STR8_NOT_FOUND || i > 200;
        ScratchRelease(t);
        if (ready)
            break;
        struct timespec ts = { 0, 1000000 };
        nanosleep(&ts, 0);
    }
    return b_true;
}

internal Module *module_of(Proc *p, Mapping const *m);

/* a module's symbol (a function or variable) by its name as written: its address in the file, 0 if none */
internal u64 module_find(Arena *a, Module *mod, String8 name) {
    u32 total = mod->sym_count + mod->obj_count;
    if (!total)
        return 0;
    if (!mod->by_name) {
        u32 cap = 16;
        while (cap < total * 2)
            cap *= 2;
        mod->by_name = PushArray(a, u32, cap);
        mod->by_name_cap = cap;
        for (u32 i = 0; i < total; i++) {
            Sym *s = i < mod->sym_count ? &mod->syms[i] : &mod->objs[i - mod->sym_count];
            u32 k = (u32)Str8Hash(s->name) & (cap - 1);
            while (mod->by_name[k])
                k = (k + 1) & (cap - 1);
            mod->by_name[k] = i + 1;
        }
    }
    u32 mask = mod->by_name_cap - 1;
    for (u32 k = (u32)Str8Hash(name) & mask; mod->by_name[k]; k = (k + 1) & mask) {
        u32 i = mod->by_name[k] - 1;
        Sym *s = i < mod->sym_count ? &mod->syms[i] : &mod->objs[i - mod->sym_count];
        if (Str8Match(s->name, name))
            return s->addr;
    }
    return 0;
}

u64 Proc_SymbolAddress(Proc *p, String8 name) {
    for (u32 i = 0; i < p->sym_count; i++)
        if (Str8Match(p->sym_names[i], name))
            return p->sym_addrs[i];
    ArenaTemp t = ScratchGet(0, 0);
    Mappings maps = Proc_Maps(p, t.arena);
    u64 addr = 0;
    for (u32 i = 0; i < maps.count && !addr; i++) {
        Mapping *m = &maps.maps[i];
        /* each file once: at its mapping of offset 0, where it is loaded */
        if (m->offset || !m->path.size || m->path.str[0] != '/')
            continue;
        Module *mod = module_of(p, m);
        u64 v = module_find(p->arena, mod, name);
        if (v)
            addr = mod->fixed ? v : m->lo + v; /* a position-independent file: from where it is mapped */
    }
    ScratchRelease(t);
    if (p->sym_count < ArrayCount(p->sym_names)) {
        p->sym_names[p->sym_count] = Str8Copy(p->arena, name);
        p->sym_addrs[p->sym_count++] = addr;
    }
    return addr;
}

u32 Proc_SymbolsEnding(Proc *p, String8 suffix, u64 *out, u32 max) {
    ArenaTemp t = ScratchGet(0, 0);
    Mappings maps = Proc_Maps(p, t.arena);
    u32 n = 0;
    for (u32 i = 0; i < maps.count && n < max; i++) {
        Mapping *m = &maps.maps[i];
        if (m->offset || !m->path.size || m->path.str[0] != '/')
            continue;
        Module *mod = module_of(p, m);
        for (u32 k = 0; k < mod->obj_count && n < max; k++) {
            String8 name = mod->objs[k].name;
            if (name.size >= suffix.size && Str8Match(Str8Suffix(name, suffix.size), suffix))
                out[n++] = mod->fixed ? mod->objs[k].addr : m->lo + mod->objs[k].addr;
        }
    }
    ScratchRelease(t);
    return n;
}

u32 Proc_SymbolsStarting(Proc *p, String8 prefix, String8 *names, u64 *addrs, u32 max) {
    ArenaTemp t = ScratchGet(0, 0);
    Mappings maps = Proc_Maps(p, t.arena);
    u32 n = 0;
    for (u32 i = 0; i < maps.count && n < max; i++) {
        Mapping *m = &maps.maps[i];
        if (m->offset || !m->path.size || m->path.str[0] != '/')
            continue;
        Module *mod = module_of(p, m);
        for (u32 k = 0; k < mod->obj_count && n < max; k++) {
            String8 name = mod->objs[k].name;
            if (name.size >= prefix.size && Str8Match(Str8Prefix(name, prefix.size), prefix)) {
                names[n] = name; /* the module's: kept as long as the program is */
                addrs[n++] = mod->fixed ? mod->objs[k].addr : m->lo + mod->objs[k].addr;
            }
        }
    }
    ScratchRelease(t);
    return n;
}

String8 *Proc_MappedFiles(Proc *p, Arena *arena, u32 *count) {
    Mappings maps = Proc_Maps(p, arena);
    String8 *files = PushArrayNoZero(arena, String8, maps.count + 1);
    u32 n = 0;
    for (u32 i = 0; i < maps.count; i++) {
        String8 path = maps.maps[i].path;
        if (!path.size || path.str[0] != '/' || Str8FindSubstr(path, Str8Lit(" (deleted)")) != STR8_NOT_FOUND)
            continue;
        b32 seen = b_false;
        for (u32 k = 0; k < n && !seen; k++)
            seen = Str8Match(files[k], path);
        if (!seen)
            files[n++] = path;
    }
    *count = n;
    return files;
}

/* the files a program will have, before it runs: itself, and the libraries its loader would load
 * (asked of the loader: `LOADER --list PROGRAM` runs nothing of it) */
String8 *Proc_FilesOf(String8 program, Arena *arena, u32 *count) {
    String8 path = Str8FindByte(program, '/') == STR8_NOT_FOUND ? OS_FindProgram(arena, program) : program;
    String8 *files = PushArrayNoZero(arena, String8, 256);
    u32 n = 0;
    if (!path.size) {
        *count = 0;
        return files;
    }
    files[n++] = path;
    /* its loader: PT_INTERP */
    String8 file = OS_FileRead(arena, path);
    String8 interp = Str8(0, 0);
    if (file.size >= sizeof(Elf64_Ehdr) && MemMatch(file.str, ELFMAG, SELFMAG) && file.str[EI_CLASS] == ELFCLASS64) {
        Elf64_Ehdr eh;
        MemCopy(&eh, file.str, sizeof(eh));
        for (u32 i = 0; i < eh.e_phnum; i++) {
            Elf64_Phdr ph;
            if (eh.e_phoff + (u64)(i + 1) * sizeof(ph) > file.size)
                break;
            MemCopy(&ph, file.str + eh.e_phoff + (u64)i * sizeof(ph), sizeof(ph));
            if (ph.p_type == PT_INTERP && ph.p_offset + ph.p_filesz <= file.size && ph.p_filesz > 1)
                interp = Str8Copy(arena, Str8(file.str + ph.p_offset, ph.p_filesz - 1));
        }
    }
    if (interp.size) {
        String8 argv[3] = { interp, Str8Lit("--list"), path };
        i32 code = 0;
        String8 out = OS_RunCapture(arena, argv, 3, &code);
        /*   libm.so.6 => /nix/store/.../libm.so.6 (0x...)    or    /lib64/ld-linux-x86-64.so.2 (0x...) */
        while (out.size && n < 255) {
            String8 line = Str8Trim(Str8Eat(&out, '\n'));
            usize arrow = Str8FindSubstr(line, Str8Lit("=> "));
            String8 lib = arrow != STR8_NOT_FOUND ? Str8Skip(line, arrow + 3) : line;
            usize paren = Str8FindSubstr(lib, Str8Lit(" ("));
            if (paren != STR8_NOT_FOUND)
                lib = Str8Prefix(lib, paren);
            lib = Str8Trim(lib);
            if (lib.size && lib.str[0] == '/')
                files[n++] = lib;
        }
    }
    *count = n;
    return files;
}

/* the first line of a file of /proc (they say they are empty: read until the end) */
internal String8 proc_file(Arena *arena, String8 path) {
    int fd = open(Str8CStr(arena, path), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return Str8(0, 0);
    String8 text = OS_ReadAll(arena, fd);
    close(fd);
    return text;
}

i32 Proc_Child(Proc *p, Arena *arena, String8 *name) {
    String8 all = proc_file(arena, Str8F(arena, "/proc/%d/task/%d/children", p->pid, p->pid));
    i32 pid = (i32)Str8ToU64(Str8Eat(&all, ' '), 10);
    *name = pid ? Str8Trim(proc_file(arena, Str8F(arena, "/proc/%d/comm", pid))) : Str8(0, 0);
    return name->size ? pid : 0;
}

Proc *Proc_Attach(i32 pid, Arena *arena, String8 *error) {
    *error = Str8(0, 0);
    String8 comm = proc_file(arena, Str8F(arena, "/proc/%d/comm", pid));
    if (!comm.size) {
        *error = Str8F(arena, "there is no process %d", pid);
        return 0;
    }
    Arena *pa = ArenaAlloc(GB(4));
    Proc *p = PushStruct(pa, Proc);
    p->arena = pa;
    p->pid = pid;
    p->attached = b_true;
    p->report_fd = -1;
    p->name = Str8Copy(pa, Str8Trim(comm));
    return p;
}

void Proc_Stop(Proc *p) {
    if (!p)
        return;
    if (p->paused)
        Proc_Resume(p);
    if (!p->attached) {
        if (!p->dead) {
            kill(p->pid, SIGKILL);
            waitpid(p->pid, 0, 0);
        }
        if (p->started_at) /* (what it started, also if it is long gone itself) */
            end_all(p->started_at, __WNOTHREAD);
        if (g_started_pid == p->pid)
            g_started_pid = 0;
    }
    if (p->mem_fd > 0)
        close(p->mem_fd);
    if (p->ring)
        munmap(p->ring, p->ring_bytes);
    ArenaRelease(p->arena);
}

b32 Proc_Attached(Proc *p) {
    return p->attached;
}

u64 *Proc_StackPointers(Proc *p, Arena *arena, u32 *count) {
    OS_DirEntries tasks = OS_DirListKinds(arena, Str8F(arena, "/proc/%d/task", p->pid));
    u64 *sp = PushArrayNoZero(arena, u64, tasks.count + 1);
    u32 n = 0;
    for (u32 i = 0; i < tasks.count; i++) {
        /* NR ARG1..ARG6 SP PC, while it waits in a system call; "running" or "-1 SP PC" otherwise */
        String8 line =
            Str8Trim(proc_file(arena, Str8F(arena, "/proc/%d/task/%.*s/syscall", p->pid, Str8Expand(tasks.names[i]))));
        String8 f[9];
        u32 k = 0;
        while (line.size && k < 9) {
            f[k++] = Str8Eat(&line, ' ');
        }
        String8 at = k == 9 ? f[7] : k == 3 ? f[1] : Str8(0, 0);
        if (Str8HasPrefix(at, Str8Lit("0x")))
            sp[n++] = Str8ToU64(Str8Skip(at, 2), 16);
    }
    *count = n;
    return sp;
}

ProcThread *Proc_Threads(Proc *p, Arena *arena, u32 *count) {
    OS_DirEntries tasks = OS_DirListKinds(arena, Str8F(arena, "/proc/%d/task", p->pid));
    ProcThread *out = PushArray(arena, ProcThread, tasks.count + 1);
    u32 n = 0;
    for (u32 i = 0; i < tasks.count; i++) {
        ProcThread *t = &out[n];
        t->tid = (i32)Str8ToU64(tasks.names[i], 10);
        if (!t->tid)
            continue;
        t->name = Str8Trim(proc_file(arena, Str8F(arena, "/proc/%d/task/%d/comm", p->pid, t->tid)));
        /* NR ARG1..ARG6 SP PC, while it waits in a system call; "running" or "-1 SP PC" otherwise */
        String8 line = Str8Trim(proc_file(arena, Str8F(arena, "/proc/%d/task/%d/syscall", p->pid, t->tid)));
        String8 f[9];
        u32 k = 0;
        while (line.size && k < 9)
            f[k++] = Str8Eat(&line, ' ');
        String8 sp = k == 9 ? f[7] : k == 3 ? f[1] : Str8(0, 0), pc = k == 9 ? f[8] : k == 3 ? f[2] : Str8(0, 0);
        if (Str8HasPrefix(sp, Str8Lit("0x")))
            t->sp = Str8ToU64(Str8Skip(sp, 2), 16);
        if (Str8HasPrefix(pc, Str8Lit("0x")))
            t->pc = Str8ToU64(Str8Skip(pc, 2), 16);
        n++;
    }
    *count = n;
    return out;
}

/* the state letter of each of its threads: true when every one is stopped (T or t) */
internal b32 all_stopped(Proc *p) {
    ArenaTemp t = ScratchGet(0, 0);
    OS_DirEntries tasks = OS_DirListKinds(t.arena, Str8F(t.arena, "/proc/%d/task", p->pid));
    b32 all = tasks.count > 0;
    for (u32 i = 0; i < tasks.count && all; i++) {
        String8 stat =
            proc_file(t.arena, Str8F(t.arena, "/proc/%d/task/%.*s/stat", p->pid, Str8Expand(tasks.names[i])));
        /* pid (comm) S ...: the letter after the last ')' */
        usize close = Str8FindByteRev(stat, ')');
        char state = close != STR8_NOT_FOUND && close + 2 < stat.size ? (char)stat.str[close + 2] : '?';
        all = state == 'T' || state == 't' || state == 'Z' || state == 'X';
    }
    ScratchRelease(t);
    return all;
}

/* The program stopped by us, if one is (its pid; 0: none). A signal that ends heappopotamus while a
 * program stands still for it (lopan sends SIGTERM to a source it takes for hanging) would leave the
 * user's program stopped for good: it is started again first, then the signal does what it does. And what
 * was started here ends, with all that it started. SIGKILL cannot be met so */
internal volatile sig_atomic_t g_stopped_pid;

internal void let_go(int sig) {
    if (g_stopped_pid)
        kill((pid_t)g_stopped_pid, SIGCONT);
    if (g_started_pid)
        end_all(g_started_at, 0);
    signal(sig, SIG_DFL);
    raise(sig);
}

internal void ends_watched(void) {
    static b32 watched;
    if (watched)
        return;
    int ends[] = { SIGTERM, SIGINT, SIGHUP, SIGQUIT };
    for (u32 i = 0; i < ArrayCount(ends); i++) {
        struct sigaction was;
        /* (one ignored by whoever started us stays ignored) */
        if (sigaction(ends[i], 0, &was) == 0 && was.sa_handler == SIG_DFL)
            signal(ends[i], let_go);
    }
    watched = b_true;
}

b32 Proc_Pause(Proc *p) {
    if (p->dead || p->paused)
        return p->paused;
    /* stopped already, by its user (Ctrl-Z, a debugger's stop): it stays so when this is over */
    p->stopped_before = all_stopped(p);
    if (p->stopped_before) {
        p->paused = b_true;
        return b_true;
    }
    ends_watched();
    g_stopped_pid = p->pid; /* (before it is stopped: a signal between the two starts what runs anyway) */
    if (kill(p->pid, SIGSTOP) != 0) {
        g_stopped_pid = 0;
        return b_false;
    }
    p->paused = b_true;
    for (u32 i = 0; i < 200 && !all_stopped(p); i++) {
        struct timespec ts = { 0, 5 * 1000000 };
        nanosleep(&ts, 0);
    }
    /* a thread that has not stopped in a second: not stopped, and said so (it is let go again) */
    if (!all_stopped(p)) {
        Proc_Resume(p);
        return b_false;
    }
    return b_true;
}

/* The stops that are waiting for it (the user's Ctrl-Z, a SIGSTOP), sent while it stood still for us: of
 * the signals pending for the process (`ShdPnd` of /proc/PID/status), those that stop; a bit each */
internal u64 stops_pending(Proc *p) {
    ArenaTemp t = ScratchGet(0, 0);
    String8 status = proc_file(t.arena, Str8F(t.arena, "/proc/%d/status", p->pid));
    usize at = Str8FindSubstr(status, Str8Lit("ShdPnd:"));
    u64 pending = 0;
    if (at != STR8_NOT_FOUND) {
        String8 rest = Str8Skip(status, at + 7);
        pending = Str8ToU64(Str8Trim(Str8Prefix(rest, Min(rest.size, Str8FindByte(rest, '\n')))), 16);
    }
    ScratchRelease(t);
    return pending &
           ((1ull << (SIGSTOP - 1)) | (1ull << (SIGTSTP - 1)) | (1ull << (SIGTTIN - 1)) | (1ull << (SIGTTOU - 1)));
}

void Proc_Resume(Proc *p) {
    if (!p->paused)
        return;
    /* Our SIGCONT throws away every stop that waits, the user's with ours: a Ctrl-Z that came while it
     * stood still for us was lost. So those are sent again after it, and the program meets them itself,
     * as if we had not been there: it stops, or blocks it, or tidies its terminal first, as it would.
     * (Not left stopped instead: a stop it would not have obeyed held it in ours for good.) */
    if (!p->stopped_before) {
        u64 stops = stops_pending(p);
        kill(p->pid, SIGCONT);
        int again[] = { SIGSTOP, SIGTSTP, SIGTTIN, SIGTTOU };
        for (u32 i = 0; i < ArrayCount(again); i++)
            if (stops >> (again[i] - 1) & 1)
                kill(p->pid, again[i]);
        g_stopped_pid = 0;
    }
    p->paused = b_false;
}

i32 Proc_Pid(Proc *p) {
    return p->pid;
}
TapRing *Proc_Ring(Proc *p) {
    return p->ring;
}
String8 Proc_Name(Proc *p) {
    return p->name;
}

String8 Proc_Program(Proc *p) {
    return p->program;
}

/* The program started another in its place (exec): the pid is the same, the memory another's. What was
 * learned of the first (its chunks, a page's bytes, an undo) is true of nothing there, so whoever keeps
 * such things asks how many times it has happened (Proc_Execs) and drops them when the number moves.
 * The reading goes on, with the program that is there now: a script that starts a runtime in its place
 * (nix's python, dotnet, node) is how most are started.
 * How it is seen: a file of /proc/PID/mem stays with the memory it was opened on, and reads nothing
 * once that is gone */
internal u32 proc_execs(Proc *p) {
    if (p->dead || p->report_fd >= 0)
        return p->execs;
    u8 byte;
    /* (asked before its memory is: what is there after that is the memory of the one that counted) */
    u32 others = p->ring ? __atomic_load_n(&p->ring->others, __ATOMIC_ACQUIRE) : 0;
    b32 there = p->mem_fd > 0 && pread(p->mem_fd, &byte, 1, (off_t)p->mem_probe) != 0;
    if (there && others && !p->execs) {
        /* Its memory never went, and yet the tap says that it is in another program: that one was there already as its memory was
         * noted for the first time (a wrapper starts it within milliseconds) */
        p->execs++;
        p->modules = 0;
        p->sym_count = 0;
    }
    if (p->mem_fd > 0 && !there) {
        /* (its memory is gone: by an exec if it has another now. One that was killed or crashed has
         * none, and is no other program: it is gone, and told as that) */
        ArenaTemp t = ScratchGet(0, 0);
        b32 has_memory = proc_file(t.arena, Str8F(t.arena, "/proc/%d/maps", p->pid)).size > 0;
        ScratchRelease(t);
        if (!has_memory)
            return p->execs;
        close(p->mem_fd);
        p->mem_fd = 0;
        p->execs++;
        p->modules = 0; /* (its files and their symbols are the other program's) */
        p->sym_count = 0;
    }
    /* Its memory noted. The program may be another at any moment here (a wrapper starts it at once), and what is read of the
     * one must not be kept with the memory of the other: that was never seen to change. So the memory is opened first, and
     * after all that is asked it must still be there */
    for (u32 time = 0; !p->mem_fd && time < 8; time++) {
        ArenaTemp t = ScratchGet(0, 0);
        char path[64];
        snprintf(path, sizeof path, "/proc/%d/mem", p->pid);
        int fd = open(path, O_RDONLY | O_CLOEXEC), why = errno;
        String8 maps = proc_file(t.arena, Str8F(t.arena, "/proc/%d/maps", p->pid)),
                ring = Str8Lit("memfd:heappopotamus");
        u64 probe = Str8ToU64(Str8Prefix(maps, Min(maps.size, Str8FindByte(maps, '-'))), 16);
        /* It may be another by now, whose own memory was never noted. The tap says who it is in, once its ring is mapped
         * there: said, and no ring in this memory, it is another's. (Mapped between the two: asked once more) */
        b32 another = !p->execs && p->ring && __atomic_load_n(&p->ring->pid, __ATOMIC_ACQUIRE) &&
                      Str8FindSubstr(maps, ring) == STR8_NOT_FOUND;
        if (another) {
            maps = proc_file(t.arena, Str8F(t.arena, "/proc/%d/maps", p->pid));
            another = Str8FindSubstr(maps, ring) == STR8_NOT_FOUND;
        }
        b32 mapped = maps.size > 0, stays = fd >= 0 && mapped && pread(fd, &byte, 1, (off_t)probe) != 0;
        ScratchRelease(t);
        if (!stays) {
            /* (in the middle of an exec, or gone: asked again the next time) */
            if (fd >= 0)
                close(fd);
            else if (why == EACCES || why == EPERM)
                p->mem_fd = -1; /* not to be read at all */
            if (!mapped)
                break;
            continue;
        }
        p->mem_fd = fd;
        p->mem_probe = probe;
        if (another)
            p->execs++, p->modules = 0, p->sym_count = 0;
    }
    return p->execs;
}

TapState Proc_Tapped(Proc *p) {
    if (!p->ring || p->dead)
        return Tap_Absent;
    ArenaTemp t = ScratchGet(0, 0);
    String8 maps = proc_file(t.arena, Str8F(t.arena, "/proc/%d/maps", p->pid));
    /* (its loader maps the tap's file, then all libraries are made ready, one after another, then the tap maps the ring) */
    TapState is = Str8FindSubstr(maps, Str8Lit("memfd:heappopotamus")) != STR8_NOT_FOUND ? Tap_There
                  : Str8FindSubstr(maps, Str8Lit("/libheappopotamus")) != STR8_NOT_FOUND ? Tap_Coming
                                                                                         : Tap_Absent;
    ScratchRelease(t);
    return is;
}

u32 Proc_Execs(Proc *p) {
    return proc_execs(p);
}

u32 Proc_ExecsSeen(Proc *p) {
    return p->execs;
}

b32 Proc_Alive(Proc *p) {
    if (p->dead)
        return b_false;
    if (p->attached) {
        /* not our child: there while /proc has it, and it is not a zombie */
        ArenaTemp t = ScratchGet(0, 0);
        String8 stat = proc_file(t.arena, Str8F(t.arena, "/proc/%d/stat", p->pid));
        usize close = Str8FindByteRev(stat, ')');
        char state = close != STR8_NOT_FOUND && close + 2 < stat.size ? (char)stat.str[close + 2] : 'X';
        p->dead = state == 'Z' || state == 'X';
        ScratchRelease(t);
        return !p->dead;
    }
    /* (with those it started and left: they are ours to wait for, see end_all) */
    int status;
    pid_t r;
    while ((r = waitpid(-1, &status, WNOHANG | __WNOTHREAD)) > 0)
        if (r == p->pid && (WIFEXITED(status) || WIFSIGNALED(status)))
            p->dead = b_true;
    return !p->dead;
}

String8 Proc_TapTrouble(Proc *p, Arena *arena) {
    if (!p->ring || __atomic_load_n(&p->ring->pid, __ATOMIC_ACQUIRE))
        return Str8(0, 0);
    /* the loader ignores LD_PRELOAD in a program that runs with more rights than its user's */
    char *path = Str8CStr(arena, p->program);
    struct stat st;
    b32 setid = stat(path, &st) == 0 && (st.st_mode & (S_ISUID | S_ISGID));
    b32 caps = getxattr(path, "security.capability", 0, 0) > 0;
    if (setid || caps)
        return Str8F(arena,
                     "the tap did not load in %.*s: it is %s, and the loader ignores LD_PRELOAD in such programs. "
                     "Start a copy without that, or attach to it running (lopan PID --with heappopotamus)",
                     Str8Expand(p->name), caps ? "given capabilities (setcap)" : "setuid or setgid");
    /* (a C library that can't take the tap ends the program before its first line) */
    if (p->dead)
        return Str8F(
            arena,
            "%.*s has ended, and the tap had not loaded in it. If it runs without heappopotamus, its C library "
            "refused the tap: that has to be glibc, 2.17 or newer (Alpine's is musl). Or it is linked statically",
            Str8Expand(p->name));
    return Str8F(arena,
                 "the tap did not load in %.*s: it may be linked statically, or not use glibc's malloc in a shared "
                 "libc, which is what heappopotamus sees (attaching needs that too)",
                 Str8Expand(p->name));
}

b32 Proc_Held(Proc *p) {
    if (!p->ring)
        return b_false;
    return __atomic_load_n(&p->ring->held, __ATOMIC_ACQUIRE) != 0;
}

/* ---- its mappings ---- */

internal int map_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = ((Mapping const *)a)->lo, y = ((Mapping const *)b)->lo;
    return x < y ? -1 : x > y;
}

Mappings Proc_Maps(Proc *p, Arena *arena) {
    Mappings m = { 0 };
    if (p->dead)
        return m;
    /* /proc says its files are empty: read until the end, not by their size */
    String8 text = Str8(0, 0);
    int fd = open(Str8CStr(arena, Str8F(arena, "/proc/%d/maps", p->pid)), O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        text = OS_ReadAll(arena, fd);
        close(fd);
    }
    u32 lines = 0;
    for (usize i = 0; i < text.size; i++)
        lines += text.str[i] == '\n';
    m.maps = PushArray(arena, Mapping, lines + 1);
    while (text.size) {
        /* lo-hi perms offset dev inode   path */
        String8 line = Str8Eat(&text, '\n');
        String8 range = Str8Eat(&line, ' ');
        String8 perms = Str8Eat(&line, ' ');
        String8 offset = Str8Eat(&line, ' ');
        Str8Eat(&line, ' '); /* dev */
        String8 inode = Str8Eat(&line, ' ');
        Mapping *one = &m.maps[m.count++];
        one->inode = Str8ToU64(inode, 10);
        one->lo = Str8ToU64(Str8Eat(&range, '-'), 16);
        one->hi = Str8ToU64(range, 16);
        one->offset = Str8ToU64(offset, 16);
        one->path = Str8Trim(line);
        one->readable = perms.size > 0 && perms.str[0] == 'r';
        one->writable = perms.size > 1 && perms.str[1] == 'w';
        one->executable = perms.size > 2 && perms.str[2] == 'x';
        one->anonymous = !one->path.size || Str8HasPrefix(one->path, Str8Lit("[anon:"));
    }
    Sort(m.maps, m.count, sizeof(Mapping), map_cmp, 0);
    return m;
}

b32 Maps_Own(Mapping const *m) {
    return m && (!m->path.size || (m->path.str[0] == '[' && !Str8HasPrefix(m->path, Str8Lit("[anon_shmem"))));
}

Mapping *Maps_Find(Mappings m, u64 addr) {
    u32 lo = SortedAfter(m.maps, m.count, hi, addr);
    if (lo < m.count && m.maps[lo].lo <= addr && addr < m.maps[lo].hi)
        return &m.maps[lo];
    return 0;
}

/* ---- its memory ---- */

b32 Proc_Write(Proc *p, u64 addr, u8 const *bytes, u32 len) {
    if (p->dead || !len)
        return b_false;
    struct iovec local = { (void *)bytes, len }, remote = { (void *)addr, len };
    return process_vm_writev(p->pid, &local, 1, &remote, 1, 0) == (ssize_t)len;
}

#define PAGES_ASKED 4096 /* so many at once */

Pages Proc_Pages(Proc *p, Arena *arena) {
    ArenaTemp t = ScratchGet(&arena, 1);
    Pages pages = { .size = (u64)sysconf(_SC_PAGESIZE) };
    pages.fd = open(Str8CStr(t.arena, Str8F(t.arena, "/proc/%d/pagemap", (int)p->pid)), O_RDONLY | O_CLOEXEC);
    /* What is told as swapped may be something else: a page that is being moved at that moment, and before Linux 6.15 a guard
     * page. How much really is in swap stands elsewhere */
    String8 status = proc_file(t.arena, Str8F(t.arena, "/proc/%d/status", (int)p->pid)), line = Str8Lit("\nVmSwap:");
    usize at = Str8FindSubstr(status, line);
    if (at != STR8_NOT_FOUND) {
        String8 kb = Str8Trim(Str8Prefix(Str8Skip(status, at + line.size), 16));
        pages.none_swapped = kb.size && kb.str[0] == '0';
    }
    ScratchRelease(t);
    if (pages.fd >= 0)
        pages.words = PushArrayNoZero(arena, u64, PAGES_ASKED);
    return pages;
}

PageIs Proc_PageIs(Pages *pages, u64 addr) {
    if (pages->fd < 0)
        return Page_Unknown;
    if (addr < pages->from || addr >= Proc_PagesEnd(pages)) {
        pages->from = addr - addr % pages->size;
        isize got = pread(pages->fd, pages->words, PAGES_ASKED * 8, (off_t)(pages->from / pages->size * 8));
        pages->count = got > 0 ? (u32)(got / 8) : 0;
        if (!pages->count) { /* (nor will it say more of the next) */
            Proc_PagesClose(pages);
            return Page_Unknown;
        }
    }
    u64 word = pages->words[(addr - pages->from) / pages->size];
    return word >> 58 & 1                      ? Page_Guard /* (it is said to be in swap, too) */
           : !(word >> 62)                     ? Page_Never
           : word >> 61 & 1                    ? Page_Filed
           : word >> 63 || pages->none_swapped ? Page_There
                                               : Page_Swapped;
}

u64 Proc_PagesEnd(Pages const *pages) {
    return pages->fd < 0 ? ~(u64)0 : pages->from + pages->count * pages->size;
}

void Proc_PagesClose(Pages *pages) {
    if (pages->fd >= 0)
        close(pages->fd);
    pages->fd = -1;
}

void Proc_ReadMany(Proc *p, u64 const *src, u8 **dst, u32 const *len, u32 *got, u32 n) {
    struct iovec local[1024], remote[1024];
    u32 i = 0;
    while (i < n) {
        if (p->dead) {
            for (; i < n; i++)
                got[i] = 0;
            return;
        }
        u32 batch = Min(n - i, 1024u);
        for (u32 k = 0; k < batch; k++) {
            local[k].iov_base = dst[i + k];
            local[k].iov_len = len[i + k];
            remote[k].iov_base = (void *)src[i + k];
            remote[k].iov_len = len[i + k];
        }
        ssize_t r = process_vm_readv(p->pid, local, batch, remote, batch, 0);
        if (r < 0) {
            /* the first is not there (freed and unmapped since): skip it */
            got[i] = 0;
            i++;
            continue;
        }
        /* what arrived fills them in order; a short read stopped at one that is not there */
        u64 left = (u64)r;
        u32 k = 0;
        for (; k < batch && left >= len[i + k]; k++) {
            got[i + k] = len[i + k];
            left -= len[i + k];
        }
        if (k < batch) {
            got[i + k] = (u32)left;
            k++;
        }
        i += k;
    }
}

/* ---- the names of its functions ---- */

internal int sym_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = ((Sym const *)a)->addr, y = ((Sym const *)b)->addr;
    return x < y ? -1 : x > y;
}

/* the functions of an ELF file, from .symtab, else .dynsym; its PT_LOAD segments */
internal void module_read(Arena *a, Module *mod, String8 file);

int Proc_OpenFile(Proc *p, Mapping const *m) {
    if (!m->path.size || m->path.str[0] != '/' || !m->inode)
        return -1;
    ArenaTemp t = ScratchGet(0, 0);
    /* (/proc/PID/map_files is the very file, but wants more rights than `just caps` gives.) As the program sees it; what it
     * runs, there even when deleted; and by its path alone, for when /proc says nothing (it has ended) */
    String8 ways[] = { Str8F(t.arena, "/proc/%d/root%.*s", p->pid, Str8Expand(m->path)),
                       Str8F(t.arena, "/proc/%d/exe", p->pid), m->path };
    int fd = -1;
    for (u32 i = 0; i < ArrayCount(ways) && fd < 0; i++) {
        struct stat is;
        /* (not waiting: a path may be a pipe by now) */
        fd = open(Str8CStr(t.arena, ways[i]), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
        if (fd >= 0 && (fstat(fd, &is) != 0 || !S_ISREG(is.st_mode) || (u64)is.st_ino != m->inode)) {
            close(fd);
            fd = -1;
        }
    }
    ScratchRelease(t);
    return fd;
}

internal Module *module_load(Proc *p, Mapping const *m) {
    Arena *a = p->arena;
    Module *mod = PushStruct(a, Module);
    mod->path = Str8Copy(a, m->path);
    mod->base = Str8PathBase(mod->path);
    mod->next = p->modules;
    p->modules = mod;

    /* the file in scratch (headers read in place: aligned as their types want); what is kept, copied */
    ArenaTemp t = ScratchGet(&a, 1);
    int fd = Proc_OpenFile(p, m);
    String8 file = fd >= 0 ? OS_ReadAll(t.arena, fd) : Str8(0, 0);
    if (fd >= 0)
        close(fd);
    if ((usize)file.str & 15) {
        u8 *aligned = (u8 *)ArenaPushAligned(t.arena, file.size, 16);
        MemCopy(aligned, file.str, file.size);
        file.str = aligned;
    }
    module_read(a, mod, file);
    ScratchRelease(t);
    return mod;
}

internal void module_read(Arena *a, Module *mod, String8 file) {
    if (file.size < sizeof(Elf64_Ehdr) || !MemMatch(file.str, ELFMAG, SELFMAG) || file.str[EI_CLASS] != ELFCLASS64)
        return;
    Elf64_Ehdr *eh = (Elf64_Ehdr *)file.str;
    if (eh->e_phoff + (u64)eh->e_phnum * sizeof(Elf64_Phdr) > file.size ||
        eh->e_shoff + (u64)eh->e_shnum * sizeof(Elf64_Shdr) > file.size)
        return;
    mod->fixed = eh->e_type == ET_EXEC;

    Elf64_Phdr *ph = (Elf64_Phdr *)(file.str + eh->e_phoff);
    mod->loads = PushArray(a, Load, eh->e_phnum + 1);
    for (u32 i = 0; i < eh->e_phnum; i++)
        if (ph[i].p_type == PT_LOAD)
            mod->loads[mod->load_count++] = (Load){ ph[i].p_vaddr, ph[i].p_offset, ph[i].p_filesz, ph[i].p_memsz };

    Elf64_Shdr *sh = (Elf64_Shdr *)(file.str + eh->e_shoff);
    Elf64_Shdr *table = 0;
    for (u32 pass = 0; pass < 2 && !table; pass++)
        for (u32 i = 0; i < eh->e_shnum; i++)
            if (sh[i].sh_type == (pass == 0 ? SHT_SYMTAB : SHT_DYNSYM))
                table = &sh[i];
    if (!table || table->sh_link >= eh->e_shnum)
        return;
    Elf64_Shdr *strs = &sh[table->sh_link];
    if (table->sh_offset + table->sh_size > file.size || strs->sh_offset + strs->sh_size > file.size)
        return;
    u64 n = table->sh_size / sizeof(Elf64_Sym);
    Elf64_Sym *syms = (Elf64_Sym *)(file.str + table->sh_offset);
    mod->syms = PushArray(a, Sym, n + 1);
    mod->objs = PushArray(a, Sym, n + 1);
    for (u64 i = 0; i < n; i++) {
        u32 type = ELF64_ST_TYPE(syms[i].st_info);
        if ((type != STT_FUNC && type != STT_OBJECT) || !syms[i].st_value || syms[i].st_name >= strs->sh_size)
            continue;
        /* a variable without a size covers nothing, but marks where something is (Go's runtime.types):
         * found by name, passed over by address (sym_holding) */
        char const *name = (char const *)file.str + strs->sh_offset + syms[i].st_name;
        Sym *s = type == STT_FUNC ? &mod->syms[mod->sym_count++] : &mod->objs[mod->obj_count++];
        s->addr = syms[i].st_value;
        s->size = syms[i].st_size;
        s->name = Str8Copy(a, Str8((u8 *)name, strnlen(name, strs->sh_size - syms[i].st_name)));
    }
    Sort(mod->syms, mod->sym_count, sizeof(Sym), sym_cmp, 0);
    Sort(mod->objs, mod->obj_count, sizeof(Sym), sym_cmp, 0);
}

internal Module *module_of(Proc *p, Mapping const *m) {
    for (Module *x = p->modules; x; x = x->next)
        if (Str8Match(x->path, m->path))
            return x;
    return module_load(p, m);
}

/* the sym of n (sorted by address) that holds vaddr: one with no size, the last before it (functions:
 * some have none), if sized_only is false; 0 if none */
internal Sym *sym_holding(Sym *syms, u32 n, u64 vaddr, b32 sized_only) {
    u32 lo = SortedAfter(syms, n, addr, vaddr);
    if (lo == 0)
        return 0;
    Sym *best = &syms[lo - 1];
    while (sized_only && !best->size && best > syms)
        best--; /* a mark (a variable of no size): what holds the address is before it */
    if (best->size ? vaddr >= best->addr + best->size : sized_only)
        return 0;
    return best;
}

/* the file's mapping that addr is in, or is right behind: zeroed data (.bss) past the file's is an anonymous one after its
 * last. 0: none. (Whether it is the file's, its headers say.) Some Linux (6.6, not 7.2) calls that one [heap], too, where
 * the heap begins right behind it: of a program whose addresses aren't randomised, as heappopotamus starts them */
internal Mapping *mapping_of_file(Mappings maps, u64 addr) {
    Mapping *m = Maps_Find(maps, addr);
    while (m && (!m->path.size || Str8Match(m->path, Str8Lit("[heap]"))) && m > maps.maps && m[-1].hi == m->lo &&
           m[-1].path.size)
        m--;
    return m && m->path.size && m->path.str[0] == '/' ? m : 0;
}

Symbol Proc_DataSymbol(Proc *p, Mappings maps, u64 addr, Arena *arena) {
    Symbol s = { 0 };
    Mapping *m = mapping_of_file(maps, addr);
    if (!m)
        return s;
    Module *mod = module_of(p, m);
    u64 at = addr - m->lo + m->offset;
    for (u32 i = 0; i < mod->load_count; i++) {
        Load *l = &mod->loads[i];
        if (l->offset <= at && at < l->offset + l->memsz) {
            Sym *v = sym_holding(mod->objs, mod->obj_count, at - l->offset + l->vaddr, b_true);
            if (v) {
                s.name = Sym_Readable(arena, v->name);
                s.module = Str8Copy(arena, mod->base);
            }
            break;
        }
    }
    return s;
}

/* May addr, by the file's mapping m, be of its segment l? In m itself, yes. Behind it only if m is of l, too: segments lie
 * close together in the file and apart in memory (arm64's by 64 KB), so what the program maps into the gap behind one
 * would be reckoned to be at the next one's place in the file. m's own place there may be in two segments' pages: which it
 * is of, its address says. By the right one the file's first segment is where the program has it */
internal b32 segment_reaches(Mappings maps, Module const *mod, Load const *l, Mapping const *m, u64 addr) {
    u64 page = Arch_PageSize(), start = ~(page - 1);
    if (addr < m->hi)
        return b_true;
    if (m->offset < (l->offset & start) || m->offset >= AlignUpPow2(l->offset + l->filesz, page))
        return b_false;
    Load const *first = &mod->loads[0];
    u64 file_at = m->lo - (m->offset - (l->offset & start)) - (l->vaddr & start); /* (where its address 0 would be) */
    Mapping const *has = Maps_Find(maps, file_at + (first->vaddr & start));
    return has && has->offset == (first->offset & start) && Str8Match(has->path, m->path);
}

b32 Proc_FileAddress(Proc *p, Mappings maps, u64 addr, String8 *path, u64 *vaddr) {
    Mapping *m = mapping_of_file(maps, addr);
    if (!m)
        return b_false;
    Module *mod = module_of(p, m);
    u64 at = addr - m->lo + m->offset;
    for (u32 i = 0; i < mod->load_count; i++) {
        Load *l = &mod->loads[i];
        if (l->offset <= at && at < l->offset + l->memsz && segment_reaches(maps, mod, l, m, addr)) {
            *path = mod->path;
            *vaddr = at - l->offset + l->vaddr;
            return b_true;
        }
    }
    return b_false;
}

b32 Proc_InFile(Proc *p, Mappings maps, u64 addr, String8 *path) {
    Mapping *m = mapping_of_file(maps, addr);
    if (!m)
        return b_false;
    Module *mod = module_of(p, m);
    u64 at = addr - m->lo + m->offset, page = Arch_PageSize();
    *path = mod->path;
    for (u32 i = 0; i < mod->load_count; i++) {
        Load *l = &mod->loads[i];
        if (l->memsz && (l->offset & ~(page - 1)) <= at && at < AlignUpPow2(l->offset + l->memsz, page) &&
            segment_reaches(maps, mod, l, m, addr))
            return b_true;
    }
    return b_false;
}

UnwindTables const *Proc_Unwind(Proc *p, Mappings maps, u64 pc, u64 *vaddr) {
    String8 path;
    Mapping *m = mapping_of_file(maps, pc);
    if (!m || !Proc_FileAddress(p, maps, pc, &path, vaddr))
        return 0;
    Module *mod = module_of(p, m);
    if (!mod->unwind) {
        mod->unwind = PushStruct(p->arena, UnwindTables);
        ArenaTemp t = ScratchGet(&p->arena, 1);
        ElfFile f = Elf_ReadAndClose(t.arena, Proc_OpenFile(p, m));
        if (f.bytes.size) {
            String8 section = Str8Copy(p->arena, Elf_Section(t.arena, &f, ".eh_frame"));
            *mod->unwind = Unwind_Read(p->arena, section, Elf_SectionAddress(&f, ".eh_frame"));
        }
        ScratchRelease(t);
    }
    return mod->unwind;
}

b32 Proc_FunctionStart(Proc *p, Mappings maps, u64 pc, u64 *vaddr) {
    u64 at;
    UnwindTables const *t = Proc_Unwind(p, maps, pc, &at);
    return t && Unwind_Function(t, at, vaddr);
}

u64 Proc_RuntimeAddress(Proc *p, Mappings maps, String8 path, u64 vaddr) {
    /* the file's bias: where its mapping of offset 0 is, less the address it gives that part */
    for (u32 i = 0; i < maps.count; i++) {
        Mapping *m = &maps.maps[i];
        if (m->offset || !Str8Match(m->path, path))
            continue;
        Module *mod = module_of(p, m);
        for (u32 k = 0; k < mod->load_count; k++)
            if (vaddr >= mod->loads[k].vaddr && vaddr < mod->loads[k].vaddr + mod->loads[k].memsz) {
                if (mod->fixed)
                    return vaddr;
                Load *first = &mod->loads[0];
                return m->lo + vaddr - (first->vaddr - first->offset);
            }
        return 0;
    }
    return 0;
}

Symbol Proc_Symbol(Proc *p, Mappings maps, u64 addr, Arena *arena) {
    Symbol s = { 0 };
    Mapping *m = Maps_Find(maps, addr);
    if (!m || !m->path.size || m->path.str[0] != '/')
        return s;
    Module *mod = module_of(p, m);
    s.module = Str8Copy(arena, mod->base);

    /* the address in the file, then where the file puts it: the segment that holds it */
    u64 at = addr - 1 - m->lo + m->offset;
    u64 vaddr = 0;
    b32 found = b_false;
    for (u32 i = 0; i < mod->load_count && !found; i++) {
        Load *l = &mod->loads[i];
        if (l->offset <= at && at < l->offset + l->filesz) {
            vaddr = at - l->offset + l->vaddr;
            found = b_true;
        }
    }
    Sym *best = found ? sym_holding(mod->syms, mod->sym_count, vaddr, b_false) : 0;
    if (!best)
        return s;
    s.name = Sym_Readable(arena, best->name);
    s.written = Str8Copy(arena, best->name);
    return s;
}

Symbol Proc_SymbolAfter(Proc *p, Mappings maps, u64 addr, Arena *arena) {
    Symbol s = { 0 };
    Mapping *m = Maps_Find(maps, addr);
    if (!m || !m->path.size || m->path.str[0] != '/')
        return s;
    Module *mod = module_of(p, m);
    s.module = Str8Copy(arena, mod->base);
    u64 at = addr - m->lo + m->offset, vaddr = 0;
    for (u32 i = 0; i < mod->load_count && !vaddr; i++)
        if (mod->loads[i].offset <= at && at < mod->loads[i].offset + mod->loads[i].filesz)
            vaddr = at - mod->loads[i].offset + mod->loads[i].vaddr;
    u32 lo = 0, hi = mod->sym_count;
    while (lo < hi) {
        u32 mid = lo + (hi - lo) / 2;
        if (mod->syms[mid].addr < vaddr)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (!vaddr || lo == mod->sym_count)
        return s;
    s.name = Sym_Readable(arena, mod->syms[lo].name);
    s.written = Str8Copy(arena, mod->syms[lo].name);
    return s;
}
