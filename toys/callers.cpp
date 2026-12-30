// callers FOLDER: allocations from where the way to the callers is easily lost: frames whose size changes, exceptions, longjmp,
// signals, coroutines, a library loaded where another was (FOLDER/one.so, two.so: toys/callers_lib.c), code without a file,
// threads, forks. For the tap that walks both ways (TAP_BOTH_WAYS, src/tap_walk.c), which ends the program where they differ
#include <alloca.h>
#include <csetjmp>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <stdexcept>
#include <string>
#include <sys/mman.h>
#include <sys/wait.h>
#include <thread>
#include <ucontext.h>
#include <unistd.h>
#include <vector>

#define NOINLINE __attribute__((noinline))
#define NO_TAIL  __asm__ volatile("" : : : "memory") /* what was called just before is no jump */

static void *volatile sink;
static void *decoy; /* a return address, with which stacks are filled: who looks in the wrong place finds one */

NOINLINE static void fill(void *x, size_t size) {
    decoy = __builtin_return_address(0);
    for (size_t i = 0; i + sizeof(decoy) <= size; i += sizeof(decoy))
        memcpy((char *)x + i, &decoy, sizeof(decoy));
    sink = x;
}

static unsigned dice(unsigned sides) {
    static unsigned r = 1;
    r = r * 1103515245 + 12345;
    return (r >> 16) % sides;
}

NOINLINE static void take(size_t size) {
    void *p = malloc(size);
    sink = p;
    free(p);
    NO_TAIL;
}

NOINLINE static void deep(int calls, size_t size) {
    calls ? deep(calls - 1, size) : take(size);
    NO_TAIL;
}

/* ---- frames whose size changes: the code address says nothing about it ---- */

NOINLINE static void by_alloca(int calls, size_t size) {
    fill(alloca(size), size);
    calls ? by_alloca(calls - 1, dice(40) * 16 + 16) : take(24);
    NO_TAIL;
}

NOINLINE static void by_array(int count) {
    long x[count];
    fill(x, sizeof(x));
    deep(dice(3), 32);
    NO_TAIL;
}

NOINLINE static void aligned(int calls) {
    alignas(64) char x[64];
    fill(x, sizeof(x));
    calls ? aligned(calls - 1) : take(40);
    NO_TAIL;
}

/* two callers whose innermost calls lie at one place on the stack */
template <int which> NOINLINE static void alike() {
    char x[256 + which];
    fill(x, 256);
    deep(1, 48);
    NO_TAIL;
}

static void frames() {
    for (int i = 0; i < 2000; i++) {
        by_alloca(dice(6), dice(40) * 16 + 16);
        by_array(1 + dice(150));
        dice(2) ? alike<0>() : alike<1>();
        if (i % 10 == 0)
            aligned(dice(4));
    }
}

/* ---- calls that are left another way than by returning ---- */

struct Bad : std::runtime_error {
    using runtime_error::runtime_error;
    ~Bad() override {
        take(56);
    }
};

NOINLINE static void throws(int calls) {
    std::string held(40 + calls, 'x');
    if (!calls)
        throw Bad("a message that is longer than what a string holds itself");
    throws(calls - 1);
    NO_TAIL;
}

static void exceptions() {
    for (int i = 0; i < 500; i++) {
        try {
            throws(dice(8));
        } catch (std::exception const &e) {
            take(strlen(e.what()));
        }
        deep(dice(5), 64);
    }
}

static jmp_buf back;

NOINLINE static void jumps(int calls) {
    take(72);
    if (!calls)
        longjmp(back, 1);
    jumps(calls - 1);
    NO_TAIL;
}

static void longjmps() {
    for (int volatile i = 0; i < 2000; i++)
        setjmp(back) ? deep(dice(4), 72) : jumps(dice(6));
}

/* ---- other stacks ---- */

static void on_signal(int) { /* (malloc in here isn't allowed, but this program is in none when the signal comes) */
    deep(dice(3), 80);
}

static void signals() {
    struct sigaction a = {};
    a.sa_handler = on_signal;
    sigaction(SIGUSR1, &a, 0);
    stack_t own = {};
    own.ss_size = 65536;
    own.ss_sp = malloc(own.ss_size);
    sigaltstack(&own, 0);
    a.sa_flags = SA_ONSTACK;
    sigaction(SIGUSR2, &a, 0);
    for (int i = 0; i < 500; i++) {
        raise(i & 1 ? SIGUSR1 : SIGUSR2);
        deep(dice(6), 88);
    }
}

enum {
    ROUTINES = 4,
    STACK = 65536
};
static ucontext_t mine, its[ROUTINES];

NOINLINE static void steps(int calls, int k) {
    if (calls) {
        steps(calls - 1, k);
    } else {
        take(104);
        swapcontext(&its[k], &mine);
        take(104);
    }
    NO_TAIL;
}

static void routine(int k) {
    for (;;)
        steps(dice(7), k);
}

