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
    /* its type is one whose objects are types: it says so itself (tp_flags, at 168 in every version). A dict's address,
     * which any word may be, leads to `type` as well, by a step more */
    b32 there;
    u64 of = Rt_ReadWord(c->p, t + 8, &there);
    if (!there || !of || (of & 7) || !(Rt_ReadWord(c->p, of + 168, &there) >> 31 & 1) || !there)
        return b_false;
    /* and its type's type's ... is a fixed point within a few steps: `type` */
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
    b32 no_gil;  /* built without the global lock: its objects begin otherwise, and it has other pools */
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
    PyLayout l = { 0, 0, 24, 16, 24, 16, 24, 32, 40, 16, 16, 24, 16, 32, 16, 32, 40, 24, 40, 32, 0, 0 };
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
    l.no_gil = a[2] == 1;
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

/* an int's value from its digits (30 bits each); of one with more than sixty of ours the first ones, and how many it has.
 * What wasn't read whole says only that it is big */
internal String8 py_int(Arena *arena, PyLayout *l, u8 const *o, u32 have) {
    enum {
        MOST = 512, /* of Python's digits: some 4,600 of ours */
        SHOWN = 60
    };
    if (have < l->long_tag + 8)
        return Str8(0, 0);
    u64 tag = GetLE(o + l->long_tag, 8), ndigits = tag >> 3, sign = tag & 3;
    if (sign == 1)
        return Str8Lit("0");
    char const *minus = sign == 2 ? "-" : "";
    if (ndigits > MOST || have < l->long_digit + ndigits * 4)
        return Str8F(arena, "%sa number of more than %llu digits", minus, (unsigned long long)((ndigits - 1) * 9));
    u32 digit[MOST];
    for (u64 d = 0; d < ndigits; d++)
        digit[d] = (u32)GetLE(o + l->long_digit + d * 4, 4) & 0x3fffffff;
    /* nine of ours at a time, the last first */
    u32 nines[MOST + 2], count = 0;
    for (u64 left = ndigits; left && count < ArrayCount(nines);) {
        u64 rest = 0;
        for (u64 d = left; d-- > 0;) {
            rest = rest << 30 | digit[d];
            digit[d] = (u32)(rest / 1000000000);
            rest %= 1000000000;
        }
        nines[count++] = (u32)rest;
        while (left && !digit[left - 1])
            left--;
    }
    Out text = OutMake();
    for (u32 i = count; i-- > 0;)
        OutF(&text, i + 1 == count ? "%u" : "%09u", nines[i]);
    String8 all = OutString(&text);
    String8 said = all.size <= SHOWN ? Str8F(arena, "%s%.*s", minus, Str8Expand(all))
                                     : Str8F(arena, "%s%.*s... (%u digits)", minus, 20, all.str, (u32)all.size);
    OutRelease(&text);
    return said;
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
#define PY_ADDR_BITS     48 /* no address of a program's is longer: 47 on x86-64, 48 on arm64 */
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
    if (!k || k[10] == 0 || k[8] < 3 || k[8] > 16 || k[9] > 44)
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
                            Str8F(arena, "list: %llu used of %llu", (unsigned long long)n,
                                  (unsigned long long)WORD(items_at + 8)),
                            0);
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
        Rt_FieldAdd(f, arena, 16, 8, Str8F(arena, "dict keys: %llu more fit in", (unsigned long long)usable), 0);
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

/* ================================================================== */
/* the heap by type                                                    */
/* ================================================================== */

/*
 * CPython keeps what is 512 bytes or less in pools of its own (pymalloc), 16 KB each at a multiple of that, in memory it
 * maps for itself; what is bigger is malloc's. A pool begins with a header whose numbers have to agree with each other
 * (its blocks' size, how far it is filled, how many are in use), so the pools are found by looking at every 16 KB of the
 * program's own memory, without knowing where the interpreter keeps its list of them: that has moved with nearly every
 * version. Free blocks are in a list that begins in the header; all others are in use.
 *
 * A block is an object if it has a reference count and a type where one has them (py_describe). The others belong to an
 * object that points to them: a list's items, a dict's table. They are counted with it.
 */
#define PY_POOL      KB(16)
#define PY_POOL_HEAD 48
#define PY_SMALL     512
#define PY_NONE      0xffffffffu

typedef struct {
    u64 addr;
    u8 *bytes;
    u32 got;
    u32 size, count; /* of a block; how many blocks were ever given out */
    u32 first;       /* its first block's place among all blocks */
} PyPool;

typedef struct {
    u32 type; /* PY_NONE: no object; else its place in the types */
    u32 form; /* and in the forms */
    u8 off;   /* where in the block the object begins; of no object: where what is in it does */
    u8 used, claimed;
} PyBlock;

typedef struct {
    HeapType is;
    b32 leaf; /* it refers to nothing: a number, letters */
    b32 shut; /* what it refers to is the program's as a whole, and not held by who has it: a module, a class, a function */
} PyType;

/* what an object is in memory: by the built-in type its class comes from, whatever that is called */
typedef enum {
    Py_Plain,  /* its members only */
    Py_Number, /* nothing in it but a number, or bytes */
    Py_Str,
    Py_List,
    Py_Tuple,
    Py_Dict,
    Py_Set,
    Py_Deque,
    Py_Array, /* numpy's: its elements are a block of numbers, or of references */
    Py_Weak,  /* a weak reference: it doesn't hold what it leads to */
    Py_Frame, /* a generator, a coroutine: the variables of its function are behind its members */
} PyKind;

/* of each class object (two classes of one name are one type to the reader, but may be two forms) */
typedef struct {
    u32 type, kind;
    String8 base;       /* the built-in type it comes from: "int"; of a plain one empty */
    u32 members, basic; /* an object's own members, from here to there: what its built-in type doesn't have */
    u32 watchers;       /* of its own members, the one with its weak references; 0: none */
    u32 before;         /* so many bytes lie before an object: the collector's header, and a place for its dict */
    b32 inline_values;  /* its attributes are behind that, in the same block (3.13 on) */
    b32 words; /* words are behind its members, as many as it says after its class: a tuple, a context's table */
} PyForm;

typedef struct {
    Proc *p;
    Arena *arena; /* for the time of the counting */
    PyLayout l;
    PyPool *pools;                   /* by address */
    u32 pool_count, pool_last;       /* (and the one asked for last: the next block asked for is mostly in it, too) */
    u32 *pool_table, pool_table_cap; /* a pool's place + 1, by its address (open addressing) */
    Chunk *big;                      /* malloc's chunks, by address; each is one block, after the pools' */
    u8 **big_bytes;
    u32 *big_got, big_count, big_first;
    PyBlock *blocks;
    u32 *
        of; /* of a block that is no object: the object it belongs to (its block) + 1; of an object, who holds it + 1 */
    u32 block_count;
    PyType *types;
    u32 type_count, type_cap;
    PyForm *forms;
    u32 form_count, form_cap;
    u32 *refs, *parts; /* what an object refers to, and the blocks that belong to it (py_refs) */
    u32 ref_count, ref_cap, part_count, part_cap;
    b32 parts_only;  /* no references are asked for (py_counted): looking them up is most of the work */
    RtCache type_at; /* a type object's address -> its form's place + 1; 0: it is none */
    RtCache by_key;
    PyCtx names;
    b32 padded;        /* PYTHONMALLOC=debug, or developer mode: bytes before what a block is asked for (py_pad) */
    String8 program;   /* the installed package that is the program (py_installed); empty: none */
    struct PyNow *now; /* what single objects are said from: as they are now, held to be of one moment (py_now); 0: from
                          * what was read of all */
    struct PyMade *made; /* which line made each block (py_made); 0: not asked yet */
    u64 *counted;        /* of an object's block, what its type counts for it (py_counted); 0: not asked yet */
} PyCensus;

/* where the pool at an address stands in the table, or would */
internal u32 *py_pool_slot(PyCensus *c, u64 addr) {
    u32 mask = c->pool_table_cap - 1, at = (u32)((addr / PY_POOL) * 0x9e3779b97f4a7c15ull >> 32) & mask;
    while (c->pool_table[at] && c->pools[c->pool_table[at] - 1].addr != addr)
        at = (at + 1) & mask;
    return &c->pool_table[at];
}

/* The allocator's checks (PYTHONMALLOC=debug, developer mode): each block begins with how much was asked for, whose
 * allocator it is, `r`, `m` or `o`, and seven bytes 0xfd. An object too big for the pools has that twice, as it is got
 * from another allocator that is checked as well. How many bytes that is; 0: they are off */
#define PY_PAD 16u
internal b32 py_pad_here(u8 const *b, u32 got) {
    return got >= PY_PAD && GetLE(b + 8, 8) >> 8 == 0xfdfdfdfdfdfdfdull;
}
internal u32 py_pad(PyCensus const *c, u8 const *b, u32 got) {
    return !c->padded || !py_pad_here(b, got)                           ? 0
           : got >= 2 * PY_PAD && py_pad_here(b + PY_PAD, got - PY_PAD) ? 2 * PY_PAD
                                                                        : PY_PAD;
}

/*
 * All blocks are read one after the other, and meanwhile the program goes on: it frees an object and gives its place to the
 * next. So an object and what it points to, read at two times, may be of two objects, and a row would show the number of one
 * and the name of another. For a count that is no matter. What is said of a single object is read anew, though, as it is
 * now, in pieces that are read twice right after one another, all of them each time: what was the same both times was so in
 * between, all of it at once. (An object may have gone and another come with the same bytes. But then what these point to is
 * another's: so that is held to be the same, too.) What changed is tried again, and if it always does, it isn't said.
 */
typedef struct {
    u64 addr;
    u8 *bytes;        /* where it is looked at: in its block, as that was read, or by itself */
    u8 *was, *next;   /* what `bytes` was made from, and what was there right after */
    u32 n, block;     /* whose head it is; PY_NONE: no block's */
    b32 asked, twice; /* in this try; `next` was read, too */
} PyPiece;

/* n bytes that something said is made from */
typedef struct {
    u32 piece, off, n, who; /* the field's place in its row, or PY_ROW_ALL */
    u32 is;                 /* Span_... */
} PySpan;

enum {
    Span_Const, /* it doesn't change as long as the object lives: if it did, that is another object */
    Span_Place, /* a reference, or what says where one is */
    Span_Size,  /* how many it has: true for a moment, whatever comes then */
    Span_Alive, /* the count of references */
};

#define PY_ROW_ALL 0xffffffffu
#define PY_HEAD    KB(4) /* so much is read of a block at first */
#define PY_TRIES   8

typedef struct PyNow {
    Arena *arena; /* for one object, all tries */
    PyPiece *pieces;
    PySpan *spans;
    u32 piece_count, piece_cap, span_count, span_cap;
    u32 who;
    b32 on, torn;  /* between py_now_try and py_now_end; something wasn't there to read */
    u32 *of_block; /* a block's head -> its piece + 1 */
    u8 *anew;      /* of a block: is there something else by now than when all were read? */
} PyNow;

internal b32 py_alive(u64 refs) {
    return refs && !(refs >> 32 & 0xffff);
}

internal PyPiece *py_piece(PyCensus *c, u64 addr, u32 n, u8 *bytes) {
    PyNow *w = c->now;
    if (w->piece_count == w->piece_cap) {
        u32 cap = Max(w->piece_cap * 2, 256u);
        PyPiece *more = PushArrayNoZero(w->arena, PyPiece, cap);
        if (w->piece_count)
            MemCopy(more, w->pieces, w->piece_count * sizeof(PyPiece));
        w->pieces = more;
        w->piece_cap = cap;
    }
    PyPiece *it = &w->pieces[w->piece_count];
    *it = (PyPiece){ .addr = addr, .n = n, .block = PY_NONE, .asked = b_true };
    it->was = PushArrayNoZero(w->arena, u8, n);
    it->next = PushArrayNoZero(w->arena, u8, n);
    it->bytes = bytes ? bytes : PushArray(w->arena, u8, n + 8);
    u32 got = 0;
    Proc_ReadMany(c->p, &addr, &it->was, &n, &got, 1);
    if (got < n)
        return 0;
    w->piece_count++;
    return it;
}

/* the head of a block as it is now */
internal void py_block_now(PyCensus *c, u32 block, u64 addr, u8 *bytes, u32 n) {
    PyNow *w = c->now;
    u32 at = w->of_block[block];
    n = Min(n, (u32)PY_HEAD);
    if (at && at <= w->piece_count && w->pieces[at - 1].bytes == bytes) {
        w->pieces[at - 1].asked = b_true;
        return;
    }
    PyPiece *it = n ? py_piece(c, addr, n, bytes) : 0;
    if (!it) {
        w->torn = b_true;
        return;
    }
    it->block = block;
    w->of_block[block] = w->piece_count;
    /* (but for the count, and the collector's list) */
    PyBlock const *b = &c->blocks[block];
    u32 from = b->type == PY_NONE ? 0 : py_pad(c, bytes, n) + b->off + 8;
    w->anew[block] |= from < n && !MemMatch(bytes + from, it->was + from, n - from);
    MemCopy(bytes, it->was, n);
}

/* any other bytes; 0: they aren't there */
internal u8 *py_bytes_now(PyCensus *c, u64 addr, u32 n, u8 *bytes) {
    PyNow *w = c->now;
    for (u32 i = w->piece_count; i-- > 0;) {
        PyPiece *it = &w->pieces[i];
        if (addr >= it->addr && n <= it->n && addr - it->addr <= it->n - n &&
            (!bytes || bytes == it->bytes + (addr - it->addr))) {
            it->asked = b_true;
            return it->bytes + (addr - it->addr);
        }
    }
    PyPiece *it = n ? py_piece(c, addr, n, bytes) : 0;
    if (!it)
        return 0;
    MemCopy(it->bytes, it->was, n);
    return it->bytes;
}

/* what is said is made from these bytes, which were read before */
internal void py_span(PyCensus *c, u64 addr, u64 n, u32 is) {
    PyNow *w = c->now;
    if (!w || !w->on || !n)
        return;
    u32 i = w->piece_count;
    while (i > 0 && !(w->pieces[i - 1].asked && addr >= w->pieces[i - 1].addr &&
                      addr - w->pieces[i - 1].addr < w->pieces[i - 1].n))
        i--;
    if (!i)
        return;
    PyPiece const *it = &w->pieces[i - 1];
    if (w->span_count == w->span_cap) {
        u32 cap = Max(w->span_cap * 2, 512u);
        PySpan *more = PushArrayNoZero(w->arena, PySpan, cap);
        if (w->span_count)
            MemCopy(more, w->spans, w->span_count * sizeof(PySpan));
        w->spans = more;
        w->span_cap = cap;
    }
    u32 off = (u32)(addr - it->addr);
    w->spans[w->span_count++] = (PySpan){ i - 1, off, (u32)Min(n, (u64)(it->n - off)), w->who, is };
}

/* `for (u32 k = 0; py_now_try(c, k); k++)`: once more, with what was asked for the time before read in one go, twice. (The
 * first time it isn't known yet what will be asked for.) */
internal b32 py_now_try(PyCensus *c, u32 k) {
    PyNow *w = c->now;
    if (!w) {
        w = c->now = PushStruct(c->arena, PyNow);
        w->arena = ArenaAlloc(GB(4));
        w->of_block = PushArray(c->arena, u32, c->block_count + 1);
        w->anew = PushArray(c->arena, u8, c->block_count + 1);
    }
    w->on = k < PY_TRIES;
    if (!w->on)
        return b_false;
    w->who = PY_ROW_ALL;
    w->torn = b_false;
    w->span_count = 0;
    if (!k) {
        ArenaClear(w->arena);
        w->pieces = 0;
        w->spans = 0;
        w->piece_count = w->piece_cap = w->span_cap = 0;
        return b_true;
    }
    u32 count = 0;
    for (u32 i = 0; i < w->piece_count; i++)
        if (w->pieces[i].asked)
            w->pieces[count++] = w->pieces[i];
    w->piece_count = count;
    ArenaTemp t = ScratchGet(0, 0);
    u64 *src = PushArrayNoZero(t.arena, u64, count * 2 + 1);
    u8 **dst = PushArrayNoZero(t.arena, u8 *, count * 2 + 1);
    u32 *want = PushArrayNoZero(t.arena, u32, count * 2 + 1), *got = PushArray(t.arena, u32, count * 2 + 1);
    for (u32 i = 0; i < count; i++) {
        PyPiece const *it = &w->pieces[i];
        src[i] = src[count + i] = it->addr;
        want[i] = want[count + i] = it->n;
        dst[i] = it->was;
        dst[count + i] = it->next;
    }
    Proc_ReadMany(c->p, src, dst, want, got, count * 2);
    u32 kept = 0;
    for (u32 i = 0; i < count; i++) {
        PyPiece it = w->pieces[i];
        if (got[i] < it.n || got[count + i] < it.n)
            continue; /* (asked for again it is read by itself) */
        MemCopy(it.bytes, it.was, it.n);
        it.asked = b_false;
        it.twice = b_true;
        w->pieces[kept++] = it;
        if (it.block != PY_NONE)
            w->of_block[it.block] = kept;
    }
    w->piece_count = kept;
    ScratchRelease(t);
    return b_true;
}

/* Was all of one moment? bad: of `count` fields, those that weren't. last: what may change at any time is let pass */
internal b32 py_now_same(PyCensus *c, b32 last, u8 *bad, u32 count) {
    PyNow *w = c->now;
    b32 same = !w->torn;
    if (count)
        MemZero(bad, count);
    b32 all = same;
    for (u32 i = 0; i < w->span_count && same; i++) {
        PySpan const *span = &w->spans[i];
        PyPiece const *it = &w->pieces[span->piece];
        if (it->twice && (span->is == Span_Alive ? py_alive(GetLE(it->next + span->off, 8))
                                                 : MemMatch(it->was + span->off, it->next + span->off, span->n)))
            continue;
        if (it->twice && span->is == Span_Size && last)
            continue;
        all = b_false;
        if (span->who >= count)
            same = b_false;
        else
            bad[span->who] |= span->is == Span_Place || !it->twice ? 2 : 1;
    }
    /* (what can't change did, and the reference to it is the same: the row is another object's by now) */
    for (u32 i = 0; i < count && same; i++)
        same = bad[i] != 1;
    for (u32 i = 0; i < count && !same; i++)
        bad[i] = 1;
    return same && (all || last);
}

internal void py_now_end(PyCensus *c) {
    if (c->now)
        c->now->on = b_false;
}

/* the block an address is in: its place, and where it begins; PY_NONE if in none */
internal u32 py_block_at(PyCensus *c, u64 addr, u64 *start) {
    u32 in = *py_pool_slot(c, addr & ~(u64)(PY_POOL - 1));
    if (in) {
        PyPool *pool = &c->pools[in - 1];
        u64 off = addr - pool->addr;
        if (c->now && c->now->on) { /* (emptied, it may have been given to blocks of another size) */
            u8 const *its = py_bytes_now(c, pool->addr + 36, 4, pool->bytes + 36);
            if (!its || (GetLE(its, 4) + 1) * 16 != pool->size)
                return PY_NONE;
        }
        if (off < PY_POOL_HEAD || (off - PY_POOL_HEAD) / pool->size >= pool->count)
            return PY_NONE;
        u32 at = (u32)((off - PY_POOL_HEAD) / pool->size);
        *start = pool->addr + PY_POOL_HEAD + (u64)at * pool->size +
                 py_pad(c, pool->bytes + PY_POOL_HEAD + (usize)at * pool->size, pool->size);
        return addr < *start ? PY_NONE : pool->first + at;
    }
    u32 at = SortedAfter(c->big, c->big_count, addr, addr);
    if (!at || addr >= c->big[at - 1].addr + c->big[at - 1].size)
        return PY_NONE;
    *start = c->big[at - 1].addr + py_pad(c, c->big_bytes[at - 1], c->big_got[at - 1]);
    return addr < *start ? PY_NONE : c->big_first + at - 1;
}

