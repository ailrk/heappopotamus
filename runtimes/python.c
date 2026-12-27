#define _GNU_SOURCE
#include "heap_rt.h"

#include <stdio.h>

/* ================================================================== */
/* Python                                                              */
/* ================================================================== */

/*
 * CPython 3.x: an object starts with its reference count and its type
 * (ob_refcnt, ob_type); a type is an object too, whose type's type is
 * `type` itself (type(type) is type), and its name is a C string at +24
 * (tp_name, after ob_size). An allocation for an object the collector
 * tracks has a header before the object (16 bytes; 16 more with a managed
 * dict or weak references), so the object is looked for at +0, +16, +32.
 */

internal char const *plural(u64 n) {
    return n == 1 ? "" : "s";
}

typedef struct {
    Proc *p;
    Arena *arena;
    RtCache types; /* a type's address -> its name (String8 *), or 1: not a type */
} PyCtx;

internal b32 py_is_type(PyCtx *c, u64 t) {
    /* its type's type's ... is a fixed point within a few steps: `type` */
    u64 x = t;
    for (u32 i = 0; i < 4; i++) {
        b32 ok;
        u64 up = Rt_ReadWord(c->p, x + 8, &ok);
        if (!ok || !up || (up & 7))
            return b_false;
        if (up == x)
            return i > 0 || x == t;
        x = up;
    }
    return b_false;
}

internal String8 py_type_name(PyCtx *c, u64 t) {
    if (!t || (t & 7) || t < 0x10000)
        return Str8(0, 0);
    b32 found;
    u64 *slot = Rt_CacheSlot(&c->types, t, &found);
    if (found)
        return *slot > 1 ? *(String8 *)*slot : Str8(0, 0);
    String8 name = Str8(0, 0);
    if (py_is_type(c, t)) {
        b32 ok;
        u64 at = Rt_ReadWord(c->p, t + 24, &ok);
        if (ok && at)
            name = Rt_ReadCStr(c->p, c->arena, at, 96);
    }
    if (slot) {
        if (name.size) {
            String8 *kept = PushStruct(c->arena, String8);
            *kept = name;
            *slot = (u64)kept;
        } else {
            *slot = 1;
        }
    }
    return name;
}

internal void py_describe(Proc *p, Chunk const *chunks, u8 *const *bytes, u32 const *got, u32 n, Arena *arena,
                          Described *out) {
    PyCtx c = { p, arena, Rt_CacheMake(arena, 8192) };
    for (u32 i = 0; i < n; i++) {
        static u32 const offs[] = { 0, 16, 32 };
        for (u32 k = 0; k < ArrayCount(offs); k++) {
            u32 off = offs[k];
            if (off + 16 > got[i] || off + 16 > chunks[i].size)
                break;
            u64 refs = Rt_WordAt(bytes[i], got[i], off);
            if (!refs)
                continue;
            String8 name = py_type_name(&c, Rt_WordAt(bytes[i], got[i], off + 8));
            if (!name.size)
                continue;
            out[i].kind = name;
            out[i].lines = off ? Str8F(arena, "a Python %.*s (the object at +%u, after the collector's header)\n",
                                       Str8Expand(name), off)
                               : Str8F(arena, "a Python %.*s\n", Str8Expand(name));
            break;
        }
    }
}

/* ---- fields, for a page: an object's header and what its type keeps ---- */

/* where CPython keeps what in its objects: from its own table (_Py_DebugOffsets, at the start of
 * _PyRuntime, 3.13 on), found by what its sections must hold; else as 3.12 keeps them */
typedef struct {
    u64 version; /* PY_VERSION_HEX, 0 if not known */
    u32 tp_name;
    u32 tuple_size, tuple_items;
    u32 list_size, list_items;
    u32 dict_keys, dict_values;
    u32 float_val;
    u32 long_tag, long_digit;
    u32 bytes_size, bytes_data;
    u32 str_length, str_state, str_ascii_size;
    u32 set_used, set_table, set_mask;
    u32 type_size, tp_flags; /* 0: not known (before 3.13): a class's attributes are not named */
} PyLayout;

