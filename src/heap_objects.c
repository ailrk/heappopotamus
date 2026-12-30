/*
 * heap_objects.c: the objects of the types that the reader is near, each with a place in its type's box.
 *
 * An object keeps its place and its id for as long as it is known (heap_same.c), wherever a collector moves it. The place of one that is
 * gone stays empty for a look, so that it is seen to be gone; then a new one may have it.
 */
#include "heap_objects.h"

#include "heap_map.h"

#define NO_BOX ~0ull /* the serial of a box whose object has it in another thousand by now */

#define REST 10 /* read again after so many times what the last reading took */

internal int serial_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = *(u64 const *)a, y = *(u64 const *)b;
    return x < y ? -1 : x > y;
}

internal OpenType *open_type(OpenTypes *open, String8 key, u32 group, u64 build) {
    u64 hash = Str8Hash(key);
    OpenType *oldest = 0;
    for (u32 i = 0; i < OPEN_TYPES; i++) {
        OpenType *it = &open->types[i];
        if (it->keep && it->key_hash == hash && it->group == group && Str8Match(it->key, key)) {
            it->used = build;
            return it;
        }
        if (it->used != build && (!oldest || it->used < oldest->used))
            oldest = it;
    }
    if (!oldest)
        return 0; /* (all are of this very build) */
    if (!oldest->keep) {
        oldest->keep = ArenaAlloc(MB(1));
        oldest->in[0] = ArenaAlloc(GB(1));
        oldest->in[1] = ArenaAlloc(GB(1));
    }
    OpenType fresh = { .key_hash = hash, .group = group, .used = build, .keep = oldest->keep };
    fresh.in[0] = oldest->in[0], fresh.in[1] = oldest->in[1];
    ArenaClear(fresh.keep);
    fresh.key = Str8Copy(fresh.keep, key);
    *oldest = fresh;
    return oldest;
}

/* room for more than there are, so that the next ones move nothing */
internal u32 slots_for(u32 count) {
    return Max(count + count / 4, 4u);
}

/* a place for each that has none: one that is free, and was in the look before */
internal void places_give(Arena *arena, OpenType *of, ObjectBox *boxes, u32 count, ObjectBox const *was,
                          u32 was_count) {
    if (count > of->slots) {
        /* (more than there is room for: all are laid anew, in the order they have) */
        of->slots = slots_for(count);
        for (u32 i = 0; i < count; i++)
            boxes[i].slot = i;
        return;
    }
    u8 *taken = PushArray(arena, u8, of->slots + 1);
    for (u32 i = 0; i < count; i++)
        if (boxes[i].slot != ~0u)
            taken[boxes[i].slot] = 1;
    for (u32 i = 0; i < was_count; i++)
        taken[was[i].slot] |= 2;
    u32 at = 0;
    for (u32 way = 0, i = 0; way < 2; way++) /* (then those that were left just now, too) */
        for (at = 0; at < of->slots; at++) {
            if (taken[at] & (way ? 1 : 3))
                continue;
            while (i < count && boxes[i].slot != ~0u)
                i++;
            if (i == count)
                return;
            boxes[i].slot = at;
            taken[at] |= 1;
        }
}

/* What stands on an object's box: itself in a few words, as its language says it; where that is only its type's name, its first fields */
internal String8 box_says(Arena *arena, HeapObject const *of) {
    enum {
        LETTERS = 60,
        FIELDS = 4
    };
    if (Str8FindByte(of->says, ' ') != STR8_NOT_FOUND || !of->field_count)
        return Str8Copy(arena, Str8PrefixUtf8(of->says, LETTERS));
    ArenaTemp t = ScratchGet(&arena, 1);
    String8 all = Str8(0, 0);
    for (u32 i = 0, shown = 0; i < of->field_count && shown < FIELDS && all.size < LETTERS; i++) {
        ObjectField const *f = &of->fields[i];
        if (!f->says.size || !f->name.size || f->name.str[0] == '(' || f->name.str[0] == '_')
            continue; /* (that it points to something says nothing of it; in brackets are the runtime's own places) */
        all = Str8F(t.arena, "%.*s%s%.*s %.*s", Str8Expand(all), shown++ ? ", " : "", Str8Expand(f->name),
                    Str8Expand(Str8PrefixUtf8(f->says, 24)));
    }
    String8 out = Str8Copy(arena, Str8PrefixUtf8(all.size ? all : of->says, LETTERS));
    ScratchRelease(t);
    return out;
}

