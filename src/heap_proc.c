/*
 * The program: started with the tap, and read from outside. Linux only:
 * memfd for the ring, /proc for the mappings, process_vm_readv for the
 * memory. heappopotamus starts the program itself, so it is the program's
 * parent and may read it under any ptrace_scope below 2.
 */

#define _GNU_SOURCE
#include "heap.h"

#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/personality.h>
#include <sys/prctl.h>
#include <sys/stat.h>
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
    u64 vaddr, offset, filesz;
} Load;
typedef struct Module Module;
struct Module {
    Module *next;
    String8 path, base;
    b32 runtime;
    Sym *syms;
    u32 sym_count;
    Load *loads;
    u32 load_count;
};

struct Proc {
    Arena *arena; /* the modules, the name */
    i32 pid;
    b32 dead;
    b32 attached; /* running before us: not ours to end */
    b32 paused;
    TapRing *ring;
    u64 ring_bytes;
    String8 name;
    String8 program; /* the file started, as found in PATH */
    Module *modules;
    int report_fd;         /* started without the tap, stopped before exec: says if exec failed, once it goes on */
    String8 sym_names[16]; /* symbols' addresses looked up (Proc_SymbolAddress), kept */
    u64 sym_addrs[16];
    u32 sym_count;
};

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
    char *fd_text = Str8CStr(t.arena, Str8F(t.arena, "%d", fd));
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
    pid_t parent = getpid();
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
        if (!probed) {
            setenv("LD_PRELOAD", preload, 1);
            setenv("HEAPPOPOTAMUS_FD", fd_text, 1);
            setenv("HEAPPOPOTAMUS_HOLD", "1", 0);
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
    ScratchRelease(t);

    Arena *pa = ArenaAlloc(GB(4));
    Proc *p = PushStruct(pa, Proc);
    p->arena = pa;
    p->pid = pid;
    p->ring = ring;
    p->ring_bytes = ring ? bytes : 0;
    p->report_fd = probed ? report[0] : -1;
    p->name = Str8Copy(pa, Str8PathBase(argv[0]));
    String8 found = Str8FindByte(argv[0], '/') == STR8_NOT_FOUND ? OS_FindProgram(arena, argv[0]) : argv[0];
    p->program = Str8Copy(pa, found.size ? found : argv[0]);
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
        b32 fixed = b_false;
        u64 v = Elf_Symbol(m->path, name, &fixed);
        if (v)
            addr = fixed ? v : m->lo + v; /* a position-independent file: from where it is mapped */
    }
    ScratchRelease(t);
    if (p->sym_count < ArrayCount(p->sym_names)) {
        p->sym_names[p->sym_count] = Str8Copy(p->arena, name);
        p->sym_addrs[p->sym_count++] = addr;
    }
    return addr;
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
    if (!p->dead && !p->attached) {
        kill(p->pid, SIGKILL);
        waitpid(p->pid, 0, 0);
    }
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

b32 Proc_Pause(Proc *p) {
    if (p->dead || p->paused)
        return p->paused;
    if (kill(p->pid, SIGSTOP) != 0)
        return b_false;
    p->paused = b_true;
    for (u32 i = 0; i < 200 && !all_stopped(p); i++) {
        struct timespec ts = { 0, 5 * 1000000 };
        nanosleep(&ts, 0);
    }
    return b_true;
}

void Proc_Resume(Proc *p) {
    if (!p->paused)
        return;
    kill(p->pid, SIGCONT);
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
    int status;
    pid_t r = waitpid(p->pid, &status, WNOHANG);
    if (r == p->pid && (WIFEXITED(status) || WIFSIGNALED(status)))
        p->dead = b_true;
    return !p->dead;
}

