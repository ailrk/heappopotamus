/*
 * heappopotamus: a program's heap as a lopan map.
 *
 *   heappopotamus serve                          lopan's remote protocol on stdin and stdout
 *   heappopotamus index [options] PROG [ARGS]    start PROG, wait, print the map as lopan's index
 *   heappopotamus index [options] --pid PID      attach to a running program instead (eBPF)
 *       --after MS     how long to let it run first (500)
 *       --site         group the chunks by call site, not by region
 *       --texts        after the index, each bucket's text, under a line `# text ID`
 *       --fields NAME  after the index, what each field is of the chunks whose name has NAME in it
 *                      (the first 4096, their first 4 pages), a line each, under a line `# fields ID NAME`;
 *                      may be given more than once
 *   heappopotamus walkcheck [--after MS] PROG [ARGS]
 *                  start PROG with the tap, pause it, walk its heap (heap_walk.c) and
 *                  compare what the walk finds with what the tap saw: the test of the walk
 *   heappopotamus allocators [PROG]
 *                  the allocators it knows (allocators/, built in, then yours in
 *                  ~/.config/heappopotamus/allocators/), what is wrong in their specs; with PROG,
 *                  which of them PROG has, and how it would be started
 *   heappopotamus runtimes
 *                  the runtimes the specs name (`describe`), each a plugin (NAME.so): where it was
 *                  found, whether it loads, and where plugins are looked for
 *   heappopotamus name SYMBOL
 *                  a function's name as the map shows it: C++ and Rust demangled to the name
 *                  alone, the compiler's clones' suffixes dropped
 *   heappopotamus gdb PID [0xADDRESS]
 *                  gdb, on a program that is open on the map: at the call it was halted in, with the block as
 *                  $block (heap_gdb.h)
 *   heappopotamus version
 */

#define _GNU_SOURCE
#include "heap_gdb.h"
#include "heap_lang.h"
#include "heap_look.h"
#include "heap_memory.h"

#include <time.h>

internal void usage(void) {
    OS_EPrintF("usage: heappopotamus serve\n"
               "       heappopotamus index [--after MS] [--site|--by-type] [--texts] [--types] [--values TYPE] "
               "[--fields NAME] PROG "
               "[ARGS...]\n"
               "       heappopotamus index [--after MS] [--site|--by-type] [--texts] [--types] [--values TYPE] "
               "[--fields NAME] --pid PID\n"
               "       heappopotamus walkcheck [--after MS] PROG [ARGS...]\n"
               "       heappopotamus allocators [PROG]\n"
               "       heappopotamus runtimes\n"
               "       heappopotamus gdb PID [0xADDRESS]\n"
               "       heappopotamus version\n");
}

/* a big heap is read in parts, one at each asking (HeapTypes.working): asked until it is whole */
internal b32 types_whole(TypeSource const *source, Arena *arena, HeapTypes *heap) {
    for (u32 part = 0; part < 10000; part++) {
        MemZero(heap, sizeof(*heap));
        if (Source_Types(source, arena, heap, 0))
            return b_true;
        if (!heap->working)
            break;
    }
    return b_false;
}

/* `--types`: a runtime's heap by type, a line each: `type WHOSE KIND COUNT BYTES YOUNG BYTES KEY MADE` (`own?`: nothing says
 * whose), then its links and rooms. One look only: `types: not now` where it came to nothing, which is no error (0): a script looks
 * for that line, and asks again */
