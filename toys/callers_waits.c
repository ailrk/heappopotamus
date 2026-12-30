/*
 * What a program may do while others of its threads allocate, and what a tap that waits for the loader, or trusts the unwind tables
 * too far, would hang or crash it by (src/tap_walk.c). Found by reading, each with a program, of which these are made.
 *
 * toy-callers-waits LIB forks|locks|opens|reuse|stack|children: LIB is this file, too, built with -DLIBRARY; -: the program allocates itself. Says "done" at its end, or what went wrong.
 */
#define _GNU_SOURCE
#include <stdlib.h>

void *volatile sink_;
/* allocates: from the program itself, or from a file that is loaded later */
void work(long n) {
    for (long i = 0; i < n; i++) {
        void *p = malloc(32);
        sink_ = p;
        free(p);
    }
}

#ifdef LIBRARY
/* and as it is loaded */
__attribute__((constructor)) static void loaded(void) {
    work(10);
}
#else
#include <dlfcn.h>
#include <link.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

static void (*works_in)(long);

/* ---- forks: a child has the loader's lock as it was at the fork, and nobody there who would let go of it ---- */

static volatile int over;

static void *works(void *x) {
    while (!over)
        works_in(100);
    return x;
}

static void forks(void) {
    enum {
        THREADS = 6,
        FORKS = 25
    };
    pthread_t t[THREADS];
    for (int i = 0; i < THREADS; i++)
        pthread_create(&t[i], 0, works, 0);
    usleep(100000);
    int hung = 0;
    for (int i = 0; i < FORKS; i++) {
        pid_t child = fork();
        if (!child) {
            alarm(5);
            _exit(!dlopen("libutil.so.1", RTLD_NOW) && !dlopen("libc.so.6", RTLD_NOW));
        }
        int how = 0;
        waitpid(child, &how, 0);
        hung += WIFSIGNALED(how);
    }
    over = 1;
    for (int i = 0; i < THREADS; i++)
        pthread_join(t[i], 0);
    if (hung)
        printf("wrong: %d of %d children hung in dlopen\n", hung, FORKS);
}

/* ---- locks: one thread holds the loader's and wants the program's, another allocates while it holds that ---- */

static pthread_mutex_t own = PTHREAD_MUTEX_INITIALIZER;

static int each(struct dl_phdr_info *file, size_t size, void *x) {
    (void)file, (void)size, (void)x;
    pthread_mutex_lock(&own);
    pthread_mutex_unlock(&own);
    return 0;
}

static void *looks(void *x) {
    for (int i = 0; i < 20000; i++)
        dl_iterate_phdr(each, 0);
    return x;
}

static void *makes(void *x) {
    for (int i = 0; i < 100000; i++) {
        pthread_mutex_lock(&own);
        works_in(1);
        pthread_mutex_unlock(&own);
    }
    return x;
}

static void hangs(int sig) {
    (void)sig;
    static char const text[] = "wrong: it waits for ever\n";
    _exit(write(1, text, sizeof(text) - 1) < 0);
}

static void locks(void) {
    signal(SIGALRM, hangs);
    alarm(60);
    pthread_t a, b;
    pthread_create(&a, 0, looks, 0);
    pthread_create(&b, 0, makes, 0);
    pthread_join(a, 0);
    pthread_join(b, 0);
}

/* ---- opens: a library is loaded, which allocates in that, and unloaded, while others allocate ---- */

static void opens(char const *lib) {
    enum {
        THREADS = 6,
        TIMES = 3000
    };
    pthread_t t[THREADS];
    signal(SIGALRM, hangs);
    alarm(60);
    for (int i = 0; i < THREADS; i++)
        pthread_create(&t[i], 0, works, 0);
    for (int i = 0; i < TIMES; i++) {
        void *one = dlopen(lib, RTLD_NOW);
        if (!one) {
            printf("wrong: %s\n", dlerror());
            break;
        }
        dlclose(one);
    }
    over = 1;
    for (int i = 0; i < THREADS; i++)
        pthread_join(t[i], 0);
}

/* ---- reuse: a library is closed, and other threads' own code comes to where it was and allocates, while the loader still names the
 * library there, whose tables are gone ---- */

#ifdef __x86_64__
static void dies(int sig, siginfo_t *info, void *context) {
    (void)sig, (void)info, (void)context;
    static char const text[] = "wrong: it read where nothing is mapped\n";
    _exit(write(1, text, sizeof(text) - 1) < 0);
}