String8 Proc_TapTrouble(Proc *p, Arena *arena) {
    if (!p->ring || __atomic_load_n(&p->ring->pid, __ATOMIC_ACQUIRE))
        return Str8(0, 0);
    if (Elf_HasFunction(p->program, Str8Lit("runtime.mallocgc")))
        return Str8F(arena,
                     "%.*s is a Go program: it has no malloc to tap (it maps its memory itself). The map shows its "
                     "mappings, named as Go names them (its heap, its stacks, the collector's); its objects are not "
                     "on it",
                     Str8Expand(p->name));
    /* the loader ignores LD_PRELOAD in a program that runs with more rights than its user's */
    char *path = Str8CStr(arena, p->program);
    struct stat st;
    b32 setid = stat(path, &st) == 0 && (st.st_mode & (S_ISUID | S_ISGID));
    b32 caps = getxattr(path, "security.capability", 0, 0) > 0;
    if (setid || caps)
        return Str8F(arena,
                     "the tap did not load in %.*s: it is %s, and the loader ignores LD_PRELOAD in such programs. "
                     "Start a copy without that, or attach to it running (heap:PID)",
                     Str8Expand(p->name), caps ? "given capabilities (setcap)" : "setuid or setgid");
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
        Str8Eat(&line, ' '); /* inode */
        Mapping *one = &m.maps[m.count++];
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

Mapping *Maps_Find(Mappings m, u64 addr) {
    u32 lo = 0, hi = m.count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (m.maps[mid].hi <= addr)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo < m.count && m.maps[lo].lo <= addr && addr < m.maps[lo].hi)
        return &m.maps[lo];
    return 0;
}

/* ---- its memory ---- */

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

internal b32 module_is_runtime(String8 base) {
    char const *runtime[] = { "libc.so", "libc-", "libstdc++", "libgcc_s", "ld-linux", "libheappopotamus" };
    for (u32 i = 0; i < ArrayCount(runtime); i++)
        if (Str8HasPrefix(base, Str8C(runtime[i])))
            return b_true;
    return Alloc_RuntimeModule(base);
}

/* the functions of an ELF file, from .symtab, else .dynsym; its PT_LOAD segments */
internal Module *module_load(Proc *p, String8 path) {
    Arena *a = p->arena;
    Module *mod = PushStruct(a, Module);
    mod->path = Str8Copy(a, path);
    mod->base = Str8PathBase(mod->path);
    mod->runtime = module_is_runtime(mod->base);
    mod->next = p->modules;
    p->modules = mod;

    String8 file = OS_FileRead(a, path);
    if ((usize)file.str & 15) {
        /* the headers are read in place: aligned as their types want */
        u8 *aligned = (u8 *)ArenaPushAligned(a, file.size, 16);
        MemCopy(aligned, file.str, file.size);
        file.str = aligned;
    }
    if (file.size < sizeof(Elf64_Ehdr) || !MemMatch(file.str, ELFMAG, SELFMAG) || file.str[EI_CLASS] != ELFCLASS64)
        return mod;
    Elf64_Ehdr *eh = (Elf64_Ehdr *)file.str;
    if (eh->e_phoff + (u64)eh->e_phnum * sizeof(Elf64_Phdr) > file.size ||
        eh->e_shoff + (u64)eh->e_shnum * sizeof(Elf64_Shdr) > file.size)
        return mod;

    Elf64_Phdr *ph = (Elf64_Phdr *)(file.str + eh->e_phoff);
    mod->loads = PushArray(a, Load, eh->e_phnum + 1);
    for (u32 i = 0; i < eh->e_phnum; i++)
        if (ph[i].p_type == PT_LOAD)
            mod->loads[mod->load_count++] = (Load){ ph[i].p_vaddr, ph[i].p_offset, ph[i].p_filesz };

    Elf64_Shdr *sh = (Elf64_Shdr *)(file.str + eh->e_shoff);
    Elf64_Shdr *table = 0;
    for (u32 pass = 0; pass < 2 && !table; pass++)
        for (u32 i = 0; i < eh->e_shnum; i++)
            if (sh[i].sh_type == (pass == 0 ? SHT_SYMTAB : SHT_DYNSYM))
                table = &sh[i];
    if (!table || table->sh_link >= eh->e_shnum)
        return mod;
    Elf64_Shdr *strs = &sh[table->sh_link];
    if (table->sh_offset + table->sh_size > file.size || strs->sh_offset + strs->sh_size > file.size)
        return mod;
    u64 n = table->sh_size / sizeof(Elf64_Sym);
    Elf64_Sym *syms = (Elf64_Sym *)(file.str + table->sh_offset);
    mod->syms = PushArray(a, Sym, n + 1);
    for (u64 i = 0; i < n; i++) {
        if (ELF64_ST_TYPE(syms[i].st_info) != STT_FUNC || !syms[i].st_value || syms[i].st_name >= strs->sh_size)
            continue;
        char const *name = (char const *)file.str + strs->sh_offset + syms[i].st_name;
        Sym *s = &mod->syms[mod->sym_count++];
        s->addr = syms[i].st_value;
        s->size = syms[i].st_size;
        s->name = Str8(name, strnlen(name, strs->sh_size - syms[i].st_name));
    }
    Sort(mod->syms, mod->sym_count, sizeof(Sym), sym_cmp, 0);
    return mod;
}