/* a block's bytes, as they were read */
internal u8 const *py_block_bytes(PyCensus *c, u32 block, u64 *size, u32 *got) {
    u8 *bytes;
    u64 addr;
    if (block >= c->big_first) {
        u32 at = block - c->big_first;
        *size = c->big[at].size;
        *got = c->big_got[at];
        bytes = c->big_bytes[at];
        addr = c->big[at].addr;
    } else {
        PyPool *pool = &c->pools[c->pool_last];
        if (block < pool->first || block - pool->first >= pool->count) {
            c->pool_last = SortedAfter(c->pools, c->pool_count, first, block) - 1;
            pool = &c->pools[c->pool_last];
        }
        *size = *got = pool->size;
        bytes = pool->bytes + PY_POOL_HEAD + (usize)(block - pool->first) * pool->size;
        addr = pool->addr + PY_POOL_HEAD + (u64)(block - pool->first) * pool->size;
    }
    if (c->now && c->now->on)
        py_block_now(c, block, addr, bytes, *got);
    u32 pad = py_pad(c, bytes, *got);
    if (pad) {
        /* (its highest byte first; behind what was asked for there is the allocator's own again) */
        u64 asked = 0;
        for (u32 i = 0; i < 8; i++)
            asked = asked << 8 | bytes[pad - PY_PAD + i];
        *got = (u32)Min((u64)(*got - pad), asked);
    }
    return bytes + pad;
}

/* bytes of the program: from what was read already, if they are there, or as they are now (py_now) */
internal u8 const *py_bytes(PyCensus *c, u64 addr, u32 n) {
    u64 start = 0, size;
    u32 got, block = py_block_at(c, addr, &start);
    if (block != PY_NONE) {
        u8 const *bytes = py_block_bytes(c, block, &size, &got);
        if (addr + n <= start + got)
            return c->now && c->now->on ? py_bytes_now(c, addr, n, (u8 *)bytes + (addr - start))
                                        : bytes + (addr - start);
    }
    return c->now && c->now->on ? py_bytes_now(c, addr, n, 0) : Rt_ReadBytes(c->p, c->arena, addr, n);
}

/* a str object's text, if it is a short plain one */
internal String8 py_str_at(PyCensus *c, u64 addr) {
    u8 const *head = addr && !(addr & 7) ? py_bytes(c, addr, 56) : 0;
    u32 kind = 0, at = head ? py_str_data(&c->l, head, 56, &kind) : 0;
    u64 n = head ? GetLE(head + c->l.str_length, 8) : 0;
    if (!at || kind != 1 || n > 4096)
        return Str8(0, 0);
    u8 const *text = py_bytes(c, addr + at, (u32)n);
    py_span(c, addr + 8, 8, Span_Const);
    py_span(c, addr + c->l.str_length, 8, Span_Const);
    py_span(c, addr + at, n, Span_Const);
    return text ? Str8Copy(c->arena, Str8((u8 *)text, n)) : Str8(0, 0);
}

/* what a dict has under a key that is a str; 0: nothing (its table as it is since 3.11: py_dict_keys) */
internal u64 py_dict_get(PyCensus *c, u64 dict, String8 key) {
    u8 const *d = dict && !(dict & 7) ? py_bytes(c, dict, c->l.dict_values + 8) : 0;
    u64 keys = d ? GetLE(d + c->l.dict_keys, 8) : 0, values = d ? GetLE(d + c->l.dict_values, 8) : 0;
    u8 const *k = keys && !(keys & 7) ? py_bytes(c, keys, 32) : 0;
    if (!k || values || k[8] < 3 || k[8] > 24 || k[9] > 27 || k[10] > 1)
        return 0;
    u64 used = GetLE(k + 24, 8), entry = k[10] ? 16 : 24, at = keys + 32 + (1ull << k[9]);
    if (used > (1u << 16))
        return 0;
    u8 const *e = py_bytes(c, at, (u32)(used * entry));
    for (u64 i = 0; e && i < used; i++) {
        u8 const *one = e + i * entry + (k[10] ? 0 : 8);
        if (GetLE(one, 8) && Str8Match(py_str_at(c, GetLE(one, 8)), key))
            return GetLE(one + 8, 8);
    }
    return 0;
}

#define PY_TYPE_DICT  264 /* tp_dict, and tp_flags (168): where they are in every version since 3.8 */
#define PY_HEAP_TYPE  (1ull << 9)
#define PY_COLLECTED  (1ull << 14)
#define PY_PRE_HEADER (3ull << 3) /* its dict's place, or that of its weak references, is before the object */

#define PY_TYPE_BASE 256 /* tp_base */
#define PY_TYPE_WEAK 208 /* tp_weaklistoffset */

/* what an object of a type is in memory, and how many bytes of it are its built-in type's */
internal u32 py_kind(PyCensus *c, u64 type, u64 flags, u32 *basic, String8 *base) {
    static struct {
        u64 flag;
        u32 kind;
    } const flagged[] = { { 1ull << 24, Py_Number }, { 1ull << 25, Py_List }, { 1ull << 26, Py_Tuple },
                          { 1ull << 27, Py_Number }, { 1ull << 28, Py_Str },  { 1ull << 29, Py_Dict } };
    static struct {
        char const *name;
        u32 kind;
    } const named[] = { { "float", Py_Number },
                        { "complex", Py_Number },
                        { "set", Py_Set },
                        { "frozenset", Py_Set },
                        { "generator", Py_Frame },
                        { "coroutine", Py_Frame },
                        { "async_generator", Py_Frame },
                        { "collections.deque", Py_Deque },
                        { "numpy.ndarray", Py_Array },
                        { "weakref.ReferenceType", Py_Weak } };
    u64 flag = 0;
    u32 kind = Py_Plain;
    for (u32 i = 0; i < ArrayCount(flagged); i++)
        if (flags & flagged[i].flag)
            flag = flagged[i].flag, kind = flagged[i].kind;
    u64 at = type;
    for (u32 steps = 0; steps < 64 && at; steps++) {
        u8 const *t = py_bytes(c, at, PY_TYPE_DICT + 8);
        if (!t)
            break;
        u64 up = GetLE(t + PY_TYPE_BASE, 8);
        *basic = (u32)Min(GetLE(t + 32, 8), (u64)MB(1));
        if (flag) {
            u8 const *above = up ? py_bytes(c, up, PY_TYPE_DICT + 8) : 0;
            if (!above || !(GetLE(above + 168, 8) & flag)) {
                *base = py_type_name(&c->names, at);
                return kind;
            }
        } else {
            /* (a class of the program's may be called so, too: its name has no module in it, a C module's has) */
            String8 name = py_type_name(&c->names, at);
            b32 theirs = GetLE(t + 168, 8) & PY_HEAP_TYPE && Str8FindByte(name, '.') == STR8_NOT_FOUND;
            for (u32 i = 0; i < ArrayCount(named); i++)
                if (!theirs && Str8Match(name, Str8C(named[i].name))) {
                    *base = name;
                    return named[i].kind;
                }
        }
        at = up;
    }
    *basic = 16; /* (object's: its count and its type) */
    return Py_Plain;
}

/* the type whose object is at `addr`: its place in the forms, PY_NONE if no type is there */
internal u32 py_form_at(PyCensus *c, u64 addr) {
    if (addr < 0x10000 || (addr & 7) || addr >> PY_ADDR_BITS)
        return PY_NONE;
    b32 found;
    u64 *slot = Rt_CacheSlot(&c->type_at, addr, &found);
    if (found)
        return *slot ? (u32)*slot - 1 : PY_NONE;
    String8 name = py_type_name(&c->names, addr);
    u8 const *t = name.size ? py_bytes(c, addr, PY_TYPE_DICT + 8) : 0;
    u32 at = PY_NONE;
    if (t) {
        u64 flags = GetLE(t + (c->l.tp_flags ? c->l.tp_flags : 168), 8);
        String8 module = Str8(0, 0);
        if (flags & PY_HEAP_TYPE)
            module = py_str_at(c, py_dict_get(c, GetLE(t + PY_TYPE_DICT, 8), Str8Lit("__module__")));
        usize dot = Str8FindByteRev(name, '.');
        if (dot != STR8_NOT_FOUND) {
            if (!module.size)
                module = Str8Prefix(name, dot);
            name = Str8Skip(name, dot + 1);
        }
        if (!module.size)
            module = Str8Lit("builtins");
        static char const *const buffers[] = { "bytes", "bytearray" };
        static char const *const leaves[] = { "str", "int", "float", "bytes", "bool", "complex", "NoneType" };
        b32 leaf = b_false;
        for (u32 i = 0; i < ArrayCount(leaves); i++)
            leaf = leaf || (Str8Match(module, Str8Lit("builtins")) && Str8Match(name, Str8C(leaves[i])));
        HeapType is = { .key = Str8F(c->arena, "%.*s.%.*s", Str8Expand(module), Str8Expand(name)),
                        .module = module,
                        .name = name,
                        .whose = Whose_Library,
                        .kind = Type_Value };
        for (u32 i = 0; i < ArrayCount(buffers); i++)
            if (Str8Match(module, Str8Lit("builtins")) && Str8Match(name, Str8C(buffers[i])))
                is.kind = Type_Bytes;
        /* (a class made twice is one to the reader) */
        b32 known;
        u64 *key = Rt_CacheSlot(&c->by_key, Str8Hash(is.key), &known);
        if (key && known) {
            at = (u32)*key - 1;
        } else {
            if (c->type_count == c->type_cap) {
                u32 cap = Max(c->type_cap * 2, 256u);
                PyType *more = PushArray(c->arena, PyType, cap);
                if (c->type_count)
                    MemCopy(more, c->types, c->type_count * sizeof(PyType));
                c->types = more;
                c->type_cap = cap;
            }
            at = c->type_count++;
            static char const *const shuts[] = { "module", "type", "function", "code", "frame", "method" };
            b32 shut = b_false;
            for (u32 i = 0; i < ArrayCount(shuts); i++)
                shut = shut || (Str8Match(module, Str8Lit("builtins")) && Str8Match(name, Str8C(shuts[i])));
            c->types[at] = (PyType){ .is = is, .leaf = leaf, .shut = shut };
            if (key)
                *key = at + 1;
        }
        if (c->form_count == c->form_cap) {
            u32 cap = Max(c->form_cap * 2, 256u);
            PyForm *more = PushArray(c->arena, PyForm, cap);
            if (c->form_count)
                MemCopy(more, c->forms, c->form_count * sizeof(PyForm));
            c->forms = more;
            c->form_cap = cap;
        }
        PyForm form = { .type = at,
                        .basic = (u32)Min(GetLE(t + 32, 8), (u64)MB(1)),
                        .watchers = (u32)GetLE(t + PY_TYPE_WEAK, 8),
                        .before = (flags & PY_COLLECTED ? 16 : 0) + (flags & PY_PRE_HEADER ? 16 : 0),
                        .inline_values = c->l.tp_flags && flags & PY_INLINE_VALUES,
                        .words = GetLE(t + 40, 8) == 8 /* tp_itemsize */ };
        form.kind = py_kind(c, addr, flags, &form.members, &form.base);
        c->forms[c->form_count] = form;
        at = c->form_count++;
    }
    if (slot)
        *slot = at == PY_NONE ? 0 : at + 1;
    return at;
}

/* the object in a block, if there is one: after the collector's header, or that and a place for its dict */
internal PyBlock py_block_read(PyCensus *c, u8 const *b, u64 size) {
    for (u32 off = 0; off <= 32 && off + 16 <= size; off += 16) {
        u64 refs = GetLE(b + off, 8);
        /* (the count is in the lower half; an address in its place is not one) */
        if (!refs || (refs >> 32 & 0xffff))
            continue;
        u32 form = py_form_at(c, GetLE(b + off + 8, 8));
        /* (where the heap is low in the memory, an address looks like a count: then the place must be right, too) */
        if (form != PY_NONE && c->forms[form].before == off)
            return (PyBlock){ c->forms[form].type, form, (u8)off, 1, 0 };
    }
    return (PyBlock){ .type = PY_NONE, .used = 1 };
}

/* the pools there are, and what is in them */
internal void py_pools_read(PyCensus *c, Chunk const *chunks, u32 n) {
    enum {
        BATCH = 1024
    };
    Mappings maps = Proc_Maps(c->p, c->arena);
    u32 cap = 0;
    u8 *heads = PushArrayNoZero(c->arena, u8, BATCH * PY_POOL_HEAD);
    u64 src[BATCH];
    u8 *dst[BATCH];
    u32 want[BATCH], got[BATCH];
    for (u32 i = 0; i < BATCH; i++) {
        dst[i] = heads + (usize)i * PY_POOL_HEAD;
        want[i] = PY_POOL_HEAD;
    }
    for (u32 m = 0; m < maps.count; m++) {
        Mapping const *map = &maps.maps[m];
        if (!map->anonymous || !map->readable || !map->writable ||
            (map->path.size && map->path.str[0] == '[' && !Str8HasPrefix(map->path, Str8Lit("[anon"))))
            continue;
        for (u64 at = AlignUpPow2(map->lo, PY_POOL); at + PY_POOL <= map->hi;) {
            u32 count = 0;
            for (; count < BATCH && at + PY_POOL <= map->hi; at += PY_POOL) {
                /* (not in one of malloc's own) */
                u32 k = SortedAfter(chunks, n, addr, at);
                if (k && at < chunks[k - 1].addr + chunks[k - 1].size && chunks[k - 1].size > PY_POOL) {
                    at = AlignUpPow2(chunks[k - 1].addr + chunks[k - 1].size, PY_POOL) - PY_POOL;
                    continue;
                }
                src[count++] = at;
            }
            Proc_ReadMany(c->p, src, dst, want, got, count);
            for (u32 i = 0; i < count; i++) {
                /* ref, freeblock, nextpool, prevpool; arenaindex, szidx, nextoffset, maxnextoffset */
                u8 const *h = dst[i];
                u64 used = GetLE(h, 8), size = (GetLE(h + 36, 4) + 1) * 16;
                u64 next = GetLE(h + 40, 4), most = GetLE(h + 44, 4);
                if (got[i] < PY_POOL_HEAD || size > PY_SMALL || !used || used > (PY_POOL - PY_POOL_HEAD) / size ||
                    most != PY_POOL - size || next < PY_POOL_HEAD || next > PY_POOL || (next - PY_POOL_HEAD) % size ||
                    used > (next - PY_POOL_HEAD) / size)
                    continue;
                if (c->pool_count == cap) {
                    cap = Max(cap * 2, 1024u);
                    PyPool *more = PushArrayNoZero(c->arena, PyPool, cap);
                    if (c->pool_count)
                        MemCopy(more, c->pools, c->pool_count * sizeof(PyPool));
                    c->pools = more;
                }
                c->pools[c->pool_count++] =
                    (PyPool){ .addr = src[i], .size = (u32)size, .count = (u32)((next - PY_POOL_HEAD) / size) };
            }
        }
    }
    c->pool_table_cap = 64;
    while (c->pool_table_cap < c->pool_count * 2)
        c->pool_table_cap *= 2;
    c->pool_table = PushArray(c->arena, u32, c->pool_table_cap);
    for (u32 from = 0; from < c->pool_count; from += BATCH) {
        u32 count = Min((u32)BATCH, c->pool_count - from);
        for (u32 i = 0; i < count; i++) {
            PyPool *pool = &c->pools[from + i];
            src[i] = pool->addr;
            dst[i] = pool->bytes = PushArrayNoZero(c->arena, u8, PY_POOL + 8);
            want[i] = PY_POOL;
        }
        Proc_ReadMany(c->p, src, dst, want, got, count);
        for (u32 i = 0; i < count; i++) {
            PyPool *pool = &c->pools[from + i];
            pool->got = got[i];
            if (got[i] < PY_POOL)
                pool->count = 0; /* gone meanwhile */
            pool->first = c->block_count;
            c->block_count += pool->count;
            *py_pool_slot(c, pool->addr) = from + i + 1;
        }
    }
}

/* Before 3.13 an instance's values are in a block of their own, which the instance points to from before its header (a
 * place that has its dict, once it has one). They begin a little into that block, and what is before them is never written:
 * there is what was there before, and it may look like an object. So these blocks are known by their instances alone */
internal void py_values_mark(PyCensus *c) {
    if (c->l.version >= 0x030d0000)
        return;
    for (u32 i = 0; i < c->block_count; i++) {
        if (c->blocks[i].type == PY_NONE || c->blocks[i].off != 32)
            continue;
        u64 size, start = 0;
        u32 got;
        u8 const *b = py_block_bytes(c, i, &size, &got);
        u64 word = GetLE(b + 8, 8);
        if (!(word & 1)) /* (a dict's address, or none; the values' has 1 taken off) */
            continue;
        word++;
        u32 at = py_block_at(c, word, &start);
        if (at != PY_NONE && at != i && c->blocks[at].used && word - start < 256)
            c->blocks[at] = (PyBlock){ .type = PY_NONE, .off = (u8)(word - start), .used = 1 };
    }
}

/* Why a Python can't be read by type, ever; empty: it can. 3.12, 3.13 and 3.14 were held against what they say of
 * themselves (tests/py_truth.py). Before, a str was laid out otherwise, and in 3.15 a list and a tuple are */
internal String8 py_never(Arena *arena, PyLayout const *l) {
    if (l->no_gil)
        return Str8Lit("a Python built without the global lock (free-threaded) is not read by type");
    if (l->version && (l->version < 0x030c0000 || l->version >= 0x030f0000))
        return Str8F(arena, "Python %u.%u is not read by type (3.12, 3.13 and 3.14 are)",
                     (u32)(l->version >> 24) & 0xff, (u32)(l->version >> 16) & 0xff);
    return Str8(0, 0);
}

/* are the allocator's checks on (py_pad)? */
internal b32 py_padded(PyCensus *c) {
    u32 seen = 0, padded = 0;
    for (u32 i = 0; i < c->pool_count && seen < 4096; i++)
        for (u32 k = 0; k < c->pools[i].count && k < 16 && c->pools[i].size >= 32; k++, seen++)
            padded += py_pad_here(c->pools[i].bytes + PY_POOL_HEAD + (usize)k * c->pools[i].size, c->pools[i].size);
    for (u32 i = 0; i < c->big_count && !c->pool_count && seen < 4096; i++)
        if (c->big_got[i] >= 32)
            seen++, padded += py_pad_here(c->big_bytes[i], c->big_got[i]);
    return padded > seen / 2;
}

