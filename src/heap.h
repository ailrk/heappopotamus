#ifndef HEAP_H
#define HEAP_H

/*
 * heappopotamus: a program's heap as a lopan map.
 *
 *   heap_proc   the program: started with the tap, its mappings
 *               (/proc/PID/maps), its memory (process_vm_readv), the names
 *               of its functions (ELF symbol tables)
 *   heap_model  the live chunks: events (from the tap's ring, tap.h, or
 *               from eBPF) kept as a table keyed by address, and the
 *               stacks they were allocated from
 *   heap_bpf    the other source of events: probes on a running program's
 *               malloc and free (eBPF uprobes), for `heap:PID`
 *   heap_walk   the chunks a running program had before it was attached
 *               to, read from glibc's own headers in its heap
 *   heap_look   a look at the program (heap_look.h): what was there, as
 *               plain values. The only place that asks the program, its
 *               model and its helpers
 *   heap_memory the program's bytes (heap_memory.h), from wherever they
 *               come: the program as it runs, or what was read before a
 *               pause, kept
 *   heap_search a search through all of its memory (heap_search.h): a text,
 *               a number, bytes, or every text there is; only reads
 *   heap_whose  whose a place in its memory is (heap_whose.h): a call site's, a
 *               stack's, a file's, or freed
 *   heap_map    the map of a look, as lopan's index format (nodes, boxes,
 *               edges, mentions), each bucket's text, colours and what
 *               changed in it since the look before
 *   heap_serve  lopan's remote protocol (lopan docs/remote.md) on stdin
 *               and stdout: `lopan ./prog --with heappopotamus` talks to `heappopotamus serve`
 */

#include "base_types.h"
#include "base_arena.h"
#include "base_string.h"
#include "base_hash.h"
#include "base_sort.h"
#include "heap_units.h"
#include "heap_elf.h"
#include "os.h"
#include "tap.h"

#ifndef HEAP_VERSION
#define HEAP_VERSION "unknown"
#endif

/* ---- an output buffer: an arena used as one growing string ---- */

typedef struct {
    Arena *arena;
    u8 *start;
    usize from; /* where it starts in the arena */
} Out;
Out OutMake(void);
void OutRelease(Out *o);
void OutStr(Out *o, String8 s);
void OutF(Out *o, char const *fmt, ...) __attribute__((format(printf, 2, 3)));
void OutField(Out *o, String8 s); /* escaped as lopan's format escapes a field */
String8 OutString(Out *o);

/* ---- finding in what is sorted ---- */

/* Of n items sorted by a number each has at the same place (4 or 8 bytes wide, key_at bytes in), the
 * first whose number is not less than key; or, `after`, the first whose number is more. n if none. The
 * one binary search: the macros below say the place by the field's name */