/* One that the reader is with isn't where it was: is it still alive? (By the rules for one that is asked for by itself: never another) */
internal void box_leaves(WithBox *with, OpenType const *of, ObjectBox const *box, TypeSource const *from, u64 look) {
    ArenaTemp t = ScratchGet(0, 0);
    HeapObject now = { 0 };
    if (from->value_at && Source_ValueAt(from, t.arena, of->key, box->addr, box->mark, box->when, &now)) {
        u64 block = Source_Block(from, &now);
        if (Objects_Still(of, box, &now, block) == Same_Known) {
            with->left = b_true;
            with->placed = b_false;
            with->addr = now.addr, with->mark = now.mark, with->when = now.when, with->block = block, with->look = look;
        }
    }
    ScratchRelease(t);
}

/* The one that left, if this is it: of this very look, or in the same block as then. After a collection by its mark, which only it had
 * when it was asked for at this look */
internal WithBox *box_comes(OpenTypes *open, OpenType const *of, HeapObject const *it, u64 block, u64 look) {
    for (u32 way = 0; way < ArrayCount(open->with); way++) {
        WithBox *with = &open->with[way];
        if (!with->is || !with->left || with->key_hash != of->key_hash)
            continue;
        if (with->when == it->when
                ? with->addr == it->addr && with->block == block && (with->look == look || block > SAME_BEFORE)
                : with->look == look && with->mark && with->mark == it->mark)
            return with;
    }
    return 0;
}

/* it is here from now on, and nowhere else */
internal void box_came(OpenTypes *open, OpenType const *to, u64 serial) {
    for (u32 i = 0; i < OPEN_TYPES; i++) {
        OpenType *of = &open->types[i];
        for (u32 k = 0; k < of->count && of->keep && of != to; k++)
            if (of->boxes[k].serial == serial)
                of->boxes[k].serial = NO_BOX;
    }
    for (u32 way = 0; way < ArrayCount(open->with); way++)
        if (open->with[way].is && open->with[way].serial == serial) {
            open->with[way].left = b_false;
            open->with[way].group = to->group;
        }
}

internal void objects_take(OpenTypes *open, OpenType *of, TypeSource const *from, HeapObject const *objects,
                           u64 const *blocks, u32 count, u64 at) {
    Arena *arena = of->in[of->cur ^ 1];
    ArenaTemp t = ScratchGet(&arena, 1);
    ArenaClear(arena);
    ObjectBox *boxes = PushArray(arena, ObjectBox, count + 1);
    SameLook look = Same_Look(arena, objects, blocks, count);
    /* (a thousand of many are other ones after a collection: which of them went where isn't asked) */
    b32 again = of->answered && (!of->group || !look.when || look.when == of->look.when);
    SameSaid said = { 0 };
    if (again)
        said = Same_Tell(t.arena, &of->look, &look, &of->learnt);
    for (u32 way = 0; way < ArrayCount(open->with); way++)
        for (u32 i = 0; i < of->count && open->with[way].is; i++)
            if (of->boxes[i].serial == open->with[way].serial && (!again || said.left[i]))
                box_leaves(&open->with[way], of, &of->boxes[i], from, at);
    u64 *quiet = PushArrayNoZero(arena, u64, (usize)of->count + count + ArrayCount(open->with) + 1);
    u32 quiets = 0;
    of->unsure = again ? said.unsure : 0;
    for (u32 i = 0; i < count; i++) {
        ObjectBox *box = &boxes[i];
        ObjectBox const *was = again && said.was[i] >= 0 ? &of->boxes[said.was[i]] : 0;
        if (was && was->serial == NO_BOX)
            was = 0;
        *box = (ObjectBox){ .serial = was ? was->serial : open->next++,
                            .addr = objects[i].addr,
                            .mark = objects[i].mark,
                            .when = objects[i].when,
                            .said = was ? was->said : of->group,
                            .size = objects[i].size,
                            .slot = was ? was->slot : ~0u,
                            .perhaps = was && (was->perhaps || said.how[i] == Same_Perhaps),
                            .says = box_says(arena, &objects[i]) };
        WithBox const *with = box_comes(open, of, &objects[i], blocks[i], at);
        if (with && with->serial != box->serial) {
            quiet[quiets++] = box->serial; /* (the box it had here is this one: no other is gone) */
            box->serial = with->serial;
            box->said = with->said;
            box->perhaps = b_false;
        }
        if (with)
            box_came(open, of, box->serial);
        if (!again || said.how[i] == Same_Unsure)
            quiet[quiets++] = box->serial;
    }
    for (u32 i = 0; i < of->count; i++)
        if (!again || said.left[i] == 2)
            quiet[quiets++] = of->boxes[i].serial;
    Sort(quiet, quiets, sizeof(u64), serial_cmp, 0);
    places_give(t.arena, of, boxes, count, of->boxes, of->count);
    of->boxes = boxes;
    of->count = count;
    of->look = look;
    of->quiet = quiet;
    of->quiet_count = quiets;
    of->cur ^= 1;
    of->answered = b_true;
    ScratchRelease(t);
}

