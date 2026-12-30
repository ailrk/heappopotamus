/*
 * The live chunks. Events come from the tap's ring, which a thread of the
 * model drains as they come, or from eBPF, whose thread hands them over
 * (Model_Feed). Either way the model keeps two tables: the chunks live now, by address, and the
 * stacks they were allocated from, each kept once. Whoever wants the
 * chunks takes a snapshot, a copy made under the lock; the work on it
 * (reading memory, building the map) is done outside it, so the ring is
 * drained all the while.
 *
 * Besides the chunks, the mappings the program made itself (mmap, not
 * through malloc), as a list: there are few, and an munmap can take away
 * part of one, or of several.
 */

#define _GNU_SOURCE
#include "arch.h"
#include "heap.h"
#include "heap_when.h"

#include <linux/futex.h>
#include <pthread.h>
#include <sched.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

/* The chunks one after another, in no order, and where each is by its address: open addressing, linear probing. (A slot is of
 * 8 bytes, not a chunk's 40: three to seven in ten are free) */
typedef struct {
    u32 hash; /* of its address */
    u32 at;   /* the chunk's place + 1; 0: free */
} ChunkSlot;
typedef struct {
    Arena *arena;  /* the chunks, nothing else */
    Chunk *chunks; /* = the arena's start */
    u32 count;
    Arena *slot_arena;
    ChunkSlot *slots;
    u64 cap; /* a power of two */
} ChunkTable;

typedef struct {
    Arena *arena;  /* the stacks, one after another: an array by id */
    Stack *stacks; /* = arena's start */
    u32 count;
    Arena *slot_arena;
    u32 *slots; /* id + 1 by hash; 0 free */
    u32 cap;
} StackTable;

struct Model {
    Arena *arena; /* the one it lives in */
    Proc *proc;
    TapRing *ring;
    pthread_t thread; /* draining the ring (when there is one) */
    b32 threaded;
    pthread_mutex_t lock; /* (model_lock) */
    u32 waiting;          /* so many want it: the reader lets them go first */
    b32 stop;
    u64 start_ns;                 /* when events started (no ring: given) */
    u64 lost_told;                /* events lost, in all, as last told (Model_Lost) */
    void (*up_to_now)(void *ctx); /* no ring: how whoever feeds it takes all the program has done (Model_FedBy) */
    void *fed_ctx;
    b32 (*ask)(void *ctx, TapAsk const *what, b32 freed_twice); /* no ring: which calls are to wait (Model_AskedBy) */
    void *ask_ctx;
    When *when; /* what the program is to be halted at; 0: nothing */
    WhenMet met;
    b32 halted;        /* it stands, by `met` */
    b32 passed;        /* the event that is taken is of a call that is over: no halt */
    u32 met_tid;       /* (no ring) in whose call it stands */
    i32 waits_tid;     /* the thread whose call the last of them is, if that waits */
    u64 halts;         /* so often */
    u64 halt_until_ms; /* then it goes on by itself */
    b32 halt_new;      /* and nobody was told so yet: */
    void (*on_halt)(void *ctx);
    void *halt_ctx;
    u64 to_free; /* the block whose free it stands in: that is done when it goes on; 0: none */
    ChunkTable chunks;
    StackTable stacks;
    Arena *mapped_arena; /* the program's own mappings, one after another: addr, size, born, stack */
    Chunk *mapped;
    u32 mapped_count;
    u64 over;   /* bit i: allocator i only passes on what another gives out (Allocator.over) */
    u32 others; /* how many times the ring said that the program is another now */
    ModelStats stats;
};

internal u64 hash_u64(u64 x) {
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdull;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ull;
    x ^= x >> 33;
    return x;
}

/* ---- its lock ---- */

internal u64 now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64)ts.tv_sec * 1000 + (u64)ts.tv_nsec / 1000000;
}

internal void model_lock(Model *m) {
    __atomic_fetch_add(&m->waiting, 1, __ATOMIC_RELAXED);
    pthread_mutex_lock(&m->lock);
    __atomic_fetch_sub(&m->waiting, 1, __ATOMIC_RELAXED);
}

internal void model_unlock(Model *m) {
    pthread_mutex_unlock(&m->lock);
}

/* The reader's way in. A program that allocates without a pause keeps it so busy that it would have the lock again before anybody
 * who waits for it has woken */
