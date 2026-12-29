/*
 * Looking at the program (heap_look.h): the one place that asks it, its model and its helpers what is
 * there, and makes a Look of the answers.
 */
#include "heap_look.h"
#include "heap_rt.h"

struct Watch {
    Arena *keep; /* the sites' names */
    Proc *proc;
    Model *model;
    u64 serial;
    u32 execs; /* Proc_Execs at the last look */
    /* sites, and the site of each stack */
    Site *sites;
    u32 site_count, site_cap;
    u32 *site_of_stack; /* site + 1 by stack id: 0 not known yet */
    u32 stack_cap;
    /* the program's allocators, looked for in each of its files once, and their specs' helper programs, running.
     * A file may come late: a wrapper starts the program after some looks, a program loads a library */
    u64 runtimes;  /* bit i: allocator i */
    u64 unhelped;  /* those of them whose helpers are still to be started */
    u64 *searched; /* the files looked in (Str8Hash of the path), in `keep` */
    u32 searched_count, searched_cap;
    Helper *helpers[64]; /* by allocator */
    /* mappings once seen with a thread's stack pointer in them: lo, hi */
    u64 stack_seen[2 * 256];
    u32 stacks_seen;
};

Watch *Watch_Make(Proc *p, Model *m) {
    Arena *keep = ArenaAlloc(GB(4));
    Watch *w = PushStruct(keep, Watch);
    w->keep = keep;
    w->proc = p;
    w->model = m;
    return w;
}

void Watch_Release(Watch *w) {
    if (w->site_of_stack)
        OS_MemRelease(w->site_of_stack, (usize)w->stack_cap * sizeof(u32));
    if (w->sites)
        OS_MemRelease(w->sites, (usize)w->site_cap * sizeof(Site));
    for (u32 i = 0; i < ArrayCount(w->helpers); i++)
        Helper_Stop(w->helpers[i]);
    ArenaRelease(w->keep);
}

/* ---- the program's allocators ---- */

/* which of the specs' allocators it has, looked for in the files that were not there before */
internal void watch_search(Watch *w, Arena *arena) {
    u32 count = 0, fresh = 0;
    String8 *files = Proc_MappedFiles(w->proc, arena, &count);
    for (u32 i = 0; i < count; i++) {
        u64 hash = Str8Hash(files[i]);
        b32 known = b_false;
        for (u32 k = 0; k < w->searched_count && !known; k++)
            known = w->searched[k] == hash;
        if (known)
            continue;
        if (w->searched_count == w->searched_cap) {
            u32 cap = w->searched_cap ? w->searched_cap * 2 : 64;
            u64 *more = PushArrayNoZero(w->keep, u64, cap);
            MemCopy(more, w->searched, w->searched_count * sizeof(u64));
            w->searched = more;
            w->searched_cap = cap;
        }
        w->searched[w->searched_count++] = hash;
        files[fresh++] = files[i];
    }
    if (!fresh)
        return;

    u64 found = Alloc_Detect(files, fresh) & ~w->runtimes;
    w->runtimes |= found;
    w->unhelped |= found;
}

/* the same, and the helpers of those found are started */
internal void watch_detect(Watch *w, Arena *arena) {
    watch_search(w, arena);
    u64 found = w->unhelped;
    w->unhelped = 0;
    for (u32 id = 1; id < Alloc_Count() && id < ArrayCount(w->helpers); id++)
        if (found >> id & 1)
            w->helpers[id] = Helper_Start(Alloc_Get(id), Proc_Pid(w->proc));
    /* the first map with what they have to say: their first run waited for, a moment */
    for (u32 id = 1; id < ArrayCount(w->helpers); id++)
        if (found >> id & 1)
            Helper_WaitFirst(w->helpers[id], 2000);
}

/* the program is another by now: what the one before had is not this one's */
internal void watch_undetect(Watch *w) {
    for (u32 id = 0; id < ArrayCount(w->helpers); id++) {
        Helper_Stop(w->helpers[id]);
        w->helpers[id] = 0;
    }
    w->runtimes = w->unhelped = 0;
    w->searched_count = 0;
}

/* ---- sites ---- */