OpenType *Objects_Of(OpenTypes *open, TypeSource const *from, String8 key, u32 group, u64 count, u64 look, u64 build) {
    OpenType *of = open_type(open, key, group, build);
    if (!of)
        return 0;
    u64 now = Map_Clock();
    if (!from || of->serial == look + 1 || (of->answered && now - of->asked_ms < of->cost_ms * REST))
        return of->answered ? of : 0;
    ArenaTemp t = ScratchGet(0, 0);
    u32 most = group ? OPEN_GROUP : SAME_MOST;
    HeapObject *objects = PushArray(t.arena, HeapObject, most);
    u32 got = Source_Values(from, t.arena, key, group ? (u64)(group - 1) * OPEN_GROUP : 0, most, objects);
    of->serial = look + 1;
    of->asked_ms = Map_Clock();
    of->cost_ms = of->asked_ms - now;
    u64 *blocks = PushArray(t.arena, u64, got + 1);
    for (u32 i = 0; i < got; i++)
        blocks[i] = Source_Block(from, &objects[i]);
    if (got || !count) /* (none, though it has some: they couldn't be read just now, and those of before stay) */
        objects_take(open, of, from, objects, blocks, got, look);
    ScratchRelease(t);
    return of->answered ? of : 0;
}

b32 Objects_Moved(ObjectBox const *box) {
    return box->serial == NO_BOX;
}

b32 Objects_Quiet(OpenType const *of, u64 serial) {
    u32 lo = SortedFromKeys(of->quiet, of->quiet_count, serial);
    return lo < of->quiet_count && of->quiet[lo] == serial;
}

String8 Objects_Id(Arena *arena, OpenType const *of, ObjectBox const *box) {
    return Str8F(arena, "box/%llx.%x/%.*s", (unsigned long long)box->serial, box->said, Str8Expand(of->key));
}

String8 Objects_KeyOf(String8 id, u64 *serial, u32 *group) {
    String8 rest = Str8Skip(id, 4);
    usize slash = Str8HasPrefix(id, Str8Lit("box/")) ? Str8FindByte(rest, '/') : STR8_NOT_FOUND;
    if (slash == STR8_NOT_FOUND)
        return Str8(0, 0);
    String8 numbers = Str8Prefix(rest, slash);
    *serial = Str8ToU64(Str8Eat(&numbers, '.'), 16);
    *group = (u32)Str8ToU64(numbers, 16);
    return Str8Skip(rest, slash + 1);
}

/* the type, or the thousand of it, that has this box */
internal OpenType const *open_with(OpenTypes const *open, String8 key, u64 serial, ObjectBox const **out) {
    for (u32 i = 0; i < OPEN_TYPES && key.size && serial != NO_BOX; i++) {
        OpenType const *of = &open->types[i];
        for (u32 k = 0; of->keep && of->answered && k < of->count && Str8Match(of->key, key); k++)
            if (of->boxes[k].serial == serial) {
                *out = &of->boxes[k];
                return of;
            }
    }
    return 0;
}