internal PyLayout py_layout_read(Proc *p, Arena *arena) {
    PyLayout l = { 0, 24, 16, 24, 16, 24, 32, 40, 16, 16, 24, 16, 32, 16, 32, 40, 24, 40, 32, 0, 0 };
    b32 ok;
    u64 v = Rt_ReadWord(p, Proc_SymbolAddress(p, Str8Lit("Py_Version")), &ok);
    if (ok)
        l.version = v & 0xffffffff;
    u64 rt = Proc_SymbolAddress(p, Str8Lit("_PyRuntime"));
    u8 *t = rt ? Rt_ReadBytes(p, arena, rt, 120 * 8) : 0;
    if (!t || !MemMatch(t, "xdebugpy", 8))
        return l;
    u64 a[120];
    for (u32 i = 0; i < 120; i++)
        a[i] = GetLE(t + i * 8, 8);
    l.version = a[1];
    /* pyobject {16, ob_type 8}, then type_object {size, tp_name 24, ..}, tuple {size, ob_item, ob_size},
     * list {size, ob_item, ob_size} */
    u32 i = 3;
    while (i + 12 < 120 && !(a[i] == 16 && a[i + 1] == 8 && a[i + 3] == 24))
        i++;
    if (i + 12 >= 120)
        return l;
    l.tp_name = (u32)a[i + 3];
    l.type_size = (u32)a[i + 2];
    l.tp_flags = (u32)a[i + 5];
    l.tuple_items = (u32)a[i + 7];
    l.tuple_size = (u32)a[i + 8];
    l.list_items = (u32)a[i + 10];
    l.list_size = (u32)a[i + 11];
    /* a set {size, used, table, mask} next, from 3.14 */
    if (a[i + 13] == 24 && a[i + 15] == 32) {
        l.set_used = (u32)a[i + 13];
        l.set_table = (u32)a[i + 14];
        l.set_mask = (u32)a[i + 15];
    }
    /* float {24, ob_fval 16}, dict {size, ma_keys, ma_values} right before it; then long {size, lv_tag,
     * ob_digit}, bytes {size, ob_size, ob_sval}, unicode {size, state, length, asciiobject_size} */
    u32 j = i + 12;
    while (j + 10 < 120 && !(a[j] == 24 && a[j + 1] == 16))
        j++;
    if (j + 10 >= 120 || a[j + 3] != 16 || a[j + 6] != 16)
        return l;
    l.dict_keys = (u32)a[j - 2];
    l.dict_values = (u32)a[j - 1];
    l.float_val = (u32)a[j + 1];
    l.long_tag = (u32)a[j + 3];
    l.long_digit = (u32)a[j + 4];
    l.bytes_size = (u32)a[j + 6];
    l.bytes_data = (u32)a[j + 7];
    l.str_state = (u32)a[j + 9];
    l.str_length = (u32)a[j + 10];
    l.str_ascii_size = j + 11 < 120 ? (u32)a[j + 11] : 40;
    return l;
}

/* a program's layout, read once (it is the interpreter's, and does not change while it runs) */
internal PyLayout py_layout(Proc *p, Arena *arena) {
    b32 fresh;
    PyLayout *kept = Rt_Kept(p, "python", sizeof(PyLayout), &fresh);
    if (fresh)
        *kept = py_layout_read(p, arena);
    return *kept;
}

/* an int's value from its digits (30 bits each), if it fits in 64 bits */
internal String8 py_int(Arena *arena, PyLayout *l, u8 const *o, u32 have) {
    if (have < l->long_tag + 8)
        return Str8(0, 0);
    u64 tag = GetLE(o + l->long_tag, 8), ndigits = tag >> 3, sign = tag & 3;
    if (sign == 1)
        return Str8Lit("0");
    if (ndigits > 2 || have < l->long_digit + ndigits * 4)
        return Str8F(arena, "%s(%llu digits)", sign == 2 ? "-" : "", (unsigned long long)ndigits);
    u64 v = 0;
    for (u64 d = ndigits; d-- > 0;)
        v = (v << 30) | (GetLE(o + l->long_digit + d * 4, 4) & 0x3fffffff);
    return Str8F(arena, "%s%llu", sign == 2 ? "-" : "", (unsigned long long)v);
}