internal u32 site_named(Watch *map, String8 name) {
    for (u32 i = 0; i < map->site_count; i++)
        if (Str8Match(map->sites[i].name, name))
            return i;
    if (map->site_count == map->site_cap) {
        u32 cap = map->site_cap ? map->site_cap * 2 : 256;
        Site *grown = (Site *)OS_MemReserve((usize)cap * sizeof(Site));
        OS_MemCommit(grown, (usize)cap * sizeof(Site));
        if (map->sites) {
            MemCopy(grown, map->sites, (usize)map->site_count * sizeof(Site));
            OS_MemRelease(map->sites, (usize)map->site_cap * sizeof(Site));
        }
        map->sites = grown;
        map->site_cap = cap;
    }
    map->sites[map->site_count].name = Str8Copy(map->keep, name);
    map->sites[map->site_count].pc = 0;
    return map->site_count++;
}

/* malloc's family and its insides, as a C library names them */
internal b32 is_allocator_name(String8 name) {
    char const *own[] = {
        "malloc",        "calloc",         "realloc", "reallocarray", "free",     "memalign",
        "aligned_alloc", "posix_memalign", "valloc",  "pvalloc",      "__libc_",  "_int_",
        "tcache_",       "sysmalloc",      "_dl_",    "__GI_",        "__malloc", "__posix_memalign"
    };
    for (u32 k = 0; k < ArrayCount(own); k++)
        if (Str8HasPrefix(name, Str8C(own[k])))
            return b_true;
    return b_false;
}

/* a frame that is no call site of the program's: in the C library, the C++ one or the tap, or an
 * allocator's own by its spec (a file of its, or a function: by the name as written or as read, since a
 * mangled name has hashes in it a glob cannot step over) */
internal b32 frame_is_runtime(Symbol const *sym) {
    char const *runtime[] = { "libc.so", "libc-", "libstdc++", "libgcc_s", "ld-linux", "libheappopotamus" };
    for (u32 i = 0; i < ArrayCount(runtime); i++)
        if (Str8HasPrefix(sym->module, Str8C(runtime[i])))
            return b_true;
    if (Alloc_RuntimeModule(sym->module))
        return b_true;
    return sym->name.size && (Alloc_RuntimeFunction(sym->written) || Alloc_RuntimeFunction(sym->name));
}

/* the site of a stack: its first frame outside the C library, the C++ one and the tap */
internal u32 site_of(Watch *map, Mappings maps, u32 stack) {
    Proc *p = map->proc;
    Model *m = map->model;
    if (stack >= map->stack_cap) {
        u32 cap = map->stack_cap ? map->stack_cap : 1024;
        while (cap <= stack)
            cap *= 2;
        u32 *grown = (u32 *)OS_MemReserve((usize)cap * sizeof(u32));
        OS_MemCommit(grown, (usize)cap * sizeof(u32));
        MemZero(grown, (usize)cap * sizeof(u32));
        if (map->site_of_stack) {
            MemCopy(grown, map->site_of_stack, (usize)map->stack_cap * sizeof(u32));
            OS_MemRelease(map->site_of_stack, (usize)map->stack_cap * sizeof(u32));
        }
        map->site_of_stack = grown;
        map->stack_cap = cap;
    }
    if (map->site_of_stack[stack])
        return map->site_of_stack[stack] - 1;

    ArenaTemp t = ScratchGet(0, 0);
    Stack s = Model_Stack(m, stack);
    /* no frames: a chunk found by walking the heap, there before heappopotamus came */
    String8 name = s.nframes ? Str8Lit("?") : Str8Lit("(found)"); /* walked: there before, or kept by a runtime */
    b32 found = b_false;
    u64 pc = 0;
    for (u32 i = 0; i < s.nframes && !found; i++) {
        Symbol sym = Proc_Symbol(p, maps, s.frames[i], t.arena);
        if (!sym.module.size || frame_is_runtime(&sym))
            continue;
        name = sym.name.size ? sym.name : Look_Unnamed(p, maps, t.arena, sym.module, s.frames[i]);
        pc = s.frames[i];
        found = b_true;
    }
    /* all of it in the runtime (the C library's own allocations; its frames, built without frame
     * pointers, are where a stack stops being followed truly): the innermost function that is not an
     * allocator's or a wrapper's, the one that called malloc, which is sure. The outermost was most
     * often a frame the walk made up */
    for (u32 pass = 0; pass < 2 && !found; pass++) /* a wrapper's name only if all of them are */
        for (u32 i = 0; i < s.nframes && !found; i++) {
            Symbol sym = Proc_Symbol(p, maps, s.frames[i], t.arena);
            if (!sym.name.size || (pass == 0 && Alloc_RuntimeFunction(sym.name)) || is_allocator_name(sym.name) ||
                Str8HasPrefix(sym.module, Str8Lit("libheappopotamus")))
                continue;
            name = sym.name;
            pc = s.frames[i];
            found = b_true;
        }
    u32 site = site_named(map, name);
    if (!map->sites[site].pc)
        map->sites[site].pc = pc;
    ScratchRelease(t);
    map->site_of_stack[stack] = site + 1;
    return site;
}