internal void index_types(Look *look, Proc *p, Arena *arena) {
    static char const *const whose[] = { "own", "library", "runtime" };
    static char const *const kinds[] = { "value", "thunk", "function", "array", "other", "bytes", "unknown" };
    TypeSource source;
    if (!Source_Of(look, p, arena, &source)) {
        OS_WriteAll(OS_STDOUT,
                    look->maps.count
                        ? Str8Lit("types: it has no debug info (cc -g), and no runtime that says its types\n")
                        : Str8Lit("types: it had ended before its memory could be read\n"));
        return;
    }
    String8 elsewhere = Source_Elsewhere(look, arena);
    if (elsewhere.size) {
        OS_WriteAll(OS_STDOUT, Str8F(arena, "types: %.*s\n", Str8Expand(elsewhere)));
        return;
    }
    HeapTypes heap;
    u64 begun = OS_NowMs();
    if (!types_whole(&source, arena, &heap)) {
        OS_WriteAll(OS_STDOUT, heap.never.size ? Str8F(arena, "types: %.*s\n", Str8Expand(heap.never))
                                               : Str8Lit("types: not now\n"));
        return;
    }
    u64 took = OS_NowMs() - begun;
    for (u32 i = 0; i < heap.count; i++) {
        HeapType *t = &heap.types[i];
        if (!t->count && !t->young_count)
            continue;
        OS_WriteAll(OS_STDOUT,
                    Str8F(arena, "type\t%s%s\t%s\t%llu\t%llu\t%llu\t%llu\t%.*s\t%.*s\t%.*s\t%.*s\n", whose[t->whose],
                          t->whose_unsaid ? "?" : "", kinds[t->kind], (unsigned long long)t->count,
                          (unsigned long long)t->bytes, (unsigned long long)t->young_count,
                          (unsigned long long)t->young_bytes, Str8Expand(t->module), Str8Expand(t->name),
                          Str8Expand(t->made), Str8Expand(t->key)));
    }
    for (u32 i = 0; i < heap.link_count; i++)
        OS_WriteAll(OS_STDOUT, Str8F(arena, "holds\t%llu\t%.*s\t%.*s\n", (unsigned long long)heap.links[i].count,
                                     Str8Expand(heap.types[heap.links[i].from].key),
                                     Str8Expand(heap.types[heap.links[i].to].key)));
    for (u32 i = 0; i < heap.room_count; i++)
        OS_WriteAll(OS_STDOUT, Str8F(arena, "room\t%llu\t%.*s\n", (unsigned long long)heap.rooms[i].bytes,
                                     Str8Expand(heap.rooms[i].name)));
    OS_WriteAll(OS_STDOUT, Str8F(arena, "types of %s: %u chunks, %llu bytes not read, %llu ms\n", source.language,
                                 source.count, (unsigned long long)heap.unread, (unsigned long long)took));
}

/* what each field is of the chunks named so (their pages' cells' notes), a line each */
internal void index_fields(Map *map, Proc *p, Arena *arena, String8 index, String8 named) {
    Out o = OutMake();
    u32 shown = 0;
    for (String8 rest = index; rest.size && shown < 4096;) {
        String8 line = Str8Eat(&rest, '\n'), f[8];
        for (u32 k = 0; k < 8; k++)
            f[k] = k < 7 ? Str8Eat(&line, '\t') : line;
        if (!Str8Match(f[0], Str8Lit("n")) || !Str8Match(f[3], Str8Lit("chunk")) ||
            Str8FindSubstr(f[7], named) == STR8_NOT_FOUND)
            continue;
        shown++;
        OutF(&o, "# fields %.*s %.*s\n", Str8Expand(f[1]), Str8Expand(f[7]));
        for (u64 k = 1; k <= 4; k++) {
            String8 text, spans;
            if (!Map_Page(map, p, b_false, arena, Str8Unescape(arena, f[1]), k, b_false, &text, &spans))
                break;
            /* its spans: LINE COL LEN CLASS KEY NOTE..., a key's note on its first */
            while (spans.size) {
                String8 span = Str8Eat(&spans, '\n');
                for (u32 skip = 0; skip < 5; skip++)
                    Str8Eat(&span, '\t');
                String8 note = Str8Eat(&span, '\t');
                if (note.size)
                    OutF(&o, "%.*s\n", Str8Expand(Str8Unescape(arena, note)));
            }
        }
    }
    OS_WriteAll(OS_STDOUT, OutString(&o));
    OutRelease(&o);
}

/* `--values TYPE` (`Main.Node`; of a C program `Node`): the first objects of a type: `value SAYS SIZE MARKED`, their fields, `field NAME
 * SAYS KIND TO MADE TYPE WITHIN`, whether each is found again (`again 1`), by its mark alone, too (`marked 1`); and of the first what
 * holds it: `held-by SAYS TYPE OFFSET`; and its values of which only the beginning is said, whole: `whole NAME FULL ALL TEXT`;
 * where its own bytes are, if it is some: `data LENGTH` */
