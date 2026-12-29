/*
 * heap_same.c: which object is which, from one look to the next (heap_same.h).
 *
 * A wrong answer is worse than none: somebody follows a box and looks at another object. So one is known again
 *  1. where it stood, if no collection came between;
 *  2. by a value that tells: of a column nearly all of whose values are one object's own in both looks. It has to be the only one with
 *     that value, before and now; two such values that lead to different ones are no answer, and more than half of what else both
 *     say has to be the same.
 * Where nothing is ever moved, one stays where it is, but its place may have been given to another since. If the block it lies in is known
 * by its birth, that decides, and in an array the place: `particles[7]` is that one, whatever stands in it. Else it is the same one if most
 * of the values that tell are the same (one is not enough: what a list begins with now leads to the same next one as what it began with
 * before); one at a place where there was none is new.
 * A value that is another in nearly all of them, as a particle's position, speaks neither for it nor against it. If nothing else speaks
 * against it, it may be that one: it keeps its box, and it is said that nobody knows. But one that says what another said before was moved
 * up in its array, and isn't the one that stood there.
 * An address never tells: malloc gives the one that comes the buffer, too, of the one that went.
 * What says exactly the same as one before takes its place: which of them it is nobody can know, nor see.
 * One with a value that nobody had is new, and one whose value nobody has any more is gone; but not where the two say the same but for
 * that: then it may be one whose value was changed, and nobody can say.
 * Unless that field has never changed yet, seen on many that are known by something else: then it is fixed.
 * It can still be wrong: where one goes and another comes that has its number by chance.
 */
#include "heap_same.h"

#define TELLING 95  /* of a hundred values of a column, so many are one object's own: then it tells who is who */
#define FIXED   100 /* a field that so many kept, and none changed, is fixed */
#define FOUND   25  /* of a hundred, so many were found again by it: then one that it doesn't know may be new */

typedef struct {
    u64 hash;
    u32 at;
} SameValue;

internal int value_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    SameValue const *x = a, *y = b;
    return x->hash != y->hash ? (x->hash < y->hash ? -1 : 1) : x->at < y->at ? -1 : x->at > y->at;
}

internal b32 says_nothing(String8 says) {
    return !says.size || Str8Match(says, Str8Lit("null")) || Str8Match(says, Str8Lit("None")) ||
           Str8Match(says, Str8Lit("Nothing")) || Str8Match(says, Str8Lit("nil")) ||
           Str8Match(says, Str8Lit("undefined"));
}

/* is an address in it, `0x5555555592a0`, outside a text? */
internal b32 says_address(String8 says) {
    b32 quoted = b_false;
    for (usize i = 0; i < says.size; i++) {
        if (says.str[i] == '\\' && quoted) {
            i++;
        } else if (says.str[i] == '"') {
            quoted = !quoted;
        } else if (!quoted && says.str[i] == '0' && i + 1 < says.size && says.str[i + 1] == 'x') {
            usize end = i + 2;
            while (end < says.size && Str8IsHex(Str8(says.str + end, 1)))
                end++;
            if (end - i - 2 >= 6)
                return b_true;
            i = end - 1;
        }
    }
    return b_false;
}

internal u64 field_said(ObjectField const *f) {
    if (f->kind == Type_Thunk || Str8Match(f->says, Str8Lit("?")) || says_address(f->says))
        return 0;
    if (!f->says.size &&
        f->to_key.size) /* (that it holds one of such a type is something, though it is seldom one's own) */
        return Str8Hash(f->to_key) | 2;
    if (says_nothing(f->says))
        return 1;
    return (Str8Hash(f->says) ^ f->full * 0x9e3779b97f4a7c15ull) | 2;
}

SameLook Same_Look(Arena *arena, HeapObject const *objects, u64 const *blocks, u32 count) {
    SameLook look = { .count = count, .when = count ? objects[0].when : 0 };
    for (u32 i = 0; i < count; i++)
        look.columns = Max(look.columns, objects[i].field_count);
    look.columns++;
    look.addr = PushArrayNoZero(arena, u64, count + 1);
    look.block = PushArray(arena, u64, count + 1);
    look.said = PushArray(arena, u64, (usize)count * look.columns + 1);
    for (u32 i = 0; i < count; i++) {
        HeapObject const *of = &objects[i];
        u64 *said = &look.said[(usize)i * look.columns], all = 0;
        b32 any = b_false;
        for (u32 f = 0; f < of->field_count; f++) {
            said[f] = field_said(&of->fields[f]);
            any = any || said[f] > 1;
            all = (all ^ said[f] ^ all >> 29) * 0xff51afd7ed558ccdull;
        }
        if (!of->field_count && !says_nothing(of->says) &&
            !says_address(of->says)) /* (a text, a number: it has no fields, it is one) */
            all = Str8Hash(of->says) ^ of->full * 0x9e3779b97f4a7c15ull, any = b_true;
        said[look.columns - 1] = any ? all | 2 : 0;
        look.addr[i] = of->addr;
        look.block[i] = blocks ? blocks[i] : 0;
    }
    return look;
}