void Objects_With(OpenTypes *open, u32 way, String8 key, u64 serial, u32 group) {
    WithBox *with = &open->with[way];
    u64 hash = Str8Hash(key);
    if (key.size && with->is && with->key_hash == hash && with->serial == serial)
        return;
    ObjectBox const *box = 0;
    OpenType const *of = open_with(open, key, serial, &box);
    *with = (WithBox){ .is = key.size > 0,
                       .key_hash = hash,
                       .serial = serial,
                       .said = box ? box->said : group,
                       .group = of ? of->group : group };
}

void Objects_Leave(OpenTypes *open, u32 way, TypeSource const *from, String8 key, u64 look) {
    WithBox *with = &open->with[way];
    if (with->is && with->left) {
        /* (a collection moved it again before it was found, or its thousand couldn't be read) */
        ArenaTemp t = ScratchGet(0, 0);
        HeapObject now = { 0 };
        with->left = from->value_at && Source_ValueAt(from, t.arena, key, with->addr, with->mark, with->when, &now) &&
                     (now.when || (with->block > SAME_BEFORE && Source_Block(from, &now) == with->block));
        with->placed = b_false;
        with->addr = now.addr, with->mark = now.mark, with->when = now.when, with->look = look;
        ScratchRelease(t);
        return;
    }
    for (u32 i = 0; i < OPEN_TYPES && with->is; i++) {
        OpenType const *of = &open->types[i];
        for (u32 k = 0; of->keep && of->answered && of->key_hash == with->key_hash && k < of->count; k++)
            if (of->boxes[k].serial == with->serial)
                box_leaves(with, of, &of->boxes[k], from, look);
    }
}

/* the type, or the thousand of it, that a box's id is of; 0: it doesn't show its objects now */
internal OpenType const *open_of(OpenTypes const *open, String8 id, u64 *serial) {
    u32 group = 0;
    String8 key = Objects_KeyOf(id, serial, &group);
    ObjectBox const *box = 0;
    OpenType const *has = open_with(open, key, *serial, &box);
    if (has)
        return has;
    for (u32 way = 0; way < ArrayCount(open->with); way++)
        if (open->with[way].is && open->with[way].serial == *serial)
            group = open->with[way].group;
    for (u32 i = 0; i < OPEN_TYPES && key.size; i++) {
        OpenType const *of = &open->types[i];
        if (of->keep && of->answered && of->group == group && Str8Match(of->key, key))
            return of;
    }
    return 0;
}

b32 Objects_Open(OpenTypes const *open, String8 id) {
    u64 serial;
    return open_of(open, id, &serial) != 0;
}

ObjectBox const *Objects_Find(OpenTypes const *open, String8 id, OpenType const **in) {
    u64 serial = 0;
    OpenType const *of = open_of(open, id, &serial);
    for (u32 k = 0; of && k < of->count; k++)
        if (of->boxes[k].serial == serial) {
            *in = of;
            return &of->boxes[k];
        }
    return 0;
}

ObjectBox const *Objects_At(OpenType const *of, u64 addr, u64 mark, u64 when) {
    ObjectBox const *marked = 0;
    u32 same = 0;
    for (u32 i = 0; i < of->count; i++) {
        ObjectBox const *box = &of->boxes[i];
        if (box->when == when && box->addr == addr)
            return box;
        if (box->when == when || !when || !box->when || !mark || box->mark != mark)
            continue;
        marked = box;
        same++;
    }
    return same == 1 && !of->group ? marked : 0; /* (of a thousand only: another may have it, too) */
}

SameHow Objects_Still(OpenType const *of, ObjectBox const *box, HeapObject const *now, u64 block) {
    if (box->when || now->when) /* (one that may be moved is asked for by its mark) */
        return Same_Known;
    ArenaTemp t = ScratchGet(0, 0);
    SameLook one = Same_Look(t.arena, now, &block, 1);
    SameHow still = Same_Still(t.arena, &of->look, &of->learnt, (u32)(box - of->boxes), &one);
    ScratchRelease(t);
    return still == Same_Known && box->perhaps ? Same_Perhaps : still;
}

void Objects_Release(OpenTypes *open) {
    for (u32 i = 0; i < OPEN_TYPES; i++)
        if (open->types[i].keep) {
            ArenaRelease(open->types[i].keep);
            ArenaRelease(open->types[i].in[0]);
            ArenaRelease(open->types[i].in[1]);
        }
    MemZero(open, sizeof(*open));
}