/* a str's text, as UTF-8 (at most max characters), from its kind's units */
internal String8 py_text(Arena *arena, u8 const *data, u64 n, u32 kind, u32 max) {
    Out o = OutMake();
    for (u64 i = 0; i < n && i < max; i++) {
        u32 c = kind == 1 ? data[i] : kind == 2 ? (u32)GetLE(data + i * 2, 2) : (u32)GetLE(data + i * 4, 4);
        if (c == '"' || c == '\\' || c < 32 || c == 127)
            OutF(&o, "\\x%02x", c & 0xff);
        else if (c < 0x80)
            OutF(&o, "%c", (char)c);
        else if (c < 0x800)
            OutF(&o, "%c%c", (char)(0xc0 | c >> 6), (char)(0x80 | (c & 0x3f)));
        else if (c < 0x10000)
            OutF(&o, "%c%c%c", (char)(0xe0 | c >> 12), (char)(0x80 | ((c >> 6) & 0x3f)), (char)(0x80 | (c & 0x3f)));
        else
            OutF(&o, "%c%c%c%c", (char)(0xf0 | c >> 18), (char)(0x80 | ((c >> 12) & 0x3f)),
                 (char)(0x80 | ((c >> 6) & 0x3f)), (char)(0x80 | (c & 0x3f)));
    }
    String8 text = Str8F(arena, "\"%.*s\"%s", Str8Expand(OutString(&o)), n > max ? "..." : "");
    OutRelease(&o);
    return text;
}

/* a str's layout: its data's offset in the object, and its kind (1, 2, 4 bytes a character); 0 if not
 * compact (its data elsewhere) */
internal u32 py_str_data(PyLayout *l, u8 const *o, u32 have, u32 *kind) {
    if (have < l->str_state + 4)
        return 0;
    u32 state = (u32)GetLE(o + l->str_state, 4);
    *kind = (state >> 2) & 7;
    b32 compact = (state >> 5) & 1, ascii = (state >> 6) & 1;
    if (!compact || (*kind != 1 && *kind != 2 && *kind != 4))
        return 0;
    return ascii ? l->str_ascii_size : l->str_ascii_size + 16; /* PyCompactUnicodeObject: utf8_length, utf8 */
}

/* an object, short, for a pointer to it: its type, and the value of a small int, float, str, bool */
internal String8 py_short(PyCtx *c, PyLayout *l, u8 const *o, u32 have) {
    if (have < 16)
        return Str8(0, 0);
    String8 type = py_type_name(c, GetLE(o + 8, 8));
    if (!type.size)
        return Str8(0, 0);
    Arena *arena = c->arena;
    if (Str8Match(type, Str8Lit("int"))) {
        String8 v = py_int(arena, l, o, have);
        return v.size ? Str8F(arena, "int %.*s", Str8Expand(v)) : type;
    }
    if (Str8Match(type, Str8Lit("bool")))
        return Str8Match(py_int(arena, l, o, have), Str8Lit("0")) ? Str8Lit("False") : Str8Lit("True");
    if (Str8Match(type, Str8Lit("NoneType")))
        return Str8Lit("None");
    if (Str8Match(type, Str8Lit("type")) && have >= l->tp_name + 8) {
        u64 name = GetLE(o + l->tp_name, 8);
        String8 called = name ? Rt_ReadCStr(c->p, arena, name, 96) : Str8(0, 0);
        return called.size ? Str8F(arena, "type %.*s", Str8Expand(called)) : type;
    }
    if (Str8Match(type, Str8Lit("float")) && have >= l->float_val + 8) {
        f64 d;
        u64 raw = GetLE(o + l->float_val, 8);
        MemCopy(&d, &raw, 8);
        return Str8F(arena, "float %.*s", Str8Expand(Rt_Real(arena, d, 8)));
    }
    if ((Str8Match(type, Str8Lit("list")) && have >= l->list_size + 8) ||
        (Str8Match(type, Str8Lit("tuple")) && have >= l->tuple_size + 8) ||
        (Str8Match(type, Str8Lit("dict")) && have >= 24)) {
        u64 n = GetLE(o + (type.str[0] == 'l' ? l->list_size : type.str[0] == 't' ? l->tuple_size : 16), 8);
        return Str8F(arena, "%.*s, %llu item%s", Str8Expand(type), (unsigned long long)n, plural(n));
    }
    if (Str8Match(type, Str8Lit("str")) && have >= l->str_length + 8) {
        u32 kind = 0, at = py_str_data(l, o, have, &kind);
        u64 n = GetLE(o + l->str_length, 8);
        if (at && at < have)
            return Str8F(arena, "str %.*s",
                         Str8Expand(py_text(arena, o + at, Min(n, (u64)(have - at) / kind), kind, 32)));
    }
    return type;
}