static inline u32 Sorted_Find(void const *items, u32 n, usize size, usize key_at, usize key_size, u64 key, b32 after) {
    u32 lo = 0, hi = n;
    while (lo < hi) {
        u32 mid = lo + (hi - lo) / 2;
        u8 const *at = (u8 const *)items + (usize)mid * size + key_at;
        u64 has;
        if (key_size == 4) {
            u32 narrow;
            MemCopy(&narrow, at, 4);
            has = narrow;
        } else {
            MemCopy(&has, at, 8);
        }
        if (has < key || (after && has == key))
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}
/* in an array of structs sorted by `field`: the first with field >= key (From), with field > key (After) */
#define SortedFrom(items, n, field, key)                                                                               \
    Sorted_Find(items, n, sizeof(*(items)), offsetof(__typeof__(*(items)), field), sizeof((items)->field), key, 0)
#define SortedAfter(items, n, field, key)                                                                              \
    Sorted_Find(items, n, sizeof(*(items)), offsetof(__typeof__(*(items)), field), sizeof((items)->field), key, 1)
/* in a sorted array of numbers */
#define SortedFromKeys(keys, n, key)  Sorted_Find(keys, n, sizeof(*(keys)), 0, sizeof(*(keys)), key, 0)
#define SortedAfterKeys(keys, n, key) Sorted_Find(keys, n, sizeof(*(keys)), 0, sizeof(*(keys)), key, 1)

/* ---- the program (heap_proc.c) ---- */

typedef struct {
    u64 lo, hi, offset;
    String8 path; /* the file, [heap], [stack]; empty: anonymous */
    b32 readable, writable, executable;
    b32 anonymous; /* no file: no path, or a name the program gave it ("[anon: glibc: malloc]") */
    u64 inode;     /* the file's number; 0: none */
} Mapping;

typedef struct {
    Mapping *maps;
    u32 count;
} Mappings;

typedef struct Proc Proc;
/* Start argv with the tap, the ring in it ($HEAPPOPOTAMUS_FD) and
 * HEAPPOPOTAMUS_HOLD=1. Its stdin is /dev/null and what it prints goes to
 * `log` (empty: nowhere). 0, with *error, if it could not be started. */
Proc *Proc_Start(String8 *argv, u32 argc, String8 tap, String8 log, u64 ring_events, Arena *arena, String8 *error);
/* `tap` empty: no tap, no ring; it waits, stopped, before exec, for the probes to be put in. Then: */
b32 Proc_Continue(Proc *p, String8 *error); /* it goes on: exec'd, its libraries loaded (false if exec failed) */
/* the files a program will have, before it runs: itself, and the libraries its loader would load */
String8 *Proc_FilesOf(String8 program, Arena *arena, u32 *count);
String8 *Proc_MappedFiles(Proc *p, Arena *arena, u32 *count); /* the files it has mapped now, each once */
/* where a symbol (a function or a variable: a runtime's global) is in its memory; 0 if not found. Kept */
u64 Proc_SymbolAddress(Proc *p, String8 name);
/* the addresses of the variables (sized data symbols) whose names end so, in every file mapped; at most max */
u32 Proc_SymbolsEnding(Proc *p, String8 suffix, u64 *out, u32 max);
/* the variables whose names start so (V8's v8dbg_type_*), their names and addresses; into the arrays, max
 * at most. The names are kept as long as the program is read */
u32 Proc_SymbolsStarting(Proc *p, String8 prefix, String8 *names, u64 *addrs, u32 max);
/* A program already running, by pid: not started, so not ended either
 * (Proc_Stop lets it be). Reading its memory needs CAP_SYS_PTRACE unless
 * ptrace_scope is 0. 0, with *error, if there is no such process, or it isn't the one that began at `started` (0: whichever it is) */
Proc *Proc_Attach(i32 pid, BootTicks started, Arena *arena, String8 *error);
/* what the kernel says of any process, by its pid in digits; false: there is none such. (A signal's handler may ask) */
typedef struct {
    i32 parent;
    char state;
    BootTicks started;
} ProcStat;
b32 Proc_StatRead(char const *pid, ProcStat *out);
/* a file of /proc, whole; empty: it can't be read. (They say that they are empty, and OS_FileRead believes it) */
String8 Proc_FileText(Arena *arena, String8 path);
/* started: killed and waited for, with all that it started; attached: let be. Then freed. One is started at a
 * time: whatever is younger than it, and ours, is taken for its. This and Proc_Alive are for the thread that
 * called Proc_Start, the first: they wait for that one's children */
void Proc_Stop(Proc *p);
b32 Proc_Attached(Proc *p);
/* held (Halt_Begin, every thread), and going again: for a look that must not change under it. False if it would not stop:
 * Proc_WhyNotPaused. One that stood still already (its user's Ctrl-Z, a debugger beside it, a longer pause) is left so by
 * Proc_Resume: only what Proc_Pause stopped goes on */
b32 Proc_Pause(Proc *p);
void Proc_Resume(Proc *p);
String8 Proc_WhyNotPaused(Proc *p);

/* A program held, every thread of it, until it is let go: heap_halt.c. It goes on by itself if heappopotamus ends, however
 * that happens, and `for_ms` after it was last said that it is still wanted (Halt_Longer). 0, with *error: it couldn't be
 * held, and runs. Its children run on. first: this thread before all others, as it won't stay where it is for long; 0: none.
 * ours: it is a child of heappopotamus' own */
typedef struct Halt Halt;
Halt *Halt_Begin(i32 pid, i32 first, b32 ours, u64 for_ms, Arena *arena, String8 *error);
/* whom the system lets hold a program (yama's ptrace_scope): 0 any of its user's, 1 who started it or was named by it, 2 root alone,
 * 3 nobody, and no right helps. 0 too where there is no yama */
u32 Halt_PtraceScope(void);
b32 Halt_Holding(Halt *h); /* false: it went on by itself, or h is 0 */
/* As soon as there is something to read at `fd` (-1: not looked for any more) it goes on by itself: while a long answer is made, the
 * window's next question waits there, and that is to go on */
void Halt_Watch(Halt *h, i32 fd);
b32 Halt_WasAsked(Halt *h); /* it went on by itself for that, and not as its time was over */
/* told as it goes on by itself, by its own thread and before it does; not at Halt_End */
void Halt_OnLeave(Halt *h, void (*told)(void *ctx), void *ctx);
void Halt_Longer(Halt *h, u64 for_ms);
/* Somebody else is to have it, a debugger, which can't attach while it is held here. As soon as `wanted` says so it is let go, by the
 * thread that holds it. With tid it doesn't move meanwhile: that thread alone goes on until `let_in` says that it has seen to it, and
 * then all are left with a SIGSTOP, for whoever comes to take away. Without, or if that takes over a second, it runs */
typedef struct {
    b32 (*wanted)(void *ctx);
    b32 (*let_in)(void *ctx);
    void (*left)(void *ctx); /* told once the SIGSTOP is sent, and before any thread is let go */
    void *ctx;
    i32 tid;
} HaltNext;
void Halt_GiveTo(Halt *h, HaltNext next);
b32 Halt_WasGiven(Halt *h);
/* Another process that has the very same memory (clone with CLONE_VM and no thread): it isn't held, and writes on. Its pid, and what
 * it is called; 0: there is none, or the kernel doesn't say */
i32 Halt_Sharer(Halt *h, Arena *arena, String8 *name);
void Halt_End(Halt *h); /* it goes on; h is gone */
i32 Proc_Pid(Proc *p);
TapRing *Proc_Ring(Proc *p); /* 0 when attached */
b32 Proc_Alive(Proc *p);     /* not exited (held at its end still counts: its memory is there) */
u32 Proc_Execs(Proc *p); /* times it started another program in its place (exec): what was learned before is stale */
/* is the tap in its memory, as it is now? Coming: it is loaded, but its turn to begin hasn't come yet */
typedef enum {
    Tap_Absent,
    Tap_Coming,
    Tap_There,
} TapState;
TapState Proc_Tapped(Proc *p);
u32 Proc_ExecsSeen(Proc *p); /* the same, as last found: nothing is asked (while a look is being taken) */
b32 Proc_Held(Proc *p);      /* it ended and waits (HEAPPOPOTAMUS_HOLD) */
/* Started: did the tap load in it (its ring says so)? When not, why that
 * is likely, in a sentence (empty if loaded or attached). What the program is made with is not looked
 * at: a runtime with no malloc to tap says so itself (Runtime_TapTrouble) */
String8 Proc_TapTrouble(Proc *p, Arena *arena);
String8 Proc_Name(Proc *p);
String8 Proc_Program(Proc *p);                        /* its file */
i32 Proc_Child(Proc *p, Arena *arena, String8 *name); /* the first of the programs it runs, as pid; 0: none */
/* where its threads' stacks are now: the stack pointer of each thread waiting in a system call
 * (/proc/PID/task/TID/syscall; needs the right to ptrace it); those running are not known */
u64 *Proc_StackPointers(Proc *p, Arena *arena, u32 *count);
u64 Proc_FirstStackPointer(Proc *p); /* of its first thread alone; 0: it runs */
/* its threads: each one's id (the program's own for its first), its name, and where it is while it waits
 * in a system call (its stack pointer, its program counter: 0 while it runs, which cannot be asked
 * without stopping it) */
typedef struct {
    i32 tid;
    String8 name;
    u64 sp, pc;
} ProcThread;
ProcThread *Proc_Threads(Proc *p, Arena *arena, u32 *count);
Mappings Proc_Maps(Proc *p, Arena *arena); /* sorted by address */
/* is it memory of the program's alone, no file's and shared with nobody? Then what of it was never touched is zeros. 0: no */
b32 Maps_Own(Mapping const *m);
Mapping *Maps_Find(Mappings m, u64 addr); /* 0 if none holds it */
/* read n regions of its memory: dst[i] gets len[i] bytes from src[i];
 * got[i] says how many arrived (0: not there any more) */
void Proc_ReadMany(Proc *p, u64 const *src, u8 **dst, u32 const *len, u32 *got, u32 n);

/* A page made of many readings that shows one moment (heap_hold.c). Between begin and end what this thread reads is remembered;
 * `Proc_HoldRound` says of the page just made whether it was all so at one moment, and `Proc_HoldNext` reads it anew in one go,
 * for the page to be made again: `for (Proc_HoldBegin(p);; Proc_HoldNext()) { make it; if (Proc_HoldRound() == Hold_Still) break; }`
 * with an end to it, and Proc_HoldEnd */
typedef enum {
    Hold_Not, /* too much was read to be remembered: not known */
    Hold_Still,
    Hold_Moved,  /* some of it changed. The page may be right all the same: what changed needn't be shown */
    Hold_Beyond, /* and it led to places that were not in the one reading */
} HoldIs;
void Proc_HoldBegin(Proc *p);
HoldIs Proc_HoldRound(void);
void Proc_HoldNext(void);
void Proc_HoldEnd(void);
/* what is read from here on is no page's, until it is said to be over (one may lie in another): a runtime reads its whole heap, to answer from it for a while */
void Proc_HoldAside(b32 aside);
/* The page is made once more: a runtime answers it from the same moment as before, however old that is by now */
b32 Proc_HoldAgain(void);
/* what the page is of, and not what that leads to: it may change at any time, and is shown as it was at the moment */
void Proc_ReadOwn(Proc *p, u64 const *src, u8 **dst, u32 const *len, u32 *got, u32 n);
/* the program itself, whatever is remembered */
void Proc_ReadNow(Proc *p, u64 const *src, u8 **dst, u32 const *len, u32 *got, u32 n);

/* Which of its pages are there (/proc/PID/pagemap), without touching them: to read one that was never touched makes a page
 * table in the program, and one in swap comes back into its memory. A program we started may bear that; one we attached to is
 * somebody else's. Asked a stretch at a time, so go through them by address */
typedef enum {
    Page_Unknown, /* the system doesn't say: it tells only the program's own user, and of a setuid one only root */
    Page_There,
    Page_Never, /* it has none: if it is no file's and not shared, it reads as zeros */
    Page_Swapped,
    Page_Filed, /* there, as the file has it, or shared with others */
    Page_Guard, /* made to fail if touched (madvise's guard pages, at the end of a thread's stack) */
} PageIs;
typedef struct {
    i32 fd; /* < 0: not known, of any */
    u64 size, from, *words;
    u32 count;
    b32 none_swapped; /* it had nothing in swap when this was made */
} Pages;
Pages Proc_Pages(Proc *p, Arena *arena);
PageIs Proc_PageIs(Pages *pages, u64 addr);
u64 Proc_PagesEnd(Pages const *pages); /* so far they are known without asking again; ~0: nothing is, nor will be */
void Proc_PagesClose(Pages *pages);
/* len bytes written to its memory at addr, all at once, with the access it is read by (its parent's, or
 * the capabilities' when attached); false if not all were (not mapped, not writable, gone) */
b32 Proc_Write(Proc *p, u64 addr, u8 const *bytes, u32 len);
/* the function a return address is in (its name empty if no symbol covers it). Whose it is, the
 * program's own or an allocator's, is not the process's to say: heap_look.c asks the specs */
typedef struct {
    String8 name;    /* as people read it (demangled) */
    String8 written; /* as the file has it */
    String8 module;  /* the file's base name */
} Symbol;
Symbol Proc_Symbol(Proc *p, Mappings maps, u64 addr, Arena *arena);
/* the first function that begins at addr or after it, in the same file: for code without a symbol, laid before the
 * function it is part of (GHC's) */
Symbol Proc_SymbolAfter(Proc *p, Mappings maps, u64 addr, Arena *arena);
/* the file a mapping is of, opened for reading: the program's own, also where its path means another one to us or
 * none (it runs in a container), or was deleted (the program itself only). -1: it can't be had. Not by path instead:
 * that may be another file */
int Proc_OpenFile(Proc *p, Mapping const *m);
/* the debug info and symbols that were taken out of it, if they are on this machine (Elf_Beside) */
ElfFile Proc_FileBeside(Proc *p, Arena *arena, ElfFile const *file, String8 path);
/* and what that has in common with others (Elf_Common) */
ElfFile Proc_FileCommon(Proc *p, Arena *arena, ElfFile const *file);
/* where an address of the program's is in its file: the file's path and the address the file gives it
 * (its symbols', its debug info's); false if in no file */
b32 Proc_FileAddress(Proc *p, Mappings maps, u64 addr, String8 *path, u64 *vaddr);
/* The unwind tables of the file whose code pc is in (heap_unwind.h), read when first asked for, and pc as the file has it; 0: it is
 * in no file */
struct UnwindTables const *Proc_Unwind(Proc *p, Mappings maps, u64 pc, u64 *vaddr);
/* where the function around pc begins, as its file has it: by those, so also of one without symbols. false: not said */
b32 Proc_FunctionStart(Proc *p, Mappings maps, u64 pc, u64 *vaddr);
/* is it in a page that a file's code or variables have, those of zeros, too? By the file's own headers: that a mapping lies
 * right behind the file's doesn't say so. *path: the file */
b32 Proc_InFile(Proc *p, Mappings maps, u64 addr, String8 *path);
/* the other way: where the program has a file's address (0 if the file is not mapped) */
u64 Proc_RuntimeAddress(Proc *p, Mappings maps, String8 path, u64 vaddr);
/* the variable (a sized data symbol) addr is in, as Proc_Symbol says a function; its name empty if none */
Symbol Proc_DataSymbol(Proc *p, Mappings maps, u64 addr, Arena *arena);
/* a function's name as people read it: C++ and Rust demangled to the name alone ("os::malloc"), the
 * compiler's clones' suffixes dropped ("foo.isra.0" -> "foo") */
String8 Sym_Readable(Arena *arena, String8 name);
/* the tap's file: $HEAPPOPOTAMUS_TAP, else libheappopotamus.so next to this program, else in ../lib */
String8 Tap_Path(Arena *arena);

/* ---- the live chunks (heap_model.c) ---- */

#define BORN_BEFORE (~0ull) /* born_ns of a chunk found by walking the heap: before heappopotamus looked */

typedef struct {
    u64 addr, size, born_ns; /* born: since the events started; BORN_BEFORE if not known */
    u32 stack;               /* which stack (Model_Stack); a stack of no frames when not known */
    u16 allocator;           /* whose it is (heap_alloc.c): 0 glibc's malloc */
    u16 cls;                 /* what kind its runtime says it is (Runtime.region names it); 0 if none */
    u64 used;                /* how much of it is filled, if its runtime says (GHC's blocks); 0 if not */
} Chunk;

typedef struct {
    u64 frames[TAP_FRAMES];
    u32 nframes;
    b32 cut; /* it isn't whole: more callers, further out, couldn't be found for sure (heap_callers.h). None is missing between two */
} Stack;
/* are all of its callers in it? Not if it was cut, nor if it is as long as one can be: then its last name isn't who began it */
b32 Stack_IsWhole(Stack const *stack);

typedef struct {
    u64 events, allocs, frees;
    u64 unknown_frees; /* frees of what was not seen allocated (before the tap, or by another allocator) */
    u64 live, live_bytes;
    u64 version;  /* goes up with every batch of events taken */
    u64 waits;    /* the program found the ring full */
    u64 left_out; /* of the heap that was there before: so many bytes were not read, it is too big */
    u64 lost;     /* events that never came: of what it holds, some may have been freed */
    /* the program moving the end of its heap itself (brk, sbrk: not malloc doing it) */
    u64 brks;      /* how often */
    u32 brk_stack; /* from where, the last time */
    u64 brk_at;    /* where to, the last time */
} ModelStats;

/* a call site: the first function of the program's own on a stack */
typedef struct {
    String8 name;
    u64 pc; /* a return address in it, the first seen (for its debug info) */
} Site;

typedef struct Model Model;
Model *Model_Start(Proc *p);     /* the tap's: a thread starts draining the ring */
Model *Model_Make(u64 start_ns); /* events come through Model_Feed (eBPF); start_ns: CLOCK_MONOTONIC */
/* last_waits: the thread whose call the last one is, if it waits for the word whether the program is to be halted in it; 0: that is over,
 * as all the others are, and halts nothing */
void Model_Feed(Model *m, TapEvent const *events, u32 count, i32 last_waits);
/* chunks found otherwise (heap_walk): those at an address it has no chunk at, as born before */
u32 Model_Seed(Model *m, Chunk const *chunks, u32 count, u64 left_out);
/* so many events were lost on their way, in all, says who feeds it */
void Model_Lost(Model *m, u64 lost);
/* between what was fed so far and what comes next, some were lost: a block may have been made anew unseen */
void Model_Gap(Model *m);
void Model_Stop(Model *m);
/* what is live now, sorted by address, in `arena` */
Chunk *Model_Snapshot(Model *m, Arena *arena, u32 *count, ModelStats *stats);
/* the mappings the program made itself (mmap, mremap; not malloc's), sorted by address: as chunks,
 * addr and size (whole pages), born_ns, stack */
Chunk *Model_Mapped(Model *m, Arena *arena, u32 *count);
Stack Model_Stack(Model *m, u32 id);
u32 Model_NoStack(Model *m); /* the stack of no frames: for chunks found, not seen allocated */
ModelStats Model_Stats(Model *m);
/* every event the program has made so far is taken (the tap's ring read to its end): to be asked with the
 * program stopped (Proc_Pause), so that what the model says then is how the program is. false: a thread was stopped in the
 * middle of writing one, and what came behind it can't be read until that thread goes on */
b32 Model_Settle(Model *m);
/* What the program had done when this was called is taken: it isn't waited for what it does since, nor longer than some
 * milliseconds. After something of a running program's memory was read, Model_At then says whose it was */
void Model_CatchUp(Model *m);
/* Who feeds it (Model_Feed) says how it is caught up with: up_to_now takes all the program has done. 0: no more */
void Model_FedBy(Model *m, void (*up_to_now)(void *ctx), void *ctx);
/* is a chunk of a look still the one it was, and not freed, or another in its place? */
b32 Model_Lives(Model *m, Chunk const *c);
/* the same of many: gone[i], by chunk */
void Model_Gone(Model *m, Chunk const *chunks, u32 count, u8 *gone);
/* every chunk known dropped: the program became another (exec), and they were the first one's */
void Model_Forget(Model *m);
/* Is the tap in the program that is there now, and has the ring's word been read that it is another? Then what the first one had
 * was dropped at that word, and what is known is the new one's. (Waits for the ring's reader, half a second at most) */
b32 Model_AnotherTold(Model *m);
/* the live chunk that begins at addr, as the events have it; its size 0 if there is none */
Chunk Model_At(Model *m, u64 addr);

/* ---- allocators other than glibc's (heap_alloc.c) ---- */

/* a term of a value: an argument, what was returned, a constant, or what one of those points to.
 * Laid out as the probes' (heap_bpf.bpf.c struct term) */
typedef struct {
    u8 src; /* 0 none (1 in a product), 1..6 an argument, 7 what was returned, 8 the constant `off` */
    u8 deref, width, pad;
    i32 off;
} AllocTerm;
typedef struct {
    AllocTerm a, b; /* a * b << shift */
    u32 shift, pad;
} AllocValue;
typedef enum {
    Probe_Alloc = 1,
    Probe_Free = 2,
    Probe_Realloc = 3
} ProbeKind;
typedef struct {
    u32 kind;
    String8 *names; /* one function, by each name it may have */
    u32 name_count;
    AllocValue size, addr, old;
} AllocProbe;
typedef struct {
    u32 id; /* 0 glibc's malloc (the tap's, the probes' own); the rest from their specs */
    String8 name, title, source;
    String8 *detect; /* there if any of these functions is, or of these sections (".text") */
    u32 detect_count;
    String8 *rt_modules, *rt_functions; /* frames of its own, not call sites (GLOB: a prefix and *) */
    u32 rt_module_count, rt_function_count;
    AllocProbe *probes;
    u32 probe_count;
    /* what it gives out another one gave it, malloc or whichever the program chose: a chunk that both report is that one's */
    b32 over;
    /* with any of these functions in the same file that other one is the C library's malloc: no need to probe it */
    String8 *on_malloc;
    u32 on_malloc_count;
    String8 describe; /* a built-in describer: python, ghc, go */
    String8 *helper;  /* a program of the user's, and its arguments */
    u32 helper_argc;
} Allocator;
void Alloc_Load(void);        /* the built-in specs, then the user's; once (the others call it) */
String8 Alloc_Problems(void); /* what was wrong in them, a line each (FILE:LINE: what) */
u32 Alloc_Count(void);        /* ids are 0 .. this - 1 */
Allocator const *Alloc_Get(u32 id);
Allocator const *Alloc_Named(String8 name);  /* 0 if none */
String8 Alloc_Names(u64 bits, Arena *arena); /* "jemalloc, python": those of the bits set (glibc's left out) */
b32 Alloc_RuntimeModule(String8 base);       /* a file whose frames are an allocator's */
b32 Alloc_RuntimeFunction(String8 name);     /* a function that is */
/* which allocators these files have (any of their `detect` functions): bit i for allocator i */
u64 Alloc_Detect(String8 const *paths, u32 count);
/* those of them that give out what the C library's malloc doesn't: it alone is not enough to look at */
u64 Alloc_ToProbe(String8 const *paths, u32 count);
b32 Elf_HasFunction(String8 path, String8 name);
/* the names a spec's function has among a file's (Elf_Functions): `name` if there, or for "*SUFFIX" each
 * that ends so; into out, max at most */
u32 Alloc_FindNames(String8 funcs, String8 name, String8 *out, u32 max);
String8 Elf_Functions(Arena *arena, String8 path); /* its functions' names: "\nname\nname\n" */
/* a symbol's value in a file (0 if none); *fixed: the file is loaded where it says (not position-independent) */
u64 Elf_Symbol(String8 path, String8 name, b32 *fixed);

/* ---- runtimes known from the inside (heap_runtime.c; plugins, runtimes/NAME.c): a spec's `describe` ---- */

/* what some bytes of a chunk are, for a page of it (lopan's cursor): from off (the chunk's start is 0),
 * len bytes, and what they are, said as a note ("field 1 of tag 0, 3 fields: int 37") */
typedef struct {
    u64 off;
    u32 len;
    String8 note;
} ChunkField;

/* a page of a chunk (or of a mapping) asked about: what was read of it (got bytes, the chunk's from
 * offset base on; base is 0 when the page ends within its runtime's read_max, so a walk can start at
 * the chunk's start), and the offsets wanted, [from, to) */
typedef struct {
    u8 const *bytes;
    u32 got;
    u64 base, from, to;
} PageView;

typedef struct {
    String8 kind;  /* what it is, short: its node's name ("dict", "gen 1: Main.Person x40") */
    String8 lines; /* what more is told, a line each ("\n"-ended): in its text, after the header */
    b32 no_bytes;  /* the lines say it better than its first bytes do: those are left out */
} Described;
/* A runtime's heap by type (Runtime.types). A type is known by its key, never by an address: a collector that copies
 * moves everything, and what is shown of a type is to stay where it is */
typedef enum {
    Whose_Own,     /* the program's: what its writer called so */
    Whose_Library, /* a library's, the language's own */
    Whose_Runtime, /* the runtime's, for itself (stacks, what is left of evaluated thunks) */
} TypeWhose;
typedef enum {
    Type_Value,
    Type_Thunk,    /* put off, and not computed yet */
    Type_Function, /* a closure of a function, or one with some of its arguments */
    Type_Array,
    Type_Other,
    Type_Bytes, /* its objects are nothing but their bytes: a text, a buffer (HeapObject.data), shown without what points to them */
    Type_Unknown, /* no type: what is known of these is only who allocated them (`name`: the call site) */
} TypeKind;
typedef struct {
    String8 key;
    String8 module, name; /* "Main", "Node"; module empty: it is in none */
    String8 made;         /* where in the source these are made ("insert, Toy.hs:41"); empty if not known */
    u8 whose, kind;
    u64 count, bytes;             /* those that have outlived a collection */
    u64 young_count, young_bytes; /* made since: some of them nobody uses any more */
    u64 holds, held; /* HeapTypes.holds_known: of the program's own, the others' bytes that are there through it; of the
                      * others, those of its bytes that are so */
    u64 chunks;      /* debug info's: they lie in so many chunks of malloc's, and are shown and changed as those are */
    b32 whose_unsaid; /* nothing says whose it is: `whose` is then the smaller mistake, and its page says that it isn't known */
} HeapType;
/* so many pointers in objects of one type (its index) to objects of another */
typedef struct {
    u32 from, to;
    u64 count;
} HeapTypeLink;

/* so many pairs of types at most does a runtime count what leads to what of: that there are more the map says */
#define HEAP_LINKS_MOST (1u << 16)
/* a place in the source that makes objects of a type */
typedef struct {
    String8 key;    /* the type it makes */
    String8 module; /* the module the line is in */
    String8 in;     /* the function there, "Shop.load"; empty: not known */
    String8 file;   /* as the program has it, the whole path if it is known */
    u32 line;       /* 0: not known */
    u8 whose; /* TypeWhose: Whose_Own, the program's code; else a library's, of which nothing of the program's was found */
    u64 count,
        bytes; /* of those there are now, how many it made; 0: not known, only that the code there makes such ones */
    /* The place's own, whatever it makes: Rt_PlaceId of what stands above, the same at every look. 0: the line isn't known,
     * and what is counted here can't be asked for by itself (Runtime.values_made: 0 is all of no known line together) */
    u64 id;
} HeapPlace;
/* a single object of a runtime's heap, as a row of its type's table */
typedef struct {
    String8 name; /* "userAgent"; empty: only its place is known */
    u32 off, len; /* where in the object, in bytes */
    String8 says; /* its value, short: `42`, `"Mozilla/5.0"`, `Just 3`; of what isn't computed yet nothing */
    u8 kind;      /* TypeKind, of what it points to: Type_Thunk, not computed yet */
    u8 certain;   /* what it says is so, whatever values_told warns of */
    String8 made; /* of a thunk or a function: where in the source it was made; empty if not known */
    u64 to,
        to_mark; /* the object it points to (at the object's own `when`), and that one's mark; 0: none, or nothing of the heap */
    String8 to_key; /* that one's type */
    /* How long the value is if `says` is only its beginning: in letters, of a list or a map in items, of a Type_Bytes in
     * bytes. 0: `says` is all of it, or it isn't known (and `says` ends in "...") */
    u64 full;
    String8 type; /* the value's type as the language writes it, "String"; empty: it is called as to_key is */
    /* The types of the records it was unpacked from into this object, outermost first, "Line.Point": one for each dot in its
     * name (`first.from.px`). Empty: not known, or it wasn't */
    String8 within;
    u64 to_place; /* HeapObject.place of the one it points to */
} Field;
typedef Field ObjectField; /* (its name before ABI 7; new code says Field) */
typedef struct {
    u64 addr;
    /* The number of the collection it was read after: `addr` is good until the next one. Always 0 if nothing moves. It
     * counts every collection that may move anything, or put another object where one was */
    u64 when;
    /* What it is known again by once it was moved: a hash of what it says itself and its fields, one step deep, by value and
     * never by address. Two that say the same have the same. 0: nothing in it tells it from others */
    u64 mark;
    u32 size;
    String8 key;  /* its type */
    String8 says; /* itself in a few words, as a field that points to it shows it */
    /* Where its bytes are what it is, a text or a buffer: those, without its header and wherever they are (a ByteString's are
     * not in it). They stand under it on the tab of bytes. data_len 0: it is no such thing */
    u64 data, data_len;
    ObjectField *fields;
    u32 field_count;
    u64 full; /* as in ObjectField */
    String8
        made; /* the place that made it: "load, shop.py:41", the nearest one in the program's own code; empty: not known
                   * (what `places` tells says why) */
    u64 place; /* HeapPlace.id of the place `places` counts it at; 0: not known, or it wasn't asked by one that has places */
    /* What its type counts for it (HeapType.bytes): with what the language keeps before `addr`, and the blocks that belong to
     * it alone (a list's table). Never less than size; 0: the same as size. Only told, nothing is read by it: from addr on
     * there are `size` bytes of it and no more */
    u64 bytes;
} Object;
typedef Object HeapObject; /* (its name before ABI 7; new code says Object) */
/* is an object still used? */
typedef enum {
    Life_Unknown,
    /* something that is used holds it; or it is counted, and then only: somebody holds it. Objects that hold each other in a
     * ring are counted, too, and are garbage all the same */
    Life_Living,
    Life_Dead, /* nobody does: its collector, or its count, says so already */
} ObjectLife;
#define RUNTIME_ADDRS 128 /* so many addresses at once (Runtime.objects_at) */
/* memory the runtime has and no object is in: "kept for later", "not filled yet" */
typedef struct {
    String8 name, note;
    u64 bytes;
} HeapRoom;
typedef struct {
    HeapType *types;
    u32 count;
    HeapTypeLink *links;
    u32 link_count;
    HeapRoom *rooms;
    u32 room_count;
    u64 unread;   /* bytes in use that could not be read as objects */
    String8 told; /* by what a type is taken for the program's own, in a sentence */
    /* What one has to know to read its values right, in a sentence above their table: "a Char or a Float looks like an
     * Int"; empty: nothing */
    String8 values_told;
    b32 holds_known; /* HeapType.holds and .held were found going from object to object; else they are estimated */
    b32 counted;     /* what nobody uses any more is let go at once (Python): there are no dead ones among them */
    u64 malloc_bytes,
        malloc_count; /* of chunks of malloc's that are counted among the types, not to be counted twice */
    /* where what is not computed yet is made isn't known: how it can be; empty: it is known. If by_file: why more isn't known of those
     * of no known type */
    String8 hint;
    /* With `false`: it is at it, and so many of a hundred parts are done (1 to 99). It is asked again at the next look, and
     * goes on */
    u32 working;
    /* With `false`: it never will be able to say it of this program, and why, in a sentence: "a Python older than 3.12 is not
     * read by type". The program is then shown by call site */
    String8 never;
    b32 by_file; /* a type's module is the file that declares it (C has no other): no part of its name */
} HeapTypes;

/* the words of a chunk that may be pointers */
typedef struct {
    u64 *bits;      /* bit w: the word at 8 * w */
    b32 none_after; /* nor is any behind the bytes that were read */
} ChunkRefs;

typedef struct {
    char const *name;     /* as a spec's `describe` names it */
    char const *language; /* as people call it ("Go"), in what is said of its programs */
    /* set if its programs have no malloc to tap (they map their memory themselves): what the map shows
     * of them, said in place of "the tap did not load" */
    char const *no_malloc;
    u32 read_max; /* bytes of each of its chunks read (for describe, and for pointers) */
    /* the chunks it keeps itself, as they are now: in place of its allocator's from events */
    Chunk *(*walk)(Proc *p, Mappings maps, u32 allocator, Arena *arena, u32 *count);
    /* each of n chunks shown (what was read of each in bytes[i], got[i] bytes): what it is */
    void (*describe)(Proc *p, Chunk const *chunks, u8 *const *bytes, u32 const *got, u32 n, Arena *arena,
                     Described *out);
    /* a mapping of its own: its name; empty if not one */
    String8 (*mapping)(Proc *p, Mapping const *m, Arena *arena);
    /* the region of its chunks of a kind (Chunk.cls, as its walk set it): a key and a name, so its
     * heap is shown in parts (GHC's generations); 0: its chunks are one region */
    String8 (*region)(u32 cls, Arena *arena, String8 *name);
    b32 also_malloc; /* describe glibc's chunks too (Python's big objects come from malloc) */
    /* its collector moves objects, or puts another where one was, as the program runs: an address and the bytes there
     * don't say which object it is, and nothing in its heap is offered to be changed */
    b32 moves;
    b32 regions_first; /* its regions before the others on the map, whatever their addresses (the stacks) */
    /* the most lines a chunk's text can have: its box is that tall from the first, open or not, full or
     * not, so nothing moves when it opens or fills (0 or none: guessed, as any chunk's) */
    u32 (*lines_hint)(Chunk const *c);
    /* what a page of chunk c is, field by field (page: its bytes, and which of them are asked about).
     * Fields may begin before the page. Returns how many, in *out */
    u32 (*fields)(Proc *p, Chunk const *c, PageView const *page, Arena *arena, ChunkField **out);
    /* the same for a page of a mapping without chunks (a runtime's own heap: the Java heap), if it is
     * one of its own: [lo, hi) the mapping, the page's offsets from lo. 0 fields: not its own, or
     * nothing to say */
    u32 (*mapping_fields)(Proc *p, u64 lo, u64 hi, PageView const *page, Arena *arena, ChunkField **out);
    /* its heap by type, for the map by type: what of each there is, counted in the chunks its walk gave (these n,
     * by address). false: it can't say it now; or never (HeapTypes.never) */
    b32 (*types)(Proc *p, Chunk const *chunks, u32 n, Arena *arena, HeapTypes *out);
    /* The objects of one of those types, by its key: from the `skip`th on in the order of the walk, at most max, with
     * their fields, all of one reading. Returns how many. Two calls are of two moments: a collection between them
     * changes the order */
    u32 (*values)(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, u64 skip, u32 max, HeapObject *out);
    /* One of them once more: at addr, if there was no collection since (`when` is still the number) and it has that type and
     * mark; else the one that has the mark, wherever it is now, if exactly one has it. false: it is gone, or can't be told
     * from others. With mark 0 and another `when` it is always false: what is at addr now is somebody else */
    b32 (*value_at)(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, u64 addr, u64 mark, u64 when,
                    HeapObject *out);
    /* what points to the object at addr, at most max of it, without their fields but for the one it is by (field_of).
     * What holds it and is no object has no key, and says what it is ("a thread's stack"). Returns how many there are */
    u32 (*held_by)(Proc *p, Chunk const *chunks, u32 n, Arena *arena, u64 addr, u32 max, HeapObject *out,
                   ObjectField *field_of);
    /* The places that make objects of a type (key empty: of all types, one entry for each type at each line), the most
     * first, those without a count after them, at most max. *told: in a sentence, how it is known, or what it would take to
     * know it (a switch at the start, a build); set also if there are none. Returns how many there are */
    u32 (*places)(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, u32 max, HeapPlace *out,
                  String8 *told);
    /* A value whole, of which a field shows only the beginning: as text, its line ends real, cut only between two letters, at
     * most `most` of them (a list: its first items, written as in `says`). Of the object value_at finds by key, addr, mark
     * and when; field: its place in the object's `fields`, ~0: what the object itself says. *all: how long it is, as `full`
     * says it; 0: not known. Asked for one at a time, when somebody stands on it. Empty: it can't, it is no text, or the
     * object isn't there any more */
    String8 (*value_whole)(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, u64 addr, u64 mark, u64 when,
                           u32 field, u64 most, u64 *all);
    /* Which words of its chunks are references, told from their bytes (got[i] of each, from its beginning; n chunks at once).
     * All bits are set when it is asked: it clears those of the words that are none. A chunk it can't tell of it leaves as it
     * is. p 0: the program can't be asked now (a pause, it has ended): by what is known of it already */
    void (*refs)(Proc *p, Chunk const *chunks, u8 *const *bytes, u32 const *got, u32 n, ChunkRefs *out);
    /* set if what its walk gives is only a part of what it made: which part, and where the rest is told, for the titles
     * where its chunks stand; 0: they are all of it */
    char const *part;
    /* As values, but only those of the type that `places` counts at one place (HeapPlace.id); place 0: those of which no
     * place is known, all of them if none is of any. 0: it can't, and has no places then either */
    u32 (*values_made)(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, u64 place, u64 skip, u32 max,
                       HeapObject *out);
    /* As walk, but its pages and not its objects: a chunk each, or for each run of them. For the map by type, which asks a look
     * only where the runtime's heap is, and types() of what is in it: with millions of small objects a chunk for each took more
     * than the program's heap itself. 0: walk is asked, whatever the map shows */
    Chunk *(*walk_pages)(Proc *p, Mappings maps, u32 allocator, Arena *arena, u32 *count);
    /* Which object each of these addresses is in, wherever in it: as value_at says it, but without its fields (addr: its
     * beginning; when, mark, size, key, says). field_of: the field of it the address is in, by name and place; no name: in
     * none it can tell. In no order, at most RUNTIME_ADDRS at once, all of one reading, so all have one `when`.
     * What a language keeps before an object's own beginning is the object's, too (Python's header for its collector, the
     * fields it lays in front): such an address is below the `addr` that is told. Where a text's bytes stand apart from its
     * object (`data`), an address in them is that object's, if that costs no search.
     * An empty key: in no object, or it can't say which. All three are zero for each address when it is asked (Life_Unknown),
     * and it leaves them so then. It never guesses from what lies beside. life: Life_Unknown where only a marking of the whole
     * heap would tell; no walk is made for this alone. false: nothing can be said now.
     * An address that was found earlier is older than this reading: what was there may have moved, and another lies there
     * now. Who asks reads again what it found there, in the same pause or with the same `when`, before it writes a name
     * beside it. 0: the runtime can't tell */
    b32 (*objects_at)(Proc *p, Chunk const *chunks, u32 n, Arena *arena, u64 const *addrs, u32 count, Object *out,
                      Field *field_of, ObjectLife *life);
} Runtime;
/* allocator id's runtime (its spec's `describe`), its plugin loaded the first time; 0 if none */
Runtime const *Runtime_Of(u32 allocator);
/* where a runtime's plugin is (NAME.so, or a path as a spec gave it), by the first of these that has
 * it: $HEAPPOPOTAMUS_RUNTIMES (directories, `:` between), ~/.config/heappopotamus/runtimes/, runtimes/
 * beside heappopotamus, ../lib/heappopotamus/runtimes/ from it. Empty if none has it */
String8 Runtime_Find(Arena *arena, String8 name);
String8 Runtime_Dirs(Arena *arena); /* those directories, a line each */
String8 Runtime_Problems(void);     /* the plugins that would not load and why, a line each */
/* of the allocators in bits (as Alloc_Detect gives them), one whose runtime has no malloc to tap; 0 if none */
Runtime const *Runtime_NoMalloc(u64 bits);
/* why the tap is not in a started program, in a sentence (empty if it is, or attached): that its runtime
 * has no malloc to tap, which is no trouble, else what the process says is likely (Proc_TapTrouble) */
String8 Runtime_TapTrouble(Proc *p, Arena *arena);

/* ---- debug info (heap_dwarf.c) ---- */

/* the fields of a page of chunk c, by the type its debug info gives it: by its allocation site (site_pc, a
 * return address in the function that allocated it), else by a typed pointer to it from the program's
 * globals (chunks: all of them, by address). *what: the type ("Node", "struct entry *[64]"); 0 fields if
 * its debug info says nothing. A pointer's note ends in "->", for what it points to to be said after */
u32 Dwarf_ChunkFields(Proc *p, Mappings maps, Chunk const *c, u64 site_pc, Chunk const *chunks, u32 nchunks,
                      PageView const *page, Arena *arena, ChunkField **out, String8 *what);

/* All of a program's malloc'd memory by type, from its debug info: what a runtime answers of its own heap (Runtime.types,
 * .values, .value_at, .held_by), answered in the same words. Nothing in it moves, so `when` is always 0, and an object is
 * known again by its place and its birth */
typedef struct {
    Proc *p;
    Mappings maps;
    Chunk const *chunks; /* by address: malloc's, and other allocators' that say nothing of theirs */
    u32 count;
    u32 const *site; /* each one's call site, one of `sites` */
    Site const *sites;
    u32 site_count;
    Model *model; /* for the stacks they were allocated from (Chunk.stack); 0: those aren't known */
} DwHeap;
/* has the program's own file debug info? Looked at once */
b32 Dwarf_Has(Proc *p, Mappings maps);
/* tight, if not 0: how tight the chunks of each of out->types lie (heap_spread.h), counted from the chunks themselves */
struct Spread;
b32 Dwarf_HeapTypes(DwHeap const *heap, Arena *arena, HeapTypes *out, struct Spread **tight);
/* what it is at is let go, and the next asking begins anew; false: it was at nothing */
b32 Dwarf_HeapAnew(Proc *p);
/* these go by the last whole answer of Dwarf_HeapTypes */
/* is the object there in a block of malloc's that is known? before: made before anybody looked, its birth isn't known */
b32 Dwarf_HeapBlock(DwHeap const *heap, u64 addr, b32 *before);
u32 Dwarf_HeapValues(DwHeap const *heap, Arena *arena, String8 key, u64 skip, u32 max, HeapObject *out);
b32 Dwarf_HeapValueAt(DwHeap const *heap, Arena *arena, String8 key, u64 addr, u64 mark, HeapObject *out);
/* a type's chunks (also of one that isn't known, `?/NAME`), by address: their places in heap->chunks. Returns how many */
u32 Dwarf_HeapChunks(DwHeap const *heap, Arena *arena, String8 key, u32 **out);
/* the object of a known type at an address, or in whose bytes it is, without its fields: for a pointer's end */
b32 Dwarf_HeapObjectAt(DwHeap const *heap, Arena *arena, u64 addr, HeapObject *out);
/* is an address in a union of such an object? *around: the path to it, as a field's name (Dw_InUnion) */
b32 Dwarf_HeapInUnion(DwHeap const *heap, Arena *arena, u64 addr, String8 *around);
u32 Dwarf_HeapHeldBy(DwHeap const *heap, Arena *arena, u64 addr, u32 max, HeapObject *out, ObjectField *field_of);

/* what kind of value a field has: how it is shown, and how what is typed for it is read */
typedef enum {
    Value_Other,   /* shown, and not to be written from here */
    Value_Number,  /* a whole number */
    Value_Real,    /* one with a point */
    Value_Text,    /* letters, up to a 0 */
    Value_Enum,    /* one of `names` */
    Value_Bool,    /* one of `names`, and no other number */
    Value_Pointer, /* its value is not said here: what an address is, the map knows */
    Value_Group,   /* a struct, a union or an array in the struct: what is in it comes after it, a level deeper */
} ValueKind;

/* a field in parts, for the editor's panel: its name, its value and its type each by themselves */
typedef struct {
    u64 off; /* from the chunk's start */
    u32 len; /* 0: where it is is not known (a bit field) */
    ValueKind kind;
    String8 path; /* its name in the struct: "age", "accounts[0]", "home.city" */
    String8 name; /* and in what it is directly in: "age", "[0]", "city" */
    u32 level;    /* in how many groups it is */
    b32 other;    /* a union's member but the first: the same bytes, read otherwise */
    b32 range; /* a group that isn't gone into: a part of a long array, or an element of it, which the place isn't in */
    String8 value, type;
    String8 names;   /* an enum's, "NAME:VALUE,NAME:VALUE"; empty if too many */
    String8 leads;   /* a pointer's: what it leads to, said short; empty if not known */
    b32 one;         /* a pointer to one object, of which that may say more itself than the pointer's type does */
    b32 said;        /* the value, or what it leads to, is written as its language does, and wants no braces */
    u64 full;        /* and is only the beginning of so many: ObjectField.full */
    u32 decl_line;   /* where the struct's member it is in is declared; 0 if not said */
    u8 const *bytes; /* the ones the value was made from (0: not all read): what a write is to find there */
} TypedField;
typedef struct {
    String8 type;
    u64 count, index; /* the chunk holds that many of it; this is which (from 0) */
    u64 off, size;    /* where in the chunk it begins */
    TypedField *fields;
    u32 field_count;
    u32 before;        /* so many fields come before these */
    b32 more;          /* and some after */
    String8 decl_path; /* the file it is declared in, as the compiler had it; empty if not said */
    u32 decl_line;
    b32 chosen;          /* its type is the reader's choice (Dwarf_Choose), and no find */
    u64 part, part_size; /* the part of a long array the place is in: from where in the chunk; size 0: it is in none */
} TypedObject;
/* what is at `at` in chunk c, by its debug info (found as Dwarf_ChunkFields finds it), read now: false if
 * that says nothing. Of its fields `most`, around the one the place is in; follow: what its pointers lead to
 * is read, too */
b32 Dwarf_Object(Proc *p, Mappings maps, Chunk const *c, u64 site_pc, Chunk const *chunks, u32 nchunks, u64 at,
                 u32 most, b32 follow, Arena *arena, TypedObject *out);
/* places in a chunk: the parts of its long arrays they are in are gone into, too (those that were open before) */
typedef struct {
    u64 at[6];
    u32 count;
} OpenParts;
/* the same with all fields the struct has, up to `most`: a long array is in parts of a hundred, and only the one the place is in
 * is gone into (TypedField.range) */
b32 Dwarf_ObjectWhole(Proc *p, Mappings maps, Chunk const *c, u64 site_pc, Chunk const *chunks, u32 nchunks, u64 at,
                      u32 most, OpenParts const *open, Arena *arena, TypedObject *out);

/* A type the reader picks for a chunk whose own is not known, or guessed wrongly: from then on Dwarf_ChunkFields and
 * Dwarf_Object go by it, for that chunk (while it lives), or for all of its call site's. It is of the types in the
 * debug info of the program and of the file the chunk was allocated in */
typedef struct {
    String8 name;
    u64 size;
} TypeName;
/* those that fit in so many bytes, the best first; 0 if there is no debug info */
u32 Dwarf_Types(Proc *p, Mappings maps, u64 site_pc, u64 size, Arena *arena, TypeName **out);
/* the one picked for a chunk, and whether it is its call site's; empty: none */
String8 Dwarf_Chosen(Proc *p, Chunk const *c, u64 site_pc, b32 *of_site, Arena *arena);
/* picks one: by its name, the beginning of it, or its number in Dwarf_Types; `-` takes it back. *before: what puts back
 * what was. false: *message says why not */
b32 Dwarf_Choose(Proc *p, Mappings maps, Chunk const *c, u64 site_pc, b32 site, String8 typed, Arena *arena,
                 String8 *before, String8 *message);

/* the file (as the compiler had it) and the line the code at pc was compiled from; false if not known. For
 * a return address ask about the one before it, which is in the call */
b32 Dwarf_Line(Proc *p, Mappings maps, u64 pc, Arena *arena, String8 *file, u32 *line);

/* where code is in the source (heap_dwarf_places.c) */
typedef struct {
    String8
        file; /* whole, as the compiler had it, without `.` and `..`; without a `/` in front if its beginning isn't known */
    u32 line;
    String8
        name; /* the function's last name, without what it is made for; of one without a name the function around it */
    b32 own;  /* it is under the folder of the program's own code */
    b32 hands_on; /* the function returns a pointer, */
    b32 wraps;    /* and it takes a size and returns a pointer to anything, as malloc does */
} CodePlace;
/* the functions that the code at pc is of, as they were written: the innermost first, each that the compiler put into another before
 * that one, which has the line of the call. How many; 0: not known. Kept as long as the program is read */
u32 Dwarf_Places(Proc *p, Mappings maps, u64 pc, Arena *arena, CodePlace const **out);
/* the folder of the program's own code, as its compiler had it: what the folder its `main` was compiled in and that file have in common.
 * Empty: not known, or a file with more than `most` bytes of debug info would have to be read whole for it */
String8 Dwarf_Folder(Proc *p, Mappings maps, u64 most);
/* the same file? One without a `/` in front is, if the other ends in it */
b32 Dwarf_SameFile(String8 a, String8 b);
/* lines of a file, both included, 0: all of it; and what is defined there, its last name; empty: not said */
typedef struct {
    String8 file;
    u32 line0, line1;
    String8 name;
} CodeLines;
/* what Dwarf_Places says, for all the code of one of the program's files (Mapping.path): each stretch of addresses, by the file's
 * own, that has the same places all along, by address. only: if not 0, of nothing but the units that have that file. Not kept */
typedef void StretchSay(void *ctx, u64 low, u64 high, CodePlace const *places, u32 count);
void Dwarf_Stretches(Proc *p, Mappings maps, String8 path, CodeLines const *only, StretchSay *say, void *ctx);
/* does code ask malloc for memory, or a runtime of its language? The more of several that is said wins */
typedef enum {
    CodeMemory_None = 0, /* there is no such code */
    CodeMemory_Own,      /* its runtime has a heap of its own */
    CodeMemory_Unknown,  /* no plugin knows its language */
    CodeMemory_Malloc,
} CodeMemory;
/* what the debug info of the program's files knows of them, whether or not that code has ever run */
typedef struct {
    b32 file;        /* the file was compiled into it, */
    b32 code;        /* and there is code from the lines */
    b32 named_there; /* a function of that name begins there; */
    b32 inside;      /* or the code there is of one that begins further up; */
    u32 elsewhere;   /* one does on another line of the file (0: none), */
    b32 several;     /* and more than one */
    CodeMemory memory;
} CodeKnown;
void Dwarf_Lines(Proc *p, Mappings maps, CodeLines const *of, CodeKnown *out);
CodeMemory Dwarf_Memory(Proc *p, Mappings maps); /* of all the code that has lines */
/* the files that places may name, each once, by name */
String8 *Dwarf_SourceFiles(Proc *p, Mappings maps, Arena *arena, u32 *count);
/* where the types are declared that have objects, of those whose debug info says it. How many */
typedef struct {
    String8 key; /* HeapType.key */
    CodePlace at;
} TypeDeclared;
u32 Dwarf_HeapDeclared(DwHeap const *heap, Arena *arena, TypeDeclared **out);
/* how much of each type (or of `?/NAME`) came by which calls, as it was when the types were read: a program that goes on may have
 * replaced most of it since. How many */
typedef struct {
    String8 key;
    u32 stack; /* Model_Stack */
    u64 bytes;
} TypeStack;
u32 Dwarf_HeapStacks(DwHeap const *heap, Arena *arena, TypeStack **out);
/* the type of what a chunk has, its key, however full it is (a hash table); empty: not known. Good until the next Dwarf_HeapTypes */
String8 Dwarf_HeapKeyOf(DwHeap const *heap, u64 chunk);

/* a frame's canonical address, where it ends (its caller's begins there), from its frame pointer: fixed by the
 * machine, or by its file's unwind tables. pc: where the function is, in the call it waits for. false: not said */
b32 Dwarf_FrameBase(Proc *p, Mappings maps, u64 pc, u64 fp, u64 *base);

/* The frames of a thread that waits at pc, by the unwind tables, from its stack pointer up, whether or not its functions keep a
 * frame pointer; `stack`: the `len` bytes there are at sp. Adds them to `out`. True: to the outermost one. Else it ends where the
 * tables say nothing, or want a register that only the thread itself has, or after `most` */
struct RtFrames;
/* how far: to the outermost; not, as something there isn't known; or not, as there is more than `len` or `most` or `out` has room for */
typedef enum {
    Frames_Some,
    Frames_All,
    Frames_Past
} FramesRead;
FramesRead Dwarf_Frames(Proc *p, Mappings maps, u64 pc, u64 sp, u8 const *stack, u64 len, u32 most,
                        struct RtFrames *out);

/* the variables of a function's frame on a thread's stack, by its debug info: pc an address in the
 * function (where it is, in that frame), fp its frame pointer (the address of its saved one), frame the
 * address the page's offsets are from. Those whose place is said from the frame's base are given (a
 * variable kept in a register, or moved about by the optimizer, is not). 0 if its debug info says nothing */
u32 Dwarf_FrameFields(Proc *p, Mappings maps, u64 pc, u64 fp, u64 frame, PageView const *page, Arena *arena,
                      ChunkField **out);

/* a struct's layout from a file's debug info (a runtime's own structs, by their name: "runtime.mspan"):
 * its size, 0 if not there; each member's offset (-1 if none) and size. A member may be a path into
 * members' own ("state.s") */
u64 Dwarf_Layout(Proc *p, String8 path, String8 type, char const *const *members, u32 n, i64 *offs, u32 *sizes);

/* ---- a file's variables and types, for whoever goes from them through a heap ---- */

#define DW_NONE 0xffffffffu
typedef enum {
    DwType_Other,  /* not known, or nothing one can say of it (void, a function) */
    DwType_Number, /* a whole number; `is_signed` */
    DwType_Real,
    DwType_Bool,
    DwType_Letter, /* char, and the like: one byte or more */
    DwType_Enum,
    DwType_Pointer, /* a reference, too: `element` is what it points to; DW_NONE: void */
    DwType_Array,   /* `count` of `element`, all dimensions together; count 0: not said (a flexible one) */
    DwType_Struct,  /* a class, too: `fields` */
    DwType_Union,
    DwType_Function, /* in C behind a pointer, of size 0; in Go a pointer itself: to a closure, that begins with its code's address */
} DwTypeKind;
/* a member that isn't always there: a Rust enum's variant. The number at `off` in the struct says which it is */
typedef struct {
    u64 off;
    u32 size;        /* of that number; 0: there is only this variant */
    u64 is;          /* it is there if that is this one; */
    u64 const * not; /* or, if it has none of its own, if that is none of these */
    u32 not_count;
} DwWhen;
typedef struct {
    String8 name; /* empty: it has none. A base class's: its type's name */
    u64 off;
    u32 type;           /* its place in DwGlobals.types; DW_NONE: not known */
    b32 bits;           /* a bit field: `off` is of the first byte it is in, as far as that is said */
    b32 base;           /* no member but what it inherits from (or, in Go, embeds) */
    DwWhen const *when; /* 0: always */
} DwField;
typedef struct {
    String8 name; /* as the source calls it: "struct node", "main.Person", a typedef's; empty: it has none */
    u64 size;     /* 0: not known */
    u8 kind;      /* DwTypeKind, seen through typedefs and qualifiers */
    b32 is_signed;
    u32 bare; /* the same without typedefs and qualifiers: two names of one type have one */
    u32 element;
    u64 count;
    DwField *fields;
    u32 field_count;
    u64 described_at; /* where the program itself describes the type, as it stands in the file (Go: since 1.2x an offset from
                       * runtime.types); 0: nowhere */
    u32 decl_line; /* where it is declared; 0: not said */
} DwType;
typedef struct {
    String8 name;
    u64 addr; /* in the program as it runs */
    u32 type;
} DwGlobal;
typedef struct {
    DwType *types;
    u32 type_count;
    DwGlobal *globals;
    u32 global_count;
} DwGlobals;
/* the variables of a file of the program's (its own: Proc_Program) that have a place of their own, `static` ones in
 * functions too, and every type one gets to from them. Types refer to each other by their place, and may go in circles.
 * The first asking reads the file's debug info, which may take a while; it is kept. The answer is made anew each time:
 * keep it. false: no debug info */
b32 Dwarf_Globals(Proc *p, Mappings maps, String8 path, Arena *arena, DwGlobals *out);
/* the variables that a closure of a Go function holds (DW_AT_go_closure_offset): by the function's address in the program;
 * `off` is from the closure's beginning, where its code pointer is. Their types are added to `types`. Returns how many */
u32 Dwarf_GoClosure(Proc *p, Mappings maps, u64 pc, Arena *arena, DwGlobals *types, DwField **vars);

/* a spec's helper: a program of the user's, run every few seconds with the pid (its last argument) */
typedef struct Helper Helper;
typedef struct {
    u64 lo, hi; /* `region LO HI NAME` */
    String8 name;
} HelperRegion;
typedef struct {
    u64 addr, size; /* `chunk ADDR SIZE NAME` */
    String8 name;
} HelperChunk;
typedef struct {
    HelperRegion *regions;
    u32 region_count;
    HelperChunk *chunks;
    u32 chunk_count;
    String8 *stats; /* `stat GROUP NAME VALUE ...` lines, for lopan's stats panel, as they came */
    u32 stat_count;
} HelperSays;
Helper *Helper_Start(Allocator const *a, i32 pid); /* 0 if the spec has none */
void Helper_Stop(Helper *h);
void Helper_WaitFirst(Helper *h, u64 ms);        /* until it has run once, ms at most */
HelperSays Helper_Says(Helper *h, Arena *arena); /* what it printed last (nothing before its first run) */

/* ---- the chunks already there (heap_walk.c) ---- */

typedef struct {
    u32 heaps;    /* regions walked: the main heap, threads' heaps */
    u32 chunks;   /* live ones found */
    u32 cached;   /* free ones malloc keeps aside (tcache, fastbins), taken out */
    u32 mmapped;  /* big chunks with a mapping of their own */
    u64 left_out; /* bytes of its heaps that were not read: too big, or caught */
    u64 caught; /* of these: in heaps that a thread was just writing to, in the middle of malloc. A moment later they can be read */
    u64 looked;           /* pages looked at for big chunks, in mappings over 1 GB */
    b32 found_main_arena; /* so its fastbins could be taken out too (glibc before 2.43: newer has none) */
    /* of a program attached to: so much was in swap and came back, as headers are in it; and so much stayed there, where big
     * chunks may be that weren't found */
    u64 back_from_swap, left_in_swap;
} WalkStats;
/* The live chunks of glibc's heaps, from the headers malloc writes before
 * each chunk: in use when the next one says so, less those it keeps aside
 * for reuse. The program should be paused (Proc_Pause). Sorted by address.
 * each: what one takes of our memory by the time all is done with it, which bounds how many are read (0: on a window's map) */
enum {
    WALK_FOR_INDEX = 1200 /* the whole index written at once: 1050 to 1150 were measured */
};
Chunk *Heap_Walk(Proc *p, Mappings maps, Arena *arena, u64 each, u32 *count, WalkStats *stats);

/* A thread's heap: it begins at a multiple of HEAP_SPAN, with heap_info. Its size, by the first HEAP_HEAD bytes at lo, if it is over
 * by `end`; 0: there is none. *ar: the arena it is of */
#define HEAP_SPAN MB(64) /* glibc's HEAP_MAX_SIZE on 64 bits */
#define HEAP_HEAD 32
u64 Heap_OfThread(u8 const *head, u64 lo, u64 end, u64 *ar);

/* The first two words of a chunk that looks in use. malloc may keep it aside to give it out again (a tcache): then they are a
 * link and the program's tcache key, a random number that glibc (2.34 and later) makes for each process */
typedef struct {
    u64 at, first, mark;
} HeapAside;
/* The key, by such chunks: the mark that most have of those that are one of glibc's own variables, too, and stand behind a
 * link; 0: none is. That many have it alone is no proof: the living ones of a type may all have the same text there */
u64 Heap_KeyOf(Proc *p, Mappings maps, HeapAside const *chunks, u32 count);
b32 Heap_MayBeAside(Mappings maps, HeapAside const *c); /* the key isn't known: is it worth asking for this one? */
b32 Heap_IsAside(Mappings maps, u64 key, HeapAside const *c);

/* One address in glibc's heap, and what its headers say of the piece it is in; the program runs on */
typedef struct {
    u64 lo, hi;      /* the piece, from its header to the next one's */
    b32 free;        /* it is in no use. Else it is, or malloc keeps it aside: */
    HeapAside aside; /* so Heap_IsAside says */
} HeapPiece;
/* Header to header from the one at `from` (16 before what malloc gave out) to the piece with addr in it. end: of its mapping.
 * false: the headers don't lead there, or not yet, as it is a long way. out->lo is how far they led then, to go on from */
b32 Heap_PieceAt(Proc *p, u64 from, u64 addr, u64 end, HeapPiece *out);

/* From header to header, by bytes that the caller reads: `at` is the next header, or as far as malloc's memory goes once `ended` */
typedef struct {
    u64 at, last; /* last: the size of the piece before it; 0: none yet */
    b32 ended;
} HeapSteps;
#define HEAP_HEADER 16
/* header: the HEAP_HEADER bytes at steps->at. end: no piece reaches beyond */
void Heap_Step(HeapSteps *steps, u8 const *header, u64 end);
/* A chunk's header: is it one, of what was given out with that size? *before: how big the free piece right before it is (0: none) */
b32 Heap_IsHeader(u8 const *header, u64 size, u64 *before);

/* ---- events from eBPF (heap_bpf.c) ---- */

typedef struct Bpf Bpf;
/* Probes on the malloc family of the C library `p` runs, feeding `m`
 * from a thread of their own. Needs CAP_BPF and CAP_PERFMON (just caps).
 * 0, with *error, if they could not be put in. */
/* `files`: those the program has (its own, its libraries), where the C library and the specs'
 * allocators are looked for; 0: those it has mapped now */
Bpf *Bpf_Attach(Proc *p, Model *m, String8 const *files, u32 nfiles, Arena *arena, String8 *error);
void Bpf_SetLibc(Bpf *b, Proc *p); /* where its C library is now (again once it has exec'd) */
b32 Bpf_Privileged(void);          /* heappopotamus can put probes in (just caps) */
/* Should `program` be started with probes, not the tap: the specs' allocators its files have (bit i
 * for allocator i); 0: the tap will do. $HEAPPOPOTAMUS_PROBES=1 always (bit 0 then), =0 never */
u64 Bpf_WantsProbes(String8 program, Arena *arena);
/* Start a program with probes instead of the tap: it waits before exec while they are put on the
 * files it will have, then goes on. Its Proc and Model in *out_p, *out_m */
Bpf *Bpf_Start(String8 *argv, u32 argc, String8 log, Arena *arena, Proc **out_p, Model **out_m, String8 *error);
String8 Bpf_Summary(Bpf *b, Arena *arena); /* the specs' allocators probed, by name: "jemalloc, python" */
u64 Bpf_Allocators(Bpf *b);                /* the same, bit i for allocator i */
void Bpf_Drain(Bpf *b);                    /* every event so far, into the model */
/* Bpf_Attach, then what the program had before: paused, its heap walked
 * (Heap_Walk, which `each` is for) into the model (Model_Seed); then it goes on. A heap caught in the middle of malloc: it goes on
 * for a moment, and all is walked again, a few times at most */
Bpf *Bpf_Begin(Proc *p, Model *m, Arena *arena, u64 each, WalkStats *walked, String8 *error);
u64 Bpf_Lost(Bpf *b);    /* events the ring had no room for */
void Bpf_Detach(Bpf *b); /* the probes taken out: the program runs as before */

/* ---- the map (heap_map.c) ---- */

typedef enum {
    View_Address, /* the program > regions of memory > buckets of addresses > chunks */
    View_Site,    /* the program > call sites > buckets of addresses > chunks */
    View_Type,    /* the program > modules > types, as its runtime says (heap_types.c) */
} ViewKind;

typedef struct Map Map;
typedef struct Look Look;     /* what was there at one look at the program (heap_look.h) */
typedef struct Watch Watch;   /* who looks, and what outlives a look */
typedef struct Memory Memory; /* the program's bytes, from wherever they come (heap_memory.h) */
Map *Map_Make(void);
void Map_Release(Map *map);
/* What was built is let go, and the looks it was built of: the next build is a first one, with nothing
 * before it to compare with or to keep places from. For when the map is to be cut another way: what the
 * other cut left would only be held (a build and its look, some 100 MB of a million chunks) until the
 * build after the next, which for a program at rest never comes */
void Map_Forget(Map *map);
/* What lopan shows (its `view`): the map from x0, y0 to x1, y1 (map units),
 * at `scale` pixels a unit, and the selection's id. The map shows the
 * chunks of the buckets in and around it, open at that scale; the rest
 * stay summaries. */
typedef struct {
    f64 x0, y0, x1, y1, scale;
    f64 open; /* a box is open (its children shown) when sqrt(w*h)*scale >= open; 0: not said */
    String8 sel;
    String8 read; /* the box the editor reads: of which a page was asked for last; empty: none */
} Visible;
/* the map of what a look found (kept by the map while it is built of it): true if the map is not what
 * it was. `memory`: where the bytes of the chunks shown are read (heap_memory.h). `vis` 0: every chunk
 * shown. A look built again (a pause, the view moved in it) has no changes to tell */
b32 Map_Build(Map *map, Look *look, Memory *memory, ViewKind view, Visible const *vis);
/* before its only build: the index goes to the file as it is made, and neither it nor the chunks' texts are kept, which are
 * many times what the program has. Map_Index and Map_Text then have nothing */
void Map_Out(Map *map, i32 fd);
/* would `vis` show other chunks than the last build did? */
b32 Map_ViewChanges(Map *map, Visible const *vis);
void Map_SetRelative(Map *map, b32 relative); /* boxes from their parent's corner (lopan's boxes-relative) */
u32 Map_Promoted(Map *map);                   /* chunks shown as nodes */
/* Has the map still something to find out that takes long? Then Map_Further does it, for when nobody waits for an answer */
b32 Map_Waits(Map const *map);
void Map_Further(Map *map, Proc *p);
b32 Map_Pending(Map *map); /* buckets the view would show still to come: build again soon */
/* did the node only come into or go out of sight in the last build (no change of its own)? */
b32 Map_InSight(Map *map, String8 id);
/* what kind of change the node had in the last build: "new", "removed", "written", "busy", "grew",
 * "shrank" (lopan's delta kinds); empty if none */
String8 Map_Kind(Map *map, String8 id);
/* the places the last build read, and what it had of each: to keep, for a pause (Memory_Kept) */
u32 Map_Reads(Map *map, u64 const **addr, u8 *const **bytes, u32 const **got);
String8 Map_Index(Map *map);             /* lopan's format: nodes, boxes, attributes, edges, mentions */
String8 Map_Text(Map *map, String8 id);  /* a bucket's text; empty if no such */
String8 Map_Paint(Map *map, String8 id); /* LINE COL LEN CLASS, a line each */
String8 Map_Hunks(Map *map, String8 id); /* LINE0 LINE1 ONLY_REMOVED OLD, a line each */
/* page K (from 1) of a chunk's bytes, PAGE_BYTES each, read now: its text, and its spans (what is said
 * of each piece of it, a line each: LINE COL LEN CLASS [KEY [NOTE [DST [EDIT [PAGE [TAB [K]]]]]]], its bytes'
 * cells and its pointers' links among them: lines from 1 at the page's top); false if no such. tab: for the
 * editor's tab of bytes, which has a panel beside it: without what that says */
b32 Map_Page(Map *map, Proc *p, b32 paused, Arena *arena, String8 id, u64 k, b32 tab, String8 *text, String8 *spans);
/* The lines of a page that are not as in the one made just before, each with a word at its end that says so; and a line under
 * them if it led to places that were not read with the rest */
void Map_ChangesMark(Arena *arena, String8 was, b32 beyond, String8 *text, String8 *spans);
/* Is this page answered by a runtime whose objects move? It holds a moment of its whole heap itself, then */
b32 Map_PageMoves(Map *map, Arena *arena, String8 id);
b32 Map_OfChunks(Map *map, Arena *arena,
                 String8 id); /* is the box one of chunks? A type of a runtime's isn't (Map_Objects) */
#define TAB_VALUES  "values"  /* a second tab, of a box of several chunks: a row for each, a column for each field */
#define VALUES_ROWS 100       /* chunks on a page of it */
b32 Map_Values(Map *map, Proc *p, b32 paused, Arena *arena, String8 id, u64 k, String8 *text, String8 *spans);
#define TAB_BYTES "bytes" /* the tab's name: what it is asked for by, the same in every language */
#define TAB_TYPE  "type"  /* the tab of a type's box: how many there are, what points to them, and what they point to */
b32 Map_TypePage(Map *map, Proc *p, Arena *arena, String8 id, u64 k, String8 *text, String8 *spans);
#define TAB_LINE "made" /* the tab of a line of the source, by call site: what it made, and its text */
b32 Map_LinePage(Map *map, Arena *arena, String8 id, u64 k, String8 *text, String8 *spans);
b32 Map_OfObjects(Map *map); /* are its boxes of objects, and not of chunks? */
/* All texts in the program's memory, those first whose copies take the most: a tab of the program's own box. What was found
 * so far, and read by whoever steps the search. One of them (key) stands beside: itself whole, and its places, by a search for
 * them of its own (places; 0: not begun). *of: the one the key means, for that */
#define TAB_TEXTS "texts"
/* the tab of a box, a chunk or the program with what the program is to be halted at (heap_halts.h) */
#define TAB_HALT "halt when"
/* What was looked for in the program's memory, and where it stands: a tab beside that, once something was. As a text and, if it
 * is one, as a number (0: it is none). A key (`h` and the address) says which place stands beside */
#define TAB_FOUND  "found"
#define FOUND_ROWS 100
typedef struct {
    struct HeapSearch *search; /* 0: it can't be looked for so */
    /* once it is read to its end: its places' numbers (Search_Hits), what is somebody's first, then what is not known, then
     * what is freed; as many as are ordered, those after them stand as they were found */
    u32 *order;
    u32 ordered;
} FoundPart;
enum {
    Found_Number, /* the word as a number: they are told under each other, in this order */
    Found_Text,
    Found_Bytes, /* `de ad be ef`: beside the text, as it may be meant so */
    FOUND_PARTS
};
typedef struct {
    FoundPart parts[FOUND_PARTS];
    String8 word;
    b32 any_case; /* it was looked for as if A were a */
    b32 held;     /* the number is an address of the program's: who holds it is asked */
    struct Whose *whose;
} FoundWord;
void Map_FoundOrder(FoundPart *part, struct Whose *whose); /* order is the caller's, to free() */
void Map_SetFoundPages(Map *map, u32 pages);               /* 0: there is no such tab */
u32 Map_FoundPages(Map const *map);
u32 Map_FoundCount(FoundWord const *of); /* so many pages it takes now */
b32 Map_Found(Map *map, Proc *p, FoundWord const *of, Arena *arena, u64 k, String8 *text, String8 *spans);
b32 Map_FoundPanel(Map *map, Proc *p, FoundWord const *of, Arena *arena, u64 k, String8 key, String8 *text,
                   String8 *spans);
#define TEXTS_ROWS 100
struct HeapSearch;
struct SearchText;
u32 Map_TextsPages(Map const *map); /* the tab has so many pages; 0: there is no such tab, as at first */
void Map_SetTextsPages(Map *map, u32 pages);
void Map_SetHalts(Map *map,
                  b32 can); /* the program can be halted at what it allocates and frees: boxes have the tab TAB_HALT */
b32 Map_Texts(Map *map, struct HeapSearch *texts, struct Whose *whose, Arena *arena, u64 k, String8 *text,
              String8 *spans);
b32 Map_TextOf(struct HeapSearch *texts, Arena *arena, u64 k, String8 key, struct SearchText *of);
b32 Map_TextPanel(Map *map, Proc *p, struct SearchText const *of, struct HeapSearch *places, struct Whose *whose,
                  Arena *arena, String8 *text, String8 *spans);
/* A type's objects as a table, a page of it; the bytes of the same ones; and what stands beside a cell of these. Read as the
 * program runs, and only read: its collector may move them (Runtime.values) */
#define OBJECTS_ROWS 100
b32 Map_Objects(Map *map, Proc *p, b32 paused, Arena *arena, String8 id, u64 k, String8 *text, String8 *spans);
b32 Map_ObjectsBytes(Map *map, Proc *p, b32 paused, Arena *arena, String8 id, u64 k, String8 *text, String8 *spans);
/* One of them alone: its bytes, and what stands beside them, as beside its type's */
b32 Map_OfOne(String8 id);
b32 Map_ObjectBytes(Map *map, Proc *p, b32 paused, Arena *arena, String8 id, u64 k, String8 *text, String8 *spans);
b32 Map_ObjectPanel(Map *map, Proc *p, Model *model, b32 paused, Arena *arena, String8 id, u64 k, String8 key,
                    String8 *text, String8 *spans);
/* what stands beside page K of that tab (`values`: of the other) when the cursor is on the cell of a key (empty: on none): the
 * object it is in, with all its fields, where it is declared and was allocated, what points to it */
b32 Map_Panel(Map *map, Proc *p, Model *model, Arena *arena, String8 id, b32 values, u64 k, String8 key, String8 *text,
              String8 *spans);
/* a write asked from a page (lopan's `edit`, `write EDIT TEXT`): edit is an id a page's span gave (which
 * bytes, what they were then, and how to read what is typed), text what to make of them (a byte: its hex
 * digits; a field: a number, a name of its enum, letters, or `x:` and its bytes in hex). Done only if the bytes are still what the page showed and their mapping
 * may be written. *undo: the `write` that puts them back; *message: why not, when not */
b32 Map_PageWrite(Map *map, Proc *p, Model *model, Arena *arena, String8 edit, String8 text, String8 *undo,
                  String8 *message);
/* An edit whose id is of a type the reader picks (Map_IsChoice): what a chunk, or all of a call site's, is read as
 * from now on (Dwarf_Choose). Nothing in the program is changed by it */
b32 Map_IsChoice(String8 edit);
b32 Map_Choose(Map *map, Proc *p, Arena *arena, String8 edit, String8 text, String8 *undo, String8 *message);
/* the chunks under a node of the last build (a bucket's, a region's or call site's, the program's: all),
 * by address; none if no such node or it holds no chunk */
u64 *Map_Under(Map *map, Arena *arena, String8 id, u32 *count);
/* What the reader chose in the grain before, as chunks: marked on every box that has some of them (`lit`), as long as they
 * live. By address; the map doesn't copy them */
typedef struct {
    u64 *addrs, *borns;
    u32 count;
} MapLit;
MapLit Map_Chosen(Map *map, Proc *p, Arena *arena,
                  String8 id); /* what is under that box now; count 0: no chunks, or no such box */
void Map_SetLit(Map *map, MapLit lit);
/* the same, by their places in the look the map was built of (Map_LookOf) */
u32 Map_ChunksIn(Map *map, Proc *p, Arena *arena, String8 id, u32 **out);
struct Look const *Map_LookOf(Map const *map); /* 0: nothing was built yet */
/* how many of a box's bytes are of some chunks: `here` and `through` say which, by chunk (0: none so); a chunk is in one of them */
typedef struct {
    String8 id;
    u64 here, through, bytes;
} BoxShare;
/* the boxes that have any, the big ones before what is in them, but not the program's own */
u32 Map_Shares(Map *map, Proc *p, Arena *arena, u8 const *here, u8 const *through, BoxShare **out);
/* by call site, of what a runtime made: the boxes of lines it knows, and what each of them makes; a line that makes several types is
 * there for each */
typedef struct {
    String8 id;
    HeapPlace const *at;
} LineBox;
u32 Types_LineBoxes(Map *map, Arena *arena, LineBox **out);
/* by type: the types' boxes, and where each is declared, as far as debug info says it */
typedef struct {
    String8 id;
    CodePlace at;
} TypeBox;
u32 Types_DeclaredBoxes(Map *map, Proc *p, Arena *arena, TypeBox **out);
/* the files that a runtime has named so far as those its objects are made in: only ever more */
u32 Types_FilesNamed(Map const *map, String8 const **out);
b32 Types_OfRuntime(Map *map); /* the map is of a runtime's types: of what they hold no chunk is known, alive or not */
b32 Types_IsFile(String8 named); /* no: `<string>`, `<frozen importlib._bootstrap>` */
/* the boxes right under the program's in the last build (call sites, or regions and mappings): their
 * ids, their names as the map shows them and their kinds; how many */
u32 Map_Tops(Map *map, Arena *arena, String8 **ids, String8 **names, String8 **kinds);
/* By type: the program has ended and is held. A runtime may have cleared its heap by then (Python, Haskell), so only what debug
 * info says is read again */
typedef enum {
    MapEnd_None,    /* it runs, or the map isn't by type */
    MapEnd_Reading, /* it is being read, a piece at each look */
    MapEnd_Read,    /* the map is as the program left it */
    MapEnd_Kept,    /* the map is as it was read last while the program ran */
} MapEnd;
MapEnd Map_TypesEnd(Map const *map);
b32 Map_TypesRead(Map const *map);         /* it was read by type, and is shown so */
String8 Map_TypesOld(Map const *map);      /* by type: how old the map is, "12 s ago"; empty: it isn't old */
String8 Map_TypesNever(Map *map);          /* by type: why the runtime never can say it; else empty */
String8 Map_SizeText(Arena *arena, u64 n); /* bytes as the map writes them: 24 B, 108 KB */
u64 Map_LastMs(Map *map);
u32 Map_Chunks(Map *map); /* chunks on the map */
u32 Map_Nodes(Map *map);
/* the regions with chunks in the last build (or call sites, by site), biggest first */
typedef struct {
    String8 id, name, short_name; /* its node; its name; a few letters of it, the same each build */
    u64 bytes;
    u32 chunks;
} MapRegion;
MapRegion const *Map_Regions(Map *map, u32 *count, u64 *live_bytes);
/* by type: what the program's memory is made of, so that it adds up to what the kernel says it has; else none */
MapRegion const *Map_Parts(Map *map, u32 *count, u64 *resident);
String8 const *Map_HelperStats(Map *map, u32 *count); /* the helpers' `stat` lines, as they said them last */

/* ---- lopan's protocol (heap_serve.c) ---- */

#define LOPAN_PROTOCOL 3 /* its number: `hello` says it, and `heappopotamus version` */

void Heap_Serve(void);

#endif /* HEAP_H */