/* everything read, and each block told for what it is; false: this is not a Python whose memory is known */
internal b32 py_census(PyCensus *c, Proc *p, Arena *arena, Chunk const *chunks, u32 n) {
    enum {
        BATCH = 1024
    };
    u64 const most = GB(2),
              each = MB(64); /* read of all of malloc's chunks, and of one: past it a chunk counts, but not
                                            * what it points to */
    *c = (PyCensus){ .p = p, .arena = arena, .l = py_layout(p, arena) };
    if (!c->l.version || py_never(arena, &c->l).size)
        return b_false;
    c->type_at = Rt_CacheMake(arena, 1 << 18);
    c->by_key = Rt_CacheMake(arena, 1 << 16);
    c->names = (PyCtx){ p, arena, Rt_CacheMake(arena, 1 << 18) };
    py_pools_read(c, chunks, n);
    /* malloc's, but for those that are pools seen being given out (attached, each of its blocks is a chunk) */
    c->big = PushArrayNoZero(arena, Chunk, n + 1);
    for (u32 i = 0; i < n; i++) {
        if (!*py_pool_slot(c, chunks[i].addr & ~(u64)(PY_POOL - 1)))
            c->big[c->big_count++] = chunks[i];
    }
    c->big_first = c->block_count;
    c->block_count += c->big_count;
    c->big_bytes = PushArray(arena, u8 *, c->big_count + 1);
    c->big_got = PushArray(arena, u32, c->big_count + 1);
    u64 src[BATCH], total = 0;
    u32 want[BATCH];
    for (u32 from = 0; from < c->big_count; from += BATCH) {
        u32 count = Min((u32)BATCH, c->big_count - from);
        for (u32 i = 0; i < count; i++) {
            u64 size = Min(c->big[from + i].size, each);
            if (total + size > most)
                size = Min(size, 64ull);
            total += size;
            src[i] = c->big[from + i].addr;
            want[i] = (u32)size;
            c->big_bytes[from + i] = PushArray(arena, u8, size + 48);
        }
        Proc_ReadMany(p, src, c->big_bytes + from, want, c->big_got + from, count);
    }
    c->padded = py_padded(c);
    c->blocks = PushArray(arena, PyBlock, c->block_count + 1);
    c->of = PushArray(arena, u32, c->block_count + 1);
    for (u32 i = 0; i < c->pool_count; i++) {
        PyPool *pool = &c->pools[i];
        /* those in the list of the free ones: marked first (`claimed`, taken back) */
        u64 free_at = pool->count ? GetLE(pool->bytes + 8, 8) : 0;
        for (u32 steps = 0; free_at && steps <= pool->count; steps++) {
            u64 off = free_at - pool->addr;
            if (off < PY_POOL_HEAD || off >= PY_POOL || (off - PY_POOL_HEAD) % pool->size ||
                (off - PY_POOL_HEAD) / pool->size >= pool->count)
                break;
            PyBlock *b = &c->blocks[pool->first + (off - PY_POOL_HEAD) / pool->size];
            if (b->claimed)
                break;
            b->claimed = 1;
            free_at = GetLE(pool->bytes + off, 8);
        }
        for (u32 k = 0; k < pool->count; k++) {
            PyBlock *b = &c->blocks[pool->first + k];
            if (b->claimed)
                *b = (PyBlock){ .type = PY_NONE };
            else {
                u8 const *bytes = pool->bytes + PY_POOL_HEAD + (usize)k * pool->size;
                u32 pad = py_pad(c, bytes, pool->size);
                *b = py_block_read(c, bytes + pad, pool->size - pad);
            }
        }
    }
    for (u32 i = 0; i < c->big_count; i++) {
        u32 pad = py_pad(c, c->big_bytes[i], c->big_got[i]);
        c->blocks[c->big_first + i] = py_block_read(c, c->big_bytes[i] + pad, c->big_got[i] - pad);
    }
    py_values_mark(c);
    return c->pool_count || c->type_count;
}

/* is a file one of the program's own? Not what came with Python, nor what was installed */
internal b32 py_own_file(String8 file) {
    return file.size && Str8FindSubstr(file, Str8Lit("/site-packages/")) == STR8_NOT_FOUND &&
           Str8FindSubstr(file, Str8Lit("/dist-packages/")) == STR8_NOT_FOUND &&
           Str8FindSubstr(file, Str8Lit("/lib/python3")) == STR8_NOT_FOUND &&
           Str8FindSubstr(file, Str8Lit("/lib64/python3")) == STR8_NOT_FOUND && file.str[0] != '<';
}

internal String8 py_package(String8 module) {
    usize dot = Str8FindByte(module, '.');
    return dot == STR8_NOT_FOUND ? module : Str8Prefix(module, dot);
}

/* A program that was installed is a few lines in a bin folder which call a package that lies with all the others. Then that
 * package is the program: the one it was started by the name of (python -m), or that the functions of those lines are of */
internal String8 py_installed(PyCensus *c, u64 dict) {
    String8 package = py_str_at(c, py_dict_get(c, dict, Str8Lit("__package__")));
    if (package.size)
        return py_package(package);
    if (Str8FindSubstr(py_str_at(c, py_dict_get(c, dict, Str8Lit("__file__"))), Str8Lit("/bin/")) == STR8_NOT_FOUND)
        return Str8(0, 0);
    u8 const *d = py_bytes(c, dict, c->l.dict_values + 8);
    u8 const *k = d ? py_bytes(c, GetLE(d + c->l.dict_keys, 8), 32) : 0;
    u64 used = k ? GetLE(k + 24, 8) : 0, entry = k && k[10] ? 16 : 24;
    u8 const *e = used && used <= 256 && k[9] < 16
                      ? py_bytes(c, GetLE(d + c->l.dict_keys, 8) + 32 + (1ull << k[9]), (u32)(used * entry))
                      : 0;
    for (u64 i = 0; e && i < used; i++) {
        u64 value = GetLE(e + i * entry + entry - 8, 8);
        u8 const *o = value && !(value & 7) ? py_bytes(c, value, 24) : 0;
        u32 form = o ? py_form_at(c, GetLE(o + 8, 8)) : PY_NONE;
        if (form == PY_NONE || !Str8Match(c->types[c->forms[form].type].is.key, Str8Lit("builtins.function")))
            continue;
        String8 module = py_str_at(c, py_dict_get(c, GetLE(o + 16, 8), Str8Lit("__name__"))); /* func_globals */
        if (module.size && !Str8Match(module, Str8Lit("__main__")))
            return py_package(module);
    }
    return Str8(0, 0);
}

/* whose the types are: each module's file says it, and the modules are objects, too */
internal void py_whose(PyCensus *c) {
    RtCache own = Rt_CacheMake(c->arena, 1 << 14);
    String8 program = Str8(0, 0);
    b32 found;
    u64 *slot = Rt_CacheSlot(&own, Str8Hash(Str8Lit("__main__")), &found);
    if (slot)
        *slot = 1;
    for (u32 i = 0; i < c->block_count; i++) {
        PyBlock *b = &c->blocks[i];
        if (b->type == PY_NONE || !Str8Match(c->types[b->type].is.key, Str8Lit("builtins.module")))
            continue;
        u64 size;
        u32 got;
        u8 const *bytes = py_block_bytes(c, i, &size, &got);
        u64 dict = b->off + 24u <= got ? GetLE(bytes + b->off + 16, 8) : 0;
        String8 name = py_str_at(c, py_dict_get(c, dict, Str8Lit("__name__")));
        if (Str8Match(name, Str8Lit("__main__")) && !program.size)
            program = py_installed(c, dict);
        if (name.size && py_own_file(py_str_at(c, py_dict_get(c, dict, Str8Lit("__file__")))) &&
            (slot = Rt_CacheSlot(&own, Str8Hash(name), &found)))
            *slot = 1;
    }
    for (u32 i = 0; i < c->type_count; i++) {
        slot = Rt_CacheSlot(&own, Str8Hash(c->types[i].is.module), &found);
        if ((found && slot && *slot) || (program.size && Str8Match(py_package(c->types[i].is.module), program)))
            c->types[i].is.whose = Whose_Own;
    }
    c->program = program;
}

/* a word that is a reference: noted, if what is there is an object that was read (None and what else is in the
 * interpreter's file is not) */
internal void py_ref(PyCensus *c, u64 word) {
    u64 start = 0;
    if (c->parts_only)
        return;
    u32 to = word < 0x10000 || word >> PY_ADDR_BITS || word & 7 ? PY_NONE : py_block_at(c, word, &start);
    if (to == PY_NONE || !c->blocks[to].used || c->blocks[to].type == PY_NONE || word != start + c->blocks[to].off)
        return;
    if (c->ref_count == c->ref_cap) {
        u32 cap = Max(c->ref_cap * 2, 4096u), *more = PushArrayNoZero(c->arena, u32, cap);
        if (c->ref_count)
            MemCopy(more, c->refs, c->ref_count * sizeof(u32));
        c->refs = more;
        c->ref_cap = cap;
    }
    c->refs[c->ref_count++] = to;
}

/* a block that is no object and belongs to the one that points to it: a list's items, a dict's table */
internal void py_part(PyCensus *c, u64 word) {
    u64 start = 0;
    u32 to = word < 0x10000 || word >> PY_ADDR_BITS ? PY_NONE : py_block_at(c, word, &start);
    if (to == PY_NONE || !c->blocks[to].used || c->blocks[to].type != PY_NONE ||
        word - start > Max((u32)c->blocks[to].off, 64u))
        return;
    /* (one is pointed to twice at most, and soon after: a deque's first block, which is its last) */
    for (u32 i = c->part_count; i > 0 && i + 4 > c->part_count; i--)
        if (c->parts[i - 1] == to)
            return;
    if (c->part_count == c->part_cap) {
        u32 cap = Max(c->part_cap * 2, 1024u), *more = PushArrayNoZero(c->arena, u32, cap);
        if (c->part_count)
            MemCopy(more, c->parts, c->part_count * sizeof(u32));
        c->parts = more;
        c->part_cap = cap;
    }
    c->parts[c->part_count++] = to;
}

/* n references one after another at an address, `step` bytes from one to the next */
internal void py_ref_array(PyCensus *c, u64 addr, u64 n, u32 step) {
    if (c->parts_only || addr & 7 || n > MB(256) / step)
        return;
    u8 const *b = n ? py_bytes(c, addr, (u32)((n - 1) * step + 8)) : 0;
    for (u64 i = 0; b && i < n; i++)
        py_ref(c, GetLE(b + i * step, 8));
}

/* a dict's: its keys and values, in one table, or its values apart from keys that all of a class have together */
internal void py_dict_refs(PyCensus *c, u64 keys, u64 values) {
    u8 const *k = keys && !(keys & 7) ? py_bytes(c, keys, 32) : 0;
    if (!k || k[8] < 3 || k[8] > 40 || k[9] > 44 || k[10] > 2)
        return;
    u64 used = GetLE(k + 24, 8), entries = keys + 32 + (1ull << k[9]);
    if (used > (1ull << k[8]))
        return;
    if (values || k[10] == 2) {
        /* (behind a word of their own from 3.13 on; the keys are the class's) */
        py_part(c, values);
        /* (its third byte: they are in the instance itself, which has said them) */
        u8 const *v = values ? py_bytes(c, values, 8) : 0;
        if (v && !(c->l.version >= 0x030d0000 && v[2]))
            py_ref_array(c, values + (c->l.version >= 0x030d0000 ? 8 : 0), used, 8);
        return;
    }
    py_part(c, keys);
    if (k[10] == 1) {
        py_ref_array(c, entries, used * 2, 8);
    } else {
        py_ref_array(c, entries + 8, used, 24);
        py_ref_array(c, entries + 16, used, 24);
    }
}

/* A generator's: its names and what it was at when it was left, then its frame, behind which are its variables and
 * what it was in the midst of (the iterator of a `for`). Not the module's names, which are in the frame as well: it
 * doesn't hold them. How far they are filled is said by its code and its frame; if these don't agree, none is taken */
internal void py_frame_refs(PyCensus *c, PyForm const *form, u8 const *o, u32 have) {
    if (form->basic > have || form->basic < 72 + 8)
        return;
    for (u32 at = 24; at <= 40; at += 8)
        py_ref(c, GetLE(o + at, 8));
    u64 code = 0;
    for (u32 at = 72; at + 8 <= form->basic; at += 8) {
        u64 start = 0, word = GetLE(o + at, 8) & ~3ull; /* (3.14 marks in the lowest bits what isn't counted) */
        u32 to = word < 0x10000 || word >> PY_ADDR_BITS ? PY_NONE : py_block_at(c, word, &start);
        if (to == PY_NONE || !c->blocks[to].used || c->blocks[to].type == PY_NONE ||
            c->forms[c->blocks[to].form].kind == Py_Dict)
            continue;
        py_ref(c, word);
        if (!code && Str8Match(c->types[c->blocks[to].type].is.key, Str8Lit("builtins.code")))
            code = word;
    }
    u8 const *about = code ? py_bytes(c, code, 80) : 0;
    if (!about)
        return;
    u32 stack = (u32)GetLE(about + 64, 4), locals = (u32)GetLE(about + 72, 4), frame = (u32)GetLE(about + 76, 4);
    u32 room = (have - form->basic) / 8, filled = (u32)GetLE(o + form->basic - 8, 4);
    if (locals > 4096 || stack > 4096 || frame < locals + stack || frame > locals + stack + 24 || locals > room)
        return;
    if (filled < locals || filled > locals + stack || filled > room || c->l.version >= 0x030e0000)
        filled = locals; /* (3.14 has an address for it; what is behind the variables is left out) */
    for (u32 i = 0; i < filled; i++)
        py_ref(c, GetLE(o + form->basic + i * 8, 8) & ~3ull);
}

/* What an object refers to (c->refs) and what belongs to it (c->parts), by what its class says it is. A word is never
 * taken for a reference because it looks like one: the letters of a str may, and what is left in a block from before.
 * Of a C module's type it isn't known which members are references. There each that leads to where an object begins is
 * taken for one, and a block it leads to is its own, but not looked into */
internal void py_refs(PyCensus *c, u32 object) {
    c->ref_count = c->part_count = 0;
    PyBlock const *self = &c->blocks[object];
    PyForm const *form = &c->forms[self->form];
    PyLayout const *l = &c->l;
    u64 size;
    u32 got, off = self->off;
    u8 const *b = py_block_bytes(c, object, &size, &got), *o = b + off;
    u32 have = got > off ? got - off : 0;
#define WORD(at) ((at) + 8u <= have ? GetLE(o + (at), 8) : 0)
    /* before the collector's header: its dict or, before 3.13, its values (py_values_mark). The word before that is who
     * watches it, and a weak reference holds nothing */
    for (u32 at = 8; at + 16 < off; at += 8) {
        u64 word = GetLE(b + at, 8);
        if (l->version >= 0x030d0000 || !(word & 1)) {
            py_ref(c, word);
            continue;
        }
        word++;
        u64 start = 0;
        u32 to = word ? py_block_at(c, word, &start) : PY_NONE;
        if (to == PY_NONE || !c->blocks[to].used || c->blocks[to].type != PY_NONE)
            continue;
        /* (how many are set is two bytes before them, and before that which, from the last to the first) */
        u64 room = Min(word - start, 256ull);
        u8 const *before = room >= 2 ? py_bytes(c, word - room, (u32)room) : 0;
        py_part(c, word);
        for (u32 k = 0; before && k < before[room - 2] && k + 3 <= room; k++)
            py_ref_array(c, word + before[room - 3 - k] * 8, 1, 8);
    }
    switch (form->kind) {
    case Py_Number:
        break;
    case Py_Str: {
        u32 kind = 0;
        if (have >= l->str_ascii_size + 24u && !py_str_data((PyLayout *)l, o, have, &kind))
            py_part(c, WORD(l->str_ascii_size + 16u)); /* its letters, elsewhere */
    } break;
    case Py_List:
        py_part(c, WORD(l->list_items));
        py_ref_array(c, WORD(l->list_items), WORD(l->list_size), 8);
        break;
    case Py_Tuple:
        for (u64 i = 0, n = WORD(l->tuple_size); i < n && l->tuple_items + i * 8 + 8 <= have; i++)
            py_ref(c, GetLE(o + l->tuple_items + i * 8, 8));
        break;
    case Py_Dict:
        py_dict_refs(c, WORD(l->dict_keys), WORD(l->dict_values));
        break;
    case Py_Set: {
        u64 table = WORD(l->set_table), mask = WORD(l->set_mask);
        py_part(c, table);
        if (table && mask < (1ull << 32))
            py_ref_array(c, table, mask + 1, 16);
    } break;
    case Py_Deque: {
        /* blocks of 64, each with the one before it first and the one after it last */
        u64 at = WORD(24), last = WORD(32), first = WORD(40), n = WORD(16);
        for (u64 left = n; at && left;) {
            u64 in = Min(left, 64 - Min(first, 64ull));
            u8 const *block = py_bytes(c, at, 66 * 8);
            if (!block || !in)
                break;
            py_part(c, at);
            py_ref_array(c, at + 8 + first * 8, in, 8);
            left -= in;
            first = 0;
            if (at == last)
                break;
            at = GetLE(block + 65 * 8, 8);
        }
    } break;
    case Py_Array: {
        /* its elements, how many dimensions, how long each is; whose elements they are if not its own; their type, by
         * whose letter O they are references */
        u64 data = WORD(16), nd = WORD(24) & 0xffffffff, dims = WORD(32), base = WORD(48), n = 1;
        u8 const *each = nd && nd <= 64 ? py_bytes(c, dims, (u32)nd * 8) : 0;
        u8 const *descr = WORD(56) ? py_bytes(c, WORD(56), 32) : 0;
        py_ref(c, base);
        py_ref(c, WORD(56));
        py_part(c, dims);
        if (base)
            break;
        py_part(c, data);
        for (u64 i = 0; each && i < nd; i++)
            n = n > MB(64) ? n : n * Min(GetLE(each + i * 8, 8), MB(64));
        if (each && descr && descr[24] == 'O')
            py_ref_array(c, data, Min(n, MB(32)), 8);
    } break;
    case Py_Weak:
        py_ref(c, WORD(24));
        break; /* (what is called when it is gone) */
    case Py_Frame:
        py_frame_refs(c, form, o, have);
        break;
    case Py_Plain:
        break;
    }
    u32 from = Max(form->members, 16u);
    /* (its members alone, then: a tuple's or a number's are of any length, and what comes behind them is none) */
    if (form->kind != Py_Tuple && form->kind != Py_Number && form->kind != Py_Frame && form->kind != Py_Array) {
        for (u32 at = from; at + 8 <= form->basic; at += 8) {
            if (at == form->watchers)
                continue;
            py_ref(c, WORD(at));
            if (form->kind != Py_Deque)
                py_part(c, WORD(at));
        }
    }
    if (form->inline_values && form->basic + 8 <= have)
        for (u32 i = 0; i < o[form->basic]; i++) /* their room, how many, whether they are here, whether still valid */
            if (o[form->basic + 3])
                py_ref(c, WORD(form->basic + 8 + i * 8));
#undef WORD
}

typedef struct {
    RtCache by_pair;
    HeapTypeLink *items;
    u32 count, cap;
} PyLinks;

/* How many bytes the elements of numpy's array take, if they are its own and in no block that was read: a big array is in
 * a mapping of its own, and where malloc's chunks weren't seen being given out (behind a wrapper) none is a block. The
 * array says itself where they are and how many. 0: they are in a block, or another's */
internal u64 py_array_apart(PyCensus *c, u32 object, u64 *data) {
    u64 size, start = 0, span = 0;
    u32 got, off = c->blocks[object].off;
    u8 const *o = py_block_bytes(c, object, &size, &got) + off;
    if (c->forms[c->blocks[object].form].kind != Py_Array || off + 64u > got)
        return 0;
    *data = GetLE(o + 16, 8);
    u64 nd = GetLE(o + 24, 4);
    u8 const *dims = nd && nd <= 64 ? py_bytes(c, GetLE(o + 32, 8), (u32)nd * 8) : 0;
    u8 const *steps = dims ? py_bytes(c, GetLE(o + 40, 8), (u32)nd * 8) : 0;
    if (!steps || GetLE(o + 48, 8) || *data < 0x10000 || *data >> PY_ADDR_BITS ||
        py_block_at(c, *data, &start) != PY_NONE)
        return 0;
    for (u64 i = 0; i < nd; i++) {
        u64 n = GetLE(dims + i * 8, 8), step = GetLE(steps + i * 8, 8);
        if (!n || n >> 40 || step >> 40)
            return 0;
        span = Max(span, n * step);
    }
    return span >> 40 ? 0 : span;
}

/* The bytes an object is counted with: its block, the blocks that belong to it, each the first's that leads to it, and an
 * array's elements (`apart` of them, at `data`). To be asked once of each object, in their order; what it refers to is in
 * `refs` then */
internal u64 py_object_count(PyCensus *c, u32 object, u64 *apart, u64 *data) {
    u64 all, size;
    u32 got;
    (void)py_block_bytes(c, object, &all, &got);
    py_refs(c, object);
    for (u32 i = 0; i < c->part_count; i++) {
        PyBlock *part = &c->blocks[c->parts[i]];
        if (part->claimed)
            continue;
        part->claimed = 1;
        c->of[c->parts[i]] = object + 1;
        (void)py_block_bytes(c, c->parts[i], &size, &got);
        all += size;
    }
    *data = 0;
    *apart = py_array_apart(c, object, data);
    return all + *apart;
}