/* ---- names as people read them ---- */

/* <len><identifier> at *at in s: the identifier, *at past it; empty if none */
internal String8 mangled_ident(String8 s, usize *at) {
    usize i = *at, len = 0;
    if (i >= s.size || s.str[i] < '0' || s.str[i] > '9')
        return Str8(0, 0);
    while (i < s.size && s.str[i] >= '0' && s.str[i] <= '9')
        len = len * 10 + (usize)(s.str[i++] - '0');
    if (i + len > s.size)
        return Str8(0, 0);
    *at = i + len;
    return Str8(s.str + i, len);
}

/* Itanium C++ (and Rust's legacy) mangling, the name only: "_ZN2os6mallocEm..." -> "os::malloc";
 * template arguments and parameters left out */
internal String8 demangle_itanium(Arena *arena, String8 s) {
    usize i = 2;
    if (i < s.size && s.str[i] == 'L')
        i++; /* a static function */
    if (i < s.size && s.str[i] != 'N') {
        String8 one = mangled_ident(s, &i);
        return one.size ? Str8Copy(arena, one) : Str8(0, 0);
    }
    i++;
    String8 out = Str8(0, 0);
    while (i < s.size && s.str[i] != 'E') {
        u8 c = s.str[i];
        if (c >= '0' && c <= '9') {
            String8 id = mangled_ident(s, &i);
            if (!id.size)
                break;
            /* Rust's legacy names end in a hash: h0123456789abcdef */
            if (id.size == 17 && id.str[0] == 'h')
                continue;
            out = out.size ? Str8F(arena, "%.*s::%.*s", Str8Expand(out), Str8Expand(id)) : Str8Copy(arena, id);
        } else if (c == 'I') {
            /* template arguments: skipped, balanced (nested names and arguments open, E closes; an
             * identifier is stepped over whole, its letters being no codes) */
            u32 depth = 0;
            do {
                u8 k = s.str[i];
                if (k >= '0' && k <= '9') {
                    if (!mangled_ident(s, &i).size)
                        break;
                    continue;
                }
                if (k == 'S') {
                    /* a substitution: S and a lowercase letter (St, Sa...), or S<seq>_ */
                    if (i + 1 < s.size && s.str[i + 1] >= 'a' && s.str[i + 1] <= 'z')
                        i += 2;
                    else {
                        while (i < s.size && s.str[i] != '_')
                            i++;
                        i++;
                    }
                    continue;
                }
                if (k == 'I' || k == 'N')
                    depth++;
                else if (k == 'E')
                    depth--;
                i++;
            } while (i < s.size && depth);
        } else if (c == 'C' || c == 'D') {
            /* a constructor is named as its class, a destructor ~so (as c++filt shows them) */
            usize colon = Str8FindByteRev(out, ':');
            String8 cls = colon == STR8_NOT_FOUND ? out : Str8Skip(out, colon + 1);
            out = Str8F(arena, "%.*s::%s%.*s", Str8Expand(out), c == 'C' ? "" : "~", Str8Expand(cls));
            i += 2;
        } else if (c == 'S' && i + 1 < s.size && s.str[i + 1] == 't') {
            out = out.size ? out : Str8Lit("std");
            i += 2;
        } else if (c == 'S') {
            /* a substitution (an earlier part of the name, again): skipped */
            if (i + 1 < s.size && s.str[i + 1] >= 'a' && s.str[i + 1] <= 'z')
                i += 2;
            else {
                while (i < s.size && s.str[i] != '_')
                    i++;
                i++;
            }
        } else if (c >= 'a' && c <= 'z' && i + 1 < s.size &&
                   ((s.str[i + 1] >= 'a' && s.str[i + 1] <= 'z') || (s.str[i + 1] >= 'A' && s.str[i + 1] <= 'Z'))) {
            /* an operator: the allocating ones by name, the rest as "operator" */
            char const *op = "operator";
            if (s.str[i] == 'n' && s.str[i + 1] == 'w')
                op = "operator new";
            else if (s.str[i] == 'n' && s.str[i + 1] == 'a')
                op = "operator new[]";
            else if (s.str[i] == 'd' && s.str[i + 1] == 'l')
                op = "operator delete";
            else if (s.str[i] == 'd' && s.str[i + 1] == 'a')
                op = "operator delete[]";
            out = out.size ? Str8F(arena, "%.*s::%s", Str8Expand(out), op) : Str8C(op);
            break; /* an operator is the name's last part */
        } else if (c == 'K' || c == 'V' || c == 'r' || c == 'L') {
            i++;
        } else {
            break;
        }
    }
    return out;
}