/* ---- chunks ---- */

/* the chunk holding addr (an interior pointer too); -1 if none */
b32 Look_Lives(Look const *look, u32 chunk) {
    Chunk const *c = &look->chunks[chunk];
    if (!look->model || c->allocator)
        return b_true;
    Model_CatchUp(look->model);
    return Model_Lives(look->model, c);
}

u8 *Look_Gone(Arena *arena, Look const *look) {
    u8 *gone = PushArray(arena, u8, look->count + 1);
    if (!look->model)
        return gone;
    Model_CatchUp(look->model);
    Model_Gone(look->model, look->chunks, look->count, gone);
    for (u32 i = 0; i < look->count; i++)
        gone[i] = gone[i] && !look->chunks[i].allocator;
    return gone;
}

i64 Look_ChunkAt(Chunk const *chunks, u32 n, u64 addr) {
    u32 lo = SortedAfter(chunks, n, addr, addr);
    if (lo == 0)
        return -1;
    Chunk const *c = &chunks[lo - 1];
    if (addr < c->addr + Max(c->size, 1ull))
        return lo - 1;
    return -1;
}

internal int chunk_addr_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = ((Chunk const *)a)->addr, y = ((Chunk const *)b)->addr;
    return x < y ? -1 : x > y;
}

/* The chunks of a look as they are put together, in an arena that holds nothing else: so there is one list of them, which grows
 * and is merged into in place, and not a copy for each step */
internal Chunk *list_sized(Arena *arena, u32 n) {
    usize want = (usize)n * sizeof(Chunk), have = ArenaPos(arena);
    if (want < have)
        ArenaPopTo(arena, want);
    else
        ArenaPush(arena, want - have);
    return (Chunk *)(void *)arena->base;
}

/* the chunks of runtimes that walk their own (GHC's), as they are now, in place of what events
 * said of them (a chunk the events knew keeps its stack and its birth). Sorted by address */
internal Chunk *walked_in(Watch *map, Look *look, Mappings maps, Arena *list, u32 *n, u64 *live_bytes, b32 by_type) {
    Proc *p = map->proc;
    Model *m = map->model;
    u32 none = Model_NoStack(m);
    Chunk *chunks = (Chunk *)(void *)list->base;
    for (u32 id = 1; id < Alloc_Count(); id++) {
        if (!(map->runtimes >> id & 1))
            continue;
        Runtime const *rt = Runtime_Of(id);
        if (!rt || !rt->walk)
            continue;
        u32 got = 0;
        b32 its_pages = by_type && rt->walk_pages;
        look->pages = look->pages || its_pages;
        Rt_LeftOutTaken(p); /* (what was said between two looks is not this walk's) */
        ArenaTemp aside = ScratchGet(&list, 1);
        Chunk *walked = (its_pages ? rt->walk_pages : rt->walk)(p, maps, id, aside.arena, &got);
        u64 left_out = Rt_LeftOutTaken(p);
        RtStacksCut *stacks = Rt_StacksCut(p);
        String8 said = look->left_out;
        if (left_out)
            look->left_out = Str8F(look->arena, "%.*s of its %s heap are left out: it is too big to be read whole",
                                   Str8Expand(Rt_SizeText(look->arena, left_out)), rt->language);
        else if (stacks->threads)
            look->left_out = Str8F(look->arena, "of %u threads the stacks of %u are left out: there are too many",
                                   stacks->of, stacks->threads);
        stacks->threads = 0; /* (said once: the next runtime's walk says nothing of it) */
        if (said.size && look->left_out.str != said.str)
            look->left_out = Str8F(look->arena, "%.*s; %.*s", Str8Expand(said), Str8Expand(look->left_out));
        /* the walk's with what the events knew of each (its stack, its birth); by address, as the rest
         * are: sorted only if its runtime did not give them so, then the two merged */
        b32 sorted = b_true;
        for (u32 i = 0; i < got; i++) {
            walked[i].stack = none;
            i64 was = Look_ChunkAt(chunks, *n, walked[i].addr);
            if (was >= 0 && chunks[was].addr == walked[i].addr && chunks[was].allocator == id) {
                walked[i].stack = chunks[was].stack;
                walked[i].born_ns = chunks[was].born_ns;
            }
            *live_bytes += walked[i].size;
            sorted = sorted && (!i || walked[i - 1].addr <= walked[i].addr);
        }
        if (!sorted)
            Sort(walked, got, sizeof(Chunk), chunk_addr_cmp, 0);
        u32 kept = 0;
        for (u32 i = 0; i < *n; i++)
            if (chunks[i].allocator != id) /* (else a walked chunk the events had as its allocator's: the walk's) */
                chunks[kept++] = chunks[i];
        /* from the end, so that none is written over before it is moved */
        chunks = list_sized(list, kept + got);
        for (u32 i = kept, wi = got; wi;) {
            b32 of_walk = !i || walked[wi - 1].addr >= chunks[i - 1].addr;
            chunks[i + wi - 1] = of_walk ? walked[wi - 1] : chunks[i - 1];
            *(of_walk ? &wi : &i) -= 1;
        }
        ScratchRelease(aside);
        /* where the two overlap (the walk is of now, events of a moment ago), the walk's */
        u32 w = 0;
        for (u32 i = 0; i < kept + got; i++) {
            if (w && chunks[i].addr < chunks[w - 1].addr + chunks[w - 1].size) {
                if (chunks[i].allocator == id && chunks[w - 1].allocator != id)
                    chunks[w - 1] = chunks[i];
                continue;
            }
            chunks[w++] = chunks[i];
        }
        *n = w;
    }
    return chunks;
}

