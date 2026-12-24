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

Runtime const Runtime_Python = {
    .name = "python",
    .language = "Python",
    .read_max = 1024,
    .describe = py_describe,
    .also_malloc = b_true,
};