internal void model_lock_last(Model *m) {
    u64 end = 0;
    while (__atomic_load_n(&m->waiting, __ATOMIC_RELAXED)) {
        u64 now = now_ms();
        end = end ? end : now + 10; /* (no longer: whoever waits may itself have been stopped) */
        if (now >= end)
            break;
        sched_yield();
    }
    pthread_mutex_lock(&m->lock);
}

/* ---- chunks by address ---- */

internal void chunks_slots(ChunkTable *t, u64 cap) {
    t->slot_arena = ArenaAlloc(GB(64));
    t->cap = cap;
    t->slots = PushArray(t->slot_arena, ChunkSlot, cap);
}

internal void chunks_init(ChunkTable *t, u64 cap) {
    t->arena = ArenaAlloc(GB(64));
    t->chunks = (Chunk *)(void *)t->arena->base;
    t->count = 0;
    chunks_slots(t, cap);
}

internal void chunks_release(ChunkTable *t) {
    ArenaRelease(t->arena);
    ArenaRelease(t->slot_arena);
}

/* its slot, or the free one where it would be */
internal u64 chunks_slot(ChunkTable const *t, u64 addr) {
    u32 hash = (u32)hash_u64(addr);
    u64 mask = t->cap - 1, i = hash & mask;
    while (t->slots[i].at && (t->slots[i].hash != hash || t->chunks[t->slots[i].at - 1].addr != addr))
        i = (i + 1) & mask;
    return i;
}

/* 0: there is none at that address */
internal Chunk *chunks_at(ChunkTable const *t, u64 addr) {
    u32 at = t->slots[chunks_slot(t, addr)].at;
    return at ? &t->chunks[at - 1] : 0;
}

internal void chunks_grow(ChunkTable *t) {
    ChunkTable old = *t;
    chunks_slots(t, old.cap * 2);
    u64 mask = t->cap - 1;
    for (u64 k = 0; k < old.cap; k++) {
        if (!old.slots[k].at)
            continue;
        u64 i = old.slots[k].hash & mask;
        while (t->slots[i].at)
            i = (i + 1) & mask;
        t->slots[i] = old.slots[k];
    }
    ArenaRelease(old.slot_arena);
}

/* in, or in place of the one at its address */
internal void chunks_put(ChunkTable *t, Chunk c) {
    /* (seven slots in ten filled before it is doubled: a look-up passes two or three at most times) */
    if ((t->count + 1ull) * 10 > t->cap * 7)
        chunks_grow(t);
    u64 i = chunks_slot(t, c.addr);
    if (!t->slots[i].at) {
        PushArrayNoZero(t->arena, Chunk, 1);
        t->slots[i] = (ChunkSlot){ (u32)hash_u64(c.addr), ++t->count };
    }
    t->chunks[t->slots[i].at - 1] = c;
}

/* the chunk taken out (size 0 if it was not there); later slots of its run shift back, and the last chunk comes in its place */
internal Chunk chunks_take(ChunkTable *t, u64 addr) {
    u64 hole = chunks_slot(t, addr);
    u32 at = t->slots[hole].at;
    if (!at)
        return (Chunk){ 0 };
    Chunk was = t->chunks[at - 1];
    if (at != t->count) {
        t->slots[chunks_slot(t, t->chunks[t->count - 1].addr)].at = at;
        t->chunks[at - 1] = t->chunks[t->count - 1];
    }
    u64 mask = t->cap - 1;
    for (u64 i = (hole + 1) & mask; t->slots[i].at; i = (i + 1) & mask) {
        u64 home = t->slots[i].hash & mask;
        /* it may move back to the hole if its home is not between the hole and it */
        b32 stays = hole <= i ? (hole < home && home <= i) : (hole < home || home <= i);
        if (!stays) {
            t->slots[hole] = t->slots[i];
            hole = i;
        }
    }
    t->slots[hole] = (ChunkSlot){ 0 };
    ArenaPopTo(t->arena, (usize)--t->count * sizeof(Chunk));
    return was;
}

internal void chunks_forget(ChunkTable *t) {
    MemZero(t->slots, t->cap * sizeof(ChunkSlot));
    t->count = 0;
    ArenaClear(t->arena);
}

/* ---- stacks, each kept once ---- */