/* a column's values by size, those that say something; own: so many are one object's alone */
internal SameValue *column_of(Arena *arena, SameLook const *look, u32 column, u32 *count, u32 *own) {
    SameValue *v = PushArrayNoZero(arena, SameValue, look->count + 1);
    u32 n = 0;
    for (u32 i = 0; i < look->count; i++) {
        u64 said = look->said[(usize)i * look->columns + column];
        if (said > 1)
            v[n++] = (SameValue){ said, i };
    }
    Sort(v, n, sizeof(*v), value_cmp, 0);
    *own = 0;
    for (u32 i = 0; i < n; i++)
        *own += (!i || v[i - 1].hash != v[i].hash) && (i + 1 == n || v[i + 1].hash != v[i].hash);
    *count = n;
    return v;
}

/* more than half of what both say, field by field, is the same */
internal b32 mostly_same(SameLook const *before, SameLook const *now, u32 x, u32 y) {
    u64 const *a = &before->said[(usize)x * before->columns], *b = &now->said[(usize)y * now->columns];
    u32 both = 0, same = 0;
    for (u32 f = 0; f + 1 < before->columns; f++)
        if (a[f] && b[f]) {
            both++;
            same += a[f] == b[f];
        }
    return !both ? a[before->columns - 1] == b[now->columns - 1] : same * 2 > both;
}

/* what one says but for a column, and but for all together */
internal u64 but_for(SameLook const *look, u32 at, u32 column) {
    u64 const *said = &look->said[(usize)at * look->columns];
    u64 all = 0;
    for (u32 f = 0; f + 1 < look->columns; f++)
        all = f == column ? all : (all ^ said[f] ^ all >> 29) * 0xff51afd7ed558ccdull + f;
    return all;
}

/* Those that a column finds in one look only: marked as new, or gone, but for a pair that says the same else */
internal void only_here(Arena *arena, SameLook const *before, SameLook const *now, u32 column, u32 const *a, u32 n,
                        u32 const *b, u32 m, u8 *lost, u8 *fresh) {
    SameValue *x = PushArrayNoZero(arena, SameValue, n + 1), *y = PushArrayNoZero(arena, SameValue, m + 1);
    for (u32 i = 0; i < n; i++)
        x[i] = (SameValue){ but_for(before, a[i], column), a[i] };
    for (u32 i = 0; i < m; i++)
        y[i] = (SameValue){ but_for(now, b[i], column), b[i] };
    Sort(x, n, sizeof(*x), value_cmp, 0);
    Sort(y, m, sizeof(*y), value_cmp, 0);
    for (u32 i = 0, j = 0; i < n || j < m;) {
        u64 h = i < n && (j == m || x[i].hash <= y[j].hash) ? x[i].hash : y[j].hash;
        u32 i0 = i, j0 = j;
        while (i < n && x[i].hash == h)
            i++;
        while (j < m && y[j].hash == h)
            j++;
        for (u32 k = i0; j == j0 && k < i; k++)
            lost[x[k].at] = 1;
        for (u32 k = j0; i == i0 && k < j; k++)
            fresh[y[k].at] = 1;
    }
}

enum {
    NOBODY = -1,
    SEVERAL = -2 /* two values that lead to different ones */
};

internal void lead(i32 *to, i32 whom) {
    *to = *to == NOBODY || *to == whom ? whom : SEVERAL;
}

/* the one at the same place before, of each now, and of each before the one now; NOBODY: there is none */
internal void by_place(Arena *arena, SameLook const *before, SameLook const *now, i32 *was, i32 *to) {
    SameValue *at = PushArrayNoZero(arena, SameValue, before->count + 1);
    for (u32 i = 0; i < before->count; i++)
        at[i] = (SameValue){ before->addr[i], i }, to[i] = NOBODY;
    Sort(at, before->count, sizeof(*at), value_cmp, 0);
    for (u32 i = 0; i < now->count; i++) {
        u32 k = SortedFrom(at, before->count, hash, now->addr[i]);
        was[i] = k < before->count && at[k].hash == now->addr[i] ? (i32)at[k].at : NOBODY;
        if (was[i] != NOBODY)
            to[was[i]] = (i32)i;
    }
}