static void coroutines() {
    void *stacks[ROUTINES] = {};
    for (int i = 0; i < 2000; i++) {
        int k = i < ROUTINES ? i : dice(ROUTINES);
        if (i < ROUTINES || i % 200 == 0) { /* a new one, on a new stack in the old one's place */
            if (stacks[k])
                munmap(stacks[k], STACK);
            stacks[k] = mmap(stacks[k], STACK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            getcontext(&its[k]);
            its[k].uc_stack.ss_sp = stacks[k];
            its[k].uc_stack.ss_size = STACK;
            its[k].uc_link = 0;
            makecontext(&its[k], (void (*)())routine, 1, k);
        }
        swapcontext(&mine, &its[k]);
        deep(dice(4), 112);
    }
}

static void threads() {
    std::vector<std::thread> all;
    for (int i = 0; i < 16; i++)
        all.emplace_back([i] {
            for (int k = 0; k < 1000; k++) {
                deep((i + k * 7) % 8, 120);
                std::string s(30 + k % 9, 'y');
                sink = &s;
            }
        });
    for (std::thread &t : all)
        t.join();
}

static void forks() {
    for (int i = 0; i < 20; i++) {
        deep(dice(5), 128);
        if (!fork()) {
            deep(3, 128);
            _exit(0);
        }
        deep(dice(5), 128);
        wait(0);
    }
}

/* ---- other code at the same address ---- */

static void *came_from;

NOINLINE static void take_from(size_t size) {
    came_from = __builtin_return_address(0);
    take(size);
    NO_TAIL;
}

static int libraries(std::string const &folder) {
    void *was = 0;
    int same = 0;
    for (int i = 0; i < 100; i++) {
        void *lib = dlopen((folder + (i & 1 ? "/two.so" : "/one.so")).c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!lib) {
            fprintf(stderr, "callers: %s\n", dlerror());
            exit(2);
        }
        auto calls = (void (*)(void (*)(size_t), void *))dlsym(lib, "calls");
        for (int k = 0; k < 5; k++)
            calls(take_from, decoy);
        same += came_from == was;
        was = came_from;
        dlclose(lib);
    }
    return same;
}

static void no_file() {
#ifdef __x86_64__
    auto *code = (unsigned char *)mmap(0, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (code == MAP_FAILED)
        return;
    for (int i = 0; i < 500; i++) {
        auto room = (unsigned char)(16 * dice(7));
        /* push rbx; sub rsp, room; call rax; add rsp, room; pop rbx; ret */
        unsigned char const its[] = { 0x53, 0x48, 0x83, 0xec, room, 0xff, 0xd0, 0x48, 0x83, 0xc4, room, 0x5b, 0xc3 };
        memcpy(code, its, sizeof(its));
        void *f = (void *)take;
        __asm__ volatile("sub $256, %%rsp\n mov $24, %%edi\n call *%1\n add $256, %%rsp" : "+a"(f) : "r"(code)
                         : "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "memory", "cc");
    }
#endif
}

/* and such code whose maker has told libgcc of its tables, as LLVM's JIT does: there the way goes on */
extern "C" void __register_frame(void *);
extern "C" void __deregister_frame(void *);

static void no_file_but_tables() {
#ifdef __x86_64__
    auto *code = (unsigned char *)mmap(0, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (code == MAP_FAILED)
        return;
    /* push rbx; sub rsp, 32; mov rax, rdi; mov rdi, rsi; call rax; add rsp, 32; pop rbx; ret */
    unsigned char const its[] = { 0x53, 0x48, 0x83, 0xec, 32,   0x48, 0x89, 0xf8, 0x48, 0x89, 0xf7,
                                  0xff, 0xd0, 0x48, 0x83, 0xc4, 32,   0x5b, 0xc3 };
    memcpy(code, its, sizeof(its));
    struct {
        unsigned size, zero;
        unsigned char is[16]; /* version 1, units 1 and -8, the return address is 16; the frame begins at rsp + 8, that lies below */
        unsigned fde_size, back;
        void *begin;
        size_t range;
        unsigned char how[8]; /* after 1 byte it is rsp + 16, after 4 more rsp + 48 */
        unsigned end;
    } static tables = { 20, 0, { 1, 0, 1, 0x78, 16, 0x0c, 7, 8, 0x90, 1 }, 28, 28, 0, sizeof(its),
                        { 0x41, 0x0e, 16, 0x44, 0x0e, 48 }, 0 };
    tables.begin = code;
    __register_frame(&tables);
    for (int i = 0; i < 100; i++) {
        ((void (*)(void (*)(size_t), size_t))code)(take, 24);
        NO_TAIL;
    }
    __deregister_frame(&tables);
#endif
}

int main(int c, char **v) {
    if (c < 2)
        return 1;
    frames();
    exceptions();
    longjmps();
    signals();
    coroutines();
    threads();
    forks();
    no_file();
    no_file_but_tables();
    int same = libraries(v[1]);
    fprintf(stderr, "callers: done, %d of 100 libraries that called from where the one before did\n", same);
}