/* what an object refers to (`refs`), as links from type to type */
internal void py_object_links(PyCensus *c, PyLinks *links, u32 object) {
    u32 owner = c->blocks[object].type;
    for (u32 i = 0; i < c->ref_count; i++) {
        u32 to = c->blocks[c->refs[i]].type;
        b32 found;
        if (links->count == links->cap)
            break;
        u64 *slot = Rt_CacheSlot(&links->by_pair, ((u64)owner << 32 | to) + 1, &found);
        if (!slot)
            continue;
        if (!found) {
            links->items[links->count++] = (HeapTypeLink){ owner, to, 0 };
            *slot = links->count;
        }
        links->items[*slot - 1].count++;
    }
}

/* What the program's own objects hold: from each of them along the pointers, through what isn't the program's, all of
 * them a step at a time, so that what two could hold is the nearer one's. Each object is held once */
internal void py_holds(PyCensus *c) {
    u32 *queue = PushArrayNoZero(c->arena, u32, c->block_count + 1), head = 0, tail = 0;
    /* (`of`, of an object: the type it is held by + 1) */
    for (u32 i = 0; i < c->block_count; i++)
        if (c->blocks[i].type != PY_NONE && c->types[c->blocks[i].type].is.whose == Whose_Own) {
            c->of[i] = c->blocks[i].type + 1;
            queue[tail++] = i;
        }
    while (head < tail) {
        u32 object = queue[head++], holder = c->of[object] - 1;
        py_refs(c, object);
        for (u32 i = 0; i < c->ref_count; i++) {
            u32 to = c->refs[i];
            PyType const *type = &c->types[c->blocks[to].type];
            if (c->of[to] || type->shut)
                continue;
            c->of[to] = holder + 1;
            if (!type->leaf)
                queue[tail++] = to;
        }
    }
    for (u32 i = 0; i < c->block_count; i++) {
        PyBlock const *b = &c->blocks[i];
        u32 object = b->type != PY_NONE ? i : c->of[i] - 1; /* (a part: its object's) */
        if (!b->used || (b->type == PY_NONE && !b->claimed))
            continue;
        u32 holder = c->of[object], type = c->blocks[object].type;
        if (!holder || c->types[type].is.whose == Whose_Own)
            continue;
        u64 size;
        u32 got;
        (void)py_block_bytes(c, i, &size, &got);
        u64 data;
        if (b->type != PY_NONE)
            size += py_array_apart(c, i, &data);
        c->types[holder - 1].is.holds += size;
        c->types[type].is.held += size;
    }
}

/* What is asked of single objects comes several times in a moment, a page six times: one reading serves all of it, while one
 * question follows the other, and for longer the longer it took (a heap of a million objects a second). It is let go when the
 * next comes, when the types are counted, and at once if there is no room for it */
typedef struct {
    Proc *p;
    Arena *arena;
    PyCensus c;
    u64 at_ms, used_ms; /* when it was read, and last asked for */
    u64 took_ms;        /* to read it, and to answer the first that asked */
    b32 whole;
} PyMoment;

internal PyMoment Py_Moment;

internal void py_moment_end(void) {
    if (Py_Moment.c.now)
        ArenaRelease(Py_Moment.c.now->arena);
    if (Py_Moment.arena)
        ArenaRelease(Py_Moment.arena);
    Py_Moment = (PyMoment){ 0 };
}

/* the objects as they are now, or were a moment ago; 0: they can't be read. Done with, py_moment_done */
internal PyCensus *py_moment(Proc *p, Chunk const *chunks, u32 n) {
    enum {
        MOMENT_MS = 250,
        TIMES = 3
    };
    PyMoment *m = &Py_Moment;
    u64 now = OS_NowMs();
    if (m->arena && m->p == p &&
        (Proc_HoldAgain() ||
         (now - m->used_ms < MOMENT_MS && now - m->at_ms < Max((u64)MOMENT_MS, m->took_ms * TIMES)))) {
        return m->whole ? &m->c : 0;
    }
    py_moment_end();
    m->p = p;
    m->arena = ArenaAlloc(GB(64));
    Proc_HoldAside(b_true);
    m->whole = py_census(&m->c, p, m->arena, chunks, n);
    if (m->whole)
        py_whose(&m->c);
    Proc_HoldAside(b_false);
    m->at_ms = now;
    m->used_ms = OS_NowMs();
    return m->whole ? &m->c : 0;
}

internal void py_moment_done(void) {
    PyMoment *m = &Py_Moment;
    if (!m->arena)
        return;
    if (ArenaPos(m->arena) > MB(128) && ArenaPos(m->arena) > Min(GB(1), Rt_MemoryFree() / 4)) {
        py_moment_end();
        return;
    }
    m->used_ms = OS_NowMs();
    m->took_ms = m->took_ms ? m->took_ms : Max(m->used_ms - m->at_ms, 1ull);
}

internal b32 py_types(Proc *p, Chunk const *chunks, u32 n, Arena *arena, HeapTypes *out) {
    enum {
        LINKS = HEAP_LINKS_MOST
    };
    py_moment_end();
    Arena *aside = ArenaAlloc(GB(64));
    PyCensus c;
    MemZero(out, sizeof(*out));
    if (!py_census(&c, p, aside, chunks, n)) {
        out->never = py_never(arena, &c.l);
        ArenaRelease(aside);
        return b_false;
    }
    py_whose(&c);
    u64 heap_lo = 0, heap_hi = 0;
    Mappings maps = Proc_Maps(p, aside);
    for (u32 i = 0; i < maps.count; i++)
        if (Str8Match(maps.maps[i].path, Str8Lit("[heap]")))
            heap_lo = maps.maps[i].lo, heap_hi = maps.maps[i].hi;
    PyLinks links = { .by_pair = Rt_CacheMake(aside, 2 * LINKS), .cap = LINKS };
    links.items = PushArrayNoZero(arena, HeapTypeLink, LINKS);
    u64 size;
    u32 got;
    for (u32 i = 0; i < c.block_count; i++) {
        PyBlock *b = &c.blocks[i];
        if (!b->used || b->type == PY_NONE)
            continue;
        u64 data, apart;
        c.types[b->type].is.count++;
        c.types[b->type].is.bytes += py_object_count(&c, i, &apart, &data);
        py_object_links(&c, &links, i);
        if (apart && data >= heap_lo && data < heap_hi)
            out->malloc_bytes += apart; /* (what is in a mapping of its own is in nobody's count) */
    }
    py_holds(&c);
    /* what no object was found to point to: the interpreter's own, or a C module's */
    HeapType rest = { .key = Str8Lit("no object"),
                      .name = Str8Lit("memory that is no object"),
                      .whose = Whose_Runtime,
                      .kind = Type_Other };
    u64 pooled = 0;
    for (u32 i = 0; i < c.block_count; i++) {
        PyBlock *b = &c.blocks[i];
        if (!b->used)
            continue;
        (void)py_block_bytes(&c, i, &size, &got);
        b32 mallocs = i >= c.big_first;
        b32 counted = b->type != PY_NONE || b->claimed || !mallocs;
        if (b->type == PY_NONE && !b->claimed && !mallocs)
            rest.count++, rest.bytes += size;
        if (!mallocs)
            pooled += size;
        else if (counted && !c.big[i - c.big_first].allocator)
            out->malloc_count++, out->malloc_bytes += size; /* (what is nobody's stays malloc's) */
    }
    out->types = PushArrayNoZero(arena, HeapType, c.type_count + 1);
    for (u32 i = 0; i < c.type_count; i++) {
        HeapType t = c.types[i].is;
        t.key = Str8Copy(arena, t.key);
        t.module = Str8Copy(arena, t.module);
        t.name = Str8Copy(arena, t.name);
        out->types[out->count++] = t;
    }
    out->types[out->count++] = rest;
    out->links = links.items;
    out->link_count = links.count;
    out->rooms = PushArray(arena, HeapRoom, 1);
    out->rooms[out->room_count++] =
        (HeapRoom){ Str8Lit("free in Python's pools"),
                    Str8Lit("16 KB each, for objects of one size: what is freed in one stays there for the next"),
                    (u64)c.pool_count * PY_POOL - pooled };
    out->counted = b_true;
    out->holds_known = b_true;
    out->told =
        Str8Lit("The program's own: classes of the script, and of modules that neither came with Python nor were "
                "installed.");
    ArenaRelease(aside);
    return b_true;
}

/* ---- single objects ---- */

enum {
    PY_ROW = 48,   /* fields said of one object at most: a long list's first ones */
    PY_SAYS = 60,  /* letters of a str */
    PY_BASES = 16, /* classes above a class that are asked for its members */
};

/* where an object is */
internal u64 py_addr(PyCensus *c, u32 block) {
    u32 off = c->blocks[block].off;
    if (block >= c->big_first) {
        u32 at = block - c->big_first;
        return c->big[at].addr + py_pad(c, c->big_bytes[at], c->big_got[at]) + off;
    }
    PyPool *pool = &c->pools[SortedAfter(c->pools, c->pool_count, first, block) - 1];
    u64 at = PY_POOL_HEAD + (u64)(block - pool->first) * pool->size;
    return pool->addr + at + py_pad(c, pool->bytes + at, pool->size) + off;
}

/* how far in its block it begins: behind the allocator's checks and what Python keeps before it */
internal u64 py_before(PyCensus *c, u32 block, u64 addr) {
    if (block >= c->big_first)
        return addr - c->big[block - c->big_first].addr;
    PyPool *pool = &c->pools[SortedAfter(c->pools, c->pool_count, first, block) - 1];
    return addr - (pool->addr + PY_POOL_HEAD + (u64)(block - pool->first) * pool->size);
}

/* the object at an address: its block, PY_NONE if none that was read begins there */
internal u32 py_object_at(PyCensus *c, u64 addr) {
    u64 start = 0;
    u32 at = addr < 0x10000 || addr >> PY_ADDR_BITS || addr & 7 ? PY_NONE : py_block_at(c, addr, &start);
    if (at != PY_NONE && c->now && c->now->on) {
        /* (what is there now needn't be what was) */
        u64 size;
        u32 got;
        u8 const *b = py_block_bytes(c, at, &size, &got);
        PyBlock is = py_block_read(c, b, got), *was = &c->blocks[at];
        if (is.type != PY_NONE && addr == start + is.off) {
            *was = (PyBlock){ is.type, is.form, is.off, 1, was->claimed };
            py_span(c, addr, 8, Span_Alive);
            py_span(c, addr + 8, 8, Span_Const);
        } else {
            return PY_NONE;
        }
    }
    return at != PY_NONE && c->blocks[at].used && c->blocks[at].type != PY_NONE && addr == start + c->blocks[at].off
               ? at
               : PY_NONE;
}

/* an object in a few words: `42`, `"rent"`, `list, 3 items`; of an instance its class */
internal String8 py_says(PyCensus *c, Arena *arena, u64 addr) {
    u32 at = py_object_at(c, addr);
    u64 size;
    u32 got = 0, have;
    u8 const *o;
    if (at != PY_NONE) {
        o = py_block_bytes(c, at, &size, &got) + c->blocks[at].off;
        have = got - Min(got, (u32)c->blocks[at].off);
        have = c->now && c->now->on ? Min(have, (u32)PY_HEAD - 64) : have; /* (it shows the beginning only) */
    } else {
        /* (None, True, the small numbers: in the interpreter's file; or what came since all were read) */
        have = 64;
        o = addr & 7 || addr < 0x10000 || addr >> PY_ADDR_BITS ? 0 : py_bytes(c, addr, have);
        if (o && !py_alive(GetLE(o, 8)))
            o = 0;
        py_span(c, addr, 8, Span_Alive);
        py_span(c, addr + 8, 8, Span_Const);
    }
    if (!o)
        return Str8(0, 0);
    u32 kind = 0, data = 0;
    /* (of a class made from one of them, too) */
    String8 base = at != PY_NONE ? c->forms[c->blocks[at].form].base : py_type_name(&c->names, GetLE(o + 8, 8));
    static char const *const constant[] = { "str", "int", "float", "bytes", "complex" };
    u32 changes = Span_Size;
    for (u32 i = 0; i < ArrayCount(constant); i++)
        changes = Str8Match(base, Str8C(constant[i])) ? Span_Const : changes;
    if (have > 16)
        py_span(c, addr + 16, changes == Span_Const ? Min(have, 1024u) - 16 : Min(have, 64u) - 16, changes);
    if (have >= c->l.str_length + 8u && Str8Match(base, Str8Lit("str"))) {
        u64 n = GetLE(o + c->l.str_length, 8);
        data = py_str_data(&c->l, o, have, &kind);
        if (data && at == PY_NONE && n * kind > have - data) { /* (more than was read of it) */
            u32 some = (u32)Min(n, (u64)PY_SAYS + 1) * kind;
            u8 const *text = py_bytes(c, addr + data, some);
            py_span(c, addr + data, some, Span_Const);
            return text ? Str8Copy(arena, py_text(c->arena, text, some / kind, kind, PY_SAYS)) : Str8(0, 0);
        }
        if (data && data < have)
            return Str8Copy(arena, py_text(c->arena, o + data, Min(n, (u64)(have - data) / kind), kind, PY_SAYS));
        /* (of a class made from str the letters are elsewhere) */
        u64 letters = !data && have >= c->l.str_ascii_size + 24u ? GetLE(o + c->l.str_ascii_size + 16, 8) : 0;
        u32 some = (u32)Min(n, (u64)PY_SAYS + 1) * kind;
        u8 const *text = letters && (kind == 1 || kind == 2 || kind == 4) && some ? py_bytes(c, letters, some) : 0;
        py_span(c, letters, some, Span_Const);
        return text ? Str8Copy(arena, py_text(c->arena, text, some / kind, kind, PY_SAYS)) : Str8(0, 0);
    }
    if (Str8Match(base, Str8Lit("bytes")) && have > c->l.bytes_data) {
        u64 n = Min(GetLE(o + c->l.bytes_size, 8), (u64)(have - c->l.bytes_data));
        return Str8F(arena, "b\"%.*s\"", Str8Expand(Rt_Text(c->arena, o + c->l.bytes_data, n, PY_SAYS)));
    }
    if (at != PY_NONE && Str8Match(base, Str8Lit("int")))
        return Str8Copy(arena, py_int(c->arena, &c->l, o, have));
    if (at != PY_NONE && Str8Match(base, Str8Lit("float")) && have >= c->l.float_val + 8) {
        f64 d;
        u64 raw = GetLE(o + c->l.float_val, 8);
        MemCopy(&d, &raw, 8);
        return Rt_Real(arena, d, 8);
    }
    String8 said = py_short(&c->names, &c->l, o, have);
    static char const *const plain[] = { "int ", "float ", "type " };
    for (u32 i = 0; i < ArrayCount(plain); i++)
        if (Str8HasPrefix(said, Str8C(plain[i])))
            said = Str8Skip(said, 4 + (i > 0) + (i > 0 && plain[i][0] == 'f'));
    usize dot = Str8FindByteRev(said, '.');
    if (at != PY_NONE && c->types[c->blocks[at].type].is.whose == Whose_Own && dot != STR8_NOT_FOUND)
        said = Str8Skip(said, dot + 1);
    /* (of what says no more than its class there is nothing to say) */
    if (at != PY_NONE && Str8Match(said, c->types[c->blocks[at].type].is.name))
        return Str8(0, 0);
    return Str8Copy(arena, said);
}

/* the object at an address, if it is one of a built-in type of that name */
internal b32 py_is(PyCensus *c, u64 addr, char const *name) {
    u32 at = py_object_at(c, addr);
    if (at == PY_NONE)
        return b_false;
    HeapType const *is = &c->types[c->blocks[at].type].is;
    return Str8Match(is->module, Str8Lit("builtins")) && Str8Match(is->name, Str8C(name));
}

/* how long a value is of which py_says shows only the beginning: a str in letters, a list or a dict in items, bytes in bytes;
 * 0: that is all of it */
internal u64 py_full(PyCensus *c, u64 addr) {
    u32 at = py_object_at(c, addr);
    if (at == PY_NONE)
        return 0;
    PyBlock const *self = &c->blocks[at];
    u64 size, n = 0;
    u32 got;
    u8 const *o = py_block_bytes(c, at, &size, &got) + self->off;
    u32 have = got - Min(got, (u32)self->off);
#define WORD(at) ((at) + 8u <= have ? GetLE(o + (at), 8) : 0)
    switch (c->forms[self->form].kind) {
    case Py_Str:
        n = WORD(c->l.str_length);
        return n > PY_SAYS ? n : 0;
    case Py_List:
        return WORD(c->l.list_size);
    case Py_Tuple:
        return WORD(c->l.tuple_size);
    case Py_Dict:
    case Py_Deque:
        return WORD(16);
    case Py_Set:
        return WORD(c->l.set_used);
    default:
        break;
    }
    if (Str8Match(c->forms[self->form].base, Str8Lit("bytes")))
        return WORD(16) > PY_SAYS ? WORD(16) : 0;
    return py_is(c, addr, "bytearray") ? WORD(16) : 0;
#undef WORD
}

/* where an object's bytes are, if it is nothing else: a str's letters (of one, two or four bytes each), a buffer's */
internal u64 py_data(PyCensus *c, u64 addr, u64 *len) {
    u32 at = py_object_at(c, addr);
    u8 const *o = at != PY_NONE ? py_bytes(c, addr, 48) : 0;
    u32 kind = 0;
    *len = 0;
    if (!o)
        return 0;
    if (c->forms[c->blocks[at].form].kind == Py_Str) {
        u32 data = py_str_data(&c->l, o, 48, &kind);
        u8 const *all = data ? 0 : py_bytes(c, addr, c->l.str_ascii_size + 24);
        u64 elsewhere = all ? GetLE(all + c->l.str_ascii_size + 16, 8) : 0;
        *len = data || elsewhere ? GetLE(o + c->l.str_length, 8) * kind : 0;
        return !*len ? 0 : data ? addr + data : elsewhere;
    }
    b32 bytes = Str8Match(c->forms[c->blocks[at].form].base, Str8Lit("bytes"));
    if (!bytes && !py_is(c, addr, "bytearray"))
        return 0;
    *len = GetLE(o + 16, 8);
    if (!*len)
        return 0;
    /* (a bytearray's are elsewhere, and need not begin where that does: ob_start) */
    return bytes ? addr + c->l.bytes_data : GetLE(o + 40, 8);
}

/* What an object is known again by. Nothing moves in Python, so its place says which it is; this tells whether another
 * is there now: of what can't change its value, of all else only its class, as a field may well have changed */
internal u64 py_mark(PyCensus *c, u64 addr) {
    u32 at = py_object_at(c, addr);
    if (at == PY_NONE)
        return 0;
    PyBlock const *self = &c->blocks[at];
    u64 hash = Str8Hash(c->types[self->type].is.key), size;
    u32 got, kind = c->forms[self->form].kind;
    u8 const *b = py_block_bytes(c, at, &size, &got);
    if (c->types[self->type].leaf && (kind == Py_Number || kind == Py_Str))
        hash ^= Str8Hash(py_says(c, c->arena, addr)) * 0x9e3779b97f4a7c15ull;
    if (kind == Py_Tuple && self->off + c->l.tuple_items <= got) {
        u64 items = Min(GetLE(b + self->off + c->l.tuple_size, 8), (u64)(got - self->off - c->l.tuple_items) / 8);
        u8 const *its = items ? py_bytes(c, addr + c->l.tuple_items, (u32)(items * 8)) : b;
        py_span(c, addr + c->l.tuple_items, items * 8, Span_Const);
        hash ^= its ? Str8Hash(Str8((u8 *)its, items * 8)) * 0x9e3779b97f4a7c15ull : 0;
    }
    return hash ? hash : 1;
}