internal void index_values(Look *look, Proc *p, Arena *arena, String8 named) {
    enum {
        SHOWN = 20
    };
    TypeSource source;
    HeapTypes heap;
    if (!Source_Of(look, p, arena, &source) || !source.values || !types_whole(&source, arena, &heap))
        return;
    String8 key = Str8(0, 0);
    for (u32 i = 0; i < heap.count && !key.size; i++) {
        HeapType const *t = &heap.types[i];
        String8 whole = heap.by_file || !t->module.size
                            ? t->name
                            : Str8F(arena, "%.*s.%.*s", Str8Expand(t->module), Str8Expand(t->name));
        if (t->count + t->young_count && Str8Match(whole, named))
            key = t->key;
    }
    HeapObject *found = PushArray(arena, HeapObject, SHOWN);
    u64 t0 = OS_NowMs();
    u32 count = key.size ? Source_Values(&source, arena, key, 0, SHOWN, found) : 0;
    u64 t1 = OS_NowMs();
    Out o = OutMake();
    for (u32 i = 0; i < count; i++) {
        HeapObject const *x = &found[i];
        OutStr(&o, Str8Lit("value\t"));
        OutField(&o, x->says);
        OutF(&o, "\t%u\t%d\n", x->size, x->mark != 0);
        for (u32 k = 0; k < x->field_count; k++) {
            ObjectField const *f = &x->fields[k];
            OutF(&o, "field\t%.*s\t", Str8Expand(f->name));
            OutField(&o, f->says);
            OutF(&o, "\t%u\t%.*s\t%.*s\t%.*s\t%.*s\n", f->kind, Str8Expand(f->to_key), Str8Expand(f->made),
                 Str8Expand(f->type), Str8Expand(f->within));
        }
        HeapObject same;
        b32 again = Source_ValueAt(&source, arena, key, x->addr, x->mark, x->when, &same);
        OutF(&o, "again\t%d\n", again && Str8Match(same.says, x->says));
        /* (as if a collection had gone by) */
        again = Source_ValueAt(&source, arena, key, 0, x->mark, x->when + 1, &same);
        OutF(&o, "marked\t%d\n", again && Str8Match(same.says, x->says));
        HeapObject one;
        ObjectField where;
        OutF(&o, "holders\t%u\n", Source_HeldBy(&source, arena, x->addr, 1, &one, &where));
    }
    for (u32 k = 0; count && source.value_whole && k <= found[0].field_count; k++) {
        /* (the last: the object itself) */
        HeapObject const *x = &found[0];
        b32 itself = k == x->field_count;
        String8 says = itself ? x->says : x->fields[k].says;
        u64 full = itself ? x->full : x->fields[k].full, all = 0;
        if (!full && (says.size < 3 || !Str8Match(Str8Skip(says, says.size - 3), Str8Lit("..."))))
            continue;
        String8 whole = Source_ValueWhole(&source, arena, x, itself ? ~0u : k, 20000, &all);
        OutF(&o, "whole\t%.*s\t%llu\t%llu\t", Str8Expand(itself ? Str8(0, 0) : x->fields[k].name),
             (unsigned long long)full, (unsigned long long)all);
        OutField(&o, whole);
        OutStr(&o, Str8Lit("\n"));
    }
    if (count && found[0].data_len)
        OutF(&o, "data\t%llu\n", (unsigned long long)found[0].data_len);
    u64 t2 = OS_NowMs();
    HeapObject *by = PushArray(arena, HeapObject, SHOWN);
    ObjectField *at = PushArray(arena, ObjectField, SHOWN);
    u32 holders = count ? Source_HeldBy(&source, arena, found[0].addr, SHOWN, by, at) : 0;
    for (u32 i = 0; i < holders && i < SHOWN; i++) {
        OutStr(&o, Str8Lit("held-by\t"));
        OutField(&o, by[i].says);
        OutF(&o, "\t%.*s\t%u\n", Str8Expand(by[i].key), at[i].off);
    }
    OutF(&o, "values of %.*s: %u, %u hold the first; %llu ms, %llu for each again, %llu for the holders\n",
         Str8Expand(named), count, holders, (unsigned long long)(t1 - t0),
         (unsigned long long)(count ? (t2 - t1) / (2 * count) : 0), (unsigned long long)(OS_NowMs() - t2));
    OS_WriteAll(OS_STDOUT, OutString(&o));
    OutRelease(&o);
}