/* Rust's v0 mangling: "_RNvCs..._7___rustc12___rust_alloc" -> "__rustc::__rust_alloc", near enough:
 * each identifier is <length>[_]<bytes> (the _ when the bytes start with _ or a digit); a crate's is
 * after its disambiguator, Cs<base62>_ */
/* Rust's v0 mangling (_R...): a path of identifiers, nested (N), in an impl (M, X, Y), with generic
 * arguments (I...E) and back references (B) to what came before. The path alone: `alloc::raw_vec::
 * RawVecInner::finish_grow`; types are stepped over, crates' disambiguators dropped. */
typedef struct {
    String8 s;
    usize at;
    u32 depth;
    b32 bad;
} RustV0;

internal u8 rv_peek(RustV0 *r) {
    return r->at < r->s.size ? r->s.str[r->at] : 0;
}
internal b32 rv_eat(RustV0 *r, u8 c) {
    if (rv_peek(r) != c)
        return b_false;
    r->at++;
    return b_true;
}
/* base-62 number ending in _ ("_" alone is 0) */
internal u64 rv_b62(RustV0 *r) {
    if (rv_eat(r, '_'))
        return 0;
    u64 x = 0;
    for (;;) {
        u8 c = rv_peek(r);
        if (!c) {
            r->bad = b_true;
            return 0;
        }
        r->at++;
        if (c == '_')
            return x + 1;
        u64 d = c >= '0' && c <= '9'   ? (u64)(c - '0')
                : c >= 'a' && c <= 'z' ? (u64)(c - 'a' + 10)
                : c >= 'A' && c <= 'Z' ? (u64)(c - 'A' + 36)
                                       : 0;
        x = x * 62 + d;
    }
}
internal String8 rv_ident(RustV0 *r) {
    if (rv_eat(r, 's'))
        rv_b62(r);
    rv_eat(r, 'u');
    usize len = 0;
    if (!(rv_peek(r) >= '0' && rv_peek(r) <= '9')) {
        r->bad = b_true;
        return Str8(0, 0);
    }
    while (rv_peek(r) >= '0' && rv_peek(r) <= '9')
        len = len * 10 + (usize)(r->s.str[r->at++] - '0');
    rv_eat(r, '_');
    if (r->at + len > r->s.size) {
        r->bad = b_true;
        return Str8(0, 0);
    }
    String8 id = Str8(r->s.str + r->at, len);
    r->at += len;
    return id;
}
internal String8 rv_path(Arena *arena, RustV0 *r);
internal void rv_type(Arena *arena, RustV0 *r);
internal void rv_args(Arena *arena, RustV0 *r) {
    while (!r->bad && r->at < r->s.size && !rv_eat(r, 'E')) {
        if (rv_eat(r, 'L')) /* a lifetime */
            rv_b62(r);
        else if (rv_eat(r, 'K')) { /* a const */
            if (rv_eat(r, 'p'))
                continue;
            rv_type(arena, r);
            while (rv_peek(r) && rv_peek(r) != '_')
                r->at++;
            rv_eat(r, '_');
        } else
            rv_type(arena, r);
    }
}
internal void rv_type(Arena *arena, RustV0 *r) {
    if (++r->depth > 64) {
        r->bad = b_true;
        return;
    }
    u8 c = rv_peek(r);
    if (c >= 'a' && c <= 'z' && c != 'u') {
        r->at++; /* a basic type */
    } else if (c == 'u' && 0) {
    } else if (rv_eat(r, 'R') || rv_eat(r, 'Q')) {
        if (rv_eat(r, 'L'))
            rv_b62(r);
        rv_type(arena, r);
    } else if (rv_eat(r, 'P') || rv_eat(r, 'O') || rv_eat(r, 'S')) {
        rv_type(arena, r);
    } else if (rv_eat(r, 'A')) {
        rv_type(arena, r);
        if (rv_eat(r, 'K'))
            while (rv_peek(r) && !rv_eat(r, '_'))
                r->at++;
    } else if (rv_eat(r, 'T')) {
        while (!r->bad && r->at < r->s.size && !rv_eat(r, 'E'))
            rv_type(arena, r);
    } else if (rv_eat(r, 'F')) {
        if (rv_eat(r, 'G'))
            rv_b62(r);
        rv_eat(r, 'U');
        if (rv_eat(r, 'K'))
            rv_ident(r);
        while (!r->bad && r->at < r->s.size && !rv_eat(r, 'E'))
            rv_type(arena, r);
        rv_type(arena, r);
    } else if (rv_eat(r, 'D')) {
        if (rv_eat(r, 'G'))
            rv_b62(r);
        while (!r->bad && r->at < r->s.size && !rv_eat(r, 'E')) {
            rv_path(arena, r);
            while (rv_eat(r, 'p')) {
                rv_ident(r);
                rv_type(arena, r);
            }
        }
        if (rv_eat(r, 'L'))
            rv_b62(r);
    } else if (rv_eat(r, 'B')) {
        rv_b62(r);
    } else {
        rv_path(arena, r);
    }
    r->depth--;
}
internal String8 rv_path(Arena *arena, RustV0 *r) {
    if (++r->depth > 64 || r->bad) {
        r->bad = b_true;
        return Str8(0, 0);
    }
    String8 out = Str8(0, 0);
    u8 c = rv_peek(r);
    r->at++;
    switch (c) {
    case 'C': /* a crate root */
        out = rv_ident(r);
        break;
    case 'N': { /* nested: namespace, the path it is in, its name */
        u8 ns = rv_peek(r);
        r->at++;
        String8 in = rv_path(arena, r);
        String8 id = rv_ident(r);
        if (ns == 'C' && !id.size)
            id = Str8Lit("{closure}");
        else if (ns == 'C')
            id = Str8F(arena, "{closure:%.*s}", Str8Expand(id));
        out = in.size ? Str8F(arena, "%.*s::%.*s", Str8Expand(in), Str8Expand(id)) : id;
        break;
    }
    case 'M': /* an inherent impl: the type's path is what it reads as */
        if (rv_eat(r, 's'))
            rv_b62(r);
        rv_path(arena, r);
        {
            usize from = r->at;
            rv_type(arena, r);
            RustV0 t = { r->s, from, r->depth, b_false };
            /* a path type reads as itself; a basic one (`<[T]>`) as the impl's crate */
            u8 tc = rv_peek(&t);
            out = tc == 'C' || tc == 'N' || tc == 'I' || tc == 'B' ? rv_path(arena, &t) : Str8Lit("<impl>");
        }
        break;
    case 'X': /* a trait impl: <Type as Trait> read as the type */
        if (rv_eat(r, 's'))
            rv_b62(r);
        rv_path(arena, r);
        {
            usize from = r->at;
            rv_type(arena, r);
            RustV0 t = { r->s, from, r->depth, b_false };
            u8 tc = rv_peek(&t);
            out = tc == 'C' || tc == 'N' || tc == 'I' || tc == 'B' ? rv_path(arena, &t) : Str8Lit("<impl>");
            rv_path(arena, r);
        }
        break;
    case 'Y': {
        usize from = r->at;
        rv_type(arena, r);
        RustV0 t = { r->s, from, r->depth, b_false };
        u8 tc = rv_peek(&t);
        out = tc == 'C' || tc == 'N' || tc == 'I' || tc == 'B' ? rv_path(arena, &t) : Str8Lit("<impl>");
        rv_path(arena, r);
        break;
    }
    case 'I': /* generic: the path, its arguments stepped over */
        out = rv_path(arena, r);
        rv_args(arena, r);
        break;
    case 'B': { /* back reference: the path at that offset (from after _R) */
        u64 to = rv_b62(r);
        if (to + 2 < r->at - 1) {
            RustV0 t = { r->s, (usize)to + 2, r->depth, b_false };
            out = rv_path(arena, &t);
        } else
            r->bad = b_true;
        break;
    }
    default:
        r->bad = b_true;
    }
    r->depth--;
    return out;
}