/* a class's attributes' names, in the order its instances keep their values inline (3.13 on): its
 * shared keys (ht_cached_keys), after its PyTypeObject and the slots of its PyHeapTypeObject (async 4,
 * number 36, mapping 3, sequence 10, buffer 2 pointers), then ht_name, ht_slots, ht_qualname, and them.
 * Only if ht_name is a str, else the layout is not this one and nothing is named. *basic: where an
 * instance's values start; 0 names if it keeps none inline */
#define PY_INLINE_VALUES (1ull << 2)
internal u32 py_attr_names(PyCtx *c, PyLayout *l, u64 type, String8 **names, u64 *basic) {
    *basic = 0;
    if (!l->type_size)
        return 0;
    u64 heap = l->type_size + 55 * 8;
    u8 *t = Rt_ReadBytes(c->p, c->arena, type, (u32)(heap + 32));
    if (!t || !(GetLE(t + l->tp_flags, 8) & PY_INLINE_VALUES))
        return 0;
    *basic = GetLE(t + 32, 8); /* tp_basicsize */
    u64 ht_name = GetLE(t + heap, 8), keys = GetLE(t + heap + 24, 8);
    b32 ok;
    if (!ht_name || !keys || !Str8Match(py_type_name(c, Rt_ReadWord(c->p, ht_name + 8, &ok)), Str8Lit("str")))
        return 0;
    u8 *k = Rt_ReadBytes(c->p, c->arena, keys, 32);
    if (!k || k[10] == 0 || k[8] < 3 || k[8] > 16)
        return 0; /* shared keys are str keys: kind 1 or 2 */
    u64 used = GetLE(k + 24, 8), entries = keys + 32 + (1ull << k[9]);
    if (used > 256)
        return 0;
    u8 *e = Rt_ReadBytes(c->p, c->arena, entries, (u32)(used * 16));
    if (!e)
        return 0;
    String8 *out = PushArray(c->arena, String8, used + 1);
    for (u64 i = 0; i < used; i++) {
        u64 key = GetLE(e + i * 16, 8);
        u8 *o = key ? Rt_ReadBytes(c->p, c->arena, key, 96) : 0;
        u32 kind = 0, at = o ? py_str_data(l, o, 96, &kind) : 0;
        u64 n = o ? GetLE(o + l->str_length, 8) : 0;
        if (at && kind == 1 && at + n <= 96)
            out[i] = Str8(o + at, n);
    }
    *names = out;
    return (u32)used;
}