/* ---- mappings ---- */

u32 Look_MappingRun(Mappings maps, u32 i, u64 *hi) {
    Mapping *mp = &maps.maps[i];
    u32 j = i + 1;
    *hi = mp->hi;
    if (mp->path.size && mp->path.str[0] != '[') {
        for (; j < maps.count; j++) {
            Mapping *q = &maps.maps[j];
            b32 none = !q->readable && !q->writable && !q->executable;
            if (!Str8Match(q->path, mp->path) &&
                !(none && !q->path.size && j + 1 < maps.count && Str8Match(maps.maps[j + 1].path, mp->path)))
                break;
            if (!none)
                *hi = q->hi;
        }
    }
    return j;
}

b32 Look_HoldsChunk(Chunk const *chunks, u32 n, u64 lo, u64 hi) {
    u32 a = SortedFrom(chunks, n, addr, lo);
    return a < n && chunks[a].addr < hi;
}

/* What is known of each mapping the map shows by itself (a run with no chunk in it, and some access):
 * a runtime's name for it; else, of an anonymous one, whether it is a thread's stack and who mapped it */
internal MappingSeen *mappings_seen(Watch *w, Look *look, Arena *arena) {
    Proc *p = w->proc;
    Mappings maps = look->maps;
    MappingSeen *seen = PushArray(arena, MappingSeen, maps.count + 1);
    u32 nmapped = 0, nsp = 0;
    Chunk *mapped = Model_Mapped(w->model, arena, &nmapped);
    u64 *sp = Proc_StackPointers(p, arena, &nsp);
    for (u32 i = 0; i < maps.count;) {
        Mapping *mp = &maps.maps[i];
        if (!mp->readable && !mp->writable && !mp->executable) {
            i++;
            continue;
        }
        u64 lo = mp->lo, hi;
        u32 j = Look_MappingRun(maps, i, &hi);
        MappingSeen *s = &seen[i];
        i = j;
        if (Look_HoldsChunk(look->chunks, look->count, lo, hi))
            continue;
        b32 named = b_false; /* by a helper: said in look->says, and nothing more is asked */
        for (u32 k = 0; k < look->says.region_count && !named; k++)
            named = lo >= look->says.regions[k].lo && lo < look->says.regions[k].hi;
        for (u32 id = 1; id < Alloc_Count() && !named && !s->runtime_name.size; id++) {
            Runtime const *rt = (w->runtimes >> id & 1) ? Runtime_Of(id) : 0;
            if (rt && rt->mapping)
                s->runtime_name = rt->mapping(p, mp, arena);
        }
        if (named || s->runtime_name.size || mp->path.size)
            continue;
        /* anonymous: who mapped it, if the program was seen doing it */
        for (u32 k = 0; k < nmapped; k++) {
            if (mapped[k].addr < lo || mapped[k].addr >= hi)
                continue;
            if (s->mmaps++)
                continue;
            s->mmap_site = site_of(w, maps, mapped[k].stack);
            s->mmap_lo = mapped[k].addr;
            s->mmap_hi = mapped[k].addr + mapped[k].size;
        }
        /* a thread's stack: a thread's stack pointer is in it (the main thread's is [stack]) */
        for (u32 k = 0; k < w->stacks_seen && !s->stack; k++)
            s->stack = w->stack_seen[2 * k] == lo && w->stack_seen[2 * k + 1] == hi;
        b32 known = s->stack;
        for (u32 k = 0; k < nsp && !s->stack; k++)
            s->stack = sp[k] >= lo && sp[k] < hi;
        /* known while its thread waits in a system call only: remembered, so it stays named so */
        if (s->stack && !known && w->stacks_seen < 256) {
            w->stack_seen[2 * w->stacks_seen] = lo;
            w->stack_seen[2 * w->stacks_seen + 1] = hi;
            w->stacks_seen++;
        }
    }
    return seen;
}