internal String8 demangle_rust_v0(Arena *arena, String8 s) {
    RustV0 r = { s, 2, 0, b_false };
    if (rv_peek(&r) >= '0' && rv_peek(&r) <= '9') /* an encoding version */
        while (rv_peek(&r) >= '0' && rv_peek(&r) <= '9')
            r.at++;
    String8 out = rv_path(arena, &r);
    return r.bad ? Str8(0, 0) : out;
}

String8 Sym_Readable(Arena *arena, String8 name) {
    String8 out = name;
    if (Str8HasPrefix(name, Str8Lit("_Z"))) {
        String8 d = demangle_itanium(arena, name);
        if (d.size)
            out = d;
    } else if (Str8HasPrefix(name, Str8Lit("_R"))) {
        String8 d = demangle_rust_v0(arena, name);
        if (d.size)
            out = d;
    }
    /* a symbol's version (`pthread_once@GLIBC_2.2.5`, `memcpy@@GLIBC_2.14`): the name alone */
    usize ver = Str8FindByte(out, '@');
    if (ver != STR8_NOT_FOUND && ver > 0)
        out = Str8Prefix(out, ver);
    /* the compiler's copies of a function (inlined into, specialized, split): its name alone */
    char const *clones[] = { ".isra.", ".part.", ".constprop.", ".lto_priv.", ".cold", ".llvm." };
    for (u32 k = 0; k < ArrayCount(clones); k++) {
        usize at = Str8FindSubstr(out, Str8C(clones[k]));
        if (at != STR8_NOT_FOUND && at > 0)
            out = Str8Prefix(out, at);
    }
    return Str8Copy(arena, out);
}

Symbol Proc_Symbol(Proc *p, Mappings maps, u64 addr, Arena *arena) {
    Symbol s = { 0 };
    Mapping *m = Maps_Find(maps, addr);
    if (!m || !m->path.size || m->path.str[0] != '/')
        return s;
    Module *mod = 0;
    for (Module *x = p->modules; x && !mod; x = x->next)
        if (Str8Match(x->path, m->path))
            mod = x;
    if (!mod)
        mod = module_load(p, m->path);
    s.module = Str8Copy(arena, mod->base);
    s.runtime = mod->runtime;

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
    if (!found || !mod->sym_count)
        return s;
    u32 lo = 0, hi = mod->sym_count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (mod->syms[mid].addr <= vaddr)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo == 0)
        return s;
    Sym *best = &mod->syms[lo - 1];
    if (best->size && vaddr >= best->addr + best->size)
        return s;
    s.name = Sym_Readable(arena, best->name);
    /* an allocator's own, its spec says: by the name as written or as read (`alloc::*`: a mangled name
     * has hashes in it a glob cannot step over) */
    s.runtime = s.runtime || Alloc_RuntimeFunction(best->name) || Alloc_RuntimeFunction(s.name);
    return s;
}