/* the object at `at` in a chunk (bytes from base): its fields in [from, to) */
internal void py_object_fields(PyCtx *c, PyLayout *l, RtFields *f, Chunk const *ch, PageView const *page, u64 at,
                               String8 type) {
    u8 const *bytes = page->bytes;
    u32 got = page->got;
    u64 base = page->base, from = page->from, to = page->to;
    Arena *arena = c->arena;
    if (at >= 32 && from < at)
        Rt_FieldAdd(f, arena, at - 32, 16, Str8Lit("the object's pre-header: its managed dict, its weak references"),
                    0);
    if (at >= 16 && from < at)
        Rt_FieldAdd(f, arena, at - 16, 16, Str8Lit("the collector's header: the links of its list of objects"), 0);
    u8 const *o = at >= base && at < base + got ? bytes + (at - base) : 0;
    u32 have = o ? (u32)(base + got - at) : 0;
    u64 end = Min(ch->size, base + got);
#define IN(off, len) ((at + (off)) + (len) > from && (at + (off)) < to && (at + (off)) + (len) <= end && o)
#define WORD(off)    GetLE(o + (off), 8)
    if (IN(0, 8)) {
        u64 refs = WORD(0) & 0xffffffff;
        Rt_FieldAdd(f, arena, at, 8,
                    refs >= (1u << 30) ? Str8Lit("refcount: immortal (never freed)")
                                       : Str8F(arena, "refcount %llu", (unsigned long long)refs),
                    0);
    }
    if (IN(8, 8))
        Rt_FieldAdd(f, arena, at + 8, 8, Str8F(arena, "type: %.*s", Str8Expand(type)), 0);
    if (Str8Match(type, Str8Lit("int")) || Str8Match(type, Str8Lit("bool"))) {
        if (IN(l->long_tag, 8)) {
            u64 tag = WORD(l->long_tag);
            Rt_FieldAdd(f, arena, at + l->long_tag, 8,
                        Str8F(arena, "%.*s: %llu digit%s, %s; its value %.*s", Str8Expand(type),
                              (unsigned long long)(tag >> 3), tag >> 3 == 1 ? "" : "s",
                              (tag & 3) == 0   ? "positive"
                              : (tag & 3) == 1 ? "zero"
                                               : "negative",
                              Str8Expand(py_int(arena, l, o, have))),
                        0);
            for (u64 d = 0; d < (tag >> 3) && d < 64; d++)
                if (IN(l->long_digit + d * 4, 4))
                    Rt_FieldAdd(
                        f, arena, at + l->long_digit + d * 4, 4,
                        Str8F(arena, "digit %llu (times 2^%llu)", (unsigned long long)d, (unsigned long long)(d * 30)),
                        0);
        }
    } else if (Str8Match(type, Str8Lit("float"))) {
        if (IN(l->float_val, 8)) {
            f64 d;
            u64 raw = WORD(l->float_val);
            MemCopy(&d, &raw, 8);
            Rt_FieldAdd(f, arena, at + l->float_val, 8, Str8F(arena, "float %.*s", Str8Expand(Rt_Real(arena, d, 8))),
                        0);
        }
    } else if (Str8Match(type, Str8Lit("str"))) {
        u32 kind = 0, data = py_str_data(l, o, have, &kind);
        u64 n = IN(l->str_length, 8) || (o && have >= l->str_length + 8) ? WORD(l->str_length) : 0;
        if (IN(l->str_length, 8))
            Rt_FieldAdd(f, arena, at + l->str_length, 8, Str8F(arena, "str: %llu characters", (unsigned long long)n),
                        0);
        if (IN(l->str_length + 8, 8))
            Rt_FieldAdd(f, arena, at + l->str_length + 8, 8, Str8Lit("str: its hash (-1 until asked)"), 0);
        if (IN(l->str_state, 4))
            Rt_FieldAdd(f, arena, at + l->str_state, 4,
                        Str8F(arena, "str: its state: %s, %u byte%s a character%s", data ? "compact" : "not compact",
                              kind, kind == 1 ? "" : "s", data == l->str_ascii_size ? ", ASCII" : ""),
                        0);
        if (data && data > l->str_ascii_size && IN(l->str_ascii_size, 16))
            Rt_FieldAdd(f, arena, at + l->str_ascii_size, 16,
                        Str8Lit("str: its UTF-8 (length, then where, once asked)"), 0);
        if (data && n && kind && IN(data, 1) && data < have) {
            u64 len = Min(n * kind + kind, end - (at + data));
            Rt_FieldAdd(f, arena, at + data, (u32)len,
                        Str8F(arena, "str %.*s",
                              Str8Expand(py_text(arena, o + data, Min(n, (u64)(have - data) / kind), kind, 60))),
                        0);
        }
    } else if (Str8Match(type, Str8Lit("bytes"))) {
        u64 n = o && have >= l->bytes_size + 8 ? WORD(l->bytes_size) : 0;
        if (IN(l->bytes_size, 8))
            Rt_FieldAdd(f, arena, at + l->bytes_size, 8, Str8F(arena, "bytes: %llu of them", (unsigned long long)n), 0);
        if (IN(l->bytes_size + 8, 8))
            Rt_FieldAdd(f, arena, at + l->bytes_size + 8, 8, Str8Lit("bytes: its hash (-1 until asked)"), 0);
        if (n && IN(l->bytes_data, 1))
            Rt_FieldAdd(f, arena, at + l->bytes_data, (u32)Min(n + 1, end - (at + l->bytes_data)),
                        Str8F(arena, "bytes: its %llu bytes, and a 0", (unsigned long long)n), 0);
    } else if (Str8Match(type, Str8Lit("tuple")) || Str8Match(type, Str8Lit("list"))) {
        b32 tuple = type.str[0] == 't';
        u32 size_at = tuple ? l->tuple_size : l->list_size, items_at = tuple ? l->tuple_items : l->list_items;
        u64 n = o && have >= size_at + 8 ? WORD(size_at) : 0;
        if (IN(size_at, 8))
            Rt_FieldAdd(f, arena, at + size_at, 8,
                        Str8F(arena, "%.*s: %llu item%s", Str8Expand(type), (unsigned long long)n, plural(n)), 0);
        if (tuple && items_at > size_at + 8 && IN(size_at + 8, 8))
            Rt_FieldAdd(f, arena, at + size_at + 8, 8, Str8Lit("tuple: its hash, kept once asked"), 0);
        if (tuple) {
            for (u64 k = 0; k < n && k < 65536; k++)
                if (IN(items_at + k * 8, 8))
                    Rt_FieldAdd(f, arena, at + items_at + k * 8, 8, Str8F(arena, "item %llu ->", (unsigned long long)k),
                                WORD(items_at + k * 8));
        } else {
            if (IN(items_at, 8))
                Rt_FieldAdd(f, arena, at + items_at, 8,
                            Str8F(arena, "list: its items, at 0x%llx", (unsigned long long)WORD(items_at)), 0);
            if (IN(items_at + 8, 8))
                Rt_FieldAdd(f, arena, at + items_at + 8, 8,
                            Str8F(arena, "list: room for %llu", (unsigned long long)WORD(items_at + 8)), 0);
        }
    } else if (Str8Match(type, Str8Lit("dict"))) {
        if (IN(16, 8))
            Rt_FieldAdd(f, arena, at + 16, 8,
                        Str8F(arena, "dict: %llu item%s", (unsigned long long)WORD(16), plural(WORD(16))), 0);
        if (IN(l->dict_keys, 8))
            Rt_FieldAdd(f, arena, at + l->dict_keys, 8,
                        Str8F(arena, "dict: its keys (and values, in one table) at 0x%llx",
                              (unsigned long long)WORD(l->dict_keys)),
                        0);
        if (IN(l->dict_values, 8))
            Rt_FieldAdd(f, arena, at + l->dict_values, 8,
                        WORD(l->dict_values) ? Str8F(arena, "dict: its values, apart, at 0x%llx",
                                                     (unsigned long long)WORD(l->dict_values))
                                             : Str8Lit("dict: no values apart (one table)"),
                        0);
    } else if (Str8Match(type, Str8Lit("set")) || Str8Match(type, Str8Lit("frozenset"))) {
        /* fill, used, mask, table, hash, finger, then a small table of 8 entries {key, hash} */
        u64 mask = o && have >= l->set_mask + 8 ? WORD(l->set_mask) : 0;
        if (IN(16, 8))
            Rt_FieldAdd(f, arena, at + 16, 8,
                        Str8F(arena, "set: %llu slots taken (dummies too)", (unsigned long long)WORD(16)), 0);
        if (IN(l->set_used, 8))
            Rt_FieldAdd(
                f, arena, at + l->set_used, 8,
                Str8F(arena, "set: %llu item%s", (unsigned long long)WORD(l->set_used), plural(WORD(l->set_used))), 0);
        if (IN(l->set_mask, 8))
            Rt_FieldAdd(f, arena, at + l->set_mask, 8, Str8F(arena, "set: %llu slots", (unsigned long long)(mask + 1)),
                        0);
        if (IN(l->set_table, 8))
            Rt_FieldAdd(f, arena, at + l->set_table, 8,
                        WORD(l->set_table) == ch->addr + at + l->set_table + 24
                            ? Str8Lit("set: its table, the small one in it")
                            : Str8F(arena, "set: its table, at 0x%llx", (unsigned long long)WORD(l->set_table)),
                        0);
        if (IN(l->set_table + 8, 8))
            Rt_FieldAdd(f, arena, at + l->set_table + 8, 8, Str8Lit("set: its hash (frozenset), -1 until asked"), 0);
        if (IN(l->set_table + 16, 8))
            Rt_FieldAdd(f, arena, at + l->set_table + 16, 8, Str8Lit("set: where pop() looks next"), 0);
        for (u32 e = 0; e < 8; e++) {
            u64 eo = l->set_table + 24 + e * 16;
            if (IN(eo, 8) && WORD(eo))
                Rt_FieldAdd(f, arena, at + eo, 8, Str8F(arena, "set: small table, entry %u ->", e), WORD(eo));
            if (IN(eo + 8, 8) && WORD(eo))
                Rt_FieldAdd(f, arena, at + eo + 8, 8, Str8F(arena, "set: small table, entry %u: its hash", e), 0);
        }
    } else if (o && have >= 16 && !Str8Match(type, Str8Lit("type"))) {
        /* an instance of a class keeping its attributes inline: each by its name */
        String8 *names = 0;
        u64 basic = 0;
        u32 n = py_attr_names(c, l, WORD(8), &names, &basic);
        if (n && IN(basic, 8))
            Rt_FieldAdd(f, arena, at + basic, 8,
                        Str8F(arena, "%.*s: its attributes' values, inline (capacity %u, %u set)", Str8Expand(type),
                              o[basic], o[basic + 1]),
                        0);
        for (u32 k = 0; k < n; k++)
            if (IN(basic + 8 + k * 8, 8) && WORD(basic + 8 + k * 8))
                Rt_FieldAdd(f, arena, at + basic + 8 + k * 8, 8,
                            Str8F(arena, "%.*s.%.*s ->", Str8Expand(type),
                                  Str8Expand(names[k].size ? names[k] : Str8F(arena, "attribute %u", k))),
                            WORD(basic + 8 + k * 8));
    }
    if (Str8Match(type, Str8Lit("type"))) {
        if (IN(l->tp_name, 8))
            Rt_FieldAdd(f, arena, at + l->tp_name, 8,
                        Str8F(arena, "type: its name: %.*s", Str8Expand(py_type_name(c, ch->addr + at))), 0);
    }
#undef IN
#undef WORD
}