internal u64 stack_hash(Stack const *s) {
    u64 h = s->nframes + (s->cut ? 0x100 : 0);
    for (u32 i = 0; i < s->nframes; i++)
        h = hash_u64(h ^ s->frames[i]);
    return h;
}

internal b32 stack_same(Stack const *a, Stack const *b) {
    return a->nframes == b->nframes && a->cut == b->cut && MemMatch(a->frames, b->frames, a->nframes * sizeof(u64));
}

internal void stacks_rehash(StackTable *t, u32 cap) {
    if (t->slot_arena)
        ArenaRelease(t->slot_arena);
    t->slot_arena = ArenaAlloc(GB(4));
    t->cap = cap;
    t->slots = PushArray(t->slot_arena, u32, cap);
    for (u32 id = 0; id < t->count; id++) {
        u32 mask = cap - 1;
        u32 i = (u32)stack_hash(&t->stacks[id]) & mask;
        while (t->slots[i])
            i = (i + 1) & mask;
        t->slots[i] = id + 1;
    }
}

internal u32 stacks_id(StackTable *t, Stack const *s) {
    if ((t->count + 1) * 2 > t->cap)
        stacks_rehash(t, t->cap ? t->cap * 2 : 1024);
    u32 mask = t->cap - 1;
    u32 i = (u32)stack_hash(s) & mask;
    for (; t->slots[i]; i = (i + 1) & mask)
        if (stack_same(&t->stacks[t->slots[i] - 1], s))
            return t->slots[i] - 1;
    Stack *kept = PushStruct(t->arena, Stack);
    *kept = *s;
    t->slots[i] = ++t->count;
    return t->count - 1;
}

/* ---- the thread ---- */

/* [addr, addr + len) no longer mapped: each mapping in it gone, those across its edges cut */
internal void mapped_cut(Model *m, u64 addr, u64 len) {
    u64 end = addr + len;
    for (u32 i = 0; i < m->mapped_count;) {
        Chunk *c = &m->mapped[i];
        u64 lo = c->addr, hi = c->addr + c->size;
        if (hi <= addr || lo >= end) {
            i++;
            continue;
        }
        if (lo < addr && hi > end) {
            /* a hole in the middle: the part after it, a mapping of its own */
            Chunk after = *c;
            after.addr = end;
            after.size = hi - end;
            c->size = addr - lo;
            *PushArrayNoZero(m->mapped_arena, Chunk, 1) = after;
            m->mapped_count++;
            i++;
        } else if (lo < addr) {
            c->size = addr - lo;
            i++;
        } else if (hi > end) {
            c->addr = end;
            c->size = hi - end;
            i++;
        } else {
            *c = m->mapped[--m->mapped_count];
            ArenaPopTo(m->mapped_arena, ArenaPos(m->mapped_arena) - sizeof(Chunk));
        }
    }
}

/* (the lock is held, and the event isn't given back to the tap yet: whoever made it waits there) */
internal void model_halt(Model *m, WhenMet const *met) {
    TapRing *r = m->ring;
    if (m->halted) /* (one thread was told before; this one stands at its next call) */
        return;
    m->halted = m->halt_new = b_true;
    m->halt_until_ms = now_ms() + HALT_FOR_MS;
    m->met = *met;
    m->met.nth = ++m->halts;
    if (!r) {
        m->met_tid = (u32)m->waits_tid;
        return;
    }
    __atomic_store_n(&r->halt_tid, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&r->halt_at, r->tail + 1, __ATOMIC_RELAXED);
    __atomic_store_n(&r->halt, 1, __ATOMIC_RELEASE);
}

/* which calls wait from now on (the lock is held). In a ring `kinds` is 0 while the rest is written */
internal b32 model_ask(Model *m, TapAsk const *ask, b32 freed_twice) {
    TapRing *r = m->ring;
    if (!r)
        return m->ask && m->ask(m->ask_ctx, ask, freed_twice);
    __atomic_store_n(&r->ask.kinds, 0, __ATOMIC_SEQ_CST);
    MemCopy((u8 *)&r->ask + sizeof(ask->kinds), (u8 *)ask + sizeof(ask->kinds), sizeof(*ask) - sizeof(ask->kinds));
    __atomic_store_n(&r->ask.kinds, ask->kinds, __ATOMIC_SEQ_CST);
    return b_true;
}

/* (the lock is held) Another program runs in its place: its functions lie elsewhere, and its blocks. What was asked for the one before
 * says nothing here */