internal int cmd_index(int argc, char **argv) {
    Arena *arena = ArenaAlloc(GB(1));
    u64 after = 500;
    ViewKind view = View_Address;
    b32 texts = b_false, types = b_false;
    String8 fields[8], values = { 0 };
    u32 nfields = 0;
    i32 pid = 0;
    int i = 0;
    for (; i < argc && argv[i][0] == '-'; i++) {
        String8 a = Str8C(argv[i]);
        if (Str8Match(a, Str8Lit("--after")) && i + 1 < argc)
            after = Str8ToU64(Str8C(argv[++i]), 10);
        else if (Str8Match(a, Str8Lit("--site")))
            view = View_Site;
        else if (Str8Match(a, Str8Lit("--by-type")))
            view = View_Type;
        else if (Str8Match(a, Str8Lit("--texts")))
            texts = b_true;
        else if (Str8Match(a, Str8Lit("--types")))
            types = b_true;
        else if (Str8Match(a, Str8Lit("--values")) && i + 1 < argc)
            values = Str8C(argv[++i]);
        else if (Str8Match(a, Str8Lit("--fields")) && i + 1 < argc && nfields < ArrayCount(fields))
            fields[nfields++] = Str8C(argv[++i]);
        else if (Str8Match(a, Str8Lit("--pid")) && i + 1 < argc)
            pid = (i32)Str8ToU64(Str8C(argv[++i]), 10);
        else {
            usage();
            return 2;
        }
    }
    if (i >= argc && !pid) {
        usage();
        return 2;
    }
    String8 error;
    Proc *p = 0;
    Model *m = 0;
    Bpf *bpf = 0;
    if (pid) {
        p = Proc_Attach(pid, 0, arena, &error);
        if (p) {
            struct timespec now;
            clock_gettime(CLOCK_MONOTONIC, &now);
            m = Model_Make((u64)now.tv_sec * 1000000000ull + (u64)now.tv_nsec);
            WalkStats ws;
            b32 whole = view != View_Type && !types && !values.size;
            bpf = Bpf_Begin(p, m, arena, whole ? WALK_FOR_INDEX : 0, &ws, &error);
            if (bpf)
                OS_EPrintF("heappopotamus: attached to %d; its heap had %u chunks (%u heaps, %u cached taken out, %u "
                           "mmapped)\n",
                           pid, ws.chunks, ws.heaps, ws.cached, ws.mmapped);
        }
    } else {
        String8 *pargv = PushArray(arena, String8, (u32)(argc - i));
        u32 pargc = 0;
        for (; i < argc; i++)
            pargv[pargc++] = Str8C(argv[i]);
        u64 wants = Bpf_WantsProbes(pargv[0], arena);
        if (wants && Bpf_Privileged()) {
            bpf = Bpf_Start(pargv, pargc, Str8(0, 0), arena, &p, &m, &error);
            if (bpf)
                OS_EPrintF("heappopotamus: started with probes (glibc's malloc%s%.*s)\n",
                           Bpf_Allocators(bpf) ? ", " : "", Str8Expand(Bpf_Summary(bpf, arena)));
        } else {
            if (wants >> 1)
                OS_EPrintF("heappopotamus: it uses %.*s, seen only with probes (run `just caps`): the tap sees "
                           "glibc's malloc alone\n",
                           Str8Expand(Alloc_Names(wants, arena)));
            p = Proc_Start(pargv, pargc, Tap_Path(arena), Str8(0, 0), 1u << 18, arena, &error);
            if (p)
                m = Model_Start(p);
        }
    }
    if (!p || !m || (pid && !bpf)) {
        if (!error.size)
            error = Str8Lit("could not start it");
        OS_EPrintF("heappopotamus: %.*s\n", Str8Expand(error));
        Model_Stop(m);
        Proc_Stop(p);
        return 1;
    }
    struct timespec ts = { (time_t)(after / 1000), (long)(after % 1000) * 1000000 };
    nanosleep(&ts, 0);
    Map *map = Map_Make();
    Watch *watch = Watch_Make(p, m);
    Look *look = Look_Take(watch, b_false);
    Memory *memory = Memory_Live(p);
    /* (asked for the types alone, the map isn't made: with every box open it takes many times what the heap has) */
    b32 mapped = !(types || values.size) || texts || nfields;
    if (mapped && !texts && !nfields)
        Map_Out(map, OS_STDOUT);
    if (mapped)
        Map_Build(map, look, memory, view, 0);
    String8 trouble = Runtime_TapTrouble(p, arena);
    if (trouble.size)
        OS_EPrintF("heappopotamus: %.*s\n", Str8Expand(trouble));
    ModelStats st = Model_Stats(m);

    String8 index = mapped ? Map_Index(map) : Str8(0, 0);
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
    for (u32 k = 0; k < nfields; k++)
        index_fields(map, p, arena, index, fields[k]);
    if (types)
        index_types(look, p, arena);
    if (values.size)
        index_values(look, p, arena, values);
    OS_EPrintF("heappopotamus: %u chunks, %u nodes, %llu events (%llu allocs, %llu frees, %llu unknown frees, "
               "%llu waits), built in %llu ms\n",
               Map_Chunks(map), Map_Nodes(map), (unsigned long long)st.events, (unsigned long long)st.allocs,
               (unsigned long long)st.frees, (unsigned long long)st.unknown_frees, (unsigned long long)st.waits,
               (unsigned long long)Map_LastMs(map));
    if (bpf)
        OS_EPrintF("heappopotamus: %llu events lost (the ring was full)\n", (unsigned long long)Bpf_Lost(bpf));
    Bpf_Detach(bpf);
    Model_Stop(m);
    Proc_Stop(p);
    Map_Release(map);
    Look_Release(look);
    Memory_Release(memory);
    Watch_Release(watch);
    return 0;
}