/* a dict's keys (PyDictKeysObject), a chunk of its own: refcount, log2 of its size, of its index's
 * bytes, its kind (0 general, 1 str keys, 2 split), a version, room left, entries used; then its index,
 * then its entries ({hash, key, value}, or {key, value} for str keys). Told by its numbers agreeing
 * with each other and with the chunk's size. Its fields in [from, to), or 0 if it is not one */
internal b32 py_dict_keys(RtFields *f, Arena *arena, Chunk const *ch, PageView const *page) {
    u8 const *b = page->bytes;
    u32 got = page->got;
    u64 from = page->from, to = page->to;
    if (got < 32)
        return b_false;
    u64 refs = GetLE(b, 8), usable = GetLE(b + 16, 8), used = GetLE(b + 24, 8);
    u32 log2_size = b[8], log2_index = b[9], kind = b[10];
    if (!refs || log2_size < 3 || log2_size > 30 || kind > 2)
        return b_false;
    u32 width = log2_size < 8 ? 0 : log2_size < 16 ? 1 : log2_size < 32 ? 2 : 3;
    u64 slots = 1ull << log2_size, entry = kind == 0 ? 24 : 16;
    if (log2_index != log2_size + width || usable + used != (slots << 1) / 3)
        return b_false;
    u64 index_at = 32, entries_at = index_at + (1ull << log2_index), end = entries_at + (usable + used) * entry;
    if (end > ch->size || end + 64 < ch->size)
        return b_false;
    static char const *const kinds[] = { "any keys", "str keys", "str keys, values apart (split)" };
#define IN(off, len) ((off) + (len) > from && (off) < to && (off) + (len) <= got)
    if (IN(0, 8))
        Rt_FieldAdd(f, arena, 0, 8, Str8F(arena, "dict keys: refcount %llu", (unsigned long long)refs), 0);
    if (IN(8, 8))
        Rt_FieldAdd(f, arena, 8, 8,
                    Str8F(arena, "dict keys: %llu slots, an index of %u-byte entries, %s", (unsigned long long)slots,
                          1u << width, kinds[kind]),
                    0);
    if (IN(16, 8))
        Rt_FieldAdd(f, arena, 16, 8, Str8F(arena, "dict keys: room for %llu more", (unsigned long long)usable), 0);
    if (IN(24, 8))
        Rt_FieldAdd(f, arena, 24, 8, Str8F(arena, "dict keys: %llu entries used", (unsigned long long)used), 0);
    if (entries_at > from && index_at < to)
        Rt_FieldAdd(f, arena, index_at, (u32)(1ull << log2_index),
                    Str8F(arena, "dict keys: its index (a hash's slot -> its entry)"), 0);
    for (u64 e = 0; e < used; e++) {
        u64 at = entries_at + e * entry;
        if (at + entry <= from || at >= to)
            continue;
        u64 key_at = kind == 0 ? at + 8 : at;
        if (kind == 0 && IN(at, 8))
            Rt_FieldAdd(f, arena, at, 8, Str8F(arena, "entry %llu: its hash", (unsigned long long)e), 0);
        if (IN(key_at, 8) && GetLE(b + key_at, 8))
            Rt_FieldAdd(f, arena, key_at, 8, Str8F(arena, "entry %llu: key ->", (unsigned long long)e),
                        GetLE(b + key_at, 8));
        if (kind != 2 && IN(key_at + 8, 8) && GetLE(b + key_at + 8, 8))
            Rt_FieldAdd(f, arena, key_at + 8, 8, Str8F(arena, "entry %llu: value ->", (unsigned long long)e),
                        GetLE(b + key_at + 8, 8));
    }
#undef IN
    return b_true;
}