/* an object's fields, as they are found */
typedef struct {
    PyCensus *c;
    Arena *arena;
    ObjectField *items;
    u32 count, max;
    u64 only; /* only those that lead there; 0: all, and what is said of them */
} PyRow;

/* from: where the reference is, in so many bytes that go with it */
internal void py_row_add(PyRow *r, String8 name, u32 off, u64 to, u64 from, u32 len) {
    if (r->count == r->max || !to || (r->only && to != r->only))
        return;
    if (r->c->now)
        r->c->now->who = r->count;
    py_span(r->c, from, len, Span_Place);
    ObjectField f = { .name = Str8Copy(r->arena, name), .off = off, .len = off ? 8 : 0 };
    u32 at = py_object_at(r->c, to);
    if (at != PY_NONE) {
        PyType const *type = &r->c->types[r->c->blocks[at].type];
        f.to = to;
        f.to_key = Str8Copy(r->arena, type->is.key);
        f.kind = type->is.kind;
    }
    if (!r->only) {
        f.says = py_says(r->c, r->arena, to);
        f.to_mark = py_mark(r->c, to);
        f.full = py_full(r->c, to);
    }
    if (r->c->now)
        r->c->now->who = PY_ROW_ALL;
    r->items[r->count++] = f;
}

/* what a dict has, by its keys: a str as it is (a name: an attribute's), anything else as it says itself.
 * values: apart from the keys, 0: with them */
internal void py_row_dict(PyRow *r, u64 keys, u64 values, b32 quoted) {
    PyCensus *c = r->c;
    u8 const *k = keys && !(keys & 7) ? py_bytes(c, keys, 32) : 0;
    if (!k || k[8] < 3 || k[8] > 40 || k[9] > 44 || k[10] > 2)
        return;
    py_span(c, keys + 8, 4, Span_Const);
    u64 used = GetLE(k + 24, 8), entries = keys + 32 + (1ull << k[9]), step = k[10] ? 16 : 24;
    if (used > (1ull << k[8]) || used > MB(8))
        return;
    u8 const *e = used ? py_bytes(c, entries, (u32)(used * step)) : 0;
    u8 const *v = values && e ? py_bytes(c, values, (u32)(used * 8)) : 0;
    for (u64 i = 0; e && i < used && r->count < r->max; i++) {
        u64 key = GetLE(e + i * step + step - 16, 8),
            value = values ? (v ? GetLE(v + i * 8, 8) : 0) : GetLE(e + i * step + step - 8, 8);
        if (!key || !value || (r->only && value != r->only))
            continue;
        if (c->now)
            c->now->who = r->count;
        String8 name = quoted ? Str8(0, 0) : py_str_at(c, key);
        name = name.size ? name : py_says(c, c->arena, key);
        py_span(c, entries + i * step, values ? 0 : step, Span_Place);
        py_row_add(r, name, 0, value, values ? values + i * 8 : entries + i * step, values ? 8 : (u32)step);
    }
}

internal void py_row_dict_at(PyRow *r, u64 dict, b32 quoted) {
    u8 const *d = dict && !(dict & 7) ? py_bytes(r->c, dict, r->c->l.dict_values + 8) : 0;
    if (!d)
        return;
    py_span(r->c, dict + r->c->l.dict_keys, 8, Span_Place);
    py_span(r->c, dict + r->c->l.dict_values, 8, Span_Place);
    u64 values = GetLE(d + r->c->l.dict_values, 8);
    py_row_dict(r, GetLE(d + r->c->l.dict_keys, 8), values ? values + (r->c->l.version >= 0x030d0000 ? 8 : 0) : 0,
                quoted);
}

/* the keys that all instances of a class have together, where their values are apart (ht_cached_keys; the size of the
 * type object before it: 3.13 says it, before that it is known). 0: none, or this isn't where they are */
internal u64 py_shared_keys(PyCensus *c, u64 type) {
    u32 size = c->l.type_size ? c->l.type_size : 416;
    u8 const *t = py_bytes(c, type, size + 55 * 8 + 32);
    if (!t || !(GetLE(t + 168, 8) & PY_HEAP_TYPE) || !py_str_at(c, GetLE(t + size + 55 * 8, 8)).size)
        return 0;
    u64 keys = GetLE(t + size + 55 * 8 + 24, 8);
    u8 const *k = keys && !(keys & 7) ? py_bytes(c, keys, 32) : 0;
    return k && k[10] == 2 ? keys : 0;
}

/* the members a class (or one above it) says its objects have: a class's __slots__, and what C types name */
internal void py_row_members(PyRow *r, u64 type, u64 addr, u8 const *o, u32 have) {
    PyCensus *c = r->c;
    u64 chain[PY_BASES];
    u32 depth = 0;
    for (u64 at = type; at && depth < PY_BASES; depth++) {
        u8 const *t = py_bytes(c, at, PY_TYPE_DICT + 8);
        if (!t)
            break;
        chain[depth] = at;
        at = GetLE(t + PY_TYPE_BASE, 8);
    }
    /* (the one furthest up first, as its members are) */
    while (depth-- > 0) {
        u8 const *t = py_bytes(c, chain[depth], PY_TYPE_DICT + 8);
        u64 members = t ? GetLE(t + 240, 8) : 0;
        for (u32 i = 0; members && i < 64; i++) {
            u8 const *m = py_bytes(c, members + i * 40, 40);
            u64 name = m ? GetLE(m, 8) : 0, off = m ? GetLE(m + 16, 8) : 0;
            u32 kind = m ? (u32)GetLE(m + 8, 4) : 0;
            if (!name)
                break;
            if ((kind != 6 && kind != 16) || off < 16 || off & 7 || off + 8 > have || GetLE(m + 24, 4) & 8)
                continue; /* (no object: a number; or an offset that isn't one from the object) */
            py_row_add(r, Rt_ReadCStr(c->p, c->arena, name, 96), (u32)off, GetLE(o + off, 8), addr + off, 8);
        }
    }
}

/* a tuple's items: how many, and where they are */
internal u64 py_tuple_at(PyCensus *c, u64 addr, u64 *items) {
    u8 const *head = addr && !(addr & 7) ? py_bytes(c, addr, c->l.tuple_items) : 0;
    *items = addr + c->l.tuple_items;
    u64 n = head ? GetLE(head + c->l.tuple_size, 8) : 0;
    return n > MB(1) ? 0 : n;
}

/* what a class has under a name, or one above it; 0: nothing */
internal u64 py_class_has(PyCensus *c, u64 type, String8 name) {
    for (u32 i = 0; type && i < PY_BASES; i++) {
        u8 const *t = py_bytes(c, type, PY_TYPE_DICT + 8);
        u64 value = t && GetLE(t + 168, 8) & PY_HEAP_TYPE ? py_dict_get(c, GetLE(t + PY_TYPE_DICT, 8), name) : 0;
        if (value || !t)
            return value;
        type = GetLE(t + PY_TYPE_BASE, 8);
    }
    return 0;
}

/* where an object has its dict, by its class (tp_dictoffset): exceptions, functions, what C modules make; 0: nowhere, or
 * before it */
#define PY_TYPE_DICT_AT 288
internal u32 py_dict_place(PyCensus *c, u64 type, u32 have) {
    u8 const *t = py_bytes(c, type, PY_TYPE_DICT_AT + 8);
    u64 at = t ? GetLE(t + PY_TYPE_DICT_AT, 8) : 0;
    return at >= 16 && !(at & 7) && at + 8 <= have ? (u32)at : 0;
}

/* What each object is counted with, by its block. All of them are gone through for it, as when the types are counted: whose a
 * block is that two lead to is only known so, and a type's objects come to the type's bytes */
internal u64 const *py_counted(PyCensus *c) {
    if (c->counted)
        return c->counted;
    c->parts_only = b_true;
    u64 *counted = PushArray(c->arena, u64, c->block_count + 1), apart, data;
    for (u32 i = 0; i < c->block_count; i++)
        if (c->blocks[i].used && c->blocks[i].type != PY_NONE)
            counted[i] = py_object_count(c, i, &apart, &data);
    c->parts_only = b_false;
    return c->counted = counted;
}

/* an object with its fields, as they are read. only: only those that lead to that address */
internal HeapObject py_object_read(PyCensus *c, Arena *arena, u32 block, u64 only, u32 max) {
    PyBlock const *self = &c->blocks[block];
    PyForm const *form = &c->forms[self->form];
    PyLayout const *l = &c->l;
    u64 size;
    u32 got;
    u8 const *b = py_block_bytes(c, block, &size, &got), *o = b + self->off;
    u32 have = got > self->off ? got - self->off : 0;
    u64 addr = py_addr(c, block);
    if (c->now && c->now->on) {
        have = Min(have, (u32)KB(64));
        if (have > PY_HEAD - 64 && !py_bytes_now(c, addr, have, (u8 *)o))
            c->now->torn = b_true;
    }
    py_span(c, addr, 8, Span_Alive);
    py_span(c, addr + 8, 8, Span_Place);
    u64 type = have >= 16 ? GetLE(o + 8, 8) : 0;
    HeapObject out = { .addr = addr,
                       .size = (u32)Min(size - py_before(c, block, addr), 0xffffffffull),
                       .bytes = py_counted(c)[block],
                       .key = Str8Copy(arena, c->types[self->type].is.key) };
    PyRow r = { c, arena, PushArray(arena, ObjectField, max), 0, max, only };
#define WORD(at) ((at) + 8u <= have ? GetLE(o + (at), 8) : 0)
    switch (form->kind) {
    case Py_List: {
        u64 n = Min(WORD(l->list_size), MB(8)), items = WORD(l->list_items);
        n = only ? n : Min(n, (u64)max);
        u8 const *v = n && items && !(items & 7) ? py_bytes(c, items, (u32)(n * 8)) : 0;
        py_span(c, addr + l->list_items, 8, Span_Place);
        py_span(c, addr + l->list_size, 8, Span_Size);
        for (u64 i = 0; v && i < n && r.count < max; i++)
            if (!only || GetLE(v + i * 8, 8) == only)
                py_row_add(&r, Str8F(c->arena, "[%llu]", (unsigned long long)i), 0, GetLE(v + i * 8, 8), items + i * 8,
                           8);
    } break;
    case Py_Tuple: {
        /* (a namedtuple's class has its items' names) */
        u64 items = 0, names = self->off && Str8Match(c->types[self->type].is.key, Str8Lit("builtins.tuple"))
                                   ? 0
                                   : py_class_has(c, type, Str8Lit("_fields"));
        u64 named = py_is(c, names, "tuple") ? py_tuple_at(c, names, &items) : 0;
        for (u64 i = 0, n = WORD(l->tuple_size); i < n && l->tuple_items + i * 8 + 8 <= have && r.count < max; i++) {
            u64 to = GetLE(o + l->tuple_items + i * 8, 8);
            if (only && to != only)
                continue;
            u8 const *name = i < named ? py_bytes(c, items + i * 8, 8) : 0;
            String8 called = name ? py_str_at(c, GetLE(name, 8)) : Str8(0, 0);
            py_row_add(&r, called.size ? called : Str8F(c->arena, "[%llu]", (unsigned long long)i),
                       (u32)(l->tuple_items + i * 8), to, addr + l->tuple_items + i * 8, 8);
        }
    } break;
    case Py_Dict:
        py_row_dict_at(&r, addr, b_true);
        break;
    case Py_Deque: {
        u64 part = WORD(24), first = WORD(40), n = Min(WORD(16), MB(8));
        py_span(c, addr + 24, 8, Span_Place);
        py_span(c, addr + 40, 8, Span_Place);
        for (u64 i = 0; part && i < n && first <= 64;) {
            u8 const *its = py_bytes(c, part, 66 * 8);
            for (; its && first < 64 && i < n && r.count < max; first++, i++)
                if (!only || GetLE(its + 8 + first * 8, 8) == only)
                    py_row_add(&r, Str8F(c->arena, "[%llu]", (unsigned long long)i), 0, GetLE(its + 8 + first * 8, 8),
                               part + 8 + first * 8, 8);
            if (!its || r.count == max)
                break;
            first = 0;
            part = GetLE(its + 65 * 8, 8);
        }
    } break;
    case Py_Set: {
        /* (None, a small number or a letter is no object of the heap; nor is the mark of what was taken out, whose type
         * is called so) */
        u64 table = WORD(l->set_table), mask = WORD(l->set_mask), taken_out = 0;
        py_span(c, addr + l->set_table, 8, Span_Place);
        py_span(c, addr + l->set_mask, 8, Span_Place);
        for (u64 i = 0; table && mask < (1u << 24) && i <= mask && r.count < max; i++) {
            u8 const *e = py_bytes(c, table + i * 16, 8);
            u64 to = e ? GetLE(e, 8) : 0;
            if (!to || to == taken_out || (only && to != only))
                continue;
            if (py_object_at(c, to) == PY_NONE) {
                u8 const *its = Rt_ReadBytes(c->p, c->arena, to, 16);
                String8 called = its ? py_type_name(&c->names, GetLE(its + 8, 8)) : Str8(0, 0);
                if (Str8HasPrefix(called, Str8Lit("<dummy key>")))
                    taken_out = to;
                if (!called.size || to == taken_out)
                    continue;
            }
            py_row_add(&r, Str8(0, 0), 0, to, table + i * 16, 8);
        }
    } break;
    default:
        break;
    }
    /* what it is itself, of a number or a text */
    if (!only && (form->kind == Py_Str || form->kind == Py_Number)) {
        String8 says = py_says(c, arena, addr);
        if (says.size && r.count < max)
            r.items[r.count++] = (ObjectField){ .name = Str8Lit("value"), .says = says, .full = py_full(c, addr) };
    }
    /* an exception's: what it was made with, what else was said, and which other one it came of */
    u8 const *its_type = type ? py_bytes(c, type, 176) : 0;
    if (its_type && GetLE(its_type + 168, 8) >> 30 & 1) {
        static char const *const said[] = { "args", "__notes__", "__traceback__", "__context__", "__cause__" };
        for (u32 i = 0; i < ArrayCount(said); i++)
            py_row_add(&r, Str8C(said[i]), 24 + i * 8, WORD(24 + i * 8), addr + 24 + i * 8, 8);
    }
    py_row_members(&r, type, addr, o, have);
    u32 dict_at = py_dict_place(c, type, have);
    if (dict_at && form->kind != Py_Dict) {
        py_span(c, addr + dict_at, 8, Span_Place);
        py_row_dict_at(&r, WORD(dict_at), b_false);
    }
    /* its attributes: in the instance itself (3.13), in a block of their own (before), or in a dict, once it has one */
    b32 inlined = form->inline_values && form->basic + 8 <= have && o[form->basic + 3];
    if (form->inline_values && form->basic + 8 <= have)
        py_span(c, addr + form->basic + 3, 1, Span_Place);
    if (inlined) {
        u64 keys = py_shared_keys(c, type);
        u8 const *k = keys ? py_bytes(c, keys, 32) : 0; /* (read once already: the program may have ended since) */
        u64 used = k && k[9] <= 44 ? Min(GetLE(k + 24, 8), (u64)o[form->basic]) : 0;
        u8 const *e = used ? py_bytes(c, keys + 32 + (1ull << k[9]), (u32)(used * 16)) : 0;
        for (u64 i = 0; e && i < used; i++)
            py_row_add(&r, py_str_at(c, GetLE(e + i * 16, 8)), (u32)(form->basic + 8 + i * 8),
                       WORD(form->basic + 8 + i * 8), addr + form->basic + 8 + i * 8, 8);
    }
    if (!inlined && self->off == 32) {
        u64 word = GetLE(b + 8, 8);
        py_span(c, addr - 24, 8, Span_Place);
        if (l->version >= 0x030d0000 || !(word & 1))
            py_row_dict_at(&r, word, b_false);
        else
            py_row_dict(&r, py_shared_keys(c, type), word + 1, b_false);
    }
#undef WORD
    out.fields = r.items;
    out.field_count = r.count;
    if (!only) {
        out.says = py_says(c, arena, addr);
        out.mark = py_mark(c, addr);
        out.full = py_full(c, addr);
        out.data = py_data(c, addr, &out.data_len);
    }
    return out;
}

/* what is in a block now is taken for what it is; false: no object */
internal b32 py_judged(PyCensus *c, u32 block) {
    u64 size;
    u32 got;
    u8 const *b = py_block_bytes(c, block, &size, &got);
    PyBlock is = c->now->torn ? (PyBlock){ .type = PY_NONE } : py_block_read(c, b, got), *was = &c->blocks[block];
    if (is.type != PY_NONE)
        *was = (PyBlock){ is.type, is.form, is.off, 1, was->claimed };
    return is.type != PY_NONE;
}

/* its bytes, and those of the blocks that belong to it: of one that came since all were counted */
internal u64 py_bytes_own(PyCensus *c, u32 block) {
    u64 all, size, data;
    u32 got;
    (void)py_block_bytes(c, block, &all, &got);
    c->parts_only = b_true;
    py_refs(c, block);
    c->parts_only = b_false;
    for (u32 i = 0; i < c->part_count; i++) {
        (void)py_block_bytes(c, c->parts[i], &size, &got);
        all += size;
    }
    return all + py_array_apart(c, block, &data);
}

internal b32 py_is_anew(PyCensus *c, u32 block) {
    return block != PY_NONE && c->now && c->now->anew[block];
}

/* The object in a block as it is now, all of one moment (PyNow); what of it changes too fast for that is `?`. false: there is
 * none by now, or one of another type than `key` (empty: of any) */
internal b32 py_object(PyCensus *c, Arena *arena, u32 block, String8 key, u64 only, u32 max, HeapObject *out) {
    u8 *bad = PushArray(c->arena, u8, max + 1);
    (void)py_counted(c); /* (of all, as they were read) */
    b32 sure = b_false;
    for (u32 k = 0; !sure && py_now_try(c, k); k++) {
        if (!py_judged(c, block) || (key.size && !Str8Match(c->types[c->blocks[block].type].is.key, key))) {
            py_now_end(c);
            return b_false;
        }
        *out = py_object_read(c, arena, block, only, max);
        if (py_is_anew(c, block))
            out->bytes = py_bytes_own(c, block);
        sure = py_now_same(c, k + 1 == PY_TRIES, bad, out->field_count);
    }
    py_now_end(c);
    for (u32 i = 0; i < out->field_count; i++)
        if (bad[i])
            out->fields[i] = (ObjectField){ .name = out->fields[i].name,
                                            .off = out->fields[i].off,
                                            .len = out->fields[i].len,
                                            .kind = Type_Other,
                                            .says = Str8Lit("?") };
    if (!sure) {
        /* (the names are its class's; what a dict or a list has isn't known) */
        if (c->forms[c->blocks[block].form].kind != Py_Plain)
            out->field_count = 0, out->says = Str8Lit("?");
        out->mark = out->full = out->data = out->data_len = 0;
    }
    return b_true;
}

/* ---- who made them ---- */

/*
 * Python keeps nowhere which line made an object, but for tracemalloc, if the program turned it on: a table by the
 * address of each allocation, with the frames it was made in. It is read from outside, as it stands.
 *
 * Without it there is the code itself, which is in memory as long as something may run it: its instructions say which
 * lines call a class of the program's. That a line makes such objects is known then, and not which, or how many.
 */

typedef struct {
    u64 dict; /* its names; also what its functions have as their globals */
    String8 name, file;
    b32 own;
} PyModule;

typedef struct {
    u64 addr;
    u32 module; /* its place + 1; 0: not known */
    u32 first;  /* the line it begins on */
    String8 file, name;
} PyCode;

typedef struct PyCodes {
    PyCensus *c;
    PyModule *modules;
    u32 module_count, module_cap;
    PyCode *items;
    u32 count, cap;
    RtCache seen; /* the code objects that are there already */
} PyCodes;

