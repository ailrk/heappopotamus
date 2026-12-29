/* is it still one of its type's? What ended lies there for a while, and is no longer listed: a thread of Java's own compiler */
internal b32 at_listed(Runtime const *rt, Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, u32 most,
                       u64 addr) {
    ArenaTemp t = ArenaTempBegin(arena);
    HeapObject *rows = PushArray(arena, HeapObject, most);
    u32 some = rt->values(p, chunks, n, arena, key, 0, most, rows);
    b32 found = b_false;
    for (u32 i = 0; i < some; i++)
        found = found || rows[i].addr == addr;
    ArenaTempEnd(t);
    return found;
}

/*
 * Whose an address is (Runtime.objects_at), asked of a heap that stands still: of each type's first objects each word, and what
 * its table says of the same object. A line for each type: how many addresses were asked, of how many a field was told; and
 * one for each answer that is another than the table's (tests/objects_at.py).
 */
internal void at_told(Runtime const *rt, Proc *p, Chunk const *chunks, u32 n, Arena *arena, HeapTypes const *types,
                      FILE *f) {
    enum {
        ROWS = 24,
        WORDS = 40
    };
    u32 front_of = 0, moved = 0, gone = 0;
    /* ($AT_TYPES: only so many of them, where each question reads the whole heap: a third are the first that have many objects,
     * the others from all over. None without an object: of hundreds of types half may have none, and nothing would be asked) */
    char const *set = getenv("AT_TYPES");
    u32 most = set ? Max((u32)atoi(set), 1u) : 0, many = most / 3, some_have = 0, nth = 0;
    for (u32 t = 0; t < types->count; t++)
        some_have += types->types[t].count != 0;
    u32 step = most ? some_have / (most - many) + 1 : 1;
    for (u32 t = 0; t < types->count; t++) {
        u64 has = types->types[t].count;
        b32 taken = !most || (has && nth++ % step == 0);
        if (!taken && many && has >= ROWS)
            taken = b_true, many--;
        if (!taken)
            continue;
        ArenaTemp one = ArenaTempBegin(arena);
        String8 key = types->types[t].key;
        HeapObject *rows = PushArray(arena, HeapObject, ROWS);
        u32 some = rt->values(p, chunks, n, arena, key, 0, ROWS, rows);
        u64 *addrs = PushArray(arena, u64, ROWS * WORDS);
        u32 *of = PushArray(arena, u32, ROWS * WORDS), count = 0, named = 0, wrong = 0, empty = 0, went = 0;
        for (u32 i = 0; i < some; i++)
            for (u32 w = 0; w < WORDS && w * 8 < rows[i].size; w++) {
                /* (any byte of the word; the last word of a big one, too) */
                u64 off = w + 1 == WORDS ? (rows[i].size - 1) & ~7ull : w * 8;
                addrs[count] = rows[i].addr + off + Min(w % 8, rows[i].size - 1 - off);
                of[count++] = i;
            }
        for (u32 at = 0; at < count; at += RUNTIME_ADDRS) {
            u32 want = Min(count - at, (u32)RUNTIME_ADDRS);
            Object out[RUNTIME_ADDRS];
            Field field_of[RUNTIME_ADDRS];
            ObjectLife life[RUNTIME_ADDRS];
            memset(out, 0, sizeof(out));
            memset(field_of, 0, sizeof(field_of));
            memset(life, 0, sizeof(life));
            if (!rt->objects_at(p, chunks, n, arena, addrs + at, want, out, field_of, life)) {
                fprintf(f, "X\t%.*s\tnothing can be said\n", Str8Expand(key));
                break;
            }
            for (u32 i = 0; i < want; i++) {
                HeapObject const *is = &rows[of[at + i]];
                u64 off = addrs[at + i] - is->addr;
                Field const *field = 0;
                for (u32 k = 0; k < is->field_count && !field; k++)
                    if (is->fields[k].name.size && off >= is->fields[k].off &&
                        off - is->fields[k].off < is->fields[k].len)
                        field = &is->fields[k];
                empty += !out[i].key.size;
                named += field_of[i].name.size != 0;
                b32 same = out[i].addr == is->addr && Str8Match(out[i].key, key) && out[i].size == is->size &&
                           out[i].mark == is->mark && out[i].when == is->when && Str8Match(out[i].says, is->says) &&
                           !out[i].field_count && !out[i].fields && life[i] <= Life_Dead &&
                           (field ? field_of[i].off == field->off && Str8Match(field_of[i].name, field->name)
                                  : !field_of[i].name.size && !field_of[i].len);
                /* (the runtime's own threads go on, too: a thunk that was there may be computed by now) */
                HeapObject now;
                if (!same && (!rt->value_at(p, chunks, n, arena, key, is->addr, is->mark, is->when, &now) ||
                              !at_listed(rt, p, chunks, n, arena, key, ROWS, is->addr))) {
                    went++;
                    continue;
                }
                if (!same && wrong++ < 3)
                    fprintf(f, "X\t%.*s\t%llx+%llu is %.*s %llx+%u %.*s .%.*s for %.*s .%.*s\n", Str8Expand(key),
                            (unsigned long long)is->addr, (unsigned long long)off, Str8Expand(out[i].key),
                            (unsigned long long)out[i].addr, out[i].size, Str8Expand(out[i].says),
                            Str8Expand(field_of[i].name), Str8Expand(is->says),
                            Str8Expand(field ? field->name : Str8(0, 0)));
            }
        }
        /* Right behind an object it is another's or nobody's; right before it, too, or its own: what is kept in front of it. In
         * Node a block that belongs to an object is told as that one's, wherever it lies */
        u64 beside[2 * ROWS];
        Object out[2 * ROWS] = { 0 };
        Field field_of[2 * ROWS] = { 0 };
        ObjectLife life[2 * ROWS] = { 0 };
        for (u32 i = 0; i < some; i++)
            beside[2 * i] = rows[i].addr + rows[i].size, beside[2 * i + 1] = rows[i].addr - 1;
        b32 said = some && rt->objects_at(p, chunks, n, arena, beside, 2 * some, out, field_of, life);
        for (u32 k = 0; said && k < 2 * some; k++) {
            HeapObject const *row = &rows[k / 2];
            b32 within = beside[k] >= out[k].addr && beside[k] - out[k].addr < out[k].size;
            b32 front = beside[k] < out[k].addr && out[k].addr - beside[k] <= 48 && !field_of[k].name.size;
            b32 apart = !within && Str8Match(Str8C(rt->name), Str8Lit("node")) && !field_of[k].name.size;
            if (out[k].key.size && !apart && ((!(k & 1) && out[k].addr == row->addr) || (!within && !front)) &&
                wrong++ < 3)
                fprintf(f, "X\t%.*s\t%s %llx+%u is %.*s %llx+%u\n", Str8Expand(key), k & 1 ? "before" : "behind",
                        (unsigned long long)row->addr, row->size, Str8Expand(out[k].key),
                        (unsigned long long)out[k].addr, out[k].size);
            front_of += (k & 1) && out[k].addr == row->addr && !apart;
        }
        HeapObject once_more;
        /* (a collection came between: of these nothing is known) */
        b32 still = !some || (rt->values(p, chunks, n, arena, key, 0, 1, &once_more) && once_more.when == rows[0].when);
        moved += !still;
        gone += still ? went : 0;
        fprintf(f, "%s\t%.*s\t%u\t%u\t%u\t%u\t%u\n", still ? "A" : "M", Str8Expand(key), some, count, named, empty,
                still ? wrong : 0);
        ArenaTempEnd(one);
    }
    /* what is in none: nothing, a low number, the program's own file, past the end of all */
    u64 none[4] = { 0, 4096, (u64)-8, chunks[0].addr - (1ull << 30) };
    Object out[4];
    Field field_of[4];
    ObjectLife life[4];
    memset(out, 0, sizeof(out));
    memset(field_of, 0, sizeof(field_of));
    memset(life, 0, sizeof(life));
    b32 said = rt->objects_at(p, chunks, n, arena, none, 4, out, field_of, life);
    static u8 const zero[sizeof(Object) + sizeof(Field)];
    for (u32 i = 0; i < 4; i++)
        if (!said || memcmp(&out[i], zero, sizeof(Object)) || memcmp(&field_of[i], zero, sizeof(Field)) || life[i])
            fprintf(f, "X\t\tan address in no object, %u, isn't empty\n", i);
    fprintf(f, "Z\t%u\t%u\t%u\n", front_of, moved, gone);
}
