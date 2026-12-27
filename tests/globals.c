/* globals PROGRAM [CLOSURES]: what Dwarf_Globals says of a program that runs: a line for each variable, `NAME TYPE`, the
 * type written out one level deep, and what is in memory there, for the simple ones. With CLOSURES, what each function's
 * closure holds, for Go. (Built with all of heappopotamus but main.c, as tests/props.c is.) */
#define _GNU_SOURCE
#include "heap_look.h"

#include <stdio.h>
#include <time.h>

internal void type_print(DwGlobals const *g, u32 at, u32 depth) {
    static char const *const kinds[] = { "other",   "number", "real",   "bool",  "letter",  "enum",
                                         "pointer", "array",  "struct", "union", "function" };
    if (at == DW_NONE) {
        printf("void");
        return;
    }
    if (at >= g->type_count) {
        printf("BEYOND");
        return;
    }
    DwType const *t = &g->types[at];
    printf("%.*s:%s/%llu", Str8Expand(t->name), kinds[t->kind], (unsigned long long)t->size);
    if (t->is_signed)
        printf("-");
    if (t->kind == DwType_Array)
        printf("[%llu]", (unsigned long long)t->count);
    if (t->described_at)
        printf("!go");
    if (depth && (t->kind == DwType_Pointer || t->kind == DwType_Array)) {
        printf(" of (");
        type_print(g, t->element, depth - 1);
        printf(")");
    }
    if (depth && t->field_count) {
        printf(" {");
        for (u32 i = 0; i < t->field_count; i++) {
            printf("%s%.*s%s%s@%llu ", i ? ", " : " ", Str8Expand(t->fields[i].name), t->fields[i].bits ? "(bits)" : "",
                   t->fields[i].base ? "(base)" : "", (unsigned long long)t->fields[i].off);
            type_print(g, t->fields[i].type, 0);
        }
        printf(" }");
    }
}

int main(int argc, char **argv) {
    if (argc < 2)
        return 2;
    Arena *arena = ArenaAlloc(GB(8));
    String8 args[] = { Str8C(argv[1]) }, error = Str8(0, 0);
    Proc *p = Proc_Start(args, 1, Str8(0, 0), Str8Lit("/dev/null"), 0, arena, &error);
    if (!p || !Proc_Continue(p, &error)) {
        printf("not started: %.*s\n", Str8Expand(error));
        return 1;
    }
    nanosleep(&(struct timespec){ 0, 400 * 1000000 }, 0);
    DwGlobals g;
    Mappings maps = Proc_Maps(p, arena);
    u64 t0 = OS_NowMs();
    if (!Dwarf_Globals(p, maps, Proc_Program(p), arena, &g)) {
        printf("no debug info\n");
        Proc_Stop(p);
        return 1;
    }
    fprintf(stderr, "%u globals, %u types, %llu ms\n", g.global_count, g.type_count,
            (unsigned long long)(OS_NowMs() - t0));
    for (u32 i = 0; i < g.global_count; i++) {
        DwGlobal const *v = &g.globals[i];
        printf("%.*s ", Str8Expand(v->name));
        type_print(&g, v->type, 2);
        b32 ok = b_false;
        u64 word = 0;
        ArenaTemp t = ArenaTempBegin(arena);
        u32 size = v->type < g.type_count ? (u32)Min(g.types[v->type].size, 8ull) : 0;
        u64 src = v->addr;
        u8 *dst = PushArray(arena, u8, 16);
        u32 got = 0;
        if (size)
            Proc_ReadMany(p, &src, &dst, &size, &got, 1);
        ok = size && got == size;
        word = GetLE(dst, size);
        ArenaTempEnd(t);
        if (ok && g.types[v->type].kind == DwType_Number)
            printf(" = %llu", (unsigned long long)word);
        else if (!ok)
            printf(" = ?");
        printf("\n");
        /* a pointer to a function, in Go to a closure: what it holds */
        if (argc > 2 && ok && word > 4096) {
            DwField *vars;
            /* (its value is where the closure is, and that begins with where its code is) */
            u64 code = 0;
            u8 *to = (u8 *)&code;
            u32 eight = 8;
            Proc_ReadMany(p, &word, &to, &eight, &got, 1);
            u32 n = code ? Dwarf_GoClosure(p, maps, code, arena, &g, &vars) : 0;
            for (u32 k = 0; k < n; k++) {
                printf("  closure %.*s@%llu ", Str8Expand(vars[k].name), (unsigned long long)vars[k].off);
                type_print(&g, vars[k].type, 1);
                printf("\n");
            }
        }
    }
    /* every reference stays within the types, and `bare` is of the same size */
    for (u32 i = 0; i < g.type_count; i++) {
        DwType const *t = &g.types[i];
        b32 good = t->bare < g.type_count && g.types[t->bare].size == t->size && g.types[t->bare].kind == t->kind &&
                   (t->element == DW_NONE || t->element < g.type_count);
        for (u32 f = 0; f < t->field_count; f++)
            good = good && (t->fields[f].type == DW_NONE || t->fields[f].type < g.type_count) &&
                   (!t->size || t->fields[f].off <= t->size);
        if (!good)
            printf("WRONG type %.*s\n", Str8Expand(t->name));
    }
    Proc_Stop(p);
    return 0;
}