/* a code object's members: the same in 3.12, 3.13 and 3.14 */
enum {
    PY_CODE_CONSTS = 24,
    PY_CODE_NAMES = 32,
    PY_CODE_FIRST = 68,
    PY_CODE_FILE = 112,
    PY_CODE_NAME = 128, /* with those it is in: "Shop.load" */
    PY_CODE_LINES = 136,
    PY_FUNCTION_GLOBALS = 16,
    PY_FUNCTION_CODE = 48,
};

internal void py_code_add(PyCodes *k, u64 addr, u32 module, u32 depth) {
    PyCensus *c = k->c;
    b32 found;
    if (!py_is(c, addr, "code") || !Rt_CacheSlot(&k->seen, addr, &found) || found)
        return;
    u8 const *code = py_bytes(c, addr, PY_CODE_LINES + 8);
    if (!code)
        return;
    if (k->count == k->cap) {
        k->cap = Max(k->cap * 2, 1024u);
        PyCode *more = PushArrayNoZero(c->arena, PyCode, k->cap);
        if (k->count)
            MemCopy(more, k->items, k->count * sizeof(PyCode));
        k->items = more;
    }
    k->items[k->count++] = (PyCode){ .addr = addr,
                                     .module = module,
                                     .first = (u32)GetLE(code + PY_CODE_FIRST, 4),
                                     .file = py_str_at(c, GetLE(code + PY_CODE_FILE, 8)),
                                     .name = py_str_at(c, GetLE(code + PY_CODE_NAME, 8)) };
    /* the functions, classes and lambdas in it are among its constants */
    u64 items, n = py_tuple_at(c, GetLE(code + PY_CODE_CONSTS, 8), &items);
    for (u64 i = 0; i < n && depth < 32; i++) {
        u8 const *item = py_bytes(c, items + i * 8, 8);
        if (item)
            py_code_add(k, GetLE(item, 8), module, depth + 1);
    }
}

/* does a file as its code calls it ("toys/heap.py") name the one a module says ("/home/me/toys/heap.py")? */
internal b32 py_same_file(String8 said, String8 whole) {
    return said.size && (Str8Match(said, whole) || (said.str[0] != '/' && whole.size > said.size &&
                                                    Str8Match(Str8Skip(whole, whole.size - said.size), said) &&
                                                    whole.str[whole.size - said.size - 1] == '/'));
}

/* the modules, and all code there is, each with the module it is of */
internal PyCodes py_codes(PyCensus *c) {
    PyCodes k = { .c = c, .seen = Rt_CacheMake(c->arena, 1 << 18) };
    RtCache by_dict = Rt_CacheMake(c->arena, 1 << 16);
    b32 found;
    for (u32 i = 0; i < c->block_count; i++) {
        u64 addr = c->blocks[i].used && c->blocks[i].type != PY_NONE ? py_addr(c, i) : 0;
        if (!addr || !py_is(c, addr, "module"))
            continue;
        u8 const *o = py_bytes(c, addr, 24);
        u64 dict = o ? GetLE(o + 16, 8) : 0;
        PyModule m = { .dict = dict,
                       .name = py_str_at(c, py_dict_get(c, dict, Str8Lit("__name__"))),
                       .file = py_str_at(c, py_dict_get(c, dict, Str8Lit("__file__"))) };
        u64 *slot = m.name.size ? Rt_CacheSlot(&by_dict, dict, &found) : 0;
        if (!slot || found)
            continue;
        m.own = Str8Match(m.name, Str8Lit("__main__")) || py_own_file(m.file) ||
                (c->program.size && Str8Match(py_package(m.name), c->program));
        if (k.module_count == k.module_cap) {
            k.module_cap = Max(k.module_cap * 2, 256u);
            PyModule *more = PushArrayNoZero(c->arena, PyModule, k.module_cap);
            if (k.module_count)
                MemCopy(more, k.modules, k.module_count * sizeof(PyModule));
            k.modules = more;
        }
        k.modules[k.module_count++] = m;
        *slot = k.module_count;
    }
    for (u32 i = 0; i < c->block_count; i++) {
        u64 addr = c->blocks[i].used && c->blocks[i].type != PY_NONE ? py_addr(c, i) : 0;
        if (!addr || !py_is(c, addr, "function"))
            continue;
        u8 const *o = py_bytes(c, addr, PY_FUNCTION_CODE + 8);
        u64 *slot = o ? Rt_CacheSlot(&by_dict, GetLE(o + PY_FUNCTION_GLOBALS, 8), &found) : 0;
        if (slot)
            py_code_add(&k, GetLE(o + PY_FUNCTION_CODE, 8), found ? (u32)*slot : 0, 0);
    }
    /* what is of no function: a module's own lines while they run (the program's main ones do as long as it does) */
    for (u32 i = 0; i < c->block_count; i++) {
        u64 addr = c->blocks[i].used && c->blocks[i].type != PY_NONE ? py_addr(c, i) : 0;
        if (!addr || !py_is(c, addr, "code"))
            continue;
        u8 const *o = py_bytes(c, addr, PY_CODE_FILE + 8);
        String8 file = o ? py_str_at(c, GetLE(o + PY_CODE_FILE, 8)) : Str8(0, 0);
        u32 module = 0;
        for (u32 m = 0; m < k.module_count && !module; m++)
            if (py_same_file(file, k.modules[m].file))
                module = m + 1;
        if (module)
            py_code_add(&k, addr, module, 0);
    }
    return k;
}

/* a code's table of lines, read from its beginning on: which instructions are of which line (3.11 on: the
 * interpreter's Objects/locations.md) */
typedef struct {
    u8 const *at, *end;
    u32 line;        /* of the last ones read; 0: of none */
    u32 from, count; /* those: 2 bytes each */
    i64 now;
} PyLines;

internal u32 py_varint(PyLines *l) {
    u32 v = 0;
    for (u32 shift = 0; l->at < l->end && shift < 32; shift += 6) {
        u8 b = *l->at++;
        v |= (u32)(b & 63) << shift;
        if (!(b & 64))
            break;
    }
    return v;
}

internal i64 py_varint_signed(PyLines *l) {
    u32 v = py_varint(l);
    return v & 1 ? -(i64)(v >> 1) : (i64)(v >> 1);
}

internal PyLines py_lines(PyCensus *c, PyCode const *code) {
    PyLines l = { .now = code->first };
    u8 const *o = py_bytes(c, code->addr, PY_CODE_LINES + 8);
    u64 table = o ? GetLE(o + PY_CODE_LINES, 8) : 0;
    u8 const *head = py_is(c, table, "bytes") ? py_bytes(c, table, c->l.bytes_data) : 0;
    u64 n = head ? GetLE(head + c->l.bytes_size, 8) : 0;
    l.at = n && n < MB(16) ? py_bytes(c, table + c->l.bytes_data, (u32)n) : 0;
    l.end = l.at ? l.at + n : 0;
    return l;
}

internal b32 py_lines_next(PyLines *l) {
    if (l->at >= l->end)
        return b_false;
    u8 b = *l->at++;
    u32 kind = b >> 3 & 15;
    l->from += l->count;
    l->count = (b & 7u) + 1;
    if (kind == 15) {
        l->line = 0;
        return b_true;
    }
    if (kind == 14) { /* the line, where it ends, the columns */
        l->now += py_varint_signed(l);
        py_varint(l), py_varint(l), py_varint(l);
    } else if (kind == 13) {
        l->now += py_varint_signed(l);
    } else if (kind >= 10) {
        l->now += kind - 10;
        l->at += 2;
    } else {
        l->at++;
    }
    l->line = l->now > 0 ? (u32)l->now : 0;
    return b_true;
}

/* the innermost function whose code has a line */
internal PyCode const *py_code_of(PyCodes *k, String8 file, u32 line) {
    PyCode const *best = 0;
    for (u32 i = 0; i < k->count; i++) {
        PyCode const *code = &k->items[i];
        if (code->first > line || (best && code->first < best->first) || !Str8Match(code->file, file))
            continue;
        PyLines l = py_lines(k->c, code);
        b32 has = b_false;
        while (!has && py_lines_next(&l))
            has = l.line == line;
        if (has)
            best = code;
    }
    return best;
}

/* What is known of a version's instructions, 2 bytes each: how many of them after each are none, but room the interpreter
 * keeps notes in; and those that get a name, also as the interpreter rewrites them when they have run a while. (Of
 * Python's own `opcode` and `_opcode_metadata`.) */
typedef struct {
    u32 version; /* the upper half: 0x030e */
    char const *skip;
    u8 extended, push_null, load_name, by_name[3], attr[2], attr_plain; /* attr: from, to */
} PyOps;

internal PyOps const Py_Ops[] = {
    { 0x030e,
      "0005000000000000000000000000000000000013000050000000300311000000000000100001000090000000000040001000111100100040"
      "000000"
      "0100000000055555555555555333333333333333333333331111111111199999999999990044110144411333333111000000000000000000"
      "000000"
      "01000111100001330101",
      69,
      33,
      93,
      { 92, 192, 193 },
      { 177, 189 },
      80 },
    { 0x030d,
      "0001010000000000000000000000000000000001300001000000030000110000000000101000010000900000000401000111100010004000"
      "000001"
      "0000000000000000000000000000000011111111111133333333333333333333111111111999999999999441101444113333331110000000"
      "000000"
      "00000011300001111100",
      71,
      34,
      92,
      { 91, 203, 204 },
      { 191, 202 },
      82 },
    { 0x030c,
      "0000001110100110101111133100330000300033333333333000000031111011111100909900999999900000000011040000000000910004"
      "440040"
      "0000110000000000000000010000004000040000011100001110030000000000000000000000000000000000000000000000000000000000"
      "000000"
      "01000300000010000000",
      144,
      2,
      101,
      { 116, 111, 112 },
      { 70, 82 },
      106 },
};

/* a class by the name it has in a module (its own, or as it was imported) */
typedef struct {
    u64 dict, name; /* the module's; the name, a str object: there is one of each name (they are interned) */
} PyAlias;

/* what a name leads to in a module; 0: nothing */
internal u64 py_global(PyCensus *c, u64 dict, u64 name) {
    String8 text = py_str_at(c, name);
    return text.size ? py_dict_get(c, dict, text) : 0;
}

/* the lines of a code that call one of the classes: `Order(...)`, or `shop.Order(...)` */
internal u32 py_calls(PyCodes *k, PyOps const *ops, PyCode const *code, PyAlias const *alias, u32 alias_count,
                      u32 *lines, u32 max) {
    PyCensus *c = k->c;
    u64 globals = code->module ? k->modules[code->module - 1].dict : 0, names;
    u32 at = py_object_at(c, code->addr);
    u8 const *head = globals && at != PY_NONE ? py_bytes(c, code->addr, PY_CODE_LINES + 8) : 0;
    if (!head)
        return 0;
    u64 name_count = py_tuple_at(c, GetLE(head + PY_CODE_NAMES, 8), &names);
    u8 const *name = name_count ? py_bytes(c, names, (u32)(name_count * 8)) : 0;
    /* (most code names none of them) */
    b32 any = b_false;
    for (u64 i = 0; name && i < name_count && !any; i++)
        for (u32 a = 0; a < alias_count && !any; a++)
            any = GetLE(name + i * 8, 8) == alias[a].name;
    u64 n = GetLE(head + 16, 8);
    u8 const *op =
        any && n && n < MB(8) ? py_bytes(c, code->addr + c->forms[c->blocks[at].form].basic, (u32)(n * 2)) : 0;
    if (!op)
        return 0;
    PyLines l = py_lines(c, code);
    u64 module = 0; /* the names of the module that was got last */
    u32 arg = 0, count = 0;
    u32 before = 0, before_that = 0; /* the instructions before this one */
    for (u64 i = 0; i < n;) {
        u32 what = op[i * 2];
        arg |= op[i * 2 + 1];
        if (what == ops->extended) {
            arg <<= 8;
            i++;
            continue;
        }
        u64 next = i + 1 + (u64)(ops->skip[what] - '0');
        b32 name_of = what == ops->by_name[0] || what == ops->by_name[1] || what == ops->by_name[2];
        b32 attr = what == ops->attr_plain || (what >= ops->attr[0] && what <= ops->attr[1]),
            plain = what == ops->load_name;
        b32 hit = b_false;
        u64 from = 0;
        if (name_of || attr || plain) {
            u32 which = plain ? arg : arg >> 1;
            u64 text = which < name_count ? GetLE(name + which * 8, 8) : 0;
            for (u32 a = 0; a < alias_count && !hit; a++)
                hit = text && alias[a].name == text && alias[a].dict == (attr ? module : globals);
            if (hit) {
                /* called: with room made for it, at once (the lowest bit), after it, or (3.12) before it */
                b32 after = next < n && op[next * 2] == ops->push_null;
                hit = (!plain && arg & 1) ||
                      (ops->version >= 0x030d ? after
                                              : before == ops->push_null || (attr && before_that == ops->push_null));
            } else if (text && !attr) {
                u64 value = py_global(c, globals, text);
                u8 const *o = py_is(c, value, "module") ? py_bytes(c, value, 24) : 0;
                from = o ? GetLE(o + 16, 8) : 0;
            }
        }
        module = from;
        if (hit) {
            while (l.from + l.count <= i && py_lines_next(&l))
                ;
            b32 there = !l.line || l.from > i;
            for (u32 q = 0; q < count && !there; q++)
                there = lines[q] == l.line;
            if (!there && count < max)
                lines[count++] = l.line;
        }
        before_that = before;
        before = what;
        arg = 0;
        i = next;
    }
    return count;
}

/* ---- tracemalloc's table ---- */

/* where an object was made: a file's name (a str object) and a line; 0: not known */
typedef struct {
    u64 file;
    u32 line;
} PySite;

/* one of the interpreter's own hash tables: how many are in it, how many lists, and where these begin. 0 if it is none */
internal u64 py_table_at(PyCensus *c, u64 addr, u64 *lists, u64 *count) {
    u8 const *t = addr > 0x10000 && !(addr >> PY_ADDR_BITS) && !(addr & 7) ? Rt_ReadBytes(c->p, c->arena, addr, 32) : 0;
    if (!t)
        return 0;
    *count = GetLE(t, 8);
    *lists = GetLE(t + 8, 8);
    u64 first = GetLE(t + 16, 8);
    b32 is = *lists >= 16 && *lists <= (1ull << 28) && !(*lists & (*lists - 1)) && *count <= *lists * 4 &&
             first > 0x10000 && !(first >> PY_ADDR_BITS) && !(first & 7);
    return is ? first : 0;
}

/* are a table's entries allocations? Some of the first: by where a block begins that was read, each leads to its size and to
 * frames, and a frame to the name of a file, a str */
internal b32 py_table_is_traces(PyCensus *c, u64 begins, u64 lists) {
    u32 n = (u32)Min(lists, 512ull), tried = 0;
    u8 const *heads = Rt_ReadBytes(c->p, c->arena, begins, n * 8);
    for (u32 i = 0; heads && i < n && tried < 256; i++) {
        u64 at = GetLE(heads + i * 8, 8), start = 0;
        u8 const *entry = at > 0x10000 && !(at >> PY_ADDR_BITS) ? Rt_ReadBytes(c->p, c->arena, at, 32) : 0;
        u64 key = entry ? GetLE(entry + 16, 8) : 0, value = entry ? GetLE(entry + 24, 8) : 0;
        if (!entry)
            continue;
        tried++;
        if (key < 0x10000 || key >> PY_ADDR_BITS || value < 0x10000 || value >> PY_ADDR_BITS ||
            py_block_at(c, key, &start) == PY_NONE || start != key)
            continue; /* (it may have been freed since) */
        u8 const *trace = Rt_ReadBytes(c->p, c->arena, value, 16);
        u64 frames = trace ? GetLE(trace + 8, 8) : 0;
        u8 const *frame = frames > 0x10000 && !(frames >> PY_ADDR_BITS) ? Rt_ReadBytes(c->p, c->arena, frames, 24) : 0;
        if (frame && GetLE(frame + 8, 2) && py_str_at(c, GetLE(frame + 12, 8)).size)
            return b_true;
    }
    return b_false;
}

/* The frames of an allocation, the latest first: the nearest one in the program's own code, else the latest */
internal PySite py_trace_site(PyCensus *c, RtCache *own, u8 const *frames, u32 got) {
    u32 n = got >= 12 ? (u32)GetLE(frames + 8, 2) : 0;
    PySite first = { 0 };
    for (u32 i = 0; i < n && 12 + (i + 1) * 12 <= got; i++) {
        PySite s = { GetLE(frames + 12 + i * 12, 8), (u32)GetLE(frames + 20 + i * 12, 4) };
        b32 found;
        u64 *slot = Rt_CacheSlot(own, s.file, &found);
        if (slot && !found)
            *slot = py_own_file(py_str_at(c, s.file)) + 1; /* (py_files_own knows more) */
        if (slot && *slot == 2)
            return s;
        if (!i)
            first = s;
    }
    return first;
}

/* where the lists of tracemalloc's table begin, and how many they are; 0: it is off */
internal u64 py_traces_at(PyCensus *c, u64 *lists) {
    u64 runtime = Proc_SymbolAddress(c->p, Str8Lit("_PyRuntime")), first = 0, count = 0;
    u8 *r = 0;
    u32 have = KB(1024);
    while (runtime && !r && have >= KB(16)) {
        r = Rt_ReadBytes(c->p, c->arena, runtime, have);
        if (!r)
            have /= 2;
    }
    /* it has a table of its own among the interpreter's: the one whose entries lead to frames */
    for (u32 at = 0; r && at + 8 <= have && !first; at += 8) {
        u64 begins = py_table_at(c, GetLE(r + at, 8), lists, &count);
        if (begins && count && py_table_is_traces(c, begins, *lists))
            first = begins;
    }
    return first;
}

/* Where the blocks that are objects were made: into sites, by block, from the table's lists. own: by a file's name (its
 * address) whether it is the program's, 2, or not, 1 */
