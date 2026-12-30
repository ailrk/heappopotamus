/* zeroed: a program's zeroed data (.bss) is its file's, by whatever name the system has the mapping: none, or [heap], as
 * Linux 6.6 calls it where the heap begins right behind. What is behind it isn't. Prints what is wrong; exits 1 if
 * anything is. (Built with all of heappopotamus but main.c) */
#define _GNU_SOURCE
#include "heap.h"

#include <signal.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>

char zeroed[1 << 20];

int main(void) {
    pid_t pid = fork();
    if (pid == 0)
        for (;;)
            pause();
    Arena *arena = ArenaAlloc(MB(64));
    String8 error, path;
    Proc *p = pid > 0 ? Proc_Attach(pid, 0, arena, &error) : 0;
    b32 wrong = !p;
    u64 at = (u64)(usize)&zeroed[sizeof(zeroed) / 2], vaddr;
    for (u32 named = 0; p && named < 2; named++) {
        Mappings maps = Proc_Maps(p, arena);
        Mapping *m = Maps_Find(maps, at);
        if (!m || m->path.size) {
            printf("zeroed data is not in a mapping without a name: nothing is tried here");
            wrong = b_true;
            break;
        }
        /* the program's own memory right behind it, as its heap is */
        Mappings with = { PushArray(arena, Mapping, maps.count + 1), 0 };
        for (u32 i = 0; i < maps.count; i++) {
            with.maps[with.count++] = maps.maps[i];
            if (&maps.maps[i] != m)
                continue;
            if (named)
                with.maps[with.count - 1].path = Str8Lit("[heap]");
            Mapping heap = with.maps[with.count - 1];
            heap.lo = m->hi;
            heap.hi = m->hi + 4096; /* (no more: its real heap may begin soon after) */
            heap.path = Str8Lit("[heap]");
            with.maps[with.count++] = heap;
        }
        char const *how = named ? "called [heap]" : "without a name";
        if (!Proc_InFile(p, with, at, &path) || !Proc_FileAddress(p, with, at, &path, &vaddr)) {
            printf("%s: zeroed data is not taken for the file's; ", how);
            wrong = b_true;
        }
        if (!Str8Match(Proc_DataSymbol(p, with, at, arena).name, Str8Lit("zeroed"))) {
            printf("%s: the variable is not known; ", how);
            wrong = b_true;
        }
        if (Proc_InFile(p, with, m->hi + 64, &path) || Proc_FileAddress(p, with, m->hi + 64, &path, &vaddr) ||
            Proc_DataSymbol(p, with, m->hi + 64, arena).name.size) {
            printf("%s: the heap behind it is taken for the file's; ", how);
            wrong = b_true;
        }
    }
    Proc_Stop(p);
    if (pid > 0) {
        kill(pid, SIGKILL);
        waitpid(pid, 0, 0);
    }
    return wrong;
}