internal void model_unasked(Model *m) {
    if (m->when)
        model_ask(m, &(TapAsk){ 0 }, b_false);
    When_Release(m->when);
    m->when = 0;
    m->to_free = 0;
}

/* (the lock is held) */
internal void model_forget(Model *m) {
    chunks_forget(&m->chunks);
    ArenaPopTo(m->mapped_arena, ArenaPos(m->mapped_arena) - m->mapped_count * sizeof(Chunk));
    m->mapped_count = 0;
    m->stats.live = 0;
    m->stats.live_bytes = 0;
    m->stats.left_out = 0;
    m->stats.lost = 0;
    m->stats.brks = 0;
    m->stats.brk_stack = 0;
    m->stats.brk_at = 0;
    m->stats.version++;
}

internal void model_freed(Model *m, u64 addr) {
    ModelStats *st = &m->stats;
    Chunk was = chunks_take(&m->chunks, addr);
    st->frees++;
    if (was.addr) {
        st->live--;
        st->live_bytes -= was.size;
    } else {
        st->unknown_frees++;
    }
}

internal void model_take(Model *m, TapEvent *e) {
    ModelStats *st = &m->stats;
    u32 kind = TAP_KIND(e->kind);
    if (kind == Tap_Nothing)
        return;
    if (kind == Tap_Another) {
        model_forget(m);
        m->others++;
        model_unasked(m);
        return;
    }
    st->events++;
    WhenCall call = !m->passed ? Call_Stands : e->kind & TAP_WAITS ? Call_GaveUp : Call_Over;
    if (kind == Tap_Map || kind == Tap_Unmap || kind == Tap_Brk) {
        Stack s = { 0 };
        s.nframes = Min(e->nframes, (u32)TAP_FRAMES);
        s.cut = e->cut != 0;
        MemCopy(s.frames, e->frames, s.nframes * sizeof(u64));
        u64 start = m->ring ? m->ring->start_ns : m->start_ns;
        u64 len = AlignUpPow2(e->size, Arch_PageSize()); /* the kernel maps whole pages */
        if (kind == Tap_Brk) {
            st->brks++;
            st->brk_stack = stacks_id(&m->stacks, &s);
            st->brk_at = e->addr;
        } else if (kind == Tap_Unmap) {
            mapped_cut(m, e->addr, len);
        } else {
            mapped_cut(m, e->addr, len); /* MAP_FIXED over what was there */
            Chunk c = { e->addr,
                        len,
                        e->time_ns > start ? e->time_ns - start : 0,
                        stacks_id(&m->stacks, &s),
                        (u16)TAP_ALLOCATOR(e->kind),
                        0,
                        0 };
            *PushArrayNoZero(m->mapped_arena, Chunk, 1) = c;
            m->mapped_count++;
        }
        return;
    }
    /* An allocator over another: the one below reports the same chunk, given out before it returns and back after it is called.
     * That one's word is taken, as for a program whose upper one isn't watched */
    u32 by = TAP_ALLOCATOR(e->kind);
    if ((kind == Tap_Alloc || kind == Tap_Free) && by < 64 && m->over >> by & 1) {
        Chunk const *there = chunks_at(&m->chunks, e->addr);
        if (there && there->allocator != by && (kind == Tap_Free || there->size >= e->size))
            return;
    }
    if (kind == Tap_Alloc) {
        Stack s = { 0 };
        s.nframes = Min(e->nframes, (u32)TAP_FRAMES);
        s.cut = e->cut != 0;
        MemCopy(s.frames, e->frames, s.nframes * sizeof(u64));
        Chunk c = { 0 };
        c.addr = e->addr;
        c.size = e->size;
        u64 start = m->ring ? m->ring->start_ns : m->start_ns;
        c.born_ns = e->time_ns > start ? e->time_ns - start : 0;
        c.stack = stacks_id(&m->stacks, &s);
        c.allocator = TAP_ALLOCATOR(e->kind);
        Chunk was = chunks_take(&m->chunks, c.addr);
        if (was.addr) {
            st->live--;
            st->live_bytes -= was.size;
        }
        chunks_put(&m->chunks, c);
        WhenMet met;
        if (m->when && When_Alloc(m->when, c.addr, c.size, call, &s, &met))
            model_halt(m, &met);
        st->allocs++;
        st->live++;
        st->live_bytes += c.size;
    } else if (kind == Tap_Free) {
        Chunk const *there = m->when ? chunks_at(&m->chunks, e->addr) : 0;
        if (m->when) {
            WhenMet met;
            Stack here = { .nframes = Min(e->nframes, (u32)TAP_FRAMES), .cut = e->cut != 0 };
            MemCopy(here.frames, e->frames, here.nframes * sizeof(u64));
            Stack const *made = there ? &m->stacks.stacks[there->stack] : 0;
            if (When_Free(m->when, e->addr, call, &here, made, there ? there->size : 0, &met) && !m->halted) {
                model_halt(m, &met);
                m->to_free = there ? e->addr : 0;
            }
            if (m->to_free && m->to_free == e->addr)
                return;
        }
        model_freed(m, e->addr);
    }
}

