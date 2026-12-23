/*
 * heappopotamus: a program's heap as a lopan map.
 *
 *   heappopotamus serve                          lopan's remote protocol on stdin and stdout
 *   heappopotamus index [options] PROG [ARGS]    start PROG, wait, print the map as lopan's index
 *       --after MS     how long to let it run first (500)
 *       --site         group the chunks by call site, not by region
 *       --texts        after the index, each bucket's text, under a line `# text ID`
 *   heappopotamus version
 */

#define _GNU_SOURCE
#include "heap.h"

#include <time.h>

internal void usage(void) {
    OS_EPrintF("usage: heappopotamus serve\n"
               "       heappopotamus index [--after MS] [--site] [--texts] PROG [ARGS...]\n"
               "       heappopotamus version\n");
}

internal int cmd_index(int argc, char **argv) {
    Arena *arena = ArenaAlloc(GB(1));
    u64 after = 500;
    ViewKind view = View_Address;
    b32 texts = b_false;
    int i = 0;
    for (; i < argc && argv[i][0] == '-'; i++) {
        String8 a = Str8C(argv[i]);
        if (Str8Match(a, Str8Lit("--after")) && i + 1 < argc)
            after = Str8ToU64(Str8C(argv[++i]), 10);
        else if (Str8Match(a, Str8Lit("--site")))
            view = View_Site;
        else if (Str8Match(a, Str8Lit("--texts")))
            texts = b_true;
        else {
            usage();
            return 2;
        }
    }
    if (i >= argc) {
        usage();
        return 2;
    }
    String8 *pargv = PushArray(arena, String8, (u32)(argc - i));
    u32 pargc = 0;
    for (; i < argc; i++)
        pargv[pargc++] = Str8C(argv[i]);

    String8 error;
    Proc *p = Proc_Start(pargv, pargc, Tap_Path(arena), Str8(0, 0), 1u << 18, arena, &error);
    if (!p) {
        OS_EPrintF("heappopotamus: %.*s\n", Str8Expand(error));
        return 1;
    }
    Model *m = Model_Start(p);
    struct timespec ts = { (time_t)(after / 1000), (long)(after % 1000) * 1000000 };
    nanosleep(&ts, 0);
    Map *map = Map_Make();
    Map_Build(map, p, m, view);
    ModelStats st = Model_Stats(m);

    String8 index = Map_Index(map);
    OS_WriteAll(OS_STDOUT, index);
    if (texts) {
        /* every file node's text */
        String8 rest = index;
        while (rest.size) {
            String8 line = Str8Eat(&rest, '\n');
            String8 kind = Str8Eat(&line, '\t');
            if (!Str8Match(kind, Str8Lit("n")))
                continue;
            String8 id = Str8Eat(&line, '\t');
            Str8Eat(&line, '\t');
            if (!Str8Match(Str8Eat(&line, '\t'), Str8Lit("file")))
                continue;
            OS_WriteAll(OS_STDOUT, Str8F(arena, "# text %.*s\n", Str8Expand(id)));
            OS_WriteAll(OS_STDOUT, Map_Text(map, Str8Unescape(arena, id)));
        }
    }
    OS_EPrintF("heappopotamus: %u chunks, %u nodes, %llu events (%llu allocs, %llu frees, %llu unknown frees, "
               "%llu waits), built in %llu ms\n",
               Map_Chunks(map), Map_Nodes(map), (unsigned long long)st.events, (unsigned long long)st.allocs,
               (unsigned long long)st.frees, (unsigned long long)st.unknown_frees, (unsigned long long)st.waits,
               (unsigned long long)Map_LastMs(map));
    Model_Stop(m);
    Proc_Stop(p);
    Map_Release(map);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        usage();
        return 2;
    }
    String8 cmd = Str8C(argv[1]);
    if (Str8Match(cmd, Str8Lit("serve"))) {
        Heap_Serve();
        return 0;
    }
    if (Str8Match(cmd, Str8Lit("index")))
        return cmd_index(argc - 2, argv + 2);
    if (Str8Match(cmd, Str8Lit("version"))) {
        OS_WriteAll(OS_STDOUT, Str8Lit("heappopotamus " HEAP_VERSION "\n"));
        return 0;
    }
    usage();
    return 2;
}