static void *generates(void *x) {
    /* push rbx; sub rsp, 32; mov rax, rdi; mov rdi, rsi; call rax; add rsp, 32; pop rbx; ret */
    static unsigned char const its[] = { 0x53, 0x48, 0x83, 0xec, 32,   0x48, 0x89, 0xf8, 0x48, 0x89,
                                         0xf7, 0xff, 0xd0, 0x48, 0x83, 0xc4, 32,   0x5b, 0xc3 };
    while (!over) {
        char *code = mmap(0, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (code == MAP_FAILED)
            break;
        memcpy(code, its, sizeof(its));
        for (int i = 0; i < 5; i++)
            ((void (*)(void (*)(long), long))code)(work, 1);
        munmap(code, 4096);
    }
    return x;
}

static void *closes(void *lib) {
    while (!over) {
        void *one = dlopen(lib, RTLD_NOW);
        if (one)
            dlclose(one);
    }
    return 0;
}

static void reuse(char *lib) {
    struct sigaction act = { .sa_sigaction = dies, .sa_flags = SA_SIGINFO };
    sigaction(SIGSEGV, &act, 0);
    enum {
        PAIRS = 3
    };
    pthread_t t[2 * PAIRS];
    for (int i = 0; i < PAIRS; i++) {
        pthread_create(&t[2 * i], 0, generates, 0);
        pthread_create(&t[2 * i + 1], 0, closes, lib);
    }
    sleep(8);
    over = 1;
    for (int i = 0; i < 2 * PAIRS; i++)
        pthread_join(t[i], 0);
}
#else
static void reuse(char *lib) {
    (void)lib;
}
#endif

/* ---- stack: a function that calls another on a stack of its own, and says in the tables where the caller's sp is kept ---- */

#ifdef __x86_64__
void on_stack(void *top, void (*f)(void));
__asm__(".globl on_stack\n.type on_stack,@function\non_stack:\n.cfi_startproc\n"
        "mov (%rsp), %rax\nmov %rsp, %rcx\nadd $8, %rcx\n" /* the return address, the caller's sp */
        "mov %rsp, %rdx\nlea -32(%rdi), %rsp\n"
        "mov %rax, 24(%rsp)\nmov %rcx, 16(%rsp)\nmov %rdx, 8(%rsp)\n"
        ".cfi_def_cfa %rsp, 32\n.cfi_offset %rip, -8\n.cfi_offset %rsp, -16\n"
        "call *%rsi\n"
        "mov 8(%rsp), %rsp\n.cfi_def_cfa %rsp, 8\n.cfi_restore %rsp\nret\n.cfi_endproc\n.size on_stack,.-on_stack\n");

static void *volatile kept;

__attribute__((noinline)) static void allocates(void) {
    void *p = malloc(40);
    kept = p;
    free(p);
}

__attribute__((noinline)) static void deep(void *top) {
    char room[9000]; /* (more than there is above the other stack) */
    memset(room, 1, sizeof(room));
    kept = room;
    on_stack(top, allocates);
    kept = room;
}

/* twice: beside unmapped memory, and within the thread's own stack, where nothing would stop a walk that goes wrong */
__attribute__((noinline)) static void within(char *mem, int size) {
    char own_part[65536] __attribute__((aligned(16)));
    memset(own_part, 0, sizeof(own_part));
    for (int i = 0; i < 10; i++) {
        deep(mem + size);
        deep(own_part + sizeof(own_part));
    }
    kept = own_part;
}

/* an address that a call returns to, in a function with a small frame: a walk that finds it goes on and on */
__attribute__((noinline)) static void *returned_to(void) {
    __asm__ volatile("");
    return __builtin_return_address(0);
}
__attribute__((noinline)) static void *small(void) {
    void *volatile it = returned_to();
    return it;
}

static void stack(void) {
    enum {
        SIZE = 65536
    };
    char *mem = mmap(0, 2 * SIZE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    mprotect(mem, SIZE, PROT_READ | PROT_WRITE);
    void *above[4096]; /* (what looks like the way to a caller, wherever one looks) */
    void *way = small();
    for (int i = 0; i < 4096; i++)
        above[i] = way;
    kept = above;
    within(mem, SIZE);
    kept = above;
}
#else
static void stack(void) {
}
#endif

/* ---- children: made without the C library's knowing (a bare clone: no handler of a fork's runs), and killed while they allocate. What
 * they leave half done isn't to be waited for ---- */

static void children(void) {
    for (int i = 0; i < 60; i++) {
        pid_t child = (pid_t)syscall(SYS_clone, SIGCHLD, 0, 0, 0, 0);
        if (!child)
            for (;;)
                works_in(1000);
        usleep(1000 + 37 * (unsigned)i);
        kill(child, SIGKILL);
        waitpid(child, 0, __WALL);
    }
    /* (more than there is room for, if nobody takes it) */
    signal(SIGALRM, hangs);
    alarm(60);
    works_in(3000000);
}

int main(int count, char **args) {
    setvbuf(stdout, 0, _IOLBF, 0);
    void *lib = count > 2 && strcmp(args[1], "-") != 0 ? dlopen(args[1], RTLD_NOW) : 0;
    works_in = lib ? (void (*)(long))dlsym(lib, "work") : work;
    if (count < 3 || (!lib && strcmp(args[1], "-") != 0))
        return 2;
    if (!strcmp(args[2], "forks"))
        forks();
    else if (!strcmp(args[2], "locks"))
        locks();
    else if (!strcmp(args[2], "opens"))
        opens(count > 3 ? args[3] : args[1]);
    else if (!strcmp(args[2], "reuse"))
        reuse(count > 3 ? args[3] : args[1]);
    else if (!strcmp(args[2], "children"))
        children();
    else
        stack();
    puts("done");
    return 0;
}
#endif