/* Nothing to be taken: for a millisecond. While calls wait for our word (TapAsk) they wake us, and for a moment after the
 * last event it isn't even slept */
internal void nap(TapRing *r, u64 tail, u64 *idle) {
    struct timespec ts = { 0, 1000000 };
    if (!__atomic_load_n(&r->ask.kinds, __ATOMIC_RELAXED)) {
        nanosleep(&ts, 0);
        return;
    }
    if (++*idle < 400) {
        sched_yield();
        return;
    }
    __atomic_store_n(&r->asleep, 1, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&r->ev[tail & (r->cap - 1)].seq, __ATOMIC_SEQ_CST) != tail + 1)
        syscall(SYS_futex, &r->asleep, FUTEX_WAIT, 1, &ts, 0, 0);
    __atomic_store_n(&r->asleep, 0, __ATOMIC_RELAXED);
}

#define TAIL_STRIDE 256 /* (few beside what the ring holds) */

internal void *model_main(void *arg) {
    Model *m = (Model *)arg;
    TapRing *r = m->ring;
    u64 idle = 0;
    while (!__atomic_load_n(&m->stop, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&r->beat_ms, now_ms(), __ATOMIC_RELAXED);
        u32 taken = 0;
        model_lock_last(m);
        u64 tail = r->tail;
        while (taken < 8192) {
            TapEvent *e = &r->ev[tail & (r->cap - 1)];
            if (__atomic_load_n(&e->seq, __ATOMIC_ACQUIRE) != tail + 1)
                break;
            m->passed = !(e->kind & TAP_WAITS); /* (made just before it was asked for, say) */
            /* (every thread asks for `tail` in every call: it is moved in strides, but is exact for an event that waits) */
            if (!m->passed)
                __atomic_store_n(&r->tail, tail, __ATOMIC_RELEASE);
            model_take(m, e);
            tail++;
            taken++;
            if (!m->passed || taken % TAIL_STRIDE == 0)
                __atomic_store_n(&r->tail, tail, __ATOMIC_RELEASE);
        }
        __atomic_store_n(&r->tail, tail, __ATOMIC_RELEASE);
        if (taken)
            m->stats.version++;
        m->stats.waits = __atomic_load_n(&r->waits, __ATOMIC_RELAXED);
        void (*on_halt)(void *) = m->halt_new ? m->on_halt : 0;
        void *halt_ctx = m->halt_ctx;
        b32 over = m->halted && now_ms() > m->halt_until_ms;
        m->halt_new = b_false;
        model_unlock(m);
        if (on_halt) {
            __atomic_store_n(&r->beat_ms, now_ms(), __ATOMIC_RELAXED);
            on_halt(halt_ctx);
        }
        if (over)
            Model_GoOn(m, 0);
        if (taken)
            idle = 0;
        else
            nap(r, tail, &idle);
    }
    return 0;
}

internal Model *model_make(void) {
    Arena *a = ArenaAlloc(MB(1));
    Model *m = PushStruct(a, Model);
    m->arena = a;
    pthread_mutex_init(&m->lock, 0);
    chunks_init(&m->chunks, 1 << 16);
    m->stacks.arena = ArenaAlloc(GB(16));
    m->stacks.stacks = (Stack *)ArenaPush(m->stacks.arena, 0);
    m->mapped_arena = ArenaAlloc(GB(4));
    m->mapped = (Chunk *)ArenaPush(m->mapped_arena, 0);
    return m;
}