/* ---- a look ---- */

Look *Look_Take(Watch *w, b32 by_type) {
    Arena *arena = ArenaAlloc(GB(16));
    Look *look = PushStruct(arena, Look);
    look->arena = arena;
    look->refs = 1;
    look->serial = ++w->serial;
    look->model = w->model;
    Proc *p = w->proc;
    Model *m = w->model;
    /* It may be another program by now (exec): asked before anything is read of it, as what was learned of the
     * one before is dropped then, its chunks with it. Noticed later, it was this look's own that was lost */
    u32 execs = Proc_Execs(p);
    if (execs != w->execs) {
        w->execs = execs;
        /* (with the tap in it, it has said so in the ring, and what came after that is its own) */
        if (Proc_Tapped(p) != Tap_There || !Model_AnotherTold(m))
            Model_Forget(m);
        watch_undetect(w);
    }

    /* the chunks are put together in steps: what events said, what helpers found, what runtimes walked */
    Arena *list = look->chunk_arena = ArenaAlloc(GB(16));
    ModelStats stats;
    u32 n = 0;
    Chunk *chunks = Model_Snapshot(m, list, &n, &stats);
    Mappings maps = Proc_Maps(p, arena);
    watch_detect(w, arena);
    /* what the helpers said last: their chunks among the rest, their regions' names */
    {
        HelperSays all = { 0 };
        all.regions = PushArrayNoZero(arena, HelperRegion, 1);
        all.chunks = PushArrayNoZero(arena, HelperChunk, 1);
        all.stats = PushArrayNoZero(arena, String8, 1);
        u32 *by = PushArrayNoZero(arena, u32, 1);
        for (u32 id = 1; id < ArrayCount(w->helpers); id++) {
            if (!w->helpers[id])
                continue;
            HelperSays one = Helper_Says(w->helpers[id], arena);
            HelperRegion *rg = PushArrayNoZero(arena, HelperRegion, all.region_count + one.region_count + 1);
            MemCopy(rg, all.regions, all.region_count * sizeof(HelperRegion));
            MemCopy(rg + all.region_count, one.regions, one.region_count * sizeof(HelperRegion));
            all.regions = rg;
            all.region_count += one.region_count;
            HelperChunk *ch = PushArrayNoZero(arena, HelperChunk, all.chunk_count + one.chunk_count + 1);
            u32 *by2 = PushArrayNoZero(arena, u32, all.chunk_count + one.chunk_count + 1);
            MemCopy(ch, all.chunks, all.chunk_count * sizeof(HelperChunk));
            MemCopy(by2, by, all.chunk_count * sizeof(u32));
            for (u32 k = 0; k < one.chunk_count; k++) {
                ch[all.chunk_count + k] = one.chunks[k];
                by2[all.chunk_count + k] = id;
            }
            all.chunks = ch;
            by = by2;
            all.chunk_count += one.chunk_count;
            /* their stats, for the window's panel */
            String8 *st = PushArrayNoZero(arena, String8, all.stat_count + one.stat_count + 1);
            MemCopy(st, all.stats, all.stat_count * sizeof(String8));
            for (u32 k = 0; k < one.stat_count; k++)
                st[all.stat_count + k] = one.stats[k];
            all.stats = st;
            all.stat_count += one.stat_count;
        }
        look->says = all;
        look->said_by = by;
        if (all.chunk_count) {
            /* a chunk not on the map yet (one the events did not see): added, as found */
            chunks = list_sized(list, n + all.chunk_count);
            u32 k = n, none = Model_NoStack(m);
            for (u32 i = 0; i < all.chunk_count; i++) {
                HelperChunk *hc = &all.chunks[i];
                i64 at = Look_ChunkAt(chunks, n, hc->addr);
                if (at >= 0 || !hc->size)
                    continue;
                chunks[k++] = (Chunk){ hc->addr, hc->size, BORN_BEFORE, none, (u16)by[i], 0, 0 };
                stats.live_bytes += hc->size;
            }
            if (k > n) {
                Sort(chunks, k, sizeof(Chunk), chunk_addr_cmp, 0);
                n = k;
            }
        }
    }
    walked_in(w, look, maps, list, &n, &stats.live_bytes, by_type);
    chunks = look->chunks = list_sized(list, n + 1);
    look->count = n;
    look->stats = stats;
    if (stats.left_out)
        look->left_out = Str8F(arena,
                               "%.*s of its heap from before are left out: too big to be read whole, or malloc was "
                               "at work in it just then; what it allocates from now on is seen%s%.*s",
                               Str8Expand(Rt_SizeText(arena, stats.left_out)), look->left_out.size ? "; " : "",
                               Str8Expand(look->left_out));
    if (stats.lost)
        look->left_out = Str8F(arena, "events were lost: blocks that were freed may still stand here%s%.*s",
                               look->left_out.size ? "; " : "", Str8Expand(look->left_out));
    look->maps = maps;
    look->runtimes = w->runtimes;

    look->site = PushArrayNoZero(arena, u32, n + 1);
    for (u32 i = 0; i < n; i++) {
        /* (a stack's runtime is the one that is shown before all others) */
        Runtime const *rt = chunks[i].allocator ? Runtime_Of(chunks[i].allocator) : 0;
        look->site[i] =
            rt && rt->regions_first ? site_named(w, Str8Lit(SITE_STACKS)) : site_of(w, maps, chunks[i].stack);
    }
    look->seen = mappings_seen(w, look, arena);
    if (stats.brks)
        look->brk_site = site_of(w, maps, stats.brk_stack);
    /* the sites as they are now: a copy, since the Watch's own list moves when it grows */
    look->site_count = w->site_count;
    look->sites = PushArrayNoZero(arena, Site, w->site_count + 1);
    MemCopy(look->sites, w->sites, (usize)w->site_count * sizeof(Site));

    look->name = Str8Copy(arena, Proc_Name(p));
    look->pid = Proc_Pid(p);
    look->held = Proc_Held(p);
    look->alive = Proc_Alive(p);
    look->tap_trouble = Runtime_TapTrouble(p, arena).size > 0;
    return look;
}