/* what speaks for one's being the one that stood there, by the values that tell */
typedef struct {
    u32 same, other;
    u32 changing; /* another value, in a column where nearly all have another: neither for it nor against it */
    u32 moved;    /* of those, so many that another said before */
    b32 fixed;    /* another value where no value ever was another */
} Speaks;

internal void speaks_of(Speaks *sp, SameLearnt const *learnt, u32 column, u64 a, u64 b, b32 elsewhere) {
    u32 is = column < SAME_FIELDS ? learnt->is[column] : Column_Stays;
    if (a == b) {
        sp->same++;
    } else if (is == Column_Stays) {
        sp->other++;
        sp->fixed = sp->fixed || (column < SAME_FIELDS && learnt->kept[column] >= FIXED && !learnt->changed[column]);
    } else {
        sp->changing++;
        sp->moved += elsewhere;
    }
}

/* lay, lies: the blocks then and now; all: they say just the same */
internal SameHow how_of(Speaks const *sp, u64 lay, u64 lies, b32 all) {
    if (lies > SAME_BEFORE && lay == lies)
        return Same_Known;
    b32 another = lay && lies && lay != lies;
    /* (nothing is as it was, and most of it is what another said: all were moved up in their array) */
    b32 moved_up = !sp->same && sp->moved * 2 > sp->changing;
    if (!another && !sp->fixed && sp->same > sp->other + sp->changing)
        return Same_Known;
    if (!sp->other && all)
        return Same_Alike;
    if (sp->fixed ||
        (another && sp->same <= sp->other + sp->changing)) /* (one that realloc left where it was says what it said) */
        return Same_New;
    return another || sp->other || moved_up ? Same_Unsure : Same_Perhaps;
}

SameHow Same_Still(Arena *arena, SameLook const *look, SameLearnt const *learnt, u32 at, SameLook const *one) {
    u64 const *before = &look->said[(usize)at * look->columns], *now = one->said;
    /* (a look has as many columns as the one with the most fields: this one may have fewer) */
    u32 last = Min(look->columns, one->columns) - 1;
    Speaks sp = { 0 };
    for (u32 c = 0; c < last; c++) {
        if (before[c] < 2 || now[c] < 2)
            continue;
        ArenaTemp t = ArenaTempBegin(arena);
        u32 n, own;
        SameValue *v = column_of(arena, look, c, &n, &own);
        if ((u64)own * 100 >= (u64)n * TELLING) {
            u32 k = SortedFrom(v, n, hash, now[c]);
            speaks_of(&sp, learnt, c, before[c], now[c], k < n && v[k].hash == now[c]);
        }
        ArenaTempEnd(t);
    }
    SameHow how = how_of(&sp, look->block[at], one->block[0], before[look->columns - 1] == now[one->columns - 1]);
    return how == Same_Alike ? Same_Known : how;
}