Model *Model_Start(Proc *p) {
    Model *m = model_make();
    m->proc = p;
    m->ring = Proc_Ring(p);
    m->threaded = b_true;
    pthread_create(&m->thread, 0, model_main, m);
    return m;
}

Model *Model_Make(u64 start_ns) {
    Model *m = model_make();
    m->start_ns = start_ns;
    for (u32 id = 1; id < Alloc_Count() && id < 64; id++)
        m->over |= (u64)(Alloc_Get(id)->over != 0) << id;
    return m;
}

void Model_Feed(Model *m, TapEvent const *events, u32 count, i32 last_waits) {
    if (!count)
        return;
    model_lock(m);
    for (u32 i = 0; i < count; i++) {
        m->passed = !last_waits || i + 1 < count;
        m->waits_tid = last_waits;
        model_take(m, (TapEvent *)&events[i]);
    }
    m->stats.version++;
    void (*on_halt)(void *) = m->halt_new ? m->on_halt : 0;
    void *halt_ctx = m->halt_ctx;
    m->halt_new = b_false;
    model_unlock(m);
    if (on_halt)
        on_halt(halt_ctx);
}

u32 Model_NoStack(Model *m) {
    model_lock(m);
    Stack none = { 0 };
    u32 id = stacks_id(&m->stacks, &none);
    model_unlock(m);
    return id;
}

u32 Model_Seed(Model *m, Chunk const *chunks, u32 count, u64 left_out) {
    model_lock(m);
    m->stats.left_out = left_out;
    Stack none = { 0 };
    u32 stack = stacks_id(&m->stacks, &none);
    u32 added = 0;
    for (u32 i = 0; i < count; i++) {
        if (chunks_at(&m->chunks, chunks[i].addr))
            continue; /* seen allocated since the events started: what the event says is better */
        Chunk c = chunks[i];
        c.born_ns = BORN_BEFORE;
        c.stack = stack;
        chunks_put(&m->chunks, c);
        m->stats.live++;
        m->stats.live_bytes += c.size;
        added++;
    }
    if (added || left_out)
        m->stats.version++;
    model_unlock(m);
    return added;
}

void Model_Lost(Model *m, u64 lost) {
    model_lock(m);
    if (lost != m->lost_told) { /* (less than before: it is counted anew) */
        m->stats.lost += lost > m->lost_told ? lost - m->lost_told : lost;
        m->lost_told = lost;
        m->stats.version++;
    }
    model_unlock(m);
}

void Model_Gap(Model *m) {
    model_lock(m);
    if (m->when)
        When_Forget(m->when);
    model_unlock(m);
}

b32 Model_HaltWhen(Model *m, WhenCond const *conds, u32 count) {
    if (!Model_CanHalt(m))
        return b_false;
    When *w = count ? When_Make(conds, count) : 0, *was;
    TapAsk ask = { 0 };
    model_lock(m);
    /* (first the tap, then what lives: what comes between waits for the lock with the reader) */
    b32 can = model_ask(m, &ask, b_false), twice = b_false;
    if (w) {
        for (u32 i = 0; i < m->chunks.count; i++)
            When_There(w, &m->stacks.stacks[m->chunks.chunks[i].stack], m->chunks.chunks[i].size);
        /* (freed since it was looked at: who has its address now isn't the one) */
        for (u32 i = 0; i < Min(count, (u32)WHEN_MOST); i++) {
            Chunk const *there = conds[i].born_ns ? chunks_at(&m->chunks, conds[i].addr) : 0;
            if (conds[i].kind == When_Freed && conds[i].born_ns && (!there || there->born_ns != conds[i].born_ns))
                When_Miss(w, i);
        }
        twice = When_Asks(w, &ask);
    }
    was = m->when;
    if (w && was)
        When_Remembers(w, was);
    m->when = w;
    can = can && (!w || model_ask(m, &ask, twice));
    model_unlock(m);
    When_Release(was);
    return can;
}

b32 Model_CanHalt(Model *m) {
    return (m->ring && m->threaded) || m->ask;
}

b32 Model_Missed(Model *m, WhenMet *met) {
    model_lock(m);
    b32 missed = m->when && When_Missed(m->when, met);
    model_unlock(m);
    return missed;
}