internal u32 py_fields(Proc *p, Chunk const *ch, PageView const *page, Arena *arena, ChunkField **out) {
    u8 const *bytes = page->bytes;
    u32 got = page->got;
    u64 base = page->base, from = page->from, to = page->to;
    PyCtx c = { p, arena, Rt_CacheMake(arena, 1024) };
    PyLayout l = py_layout(p, arena);
    RtFields f = { 0 };
    /* the object in it: at +0, or after the collector's header (+16), or a pre-header too (+32) */
    u64 obj = ~0ull;
    String8 type = Str8(0, 0);
    if (base == 0)
        for (u32 off = 0; off <= 32 && off + 16 <= got && off + 16 <= ch->size && obj == ~0ull; off += 16)
            if (GetLE(bytes + off, 8) && (type = py_type_name(&c, GetLE(bytes + off + 8, 8))).size)
                obj = off;
    if (obj != ~0ull)
        py_object_fields(&c, &l, &f, ch, page, obj, type);
    else if (base == 0)
        py_dict_keys(&f, arena, ch, page);
    /* any word left that points to an object: said by what it points to */
    for (u64 w = (from + 7) & ~7ull; w + 8 <= to && w + 8 <= base + got; w += 8) {
        b32 taken = b_false;
        for (u32 k = 0; k < f.count && !taken; k++)
            taken = w < f.items[k].off + f.items[k].len && f.items[k].off < w + 8;
        u64 v = w >= base ? GetLE(bytes + (w - base), 8) : 0;
        if (!taken && v > 0x10000 && !(v & 7))
            Rt_FieldAdd(&f, arena, w, 8, Str8Lit("->"), v);
    }
    /* what each pointer points to, read at once: its type, and a small value */
    u32 np = 0;
    for (u32 i = 0; i < f.count; i++)
        np += f.ref[i] != 0;
    u64 *src = PushArrayNoZero(arena, u64, np + 1);
    u8 **dst = PushArrayNoZero(arena, u8 *, np + 1);
    u32 *want = PushArrayNoZero(arena, u32, np + 1), *had = PushArray(arena, u32, np + 1);
    u32 k = 0;
    for (u32 i = 0; i < f.count; i++)
        if (f.ref[i]) {
            src[k] = f.ref[i];
            dst[k] = PushArrayNoZero(arena, u8, 128 + 8);
            want[k] = 128;
            k++;
        }
    Proc_ReadMany(p, src, dst, want, had, np);
    u32 n = 0;
    for (u32 i = 0, j = 0; i < f.count; i++) {
        ChunkField it = f.items[i];
        if (f.ref[i]) {
            String8 what = py_short(&c, &l, dst[j], had[j]);
            j++;
            if (!what.size && Str8Match(it.note, Str8Lit("->")))
                continue; /* not an object: left to what anyone's pointers say */
            it.note = what.size ? Str8F(arena, "%.*s %.*s", Str8Expand(it.note), Str8Expand(what))
                                : Str8F(arena, "%.*s 0x%llx", Str8Expand(it.note), (unsigned long long)f.ref[i]);
        }
        f.items[n++] = it;
    }
    *out = f.items;
    return n;
}

internal Runtime const Runtime_Python = {
    .name = "python",
    .language = "Python",
    .read_max = 1024,
    .describe = py_describe,
    .also_malloc = b_true,
    .fields = py_fields,
};

HEAP_RUNTIME_EXPORT(Runtime_Python);