internal int addr_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = ((Chunk const *)a)->addr, y = ((Chunk const *)b)->addr;
    return x < y ? -1 : x > y;
}

internal int cmd_walkcheck(int argc, char **argv) {
    Arena *arena = ArenaAlloc(GB(8));
    u64 after = 500;
    int i = 0;
    if (i + 1 < argc && Str8Match(Str8C(argv[i]), Str8Lit("--after"))) {
        after = Str8ToU64(Str8C(argv[i + 1]), 10);
        i += 2;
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
    Proc_Pause(p);
    /* every event written, taken */
    TapRing *ring = Proc_Ring(p);
    for (u32 k = 0;
         k < 200 && __atomic_load_n(&ring->tail, __ATOMIC_ACQUIRE) != __atomic_load_n(&ring->head, __ATOMIC_ACQUIRE);
         k++) {
        struct timespec one = { 0, 1000000 };
        nanosleep(&one, 0);
    }
    u32 n_tap = 0, n_walk = 0;
    Chunk *tap = Model_Snapshot(m, arena, &n_tap, 0);
    WalkStats ws;
    Chunk *walk = Heap_Walk(p, Proc_Maps(p, arena), arena, 0, &n_walk, &ws);
    Proc_Resume(p);
    Sort(walk, n_walk, sizeof(Chunk), addr_cmp, 0);

    u32 both = 0, only_tap = 0, only_walk = 0, size_ok = 0;
    for (u32 a = 0, b = 0; a < n_tap || b < n_walk;) {
        if (b >= n_walk || (a < n_tap && tap[a].addr < walk[b].addr)) {
            if (only_tap < 5)
                OS_EPrintF("  only the tap: 0x%llx (%llu B)\n", (unsigned long long)tap[a].addr,
                           (unsigned long long)tap[a].size);
            only_tap++;
            a++;
        } else if (a >= n_tap || walk[b].addr < tap[a].addr) {
            if (only_walk < 5)
                OS_EPrintF("  only the walk: 0x%llx (%llu B)\n", (unsigned long long)walk[b].addr,
                           (unsigned long long)walk[b].size);
            only_walk++;
            b++;
        } else {
            both++;
            size_ok += walk[b].size >= tap[a].size && walk[b].size < tap[a].size + 64;
            a++;
            b++;
        }
    }
    /* each big chunk the tap saw: where, in what mapping, and how the walk took it (a test failing
     * on another machine says why from this) */
    {
        Mappings maps = Proc_Maps(p, arena);
        for (u32 a = 0; a < n_tap; a++) {
            if (tap[a].size < 128 * 1024)
                continue;
            Mapping *mp = Maps_Find(maps, tap[a].addr);
            i64 w = -1;
            for (u32 b = 0; b < n_walk && w < 0; b++)
                if (walk[b].addr == tap[a].addr)
                    w = b;
            OS_WriteAll(OS_STDOUT, Str8F(arena, "  big 0x%llx %llu B in %llx-%llx %c%c %.*s; walk: %s\n",
                                         (unsigned long long)tap[a].addr, (unsigned long long)tap[a].size,
                                         (unsigned long long)(mp ? mp->lo : 0), (unsigned long long)(mp ? mp->hi : 0),
                                         mp && mp->readable ? 'r' : '-', mp && mp->writable ? 'w' : '-',
                                         Str8Expand(mp && mp->path.size ? mp->path : Str8Lit("anonymous")),
                                         w < 0 ? "not found" : "found"));
        }
    }
    OS_WriteAll(OS_STDOUT, Str8F(arena,
                                 "tap %u walk %u both %u only-tap %u only-walk %u sizes-agree %u heaps %u cached %u "
                                 "mmapped %u main-arena %u left-out %llu\n",
                                 n_tap, n_walk, both, only_tap, only_walk, size_ok, ws.heaps, ws.cached, ws.mmapped,
                                 ws.found_main_arena, (unsigned long long)ws.left_out));
    Model_Stop(m);
    Proc_Stop(p);
    return 0;
}

internal int cmd_allocators(int argc, char **argv) {
    Arena *arena = ArenaAlloc(GB(1));
    Out o = OutMake();
    for (u32 id = 0; id < Alloc_Count(); id++) {
        Allocator const *a = Alloc_Get(id);
        OutF(&o, "%-10.*s %2u probes  %-9.*s %.*s\n", Str8Expand(a->name), a->probe_count,
             Str8Expand(a->describe.size ? a->describe : Str8Lit("-")), Str8Expand(a->source));
    }
    String8 problems = Alloc_Problems();
    if (problems.size)
        OutF(&o, "problems:\n%.*s", Str8Expand(problems));
    if (argc > 0) {
        u32 n = 0;
        String8 *files = Proc_FilesOf(Str8C(argv[0]), arena, &n);
        u64 has = Alloc_Detect(files, n), probes = Bpf_WantsProbes(Str8C(argv[0]), arena);
        OutF(&o, "%s: %.*s; started with %s\n", argv[0],
             Str8Expand(Alloc_Names(has, arena).size ? Alloc_Names(has, arena) : Str8Lit("glibc's malloc alone")),
             !probes            ? "the tap"
             : Bpf_Privileged() ? "probes"
                                : "the tap (probes need `just caps`)");
    }
    OS_WriteAll(OS_STDOUT, OutString(&o));
    return problems.size ? 1 : 0;
}

internal int cmd_runtimes(void) {
    Arena *arena = ArenaAlloc(MB(16));
    Out o = OutMake();
    for (u32 id = 1; id < Alloc_Count() && id < 64; id++) {
        String8 name = Alloc_Get(id)->describe;
        b32 seen = !name.size;
        for (u32 k = 1; k < id && !seen; k++)
            seen = Str8Match(Alloc_Get(k)->describe, name);
        if (seen)
            continue;
        String8 path = Runtime_Find(arena, name);
        Runtime const *rt = Runtime_Of(id);
        OutF(&o, "%-8.*s %-8s %.*s\n", Str8Expand(name), rt ? rt->language : "-",
             Str8Expand(path.size ? path : Str8Lit("not found")));
    }
    OutF(&o, "languages, by debug info, in the order they are asked:\n%.*s", Str8Expand(Runtime_LanguagesTold(arena)));
    OutF(&o, "looked for in:\n");
    for (String8 rest = Runtime_Dirs(arena); rest.size;) {
        usize nl = Str8FindByte(rest, '\n');
        OutF(&o, "  %.*s\n", Str8Expand(Str8Prefix(rest, nl)));
        rest = Str8Skip(rest, nl + 1);
    }
    String8 problems = Runtime_Problems();
    if (problems.size)
        OutF(&o, "problems:\n%.*s", Str8Expand(problems));
    OS_WriteAll(OS_STDOUT, OutString(&o));
    return problems.size ? 1 : 0;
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
    if (Str8Match(cmd, Str8Lit("name")) && argc == 3) {
        /* a function's name as the map shows it (demangled, clones' suffixes dropped) */
        Arena *arena = ArenaAlloc(MB(1));
        OS_WriteAll(OS_STDOUT, Str8F(arena, "%.*s\n", Str8Expand(Sym_Readable(arena, Str8C(argv[2])))));
        return 0;
    }
    if (Str8Match(cmd, Str8Lit("allocators")))
        return cmd_allocators(argc - 2, argv + 2);
    if (Str8Match(cmd, Str8Lit("runtimes")))
        return cmd_runtimes();
    if (Str8Match(cmd, Str8Lit("walkcheck")))
        return cmd_walkcheck(argc - 2, argv + 2);
    if (Str8Match(cmd, Str8Lit("gdb")) && (argc == 3 || argc == 4))
        return Gdb_Run(Str8C(argv[2]), argc == 4 ? Str8C(argv[3]) : Str8(0, 0));
    if (Str8Match(cmd, Str8Lit("version"))) {
        OS_WriteAll(OS_STDOUT,
                    Str8F(ArenaAlloc(KB(64)), "heappopotamus " HEAP_VERSION " (lopan protocol %u)\n", LOPAN_PROTOCOL));
        return 0;
    }
    usage();
    return 2;
}