void Model_AskedBy(Model *m, b32 (*ask)(void *ctx, TapAsk const *what, b32 freed_twice), void *ctx) {
    model_lock(m);
    m->ask = ask;
    m->ask_ctx = ctx;
    model_unlock(m);
}

b32 Model_Halted(Model *m, WhenMet *met, u32 *tid) {
    model_lock(m);
    b32 halted = m->halted;
    if (halted && met)
        *met = m->met;
    if (tid)
        *tid = !halted ? 0 : m->ring ? __atomic_load_n(&m->ring->halt_tid, __ATOMIC_ACQUIRE) : m->met_tid;
    model_unlock(m);
    return halted;
}

void Model_OnHalt(Model *m, void (*told)(void *ctx), void *ctx) {
    model_lock(m);
    m->on_halt = told;
    m->halt_ctx = ctx;
    model_unlock(m);
}

void Model_HaltFor(Model *m, u64 ms) {
    model_lock(m);
    m->halt_until_ms = now_ms() + ms;
    model_unlock(m);
}

void Model_GoOn(Model *m, u64 nth) {
    model_lock(m);
    if (m->halted && (!nth || nth == m->met.nth)) {
        m->halted = b_false;
        if (m->to_free) {
            model_freed(m, m->to_free);
            m->to_free = 0;
            m->stats.version++;
        }
        if (m->ring)
            __atomic_store_n(&m->ring->halt, 0, __ATOMIC_RELEASE);
    }
    model_unlock(m);
}

u64 Model_WhenLive(Model *m, u32 cond) {
    model_lock(m);
    u64 live = m->when ? When_Live(m->when, cond) : 0;
    model_unlock(m);
    return live;
}

u64 Model_WhenUnsure(Model *m, u32 cond) {
    model_lock(m);
    u64 unsure = m->when ? When_Unsure(m->when, cond) : 0;
    model_unlock(m);
    return unsure;
}

void Model_Stop(Model *m) {
    if (!m)
        return;
    if (m->ring && m->threaded) { /* (nobody is to wait for a word that doesn't come) */
        Model_HaltWhen(m, 0, 0);
        Model_GoOn(m, 0);
    }
    __atomic_store_n(&m->stop, b_true, __ATOMIC_RELEASE);
    if (m->threaded)
        pthread_join(m->thread, 0);
    chunks_release(&m->chunks);
    ArenaRelease(m->stacks.arena);
    ArenaRelease(m->mapped_arena);
    if (m->stacks.slot_arena)
        ArenaRelease(m->stacks.slot_arena);
    pthread_mutex_destroy(&m->lock);
    ArenaRelease(m->arena); /* m itself: last */
}

/* by address: a radix sort, 16 bits at a time (addresses are 48 bits), as fast as reading them a few times */
internal void chunks_sort(Arena *arena, Chunk *c, u32 n) {
    ArenaTemp t = ScratchGet(&arena, 1);
    Chunk *tmp = PushArrayNoZero(t.arena, Chunk, n + 1);
    u32 *count = PushArrayNoZero(t.arena, u32, 1 << 16);
    Chunk *from = c, *to = tmp;
    for (u32 shift = 0; shift < 48; shift += 16) {
        MemZero(count, sizeof(u32) << 16);
        for (u32 i = 0; i < n; i++)
            count[(from[i].addr >> shift) & 0xffff]++;
        u32 at = 0;
        for (u32 k = 0; k < (1u << 16); k++) {
            u32 here = count[k];
            count[k] = at;
            at += here;
        }
        for (u32 i = 0; i < n; i++)
            to[count[(from[i].addr >> shift) & 0xffff]++] = from[i];
        Chunk *swap = from;
        from = to;
        to = swap;
    }
    if (from != c)
        MemCopy(c, from, (usize)n * sizeof(Chunk));
    ScratchRelease(t);
}

void Model_Forget(Model *m) {
    model_lock(m);
    model_forget(m);
    model_unasked(m);
    model_unlock(m);
}

b32 Model_AnotherTold(Model *m) {
    TapRing *r = m->ring;
    u32 others = r && m->threaded ? __atomic_load_n(&r->others, __ATOMIC_ACQUIRE) : 0;
    b32 told = b_false;
    for (u32 i = 0; others && !told && i < 500; i++) {
        model_lock(m);
        told = m->others >= others;
        model_unlock(m);
        struct timespec ts = { 0, 1000000 }; /* a millisecond: the thread that reads the ring is at it */
        if (!told)
            nanosleep(&ts, 0);
    }
    return told;
}

