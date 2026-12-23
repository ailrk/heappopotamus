#include "base_intern.h"

String8 Intern_Str(Intern *t, u32 id) {
    return id < t->count ? ((String8 *)t->list->base)[id] : Str8(0, 0);
}

u32 Intern_Id(Intern *t, String8 s) {
    if (!s.size)
        return 0;
    if (!t->list) {
        /* enough for every name in a Linux tree (reserved: only what is used
         * is backed); a page in a browser cuts these to tens of MB */
        t->text = ArenaAlloc(GB(2));
        t->list = ArenaAlloc(GB(1));
        t->slot_arena = ArenaAlloc(GB(1));
        *PushStruct(t->list, String8) = Str8(0, 0);
        t->count = 1;
    }
    /* grown at half full, so a free slot is always near; made again from the list */
    if (2 * (t->count + 1) > t->slot_count) {
        u32 n = t->slot_count ? t->slot_count * 2 : 1 << 12;
        ArenaClear(t->slot_arena);
        u32 *slots = PushArray(t->slot_arena, u32, n);
        String8 *list = (String8 *)t->list->base;
        for (u32 a = 1; a < t->count; a++) {
            u32 at = (u32)Str8Hash(list[a]) & (n - 1);
            while (slots[at])
                at = (at + 1) & (n - 1);
            slots[at] = a;
        }
        t->slots = slots;
        t->slot_count = n;
    }
    String8 *list = (String8 *)t->list->base;
    u32 at = (u32)Str8Hash(s) & (t->slot_count - 1);
    while (t->slots[at]) {
        u32 a = t->slots[at];
        if (Str8Match(list[a], s))
            return a;
        at = (at + 1) & (t->slot_count - 1);
    }
    *PushStruct(t->list, String8) = Str8Copy(t->text, s);
    t->slots[at] = t->count;
    return t->count++;
}

String8 Intern_Keep(Intern *t, String8 s) {
    return Intern_Str(t, Intern_Id(t, s));
}

usize Intern_Bytes(Intern *t) {
    return t->list ? t->text->pos + t->list->pos + t->slot_arena->pos : 0;
}

void Intern_Release(Intern *t) {
    if (t->list) {
        ArenaRelease(t->text);
        ArenaRelease(t->list);
        ArenaRelease(t->slot_arena);
    }
    MemZero(t, sizeof(*t));
}