internal void py_traced(PyCensus *c, u64 first, u64 lists, RtCache *own, PySite *sites) {
    enum {
        BATCH = 1024,
        FRAMES = 16,
        ENTRY = 32,
        FRAME_BYTES = 12 + FRAMES * 12
    };
    /* the first of each list, all at once; then each one's next, till there are none */
    u64 *next = PushArrayNoZero(c->arena, u64, lists + 1);
    u32 left = 0;
    for (u64 from = 0; from < lists; from += KB(64)) {
        u32 n = (u32)Min((u64)KB(64), lists - from) * 8, got = 0;
        u64 at = first + from * 8;
        u8 *dst = PushArrayNoZero(c->arena, u8, n);
        Proc_ReadMany(c->p, &at, &dst, &n, &got, 1);
        for (u32 i = 0; i + 8 <= got; i += 8)
            if (GetLE(dst + i, 8))
                next[left++] = GetLE(dst + i, 8);
    }
    u8 *room = PushArrayNoZero(c->arena, u8, BATCH * FRAME_BYTES), *dst[BATCH];
    u64 src[BATCH];
    u32 len[BATCH], got[BATCH], block[BATCH];
    /* (what the frames of a trace say, by where they are: many allocations have the same) */
    RtCache known = Rt_CacheMake(c->arena, 1 << 18);
    typedef struct {
        u64 value;
        u32 block;
    } Wanted;
    Wanted *traces = PushArrayNoZero(c->arena, Wanted, c->block_count + 1);
    u32 trace_count = 0;
    for (u32 round = 0; left && round < 64; round++) {
        u32 kept = 0;
        for (u32 from = 0; from < left; from += BATCH) {
            u32 n = Min((u32)BATCH, left - from);
            for (u32 i = 0; i < n; i++)
                dst[i] = room + i * ENTRY, len[i] = ENTRY;
            Proc_ReadMany(c->p, next + from, dst, len, got, n);
            for (u32 i = 0; i < n; i++) {
                /* the next one, its key's hash, its key (where the block is), its value */
                u64 key = got[i] == ENTRY ? GetLE(dst[i] + 16, 8) : 0, start = 0;
                if (!key)
                    continue;
                u32 at = py_block_at(c, key, &start);
                if (at != PY_NONE && start == key && c->blocks[at].used && c->blocks[at].type != PY_NONE &&
                    trace_count < c->block_count)
                    traces[trace_count++] = (Wanted){ GetLE(dst[i] + 24, 8), at };
                if (GetLE(dst[i], 8))
                    next[kept++] = GetLE(dst[i], 8);
            }
        }
        left = kept;
    }
    for (u32 from = 0; from < trace_count; from += BATCH) {
        u32 n = Min((u32)BATCH, trace_count - from), reads = 0;
        for (u32 i = 0; i < n; i++)
            src[i] = traces[from + i].value, dst[i] = room + i * 16, len[i] = 16;
        Proc_ReadMany(c->p, src, dst, len, got, n);
        /* its size, then its frames */
        for (u32 i = 0; i < n; i++) {
            u64 frames = got[i] == 16 ? GetLE(dst[i] + 8, 8) : 0;
            u32 at = traces[from + i].block;
            b32 found = b_false;
            u64 *slot = frames ? Rt_CacheSlot(&known, frames, &found) : 0;
            if (!frames)
                continue;
            if (slot && found) {
                sites[at] = *(PySite *)*slot;
                continue;
            }
            src[reads] = frames; /* (behind this one: i is never less than reads) */
            block[reads++] = at;
            if (slot)
                *slot = (u64)&sites[at]; /* filled in below, for those after it in this batch as well */
        }
        for (u32 i = 0; i < reads; i++)
            dst[i] = room + i * FRAME_BYTES, len[i] = FRAME_BYTES;
        Proc_ReadMany(c->p, src, dst, len, got, reads);
        for (u32 i = 0; i < reads; i++)
            sites[block[i]] = py_trace_site(c, own, dst[i], got[i]);
        /* (those that had the frames of one of this batch's before they were read) */
        for (u32 i = 0; i < n; i++) {
            u32 at = traces[from + i].block;
            u8 value[16], *one = value;
            u32 sixteen = 16, have16 = 0;
            if (sites[at].file)
                continue;
            Proc_ReadMany(c->p, &traces[from + i].value, &one, &sixteen, &have16, 1);
            b32 found = b_false;
            u64 *slot = have16 == 16 && GetLE(value + 8, 8) ? Rt_CacheSlot(&known, GetLE(value + 8, 8), &found) : 0;
            if (slot && found)
                sites[at] = *(PySite *)*slot;
        }
    }
}

/* of the files whose modules are known, whether they are the program's: an installed program's lie with the others */
internal RtCache py_files_own(PyCodes *k) {
    RtCache own = Rt_CacheMake(k->c->arena, 1 << 16);
    for (u32 i = 0; i < k->count; i++) {
        PyCode const *code = &k->items[i];
        u8 const *o = code->module ? py_bytes(k->c, code->addr, PY_CODE_FILE + 8) : 0;
        b32 found;
        u64 *slot = o ? Rt_CacheSlot(&own, GetLE(o + PY_CODE_FILE, 8), &found) : 0;
        if (slot && (!found || k->modules[code->module - 1].own))
            *slot = (u64)k->modules[code->module - 1].own + 1;
    }
    return own;
}

internal String8 py_file_name(String8 path) {
    usize cut = Str8FindByteRev(path, '/');
    return cut == STR8_NOT_FOUND ? path : Str8Skip(path, cut + 1);
}

/* a place in a few words: "Shop.load, shop.py:41" */
internal String8 py_place_said(Arena *arena, String8 in, String8 file, u32 line) {
    return Str8F(arena, "%.*s%s%.*s:%u", Str8Expand(in), in.size ? ", " : "", Str8Expand(py_file_name(file)), line);
}

/* Python's lines are known by file and line alone: what function and module they are in follows from that, as long as the code
 * is still there. So these are left out, and the id stays when a module's code has run and is gone */
internal u64 py_place_id(String8 file, u32 line) {
    return Rt_PlaceId(Str8(0, 0), Str8(0, 0), file, line);
}

/* which line made each object, for all that is asked of one reading */
typedef struct PyMade {
    PyCodes codes; /* all of the program's code takes a while to read: py_made_codes */
    b32 has_codes;
    RtCache own;
    b32 traced;    /* tracemalloc is on */
    PySite *sites; /* by block */
    RtCache ids;   /* a file's name (its address) and a line -> py_place_id */
} PyMade;

internal PyCodes *py_made_codes(PyCensus *c, PyMade *made) {
    if (!made->has_codes)
        made->codes = py_codes(c);
    made->has_codes = b_true;
    return &made->codes;
}

internal PyMade *py_made(PyCensus *c) {
    if (c->made)
        return c->made;
    PyMade *made = PushStruct(c->arena, PyMade);
    made->sites = PushArray(c->arena, PySite, c->block_count + 1);
    made->ids = Rt_CacheMake(c->arena, 1 << 16);
    u64 lists = 0, first = py_traces_at(c, &lists);
    made->traced = first != 0;
    if (first) {
        made->own = py_files_own(py_made_codes(c, made));
        py_traced(c, first, lists, &made->own, made->sites);
    }
    return c->made = made;
}

/* the id of the place that made a block; 0: not known (of what no Python code ran for, tracemalloc says "<unknown>", line 0) */
internal u64 py_block_place(PyCensus *c, PyMade *made, u32 block) {
    PySite const *site = block == PY_NONE ? 0 : &made->sites[block];
    if (!site || !site->file || !site->line)
        return 0;
    b32 found;
    u64 of[2] = { site->file, site->line };
    u64 *slot = Rt_CacheSlot(&made->ids, Str8Hash(Str8((u8 *)of, sizeof(of))) | 1, &found);
    if (slot && found)
        return *slot;
    u64 id = py_place_id(py_str_at(c, site->file), site->line);
    if (slot)
        *slot = id;
    return id;
}

/* the places that made objects which have been read, and what their fields lead to, where tracemalloc says it */
internal void py_objects_made(PyCensus *c, Arena *arena, HeapObject *objects, u32 count) {
    PyMade *made = py_made(c);
    for (u32 i = 0; made->traced && i < count; i++) {
        /* (what came since all were read may be of another line) */
        for (u32 k = 0; k < objects[i].field_count; k++) {
            u32 to = objects[i].fields[k].to ? py_object_at(c, objects[i].fields[k].to) : PY_NONE;
            objects[i].fields[k].to_place = py_is_anew(c, to) ? 0 : py_block_place(c, made, to);
        }
        u32 at = objects[i].key.size ? py_object_at(c, objects[i].addr) : PY_NONE;
        objects[i].place = py_is_anew(c, at) ? 0 : py_block_place(c, made, at);
        if (!objects[i].place)
            continue;
        String8 file = py_str_at(c, made->sites[at].file);
        PyCode const *in = py_code_of(&made->codes, file, made->sites[at].line);
        objects[i].made = py_place_said(arena, in ? in->name : Str8(0, 0), file, made->sites[at].line);
    }
}

internal int py_place_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    HeapPlace const *x = a, *y = b;
    if (x->bytes != y->bytes)
        return x->bytes > y->bytes ? -1 : 1;
    if (x->count != y->count)
        return x->count > y->count ? -1 : 1;
    if (x->whose != y->whose)
        return x->whose < y->whose ? -1 : 1;
    int order = Str8Cmp(x->file, y->file);
    return order ? order : x->line < y->line ? -1 : x->line > y->line;
}

typedef struct {
    PyCodes *codes;
    Arena *arena;
    HeapPlace *items;
    u32 count, cap;
} PyPlaces;

internal HeapPlace *py_place_add(PyPlaces *l, String8 key, PyCode const *code, String8 file, u32 line, b32 own) {
    if (l->count == l->cap) {
        l->cap = Max(l->cap * 2, 256u);
        HeapPlace *more = PushArray(l->codes->c->arena, HeapPlace, l->cap);
        if (l->count)
            MemCopy(more, l->items, l->count * sizeof(HeapPlace));
        l->items = more;
    }
    String8 module = code && code->module ? l->codes->modules[code->module - 1].name : Str8(0, 0);
    l->items[l->count] = (HeapPlace){ .key = key,
                                      .module = module,
                                      .in = code ? code->name : Str8(0, 0),
                                      .file = file,
                                      .line = line,
                                      .id = py_place_id(file, line),
                                      .whose = own ? Whose_Own : Whose_Library };
    return &l->items[l->count++];
}

/* counted, by what tracemalloc keeps. How many of the objects it says nothing of, in *before; false: it is off */
internal b32 py_places_traced(PyPlaces *l, String8 key, u64 *before) {
    PyCensus *c = l->codes->c;
    PyMade *made = py_made(c);
    if (!made->traced)
        return b_false;
    RtCache places = Rt_CacheMake(c->arena, 1 << 18);
    for (u32 i = 0; i < c->block_count; i++) {
        if (!c->blocks[i].used || c->blocks[i].type == PY_NONE ||
            (key.size && !Str8Match(c->types[c->blocks[i].type].is.key, key)))
            continue;
        PySite const *site = &made->sites[i];
        u64 of[2] = { py_block_place(c, made, i), c->blocks[i].type }, size;
        if (!of[0]) {
            ++*before;
            continue;
        }
        b32 found;
        u32 got;
        u64 *slot = Rt_CacheSlot(&places, Str8Hash(Str8((u8 *)of, sizeof(of))) | 1, &found);
        if (!slot)
            continue;
        if (!found) {
            b32 known;
            u64 *is = Rt_CacheSlot(&made->own, site->file, &known);
            (void)py_place_add(l, c->types[c->blocks[i].type].is.key, 0, py_str_at(c, site->file), site->line,
                               is && *is == 2);
            *slot = l->count;
        }
        HeapPlace *place = &l->items[*slot - 1];
        (void)py_block_bytes(c, i, &size, &got);
        place->count++;
        place->bytes += size;
    }
    return b_true;
}

/* not counted: the lines that call the class, in the code there is */
internal void py_places_called(PyPlaces *l, String8 key) {
    enum {
        LINES = 256
    };
    PyCodes *k = l->codes;
    PyCensus *c = k->c;
    PyOps const *ops = 0;
    for (u32 i = 0; i < ArrayCount(Py_Ops); i++)
        if (Py_Ops[i].version == c->l.version >> 16)
            ops = &Py_Ops[i];
    if (!ops)
        return;
    /* the class by each name a module has for it */
    PyAlias *alias = PushArrayNoZero(c->arena, PyAlias, LINES);
    u32 alias_count = 0, lines[LINES];
    for (u32 m = 0; m < k->module_count; m++) {
        u8 const *d = py_bytes(c, k->modules[m].dict, c->l.dict_values + 8);
        u64 keys = d ? GetLE(d + c->l.dict_keys, 8) : 0;
        u8 const *head = keys && !(keys & 7) ? py_bytes(c, keys, 32) : 0;
        u64 used = head ? GetLE(head + 24, 8) : 0, step = head && head[10] ? 16 : 24;
        u8 const *e =
            used && used < MB(1) && head[9] < 30 ? py_bytes(c, keys + 32 + (1ull << head[9]), (u32)(used * step)) : 0;
        for (u64 i = 0; e && i < used && alias_count < LINES; i++) {
            u64 value = GetLE(e + i * step + step - 8, 8);
            u32 form = py_is(c, value, "type") || py_object_at(c, value) != PY_NONE ? py_form_at(c, value) : PY_NONE;
            if (form != PY_NONE && Str8Match(c->types[c->forms[form].type].is.key, key))
                alias[alias_count++] = (PyAlias){ k->modules[m].dict, GetLE(e + i * step + step - 16, 8) };
        }
    }
    for (u32 i = 0; i < k->count && alias_count; i++) {
        PyCode const *code = &k->items[i];
        u32 n = py_calls(k, ops, code, alias, alias_count, lines, LINES);
        for (u32 q = 0; q < n; q++)
            (void)py_place_add(l, key, code, code->file, lines[q], k->modules[code->module - 1].own);
    }
}

internal u32 py_places(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, u32 max, HeapPlace *out,
                       String8 *told) {
    Proc_HoldAside(b_true); /* (of a type, and of the program's code: not of the object a page is of) */
    PyCensus *c = py_moment(p, chunks, n);
    PyPlaces l = { .arena = arena };
    u64 before = 0;
    *told = Str8(0, 0);
    if (c) {
        PyCodes *codes = py_made_codes(c, py_made(c));
        l.codes = codes;
        if (py_places_traced(&l, key, &before)) {
            *told =
                before
                    ? Str8F(arena,
                            "Said by tracemalloc, which the program has on; %llu were made before it was, or by C code",
                            (unsigned long long)before)
                    : Str8Lit("Said by tracemalloc, which the program has on");
        } else {
            b32 of_code = key.size && c->l.version;
            if (of_code)
                py_places_called(&l, key);
            *told = l.count ? Str8Lit("The lines that call the class; not found is what cls(...), pickle or a "
                                      "library's own ways make. "
                                      "Which line made which object Python keeps only with tracemalloc on: "
                                      "PYTHONTRACEMALLOC=10 at the start (slower)")
                            : Str8Lit("Python keeps who made an object only with tracemalloc on: PYTHONTRACEMALLOC=10 "
                                      "at the start (slower)");
        }
        Sort(l.items, l.count, sizeof(HeapPlace), py_place_cmp, 0);
        for (u32 i = 0; i < l.count && i < max; i++) {
            HeapPlace place = l.items[i];
            if (!place.in.size) {
                PyCode const *in = py_code_of(codes, place.file, place.line);
                place.in = in ? in->name : Str8(0, 0);
                place.module = in && in->module ? codes->modules[in->module - 1].name : Str8(0, 0);
            }
            place.key = Str8Copy(arena, place.key);
            place.module = Str8Copy(arena, place.module);
            place.in = Str8Copy(arena, place.in);
            place.file = Str8Copy(arena, place.file);
            out[i] = place;
        }
    }
    py_moment_done();
    Proc_HoldAside(b_false);
    return l.count;
}

/* the objects of a type; by_place: only those made at `place` */
internal u32 py_values_of(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, b32 by_place, u64 place,
                          u64 skip, u32 max, HeapObject *out) {
    enum {
        GONE = 1 << 17 /* so many that went are passed over at most */
    };
    PyCensus *c = py_moment(p, chunks, n);
    u32 found = 0, gone = 0;
    if (c) {
        for (u32 i = 0; i < c->block_count && found < max && gone < GONE; i++) {
            if (!c->blocks[i].used || c->blocks[i].type == PY_NONE ||
                !Str8Match(c->types[c->blocks[i].type].is.key, key) ||
                (by_place && py_block_place(c, py_made(c), i) != place))
                continue;
            if (skip)
                skip--;
            else if (py_object(c, arena, i, key, 0, PY_ROW, &out[found]) && !(by_place && py_is_anew(c, i)))
                found++;
            else
                gone++;
        }
        py_objects_made(c, arena, out, found);
    }
    py_moment_done();
    return found;
}

internal u32 py_values(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, u64 skip, u32 max,
                       HeapObject *out) {
    return py_values_of(p, chunks, n, arena, key, b_false, 0, skip, max, out);
}

internal u32 py_values_made(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, u64 place, u64 skip,
                            u32 max, HeapObject *out) {
    return py_values_of(p, chunks, n, arena, key, b_true, place, skip, max, out);
}

/* the object at an address, if it is still the one with that mark */
internal b32 py_object_marked(PyCensus *c, Arena *arena, u64 addr, String8 key, u64 mark, HeapObject *out) {
    u64 start;
    u32 at = addr < 0x10000 || addr >> PY_ADDR_BITS || addr & 7 ? PY_NONE : py_block_at(c, addr, &start);
    return at != PY_NONE && py_object(c, arena, at, key, 0, PY_ROW, out) && out->addr == addr &&
           (!mark || !out->mark || out->mark == mark);
}

/* One of them once more. Another object may have come to its place after a free: if it can be told by its mark, false */
internal b32 py_value_at(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, u64 addr, u64 mark, u64 when,
                         HeapObject *out) {
    Unused(when); /* nothing moves: always 0 */
    PyCensus *c = py_moment(p, chunks, n);
    b32 there = b_false;
    if (c) {
        there = py_object_marked(c, arena, addr, key, mark, out);
        if (there)
            py_objects_made(c, arena, out, 1);
    }
    py_moment_done();
    return there;
}

/* Whose the addresses are: a block has one object at most. A list's table or a dict's keys are blocks of their own, and whose
 * they are only a search would tell: no object */
internal b32 py_objects_at(Proc *p, Chunk const *chunks, u32 n, Arena *arena, u64 const *addrs, u32 count, Object *out,
                           Field *field_of, ObjectLife *life) {
    PyCensus *c = py_moment(p, chunks, n);
    for (u32 i = 0; c && i < count; i++) {
        u64 start, addr = addrs[i];
        u32 at = addr < 0x10000 || addr >> PY_ADDR_BITS ? PY_NONE : py_block_at(c, addr, &start);
        Object of;
        if (at == PY_NONE || !py_object(c, arena, at, Str8(0, 0), 0, PY_ROW, &of) ||
            (addr >= of.addr && addr - of.addr >= of.size))
            continue;
        Rt_ObjectOf(&of, addr, &out[i], &field_of[i]);
        life[i] = Life_Living; /* (its count isn't 0) */
    }
    py_moment_done();
    return c != 0;
}

/* bytes that are text, UTF-8 all of them, at most so many letters; empty: they are none */
internal String8 py_utf8(Arena *arena, u8 const *b, u64 n, b32 whole, u64 most) {
    u64 at = 0, letters = 0;
    while (at < n && letters < most) {
        u8 c = b[at];
        u32 len = c < 0x80 ? 1 : c >= 0xc2 && c < 0xe0 ? 2 : c >= 0xe0 && c < 0xf0 ? 3 : c >= 0xf0 && c < 0xf5 ? 4 : 0;
        if (at + len > n && !whole)
            break; /* (cut where it was read) */
        if (!len || at + len > n || (c < 32 && c != '\n' && c != '\t' && c != '\r') || c == 127)
            return Str8(0, 0);
        for (u32 k = 1; k < len; k++)
            if ((b[at + k] & 0xc0) != 0x80)
                return Str8(0, 0);
        at += len;
        letters++;
    }
    return Str8Copy(arena, Str8((u8 *)b, at));
}

/* the text of a str, or of bytes, as they are read; false: it is neither */
internal b32 py_whole_text(PyCensus *c, Arena *arena, u64 addr, u64 most, u64 *all, String8 *out) {
    *out = Str8(0, 0);
    *all = 0;
    u32 at = py_object_at(c, addr);
    if (at == PY_NONE)
        return b_true;
    u32 kind = c->forms[c->blocks[at].form].kind;
    u64 len, data = py_data(c, addr, &len);
    *all = py_full(c, addr);
    if (data) {
        u32 wide = 1;
        if (kind == Py_Str) {
            u8 const *o = py_bytes(c, addr, 48);
            if (o)
                (void)py_str_data(&c->l, o, 48, &wide);
            if (!o || (wide != 1 && wide != 2 && wide != 4)) /* (it is another by now, or gone) */
                return b_true;
        }
        u64 letters = len / wide, some = Min(letters, Min(most, MB(4)));
        *all = letters;
        u8 const *b = some ? py_bytes(c, data, (u32)(some * wide)) : 0;
        py_span(c, addr + 16, 32, Span_Const);
        py_span(c, data, some * wide, Span_Const);
        if (!b)
            return b_true;
        if (kind != Py_Str) {
            *out = py_utf8(arena, b, some, some == letters, most);
            return b_true;
        }
        Out text = OutMake();
        for (u64 i = 0; i < some; i++) {
            u32 u = (u32)GetLE(b + i * wide, wide);
            u8 one[4];
            if (u < 0x80)
                one[0] = (u8)u, len = 1;
            else if (u < 0x800)
                one[0] = (u8)(0xc0 | u >> 6), one[1] = (u8)(0x80 | (u & 0x3f)), len = 2;
            else if (u < 0x10000)
                one[0] = (u8)(0xe0 | u >> 12), one[1] = (u8)(0x80 | (u >> 6 & 0x3f)), one[2] = (u8)(0x80 | (u & 0x3f)),
                len = 3;
            else
                one[0] = (u8)(0xf0 | u >> 18), one[1] = (u8)(0x80 | (u >> 12 & 0x3f)),
                one[2] = (u8)(0x80 | (u >> 6 & 0x3f)), one[3] = (u8)(0x80 | (u & 0x3f)), len = 4;
            OutStr(&text, Str8(one, len));
        }
        *out = Str8Copy(arena, OutString(&text));
        OutRelease(&text);
        return b_true;
    }
    return b_false;
}