b32 Model_Settle(Model *m) {
    TapRing *r = m->ring;
    for (u32 i = 0; r && m->threaded && i < 500; i++) {
        model_lock(m);
        u64 tail = r->tail;
        b32 more = __atomic_load_n(&r->ev[tail & (r->cap - 1)].seq, __ATOMIC_ACQUIRE) == tail + 1;
        b32 all = tail == __atomic_load_n(&r->head, __ATOMIC_ACQUIRE);
        model_unlock(m);
        if (!more)
            return all;
        struct timespec ts = { 0, 1000000 }; /* a millisecond: the thread that reads the ring is at it */
        nanosleep(&ts, 0);
    }
    return !(r && m->threaded);
}

void Model_FedBy(Model *m, void (*up_to_now)(void *ctx), void *ctx) {
    m->up_to_now = up_to_now;
    m->fed_ctx = ctx;
}

void Model_CatchUp(Model *m) {
    if (m->up_to_now)
        m->up_to_now(m->fed_ctx);
    TapRing *r = m->ring;
    u64 made = r && m->threaded ? __atomic_load_n(&r->head, __ATOMIC_ACQUIRE) : 0;
    for (u32 i = 0; made && i < 100; i++) {
        model_lock(m);
        b32 taken = r->tail >= made;
        model_unlock(m);
        if (taken)
            return;
        struct timespec ts = { 0, 200000 };
        nanosleep(&ts, 0);
    }
}

Chunk Model_At(Model *m, u64 addr) {
    model_lock(m);
    Chunk const *there = chunks_at(&m->chunks, addr);
    Chunk c = there ? *there : (Chunk){ 0 };
    model_unlock(m);
    return c;
}

/* (one that was there before the events is known by walking the heap, and maybe not to them) */
internal b32 is_still(Chunk now, Chunk const *c) {
    return now.size ? now.born_ns == c->born_ns && now.size == c->size : c->born_ns == BORN_BEFORE;
}

b32 Model_Lives(Model *m, Chunk const *c) {
    return is_still(Model_At(m, c->addr), c);
}

void Model_Gone(Model *m, Chunk const *chunks, u32 count, u8 *gone) {
    enum {
        BATCH = 4096 /* (who takes the events in has to come in between) */
    };
    for (u32 done = 0; done < count; done += BATCH) {
        model_lock(m);
        for (u32 i = done; i < Min(done + BATCH, count); i++) {
            Chunk const *now = chunks_at(&m->chunks, chunks[i].addr);
            gone[i] = !is_still(now ? *now : (Chunk){ 0 }, &chunks[i]);
        }
        model_unlock(m);
    }
}

Chunk *Model_Snapshot(Model *m, Arena *arena, u32 *count, ModelStats *stats) {
    model_lock(m);
    u32 n = m->chunks.count;
    Chunk *out = PushArrayNoZero(arena, Chunk, n + 1);
    MemCopy(out, m->chunks.chunks, (usize)n * sizeof(Chunk));
    if (stats)
        *stats = m->stats;
    model_unlock(m);
    chunks_sort(arena, out, n);
    *count = n;
    return out;
}

internal int mapped_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = ((Chunk const *)a)->addr, y = ((Chunk const *)b)->addr;
    return x < y ? -1 : x > y;
}

Chunk *Model_Mapped(Model *m, Arena *arena, u32 *count) {
    model_lock(m);
    u32 n = m->mapped_count;
    Chunk *out = PushArrayNoZero(arena, Chunk, n + 1);
    MemCopy(out, m->mapped, (usize)n * sizeof(Chunk));
    model_unlock(m);
    Sort(out, n, sizeof(Chunk), mapped_cmp, 0);
    *count = n;
    return out;
}

b32 Stack_IsWhole(Stack const *stack) {
    return !stack->cut && stack->nframes < TAP_FRAMES;
}

Stack Model_Stack(Model *m, u32 id) {
    model_lock(m);
    Stack s = id < m->stacks.count ? m->stacks.stacks[id] : (Stack){ 0 };
    model_unlock(m);
    return s;
}

ModelStats Model_Stats(Model *m) {
    model_lock(m);
    ModelStats s = m->stats;
    model_unlock(m);
    return s;
}