b32 Look_IsPage(Look const *look, i64 chunk) {
    if (!look->pages || chunk < 0)
        return b_false;
    u32 allocator = look->chunks[chunk].allocator;
    Runtime const *rt = allocator ? Look_RuntimeOf(look, allocator) : 0;
    return rt && rt->walk_pages;
}

Look *Look_Keep(Look *look) {
    look->refs++;
    return look;
}

void Look_Release(Look *look) {
    if (look && !--look->refs) {
        Look *of = look->of;
        HeldBy_Release(look->held_by);
        Copies_Release(look->copies);
        if (look->chunk_arena)
            ArenaRelease(look->chunk_arena);
        ArenaRelease(look->arena);
        Look_Release(of);
    }
}

Runtime const *Look_RuntimeOf(Look const *look, u32 allocator) {
    if (allocator)
        return Runtime_Of(allocator);
    for (u32 id = 1; id < Alloc_Count(); id++) {
        if (!(look->runtimes >> id & 1))
            continue;
        Runtime const *rt = Runtime_Of(id);
        if (rt && rt->also_malloc)
            return rt;
    }
    return 0;
}

internal Runtime const *types_of(u64 runtimes, u32 *allocator) {
    for (u32 id = 1; id < Alloc_Count() && id < 64; id++) {
        Runtime const *rt = runtimes >> id & 1 ? Runtime_Of(id) : 0;
        if (rt && rt->types) {
            if (allocator)
                *allocator = id;
            return rt;
        }
    }
    return 0;
}

