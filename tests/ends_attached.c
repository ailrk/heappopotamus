/*
 * ends_attached: a program attached to runs on when the map is closed, and so does its child; also when both are
 * children of whoever attached. No probe is put in. Prints what is wrong; exits 1 if anything is.
 */
#define _GNU_SOURCE
#include "heap.h"

#include <signal.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>

int main(void) {
    int told[2];
    if (pipe(told) != 0)
        return 1;
    pid_t pid = fork();
    if (pid == 0) {
        pid_t child = fork();
        if (child != 0 && write(told[1], &child, sizeof(child)) != sizeof(child))
            _exit(1);
        for (;;)
            pause();
    }
    pid_t child = 0;
    if (pid < 0 || read(told[0], &child, sizeof(child)) != sizeof(child))
        return 1;
    Arena *arena = ArenaAlloc(MB(16));
    String8 error;
    Proc *p = Proc_Attach(pid, 0, arena, &error);
    b32 alive = p && Proc_Alive(p);
    Proc_Stop(p);
    usleep(50000);
    b32 wrong = b_false;
    if (!alive || waitpid(pid, 0, WNOHANG) != 0) {
        printf("the program attached to was ended");
        wrong = b_true;
    }
    if (OS_StatPath(Str8F(arena, "/proc/%d", child)).kind == OS_Kind_None) {
        printf("its child was ended");
        wrong = b_true;
    }
    kill(child, SIGKILL);
    kill(pid, SIGKILL);
    waitpid(pid, 0, 0);
    return wrong;
}