/* a value whole: a str's text as it is, of a list or the like its first items as they are said */
internal String8 py_whole(PyCensus *c, Arena *arena, u64 addr, u64 most, u64 *all) {
    enum {
        ITEMS = 300
    };
    String8 its;
    b32 text_of = b_false, sure = b_false;
    for (u32 k = 0; !sure && py_now_try(c, k); k++) {
        text_of = py_whole_text(c, arena, addr, most, all, &its);
        sure = py_now_same(c, k + 1 == PY_TRIES, 0, 0);
    }
    py_now_end(c);
    if (!sure)
        *all = 0;
    if (text_of)
        return sure ? its : Str8(0, 0);
    u32 at = py_object_at(c, addr);
    if (at == PY_NONE)
        return Str8(0, 0);
    u32 kind = c->forms[c->blocks[at].form].kind;
    char const *ends = kind == Py_List || kind == Py_Deque ? "[]"
                       : kind == Py_Tuple                  ? "()"
                       : kind == Py_Dict || kind == Py_Set ? "{}"
                                                           : 0;
    if (!ends)
        return Str8(0, 0);
    HeapObject one;
    if (!py_object(c, c->arena, at, c->types[c->blocks[at].type].is.key, 0, ITEMS, &one))
        return Str8(0, 0);
    *all = Max(one.full, (u64)one.field_count);
    Out text = OutMake();
    OutF(&text, "%c", ends[0]);
    for (u32 i = 0; i < one.field_count && OutString(&text).size < most; i++) {
        ObjectField const *f = &one.fields[i];
        String8 says = f->says.size ? f->says : f->to_key;
        if (kind == Py_Dict)
            OutF(&text, "%s%.*s: %.*s", i ? ", " : "", Str8Expand(f->name), Str8Expand(says));
        else
            OutF(&text, "%s%.*s", i ? ", " : "", Str8Expand(says));
    }
    OutF(&text, "%s%c", one.field_count >= *all ? "" : one.field_count ? ", ..." : "...", ends[1]);
    String8 said = Str8Copy(arena, OutString(&text));
    OutRelease(&text);
    return said;
}

internal String8 py_value_whole(Proc *p, Chunk const *chunks, u32 n, Arena *arena, String8 key, u64 addr, u64 mark,
                                u64 when, u32 field, u64 most, u64 *all) {
    Unused(when);
    PyCensus *c = py_moment(p, chunks, n);
    String8 said = Str8(0, 0);
    *all = 0;
    HeapObject one, after;
    /* (what it leads to is read by itself: so the object has to be the same before and after) */
    b32 done = b_false;
    for (u32 k = 0; c && k < PY_TRIES && !done && py_object_marked(c, c->arena, addr, key, mark, &one); k++) {
        b32 itself = field == ~0u || (field < one.field_count && !one.fields[field].to &&
                                      Str8Match(one.fields[field].name, Str8Lit("value")));
        u64 to = itself ? addr : field < one.field_count ? one.fields[field].to : 0;
        if (!to)
            break;
        String8 its = py_whole(c, arena, to, most, all);
        b32 same = py_object_marked(c, c->arena, addr, key, one.mark, &after) && after.field_count == one.field_count;
        for (u32 i = 0; same && !itself && i < one.field_count; i++)
            same = i == field ? after.fields[i].to == to && after.fields[i].to_mark == one.fields[i].to_mark
                              : after.fields[i].to != one.fields[i].to || !one.fields[i].to_mark ||
                                    !after.fields[i].to_mark || after.fields[i].to_mark == one.fields[i].to_mark;
        if (same)
            said = its, done = b_true;
    }
    if (!done)
        *all = 0;
    py_moment_done();
    return said;
}

/* is a dict the one an object keeps its attributes in, or a module or a class its names? */
internal b32 py_dict_of(PyCensus *c, u32 object, u64 dict) {
    PyBlock const *self = &c->blocks[object];
    u64 size;
    u32 got;
    u8 const *b = py_block_bytes(c, object, &size, &got);
    if (self->off == 32 && GetLE(b + 8, 8) == dict)
        return b_true;
    String8 name = c->types[self->type].is.name;
    u32 at = Str8Match(name, Str8Lit("module")) ? 16 : 0;
    if (!at && c->forms[self->form].kind == Py_Plain &&
        c->forms[self->form].basic >= 800) /* (a class: nothing else is) */
        at = PY_TYPE_DICT;
    return at && self->off + at + 8u <= got && GetLE(b + self->off + at, 8) == dict;
}

/* where in the program's memory a word is, but for the blocks: 0 if nowhere */
internal u64 py_stands(PyCensus *c, u64 word) {
    enum {
        STEP = MB(1)
    };
    Mappings maps = Proc_Maps(c->p, c->arena);
    u8 *b = PushArrayNoZero(c->arena, u8, STEP);
    u64 read = 0;
    for (u32 m = 0; m < maps.count; m++) {
        Mapping const *map = &maps.maps[m];
        for (u64 at = map->lo; map->readable && map->writable && at < map->hi && read < GB(1); at += STEP) {
            u32 want = (u32)Min((u64)STEP, map->hi - at), got = 0;
            Proc_ReadMany(c->p, &at, &b, &want, &got, 1);
            read += want;
            for (u32 k = 0; k + 8 <= got; k += 8) {
                u64 start;
                if ((GetLE(b + k, 8) & ~3ull) == word && py_block_at(c, at + k, &start) == PY_NONE)
                    return at + k;
            }
        }
    }
    return 0;
}

/* does an object refer to that address, as it is now? */
internal b32 py_holds_now(PyCensus *c, u32 block, u64 addr) {
    b32 holds = b_false;
    if (py_now_try(c, 0) && py_judged(c, block)) {
        u32 target = py_object_at(c, addr);
        py_refs(c, block);
        for (u32 k = 0; k < c->ref_count && !holds; k++)
            holds = c->refs[k] == target;
    }
    py_now_end(c);
    return holds;
}

/* What refers to an object. One that has it in the dict of its attributes is said itself, and not that dict */
internal u32 py_held_by(Proc *p, Chunk const *chunks, u32 n, Arena *arena, u64 addr, u32 max, HeapObject *out,
                        ObjectField *field_of) {
    PyCensus *c = py_moment(p, chunks, n);
    if (!c)
        return 0;
    u32 count = 0, kept = 0;
    u32 target = PY_NONE;
    if (c) {
        target = py_object_at(c, addr);
    }
    u32 *holder = PushArrayNoZero(c->arena, u32, max + 1);
    for (u32 i = 0; target != PY_NONE && i < c->block_count; i++) {
        if (!c->blocks[i].used || c->blocks[i].type == PY_NONE || c->types[c->blocks[i].type].leaf)
            continue;
        py_refs(c, i);
        b32 holds = b_false;
        for (u32 k = 0; k < c->ref_count && !holds; k++)
            holds = c->refs[k] == target;
        if (!holds)
            continue;
        count++;
        if (kept == max)
            continue;
        /* (is it so now, too?) */
        String8 its = c->types[c->blocks[i].type].is.key;
        if (!py_object(c, arena, i, its, addr, 1, &out[kept]) ||
            (!out[kept].field_count && !py_holds_now(c, i, addr))) {
            count--;
            continue;
        }
        field_of[kept] = out[kept].field_count ? out[kept].fields[0] : (ObjectField){ .to = addr };
        holder[kept++] = i;
    }
    /* By no object: a function that runs may have it in its variables, or C code. Those aren't read as what they are, so
     * no more is said than that its address stands somewhere outside of all objects */
    if (target != PY_NONE && !count && max) {
        u64 at = py_stands(c, addr);
        if (at) {
            out[0] =
                (HeapObject){ .addr = at,
                              .says = Str8F(arena,
                                            "no object: its address stands at 0x%llx (a function that runs, or C code)",
                                            (unsigned long long)at) };
            field_of[0] = (ObjectField){ .to = addr,
                                         .to_mark = py_mark(c, addr),
                                         .to_key = Str8Copy(arena, c->types[c->blocks[target].type].is.key) };
            count = 1;
        }
    }
    /* whose dicts they are */
    b32 dicts = b_false;
    for (u32 k = 0; k < kept; k++)
        dicts = dicts || c->forms[c->blocks[holder[k]].form].kind == Py_Dict;
    for (u32 i = 0; dicts && i < c->block_count; i++) {
        if (!c->blocks[i].used || c->blocks[i].type == PY_NONE || c->types[c->blocks[i].type].leaf)
            continue;
        for (u32 k = 0; k < kept; k++) {
            if (c->forms[c->blocks[holder[k]].form].kind != Py_Dict || !py_dict_of(c, i, out[k].addr))
                continue;
            /* (its key is a name now, and no str) */
            String8 name = field_of[k].name;
            if (name.size > 1 && name.str[0] == '"' && name.str[name.size - 1] == '"')
                field_of[k].name = Str8(name.str + 1, name.size - 2);
            HeapObject its;
            if (py_object(c, arena, i, c->types[c->blocks[i].type].is.key, addr, 1, &its))
                out[k] = its, holder[k] = i;
        }
    }
    for (u32 k = 0; k < kept; k++) {
        out[k].fields = 0;
        out[k].field_count = 0;
        b32 sure = b_false;
        for (u32 q = 0; !sure && py_now_try(c, q); q++) {
            out[k].says = py_says(c, arena, out[k].addr);
            out[k].mark = py_mark(c, out[k].addr);
            sure = py_now_same(c, q + 1 == PY_TRIES, 0, 0);
        }
        py_now_end(c);
        if (!sure)
            out[k].says = Str8Lit("?"), out[k].mark = 0;
        field_of[k].to_mark = py_mark(c, addr);
        field_of[k].to_key = Str8Copy(arena, c->types[c->blocks[target].type].is.key);
    }
    py_objects_made(c, arena, out, kept);
    u64 place = target == PY_NONE ? 0 : py_block_place(c, py_made(c), target);
    for (u32 k = 0; k < Min(count, max); k++)
        field_of[k].to_place = place;
    py_moment_done();
    return count;
}

/* ---- which words are references, for the maps by call site and by address ---- */

/*
 * There every word of a chunk that is an address in another counts as a pointer. Python's objects say more: letters and
 * numbers are none, nor are a hash, the links of the collector's list, or what is left behind an object's end of the one
 * before it. What a chunk is, is told by its first bytes; its class is looked up once and known for a while.
 */
typedef struct {
    Proc *p;
    i32 pid; /* (the next program may lie where the last one did) */
    Arena *arena;
    PyCensus c; /* of it only what is known of classes: no blocks */
    u64 at_ms;
} PyKnown;

internal PyKnown Py_Known;

/* the classes as they were met; 0: none can be asked for now */
internal PyCensus *py_known(Proc *p) {
    enum {
        KNOWN_MS = 10000 /* (a class may go, and another come to its place) */
    };
    PyKnown *k = &Py_Known;
    if (!p || (k->arena && k->p == p && k->pid == Proc_Pid(p) && OS_NowMs() - k->at_ms < KNOWN_MS))
        return k->arena && (!p || k->p == p) && k->c.l.version && !py_never(k->arena, &k->c.l).size ? &k->c : 0;
    if (k->arena)
        ArenaRelease(k->arena);
    k->p = p;
    k->pid = Proc_Pid(p);
    k->arena = ArenaAlloc(GB(1));
    k->c = (PyCensus){ .p = p, .arena = k->arena, .l = py_layout(p, k->arena) };
    k->c.pool_table_cap = 64;
    k->c.pool_table = PushArray(k->arena, u32, k->c.pool_table_cap);
    k->c.type_at = Rt_CacheMake(k->arena, 1 << 16);
    k->c.by_key = Rt_CacheMake(k->arena, 1 << 16);
    k->c.names = (PyCtx){ p, k->arena, Rt_CacheMake(k->arena, 1 << 16) };
    k->at_ms = OS_NowMs();
    return k->c.l.version && !py_never(k->arena, &k->c.l).size ? &k->c : 0;
}

/* the class of what begins at off, from what is known, or asked for now; PY_NONE: none is there */
internal u32 py_known_form(PyCensus *c, b32 ask, u8 const *b, u32 got, u32 off) {
    if (off + 16 > got)
        return PY_NONE;
    u64 refs = GetLE(b + off, 8), type = GetLE(b + off + 8, 8);
    if (!refs || (refs >> 32 & 0xffff) || type < 0x10000 || (type & 7) || type >> PY_ADDR_BITS)
        return PY_NONE;
    if (!ask) { /* (looked for without being put in, as Rt_CacheSlot does) */
        RtCache const *t = &c->type_at;
        u32 mask = t->cap - 1, at = (u32)((type * 0x9e3779b97f4a7c15ull) >> 40) & mask;
        while (t->keys[at] && t->keys[at] != type)
            at = (at + 1) & mask;
        return t->keys[at] && t->vals[at] ? (u32)t->vals[at] - 1 : PY_NONE;
    }
    u32 form = py_form_at(c, type);
    return form;
}

internal void refs_set(u64 *bits, u32 off, u32 got) {
    if (off + 8 <= got)
        bits[off / 512] |= 1ull << (off / 8 & 63);
}

/* a dict's table: its keys and values are references, its hashes and its index are none. false: it is no such table */
internal b32 py_table_refs(u8 const *b, u32 got, u64 size, u64 *bits) {
    u64 refs = got >= 32 ? GetLE(b, 8) : 0, usable = refs ? GetLE(b + 16, 8) : 0, used = refs ? GetLE(b + 24, 8) : 0;
    u32 slots = refs ? b[8] : 0, index = refs ? b[9] : 0, kind = refs ? b[10] : 0;
    if (!refs || refs >> 32 || slots < 3 || slots > 30 || index > 40 || kind > 2)
        return b_false;
    u32 width = slots < 8 ? 0 : slots < 16 ? 1 : slots < 32 ? 2 : 3;
    u64 entry = kind == 0 ? 24 : 16, at = 32 + (1ull << index);
    if (index != slots + width || usable + used != (1ull << slots << 1) / 3 || at + (usable + used) * entry > size)
        return b_false;
    MemZero(bits, (got / 512 + 1) * 8);
    for (u64 i = 0; i < used && at + entry <= got; i++, at += entry) {
        refs_set(bits, (u32)(at + entry - 16), got);
        if (kind != 2)
            refs_set(bits, (u32)(at + entry - 8), got);
    }
    return b_true;
}

/* those of an object at off, from one place in it to another */
internal void refs_range(u64 *bits, u32 off, u32 got, u64 from, u64 to) {
    for (u64 at = from; at < to && off + at + 8 <= got; at += 8)
        refs_set(bits, (u32)(off + at), got);
}

internal void py_refs_of(PyCensus *c, u32 form, u8 const *b, u32 off, u32 got, ChunkRefs *out) {
    PyForm const *f = &c->forms[form];
    PyLayout const *l = &c->l;
    u8 const *o = b + off;
    u32 have = got - off, words = got / 512 + 1;
#define WORD(at) ((at) + 8u <= have ? GetLE(o + (at), 8) : 0)
#define REF(at)  refs_set(out->bits, off + (at), got)
    MemZero(out->bits, words * 8);
    /* what is before the collector's header: its dict or values. Not the weak references to it: neither holds the other */
    if (f->before == 32)
        refs_set(out->bits, off - 24, got);
    REF(8); /* its class */
    switch (f->kind) {
    case Py_Number:
        break;
    case Py_Str:
        if (have >= l->str_state + 4u && !(GetLE(o + l->str_state, 4) >> 6 & 1)) /* (no ASCII: its UTF-8, once asked) */
            REF(l->str_ascii_size + 8);
        if (have >= l->str_state + 4u && !(GetLE(o + l->str_state, 4) >> 5 & 1))
            REF(l->str_ascii_size + 16); /* its letters, elsewhere */
        break;
    case Py_List:
        REF(l->list_items);
        break;
    case Py_Tuple:
        refs_range(out->bits, off, got, l->tuple_items, l->tuple_items + Min(WORD(l->tuple_size), (u64)have) * 8);
        break;
    case Py_Dict:
        REF(l->dict_keys), REF(l->dict_values);
        break;
    case Py_Set:
        REF(l->set_table);
        for (u32 i = 0; i < 8; i++)
            REF(l->set_table + 24 + i * 16);
        break;
    case Py_Deque:
        REF(24), REF(32);
        break;
    case Py_Weak:
        REF(24);
        break; /* (what is called when it is gone) */
    default:
        refs_range(out->bits, off, got, 16, f->basic + (f->words ? Min(WORD(16), (u64)have) * 8 : 0));
        break;
    }
    if (f->kind == Py_Frame)
        refs_range(out->bits, off, got, f->basic, have);
    /* its own members, of a class made from one of those */
    if (f->kind != Py_Tuple && f->kind != Py_Number && f->kind != Py_Weak)
        refs_range(out->bits, off, got, Max(f->members, 16u), f->basic);
    if (f->watchers >= 16 && f->watchers < f->basic && off + f->watchers + 8 <= got)
        out->bits[(off + f->watchers) / 512] &= ~(1ull << ((off + f->watchers) / 8 & 63));
    if (f->inline_values && f->basic + 8 <= have)
        refs_range(out->bits, off, got, f->basic + 8, f->basic + 8 + (u64)o[f->basic] * 8);
    /* (a long tuple goes on, and what is in a generator) */
    out->none_after = f->kind != Py_Tuple && f->kind != Py_Frame && !(f->kind == Py_Plain && f->words);
#undef WORD
#undef REF
#undef REFS
}

internal void py_chunk_refs(Proc *p, Chunk const *chunks, u8 *const *bytes, u32 const *got, u32 n, ChunkRefs *out) {
    PyCensus *c = py_known(p);
    if (!c)
        return;
    for (u32 i = 0; i < n; i++) {
        u8 const *b = bytes[i];
        /* (the allocator's checks: 16 bytes before it, or twice that) */
        u32 pad = !py_pad_here(b, got[i])                                            ? 0
                  : got[i] >= 2 * PY_PAD && py_pad_here(b + PY_PAD, got[i] - PY_PAD) ? 2 * PY_PAD
                                                                                     : PY_PAD;
        u32 form = PY_NONE, off = pad;
        for (; off <= pad + 32 && form == PY_NONE; off += form == PY_NONE ? 16 : 0) {
            form = py_known_form(c, p != 0, b + pad, got[i] - pad, off - pad);
            if (form != PY_NONE && c->forms[form].before != off - pad)
                form = PY_NONE;
        }
        if (form != PY_NONE)
            py_refs_of(c, form, b, off, got[i], &out[i]);
        else if (!pad)
            (void)py_table_refs(b, got[i], chunks[i].size, out[i].bits);
    }
}

internal Runtime const Runtime_Python = {
    .name = "python",
    .language = "Python",
    .read_max = 1024,
    .describe = py_describe,
    .also_malloc = b_true,
    .fields = py_fields,
    .types = py_types,
    .values = py_values,
    .value_at = py_value_at,
    .objects_at = py_objects_at,
    .held_by = py_held_by,
    .places = py_places,
    .values_made = py_values_made,
    .value_whole = py_value_whole,
    .refs = py_chunk_refs,
};

HEAP_RUNTIME_EXPORT(Runtime_Python);