b32 Look_Walked(String8 site) {
    return Str8HasPrefix(site, Str8Lit(SITE_FOUND)) || Str8HasPrefix(site, Str8Lit(SITE_STACKS));
}

String8 Look_Unnamed(Proc *p, Mappings maps, Arena *arena, String8 module, u64 pc) {
    String8 path;
    u64 in_file;
    /* (by its function, as one with symbols: two calls in one function are one call site there, too. pc is where the call
     * returns to, which may be behind the function's end) */
    if (!Proc_FunctionStart(p, maps, pc - 1, &in_file) && !Proc_FileAddress(p, maps, pc, &path, &in_file)) {
        /* (no ELF file, as .NET's .dll with its code made before: how far into the file) */
        Mapping const *m = Maps_Find(maps, pc);
        in_file = m && Str8HasPrefix(m->path, Str8Lit("/")) ? pc - m->lo + m->offset : pc;
    }
    return Str8F(arena, "%.*s+%llx", Str8Expand(module), (unsigned long long)in_file);
}

Runtime const *Look_TypesOf(Look const *look, u32 *allocator) {
    return types_of(look->runtimes, allocator);
}

b32 Watch_SaysTypes(Watch *w) {
    ArenaTemp t = ScratchGet(0, 0);
    watch_search(w, t.arena);
    ScratchRelease(t);
    return types_of(w->runtimes, 0) != 0;
}

Runtime const *Runtime_Untyped(u64 runtimes) {
    for (u32 id = 1; id < Alloc_Count() && id < 64; id++) {
        Runtime const *rt = runtimes >> id & 1 ? Runtime_Of(id) : 0;
        if (rt && rt->language && !rt->types && !rt->regions_first) /* (a stack's frames are no language's) */
            return rt;
    }
    return 0;
}

b32 Watch_Untyped(Watch *w) {
    return Runtime_Untyped(w->runtimes) != 0;
}

ChunkRefs *Look_Refs(Look const *look, Proc *live, Arena *arena, u32 const *which, u32 first, u8 *const *bytes,
                     u32 const *got, u32 count) {
    ChunkRefs *refs = 0;
    u32 allocator = ~0u, *mine = 0;
    Runtime const *rt = 0;
    /* (a runtime's chunks at once; there are two at most, of its own and malloc's, and mostly none) */
    for (u32 done = 0; done < count;) {
        u32 n = 0;
        Runtime const *asked = 0;
        u32 from = done;
        done = count;
        for (u32 i = from; i < count; i++) {
            Chunk const *c = &look->chunks[which ? which[i] : first + i];
            if (c->allocator != allocator) {
                allocator = c->allocator;
                rt = Look_RuntimeOf(look, allocator);
            }
            if (!rt || !rt->refs || !got[i] || (refs && refs[i].bits))
                continue;
            if (asked && rt != asked) {
                done = Min(done, i); /* the next time round */
                continue;
            }
            if (!refs) {
                refs = PushArray(arena, ChunkRefs, count);
                mine = PushArrayNoZero(arena, u32, count);
            }
            asked = rt;
            u32 words = got[i] / 512 + 1;
            refs[i].bits = PushArrayNoZero(arena, u64, words);
            for (u32 k = 0; k < words; k++)
                refs[i].bits[k] = ~0ull;
            mine[n++] = i;
        }
        if (!n)
            break;
        Chunk *cs = PushArrayNoZero(arena, Chunk, n);
        u8 **bs = PushArrayNoZero(arena, u8 *, n);
        u32 *gs = PushArrayNoZero(arena, u32, n);
        ChunkRefs *out = PushArrayNoZero(arena, ChunkRefs, n);
        for (u32 k = 0; k < n; k++) {
            cs[k] = look->chunks[which ? which[mine[k]] : first + mine[k]];
            bs[k] = bytes[mine[k]];
            gs[k] = got[mine[k]];
            out[k] = refs[mine[k]];
        }
        asked->refs(live, cs, bs, gs, n, out);
        for (u32 k = 0; k < n; k++)
            refs[mine[k]] = out[k];
    }
    return refs;
}
