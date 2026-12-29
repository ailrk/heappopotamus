/*
 * heap_chosen.c: the lines of the object that is chosen on the map by type. What it leads to is in its fields, and known at once. Who holds
 * it is found by going through all of the heap; so that is asked for by itself, when nobody waits for an answer.
 */
#include "heap_chosen.h"

#include "heap_map.h"

#define HOLDERS 60 /* so many are drawn at most, as stand beside its bytes */

#define REST 10 /* asked again after so many times what it took */

internal void end_add(LineEnds *to, Arena *arena, LineEnd const *one) {
    if (!one->key.size)
        return; /* (a stack, a variable: they have no box) */
    for (u32 i = 0; i < to->count; i++)
        if (to->ends[i].addr == one->addr && Str8Match(to->ends[i].key, one->key)) {
            to->ends[i].times++;
            return;
        }
    LineEnd *new = &to->ends[to->count++];
    *new = *one;
    new->times = 1;
    new->key = Str8Copy(arena, one->key);
}

void Chosen_None(Chosen *c) {
    c->hash = c->look = c->held_look = 0;
    c->out.count = c->held.count = 0;
    c->fresh = b_false;
}

b32 Chosen_Read(Chosen *c, TypeSource const *from, u64 hash, LineEnd const *of, u64 look) {
    Ms begun = Map_Clock();
    if (c->hash == hash && (c->look == look + 1 || begun - c->read_ms < c->read_cost_ms * REST))
        return b_true;
    if (c->hash != hash)
        Chosen_None(c);
    for (u32 i = 0; i < 2 && !c->in[i]; i++)
        c->in[i] = ArenaAlloc(MB(16));
    ArenaTemp t = ScratchGet(0, 0);
    HeapObject it;
    b32 there = from->value_at && Source_ValueAt(from, t.arena, of->key, of->addr, of->mark, of->when, &it) && it.addr;
    if (there) {
        Arena *arena = c->in[0];
        /* (which thousand one is in stays known, as long as it stands where it was) */
        LineEnds was = { PushArray(t.arena, LineEnd, c->out.count + 1), c->out.count };
        for (u32 i = 0; i < was.count; i++) {
            was.ends[i] = c->out.ends[i];
            was.ends[i].key = Str8Copy(t.arena, was.ends[i].key);
        }
        ArenaClear(arena);
        c->hash = hash;
        c->look = look + 1;
        c->it = (LineEnd){ it.addr, it.mark, it.when, it.place, Str8Copy(arena, of->key), 0, 1 };
        c->out = (LineEnds){ PushArray(arena, LineEnd, it.field_count + 1), 0 };
        for (u32 i = 0; i < it.field_count; i++) {
            ObjectField const *f = &it.fields[i];
            if (f->to)
                end_add(&c->out, arena, &(LineEnd){ f->to, f->to_mark, it.when, f->to_place, f->to_key, 0, 1 });
        }
        for (u32 i = 0; i < c->out.count; i++)
            for (u32 q = 0; q < was.count; q++) {
                LineEnd *to = &c->out.ends[i];
                if (was.ends[q].addr == to->addr && was.ends[q].when == to->when && Str8Match(was.ends[q].key, to->key))
                    to->group = was.ends[q].group;
            }
    }
    ScratchRelease(t);
    c->read_ms = Map_Clock();
    c->read_cost_ms = c->read_ms - begun;
    return there;
}

b32 Chosen_Waits(Chosen const *c, u64 look) {
    return c->hash && c->look && c->held_look != look + 1 &&
           (!c->held_look || Map_Clock() - c->asked_ms >= c->cost_ms * REST);
}

void Chosen_AskHeld(Chosen *c, TypeSource const *from, u64 look) {
    ArenaTemp t = ScratchGet(0, 0);
    HeapObject *holders = PushArray(t.arena, HeapObject, HOLDERS), still;
    ObjectField *by = PushArray(t.arena, ObjectField, HOLDERS);
    Ms begun = Map_Clock();
    u32 found = Source_HeldBy(from, t.arena, c->it.addr, HOLDERS, holders, by);
    /* (a collection meanwhile: then these hold what is at that address now) */
    b32 same = Source_ValueAt(from, t.arena, c->it.key, c->it.addr, c->it.mark, c->it.when, &still) &&
               still.addr == c->it.addr && still.when == c->it.when;
    c->asked_ms = Map_Clock();
    c->cost_ms = c->asked_ms - begun;
    c->held_look = look + 1;
    if (same) {
        Arena *arena = c->in[1];
        ArenaClear(arena);
        c->held = (LineEnds){ PushArray(arena, LineEnd, HOLDERS), 0 };
        for (u32 i = 0; i < Min(found, (u32)HOLDERS); i++) {
            HeapObject const *h = &holders[i];
            end_add(&c->held, arena, &(LineEnd){ h->addr, h->mark, h->when, h->place, h->key, 0, 1 });
        }
        c->fresh = b_true;
    }
    ScratchRelease(t);
}

void Chosen_Release(Chosen *c) {
    for (u32 i = 0; i < 2; i++)
        if (c->in[i])
            ArenaRelease(c->in[i]);
    MemZero(c, sizeof(*c));
}
