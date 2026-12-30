/* Where a running program's code is: see heap_folders.h */

#define _GNU_SOURCE
#include "heap_folders.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#define DEBUG_MOST MB(64) /* the debug info of a bigger program isn't read for this: the window waits for the answer */

typedef struct {
    Arena *arena;
    String8 home; /* the user's, as it really is */
    String8 *out;
    u32 count;
} Folders;

/* One somebody works in: it is here, and the user's to write to (/usr/bin or a package's isn't). Not the home itself or what is around
 * it: every project is in there */
internal void folder_add(Folders *f, String8 path) {
    String8 real = path.size && path.str[0] == '/' ? OS_RealPath(f->arena, path) : Str8(0, 0);
    struct stat st;
    if (real.size < 2 || f->count == FOLDERS_MOST || stat(Str8CStr(f->arena, real), &st) != 0 || !S_ISDIR(st.st_mode) ||
        access(Str8CStr(f->arena, real), W_OK) != 0)
        return;
    if (Str8HasPrefix(f->home, real) && (f->home.size == real.size || f->home.str[real.size] == '/'))
        return;
    if (Str8FindByte(real, '\n') != STR8_NOT_FOUND) /* (they are told a line each) */
        return;
    for (u32 i = 0; i < f->count; i++)
        if (Str8Match(f->out[i], real))
            return;
    f->out[f->count++] = real;
}

/* the first of its arguments that is a file: what an interpreter runs (`node server.js`, `java -jar shop.jar`) */
internal String8 file_it_runs(Arena *arena, i32 pid, String8 cwd) {
    int fd = open(Str8CStr(arena, Str8F(arena, "/proc/%d/cmdline", pid)), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return Str8(0, 0);
    String8 rest = OS_ReadAll(arena, fd);
    close(fd);
    Str8Eat(&rest, 0);
    while (rest.size) {
        String8 arg = Str8Eat(&rest, 0);
        if (!arg.size || arg.str[0] == '-')
            continue;
        String8 path = arg.str[0] == '/' ? arg : Str8F(arena, "%.*s/%.*s", Str8Expand(cwd), Str8Expand(arg));
        struct stat st;
        if (stat(Str8CStr(arena, path), &st) == 0 && S_ISREG(st.st_mode))
            return OS_RealPath(arena, path);
    }
    return Str8(0, 0);
}

u32 Folders_Of(Proc *p, Mappings maps, Arena *arena, String8 out[FOLDERS_MOST]) {
    i32 pid = Proc_Pid(p);
    Folders f = { .arena = arena, .home = OS_RealPath(arena, OS_Env("HOME")), .out = out };
    struct stat st;
    b32 told = Dwarf_Has(p, maps);
    if (told && stat(Str8CStr(arena, Str8F(arena, "/proc/%d/exe", pid)), &st) == 0 && (u64)st.st_size <= DEBUG_MOST)
        folder_add(&f, Dwarf_Folder(p, maps));
    folder_add(&f, Str8PathDir(OS_RealPath(arena, Proc_Program(p))));
    if (!told) { /* (its own arguments are data, as a rule, and it may be run from anywhere) */
        String8 cwd = OS_RealPath(arena, Str8F(arena, "/proc/%d/cwd", pid));
        folder_add(&f, Str8PathDir(file_it_runs(arena, pid, cwd)));
        folder_add(&f, cwd);
    }
    return f.count;
}