/* Where nothing moves */
internal void tell_unmoved(Arena *arena, SameLook const *before, SameLook const *now, SameLearnt *learnt, SameSaid *out,
                           i32 *to) {
    enum {
        NEARLY_ALL = 80 /* of a hundred */
    };
    by_place(arena, before, now, out->was, to);
    /* which columns tell who is who, in both looks: those of before, by value; and which of them change all the time */
    u32 last = now->columns - 1, columns = before->columns == now->columns ? last : 0;
    SameValue **tells = PushArray(arena, SameValue *, columns + 1);
    u32 *many = PushArray(arena, u32, columns + 1);
    for (u32 c = 0; c < columns; c++) {
        u32 n, m, own_n, own_m, both = 0, changed = 0;
        SameValue *v = column_of(arena, before, c, &n, &own_n);
        column_of(arena, now, c, &m, &own_m);
        if (!n || !m || (u64)own_n * 100 < (u64)n * TELLING || (u64)own_m * 100 < (u64)m * TELLING)
            continue;
        tells[c] = v, many[c] = n;
        for (u32 i = 0; i < now->count; i++) {
            u64 a = out->was[i] == NOBODY ? 0 : before->said[(usize)out->was[i] * before->columns + c],
                b = now->said[(usize)i * now->columns + c];
            both += a > 1 && b > 1;
            changed += a > 1 && b > 1 && a != b;
        }
        if (changed && c < SAME_FIELDS)
            learnt->is[c] = (u64)changed * 100 >= (u64)both * NEARLY_ALL ? Column_Changes : Column_Stays;
    }
    for (u32 i = 0; i < now->count; i++) {
        i32 w = out->was[i];
        if (w == NOBODY) {
            out->how[i] = Same_New;
            continue;
        }
        u64 const *says = &now->said[(usize)i * now->columns], *said = &before->said[(usize)w * before->columns];
        Speaks sp = { 0 };
        for (u32 c = 0; c < columns; c++) {
            if (said[c] < 2 || says[c] < 2 || !tells[c])
                continue;
            u32 k = SortedFrom(tells[c], many[c], hash, says[c]);
            speaks_of(&sp, learnt, c, said[c], says[c], k < many[c] && tells[c][k].hash == says[c]);
        }
        u64 lay = before->block[w], lies = now->block[i];
        out->how[i] = (u8)how_of(&sp, lay, lies, said[before->columns - 1] == says[last]);
        b32 known = out->how[i] == Same_Known && (sp.same > 1 || (lies > SAME_BEFORE && lay == lies));
        for (u32 c = 0; c < columns && c < SAME_FIELDS && known; c++)
            if (said[c] && says[c])
                *(said[c] == says[c] ? &learnt->kept[c] : &learnt->changed[c]) += 1;
    }
    for (u32 i = 0; i < now->count; i++) {
        i32 w = out->was[i];
        out->unsure += out->how[i] == Same_Unsure || out->how[i] == Same_Perhaps;
        if (w != NOBODY && (out->how[i] == Same_New || out->how[i] == Same_Unsure)) {
            out->left[w] = out->how[i] == Same_New ? 1 : 2;
            out->was[i] = NOBODY;
        }
    }
    for (u32 i = 0; i < before->count; i++)
        if (to[i] == NOBODY)
            out->left[i] = 1;
}

SameSaid Same_Tell(Arena *arena, SameLook const *before, SameLook const *now, SameLearnt *learnt) {
    SameSaid out = { .was = PushArrayNoZero(arena, i32, now->count + 1),
                     .how = PushArray(arena, u8, now->count + 1),
                     .left = PushArray(arena, u8, before->count + 1) };
    ArenaTemp t = ScratchGet(&arena, 1);
    i32 *to = PushArrayNoZero(t.arena, i32, before->count + 1); /* of each before: which now */
    /* a value of its own that tells, and that nobody has in the other look: it is new, or gone */
    u8 *fresh = PushArray(t.arena, u8, now->count + 1), *lost = PushArray(t.arena, u8, before->count + 1);
    for (u32 i = 0; i < now->count; i++)
        out.was[i] = NOBODY;
    for (u32 i = 0; i < before->count; i++)
        to[i] = NOBODY;

    u32 *led =
        PushArray(t.arena, u32, now->count + 1); /* by which columns, a bit each; the last bit: by all together */
    if (learnt->columns != now->columns)
        *learnt = (SameLearnt){ .columns = now->columns };

    b32 still = before->when && before->when == now->when; /* no collection between: each is where it was */
    if (!before->when && !now->when) {
        tell_unmoved(t.arena, before, now, learnt, &out, to);
        ScratchRelease(t);
        return out;
    }
    if (still) {
        by_place(t.arena, before, now, out.was, to);
    } else if (before->columns == now->columns) {
        for (u32 c = 0; c < now->columns; c++) {
            u32 n, m, own_n, own_m, found = 0;
            SameValue *a = column_of(t.arena, before, c, &n, &own_n), *b = column_of(t.arena, now, c, &m, &own_m);
            if (!n || !m || (u64)own_n * 100 < (u64)n * TELLING || (u64)own_m * 100 < (u64)m * TELLING)
                continue;
            u32 *gone = PushArrayNoZero(t.arena, u32, n + 1), *come = PushArrayNoZero(t.arena, u32, m + 1);
            u32 gone_n = 0, come_n = 0;
            for (u32 i = 0, j = 0; i < n || j < m;) {
                u64 h = i < n && (j == m || a[i].hash <= b[j].hash) ? a[i].hash : b[j].hash;
                u32 i0 = i, j0 = j;
                while (i < n && a[i].hash == h)
                    i++;
                while (j < m && b[j].hash == h)
                    j++;
                if (i - i0 == 1 && j - j0 == 1) {
                    found++;
                    lead(&to[a[i0].at], (i32)b[j0].at);
                    lead(&out.was[b[j0].at], (i32)a[i0].at);
                    led[b[j0].at] |= c < SAME_FIELDS ? 1u << c : 0;
                }
                for (u32 k = i0; j == j0 && k < i; k++)
                    gone[gone_n++] = a[k].at;
                for (u32 k = j0; i == i0 && k < j; k++)
                    come[come_n++] = b[k].at;
            }
            /* (Not by a column that is written all the time: it finds few. Nor where one hasn't that value computed yet: it may be that
             * one. Nor by all they say together, where a single change makes another of it) */
            if ((u64)found * 100 >= (u64)Min(n, m) * FOUND && n == before->count && m == now->count &&
                (c + 1 < now->columns || now->columns == 1)) {
                if (c < SAME_FIELDS && learnt->kept[c] >= FIXED && !learnt->changed[c]) {
                    for (u32 i = 0; i < gone_n; i++)
                        lost[gone[i]] = 1;
                    for (u32 i = 0; i < come_n; i++)
                        fresh[come[i]] = 1;
                } else {
                    only_here(t.arena, before, now, c, gone, gone_n, come, come_n, lost, fresh);
                }
            }
        }
    }
    /* (one that a value led somewhere, though not for sure, isn't called new) */
    for (u32 i = 0; i < now->count; i++)
        fresh[i] = fresh[i] && out.was[i] == NOBODY;
    for (u32 i = 0; i < before->count; i++)
        lost[i] = lost[i] && to[i] == NOBODY;

    /* each leads to the other, and the rest of them agrees */
    for (u32 i = 0; i < now->count; i++) {
        i32 w = out.was[i];
        if (w >= 0 && to[w] == (i32)i && (still || mostly_same(before, now, (u32)w, i)))
            out.how[i] = Same_Known;
    }
    for (u32 i = 0; i < before->count; i++)
        to[i] = to[i] >= 0 && out.how[to[i]] == Same_Known && out.was[to[i]] == (i32)i ? to[i] : NOBODY;
    for (u32 i = 0; i < now->count; i++)
        out.was[i] = out.how[i] == Same_Known ? out.was[i] : NOBODY;

    /* which fields change: of each that is known without it */
    for (u32 i = 0; i < now->count; i++)
        for (u32 c = 0; out.how[i] == Same_Known && c + 1 < now->columns && c < SAME_FIELDS; c++) {
            u64 a = before->said[(usize)out.was[i] * before->columns + c], b = now->said[(usize)i * now->columns + c];
            if (a && b &&
                (still || led[i] & ~(1u << c) & (now->columns > SAME_FIELDS ? ~0u : (1u << (now->columns - 1)) - 1)))
                *(a == b ? &learnt->kept[c] : &learnt->changed[c]) += 1;
        }

    /* those that say just the same, one for one, in the order they came */
    if (!still && before->columns == now->columns) {
        u32 n, m, own;
        SameValue *a = column_of(t.arena, before, now->columns - 1, &n, &own),
                  *b = column_of(t.arena, now, now->columns - 1, &m, &own);
        for (u32 i = 0, j = 0; i < n && j < m;) {
            if (to[a[i].at] != NOBODY || a[i].hash < b[j].hash) {
                i++;
            } else if (out.was[b[j].at] != NOBODY || b[j].hash < a[i].hash) {
                j++;
            } else {
                to[a[i].at] = (i32)b[j].at;
                out.was[b[j].at] = (i32)a[i].at;
                out.how[b[j].at] = Same_Alike;
                i++, j++;
            }
        }
    }

    /* what is left on one side only is new, or gone, for sure: there is nothing else it could be */
    u32 left_before = 0, left_now = 0;
    for (u32 i = 0; i < before->count; i++)
        left_before += to[i] == NOBODY;
    for (u32 i = 0; i < now->count; i++)
        left_now += out.was[i] == NOBODY;
    for (u32 i = 0; i < before->count; i++)
        if (to[i] == NOBODY)
            out.left[i] = still || !left_now || lost[i] ? 1 : 2;
    for (u32 i = 0; i < now->count; i++)
        if (out.was[i] == NOBODY) {
            out.how[i] = still || !left_before || fresh[i] ? Same_New : Same_Unsure;
            out.unsure += out.how[i] == Same_Unsure;
        }
    ScratchRelease(t);
    return out;
}
