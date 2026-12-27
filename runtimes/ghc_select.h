/*
 * Which field of a record a GHC selector takes, told by its code (for ghc.c).
 *
 * An object says nothing of its fields' names, but a program has a function for each: `$fld:Session:userAgent`
 * loads the field from its place, wraps it up again if it was unpacked, and returns it. So the function is followed
 * here, instruction by instruction, as if it were called with an object of one given constructor, and what comes out is
 * read: which bytes of the object, and in what they were wrapped (`I#`, a pair, another record). With several
 * constructors it is followed once for each, and its own comparisons say where the field is in which.
 *
 * Nothing is run and nothing guessed: known are the few instructions GHC writes there (its own code generator, x86-64 and
 * arm64); at any other, at a comparison of something that isn't known, and after too many steps it stops, and there is
 * no answer.
 */
#pragma once
#include "heap_rt.h"

typedef enum {
    Select_x86_64,
    Select_arm64
} SelectArch;

typedef struct {
    SelectArch arch;
    /* len bytes at an address of the program; false: they can't be read */
    b32 (*read)(void *user, u64 addr, u8 *out, u32 len);
    /* is that one of the runtime's functions that apply R1 to arguments (stg_ap_p_fast)? */
    b32 (*applies)(void *user, u64 addr);
    void *user;
} SelectFrom;

typedef enum {
    Sel_Unknown,
    Sel_Number, /* v: a number, or an address: of the program, or of one of the areas below */
    Sel_Field,  /* len bytes of the object, from byte v */
    Sel_Given, /* an argument after the object: a class's functions, for a field whose type wants some. Not looked at */
    Sel_Tag,   /* the last three bits of the pointer in the field at v: is it evaluated? */
    Sel_Behind, /* the first word of what the field at v points to: jumped to, the field is evaluated and returned */
} SelKind;

typedef struct {
    u8 kind, len;
    u64 v;
} SelValue;

enum {
    SEL_WORDS = 64, /* what it may put on the stack and in the heap */
    SEL_STEPS = 200,
};

/* the areas, where no address of a program is */
#define SEL_OBJECT  (1ull << 60)
#define SEL_HEAP    (2ull << 60)
#define SEL_STACK   (3ull << 60)
#define SEL_BASE    (4ull << 60) /* GHC's own registers, kept in memory: only the heap's end is asked for */
#define SEL_RETURN  (5ull << 60) /* where the function returns to */
#define SEL_END     (6ull << 60) /* the heap's end: never reached */
#define SEL_AREA(v) ((v) & (0xfull << 60))

typedef struct {
    SelValue result;              /* a field, or a number: a pointer into `heap` (tagged), if it was wrapped up */
    SelValue heap[SEL_WORDS * 8]; /* by byte: what was put there, at its first */
    /* from here on how far it is */
    SelectFrom const *from;
    u64 pc, info;
    u32 size; /* of the object, in bytes */
    SelValue reg[32], real[32], stack[SEL_WORDS];
    b32 zero, carry, sign, over, only_zero, compared; /* the last comparison */
    b32 done;
} Selecting;

internal SelValue sel_number(u64 v) {
    return (SelValue){ Sel_Number, 8, v };
}

/* a place in the stack (a word) or the heap (kept by where its first byte is; an object's small fields share a word) */
internal SelValue *sel_place(Selecting *s, u64 addr, u32 len) {
    u64 area = SEL_AREA(addr), off = addr & ~area;
    if (off % len || off >= SEL_WORDS * 8)
        return 0;
    return area == SEL_STACK && len == 8 ? &s->stack[off / 8] : area == SEL_HEAP ? &s->heap[off] : 0;
}

internal b32 sel_load(Selecting *s, SelValue at, u32 len, SelValue *out) {
    *out = (SelValue){ 0 };
    if (at.kind == Sel_Field && at.len == 8 && len == 8) {
        *out = (SelValue){ Sel_Behind, 8, at.v };
        return b_true;
    }
    if (at.kind != Sel_Number)
        return b_false;
    u64 area = SEL_AREA(at.v), off = at.v & ~area;
    if (area == SEL_OBJECT) {
        if (off == 0 && len == 8)
            *out = sel_number(s->info);
        else if (off >= 8 && off + len <= s->size)
            *out = (SelValue){ Sel_Field, (u8)len, off };
        return out->kind != Sel_Unknown;
    }
    if (area == SEL_BASE) {
        *out = sel_number(SEL_END);
        return len == 8;
    }
    if (area == SEL_STACK || area == SEL_HEAP) {
        SelValue *place = sel_place(s, at.v, len);
        if (!place || (area == SEL_HEAP && place->len != len))
            return b_false;
        *out = *place;
        return out->kind != Sel_Unknown;
    }
    u8 bytes[8];
    if (area || !s->from->read(s->from->user, at.v, bytes, len))
        return b_false;
    *out = sel_number(GetLE(bytes, len));
    return b_true;
}

internal b32 sel_store(Selecting *s, SelValue at, SelValue v, u32 len) {
    if (at.kind != Sel_Number)
        return b_false;
    if (SEL_AREA(at.v) == SEL_BASE)
        return b_true; /* (how much heap it would like) */
    SelValue *place = sel_place(s, at.v, len);
    if (!place || (v.kind == Sel_Field && v.len != len))
        return b_false; /* (a part of a field, or more than it: not GHC's) */
    v.len = (u8)len;
    *place = v;
    return b_true;
}

/* a - b, or a & b, looked at: len bytes of each */
internal b32 sel_compare(Selecting *s, SelValue a, SelValue b, u32 len, b32 and) {
    s->compared = b_true;
    s->only_zero = b_false;
    if (and&&a.kind == Sel_Field && a.len == 8 && b.kind == Sel_Number && b.v == 7) {
        /* is the field evaluated? If not it is evaluated first, and the same comes out */
        s->only_zero = b_true;
        s->zero = b_false;
        return b_true;
    }
    if (a.kind != Sel_Number || b.kind != Sel_Number)
        return b_false;
    u32 bits = len * 8;
    u64 mask = bits == 64 ? ~0ull : (1ull << bits) - 1, x = a.v & mask, y = b.v & mask;
    u64 r = (and? x & y : x - y) & mask;
    s->zero = r == 0;
    s->sign = r >> (bits - 1) & 1;
    s->carry = !and&&x < y;
    s->over = !and&&((x ^ y) & (x ^ r)) >> (bits - 1) & 1;
    return b_true;
}

internal b32 sel_goto(Selecting *s, SelValue to) {
    if (to.kind == Sel_Behind) {
        s->result = (SelValue){ Sel_Field, 8, to.v };
        s->done = b_true;
        return b_true;
    }
    if (to.kind != Sel_Number)
        return b_false;
    if (to.v == SEL_RETURN) {
        s->result = s->reg[s->from->arch == Select_x86_64 ? 3 : 22]; /* R1: rbx, x22 */
        s->done = b_true;
        return b_true;
    }
    SelValue r1 = s->reg[s->from->arch == Select_x86_64 ? 3 : 22];
    if (r1.kind == Sel_Field && r1.len == 8 && s->from->applies(s->from->user, to.v)) {
        s->result = r1; /* (the field is a function of the class's, and given those at once) */
        s->done = b_true;
        return b_true;
    }
    s->pc = to.v;
    return !SEL_AREA(to.v);
}

/* the value in len bytes of a register, put into the whole of it */
internal SelValue sel_low(SelValue v, u32 len) {
    if (v.kind == Sel_Number && len < 8)
        v.v &= (1ull << len * 8) - 1;
    return v;
}

/* ---- x86-64 ---- */

typedef struct {
    u8 const *at, *end;
    b32 wide, half, short_end; /* REX.W, 66; it goes on past what was read */
    u32 rex, reg, rm;
    b32 memory;
    SelValue where; /* memory: its address */
} SelX86;

internal u64 x86_take(SelX86 *x, u32 n, b32 is_signed) {
    if (x->end - x->at < (isize)n) {
        x->short_end = b_true;
        return 0;
    }
    u64 v = GetLE(x->at, n);
    x->at += n;
    if (is_signed && n < 8 && (v >> (n * 8 - 1) & 1))
        v |= ~0ull << n * 8;
    return v;
}

/* the operands: a register, and a register or a place in memory. imm: how many bytes come after them */
internal b32 x86_operands(Selecting *s, SelX86 *x, u32 imm) {
    u32 m = (u32)x86_take(x, 1, b_false), mod = m >> 6;
    x->reg = (m >> 3 & 7) | (x->rex & 4) << 1;
    x->rm = (m & 7) | (x->rex & 1) << 3;
    x->memory = mod != 3;
    if (mod == 3)
        return !x->short_end;
    SelValue at = { 0 };
    u64 add = 0;
    b32 of_pc = b_false;
    if ((m & 7) == 4) {
        u32 sib = (u32)x86_take(x, 1, b_false);
        u32 base = (sib & 7) | (x->rex & 1) << 3, index = (sib >> 3 & 7) | (x->rex & 2) << 2;
        if ((sib & 7) == 5 && mod == 0) {
            at = sel_number(0);
            add = x86_take(x, 4, b_true);
        } else {
            at = s->reg[base];
        }
        if (index != 4) {
            if (s->reg[index].kind != Sel_Number)
                return b_false;
            add += s->reg[index].v << (sib >> 6);
        }
    } else if ((m & 7) == 5 && mod == 0) {
        of_pc = b_true;
        add = x86_take(x, 4, b_true);
    } else {
        at = s->reg[x->rm];
    }
    if (mod == 1)
        add += x86_take(x, 1, b_true);
    else if (mod == 2)
        add += x86_take(x, 4, b_true);
    if (of_pc)
        at = sel_number(s->pc + imm); /* (the address of what follows: `at` is set to it below) */
    x->where = at;
    if (at.kind == Sel_Number)
        x->where.v += add;
    else if (add)
        return b_false;
    return !x->short_end;
}

internal b32 x86_condition(Selecting const *s, u32 code, b32 *yes) {
    if (!s->compared || (s->only_zero && code >> 1 != 2))
        return b_false;
    b32 is = b_false;
    switch (code >> 1) {
    case 1:
        is = s->carry;
        break;
    case 2:
        is = s->zero;
        break;
    case 3:
        is = s->carry || s->zero;
        break;
    case 4:
        is = s->sign;
        break;
    case 6:
        is = s->sign != s->over;
        break;
    case 7:
        is = s->zero || s->sign != s->over;
        break;
    default:
        return b_false;
    }
    *yes = (code & 1) ? !is : is;
    return b_true;
}

/* add, and, sub, cmp by a number or a register (the operation as x86 numbers them) */
internal b32 x86_arithmetic(Selecting *s, u32 op, SelValue a, SelValue b, u32 len, SelValue *out, b32 *kept) {
    *kept = b_true;
    *out = a;
    if (op == 7) {
        *kept = b_false;
        return sel_compare(s, a, b, len, b_false);
    }
    if (op == 4 && a.kind == Sel_Field && a.len == 8 && len == 8 && b.kind == Sel_Number && b.v == ~7ull) {
        s->compared = b_false;
        return b_true; /* the pointer without its tag */
    }
    if (a.kind != Sel_Number || b.kind != Sel_Number || len < 4 || (op != 0 && op != 4 && op != 5))
        return b_false;
    out->v = op == 0 ? a.v + b.v : op == 5 ? a.v - b.v : a.v & b.v;
    *out = sel_low(*out, len);
    s->compared = b_false; /* (nobody asks what an addition left) */
    return b_true;
}

internal b32 x86_step(Selecting *s) {
    /* a page's end may be near: fewer bytes then */
    u8 bytes[16];
    u32 got = sizeof(bytes);
    while (got && !s->from->read(s->from->user, s->pc, bytes, got))
        got /= 2;
    if (!got)
        return b_false;
    SelX86 x = { .at = bytes, .end = bytes + got };
    u32 repeat = 0;
    u32 op = (u32)x86_take(&x, 1, b_false);
    for (; op == 0x66 || op == 0xf2 || op == 0xf3; op = (u32)x86_take(&x, 1, b_false))
        op == 0x66 ? (void)(x.half = b_true) : (void)(repeat = op);
    if ((op & 0xf0) == 0x40) {
        x.rex = op & 15;
        x.wide = (op & 8) != 0;
        op = (u32)x86_take(&x, 1, b_false);
    }
    if (op == 0x0f)
        op = 0x0f00 | (u32)x86_take(&x, 1, b_false);
    u32 len = x.wide ? 8 : x.half ? 2 : 4, imm = len == 2 ? 2 : 4;
    /* how long it is has to be known before an address is made of where it ends */
    b32 operands = op == 0x89 || op == 0x8b || op == 0x88 || op == 0x8a || op == 0x8d || op == 0xc7 || op == 0x63 ||
                   op == 0x81 || op == 0x83 || op == 0x80 || op == 0x39 || op == 0x3b || op == 0x85 || op == 0x84 ||
                   op == 0xf6 || op == 0xf7 || op == 0xff || op == 0x01 || op == 0x03 || op == 0x31 || op == 0x33 ||
                   op == 0x0f10 || op == 0x0f11 || op == 0x0f28 || op == 0x0fb6 || op == 0x0fb7 || op == 0x0fbe ||
                   op == 0x0fbf || op == 0x0f1f;
    u32 after = op == 0xc7 || op == 0x81 || op == 0xf7 ? imm : op == 0x83 || op == 0x80 || op == 0xf6 ? 1 : 0;
    if (operands) {
        u64 pc = s->pc;
        SelX86 ahead = x;
        /* once to see how long it is, once for the address, counted from its end */
        s->pc = 0;
        b32 ok = x86_operands(s, &ahead, after);
        s->pc = pc + (u64)(ahead.at - bytes);
        ok = ok && x86_operands(s, &x, after);
        if (!ok) {
            s->pc = pc;
            return b_false;
        }
    }
    u64 number = after ? x86_take(&x, after, b_true) : 0;
    u64 near = 0;
    if (op == 0xeb || (op >= 0x70 && op < 0x80) || op == 0xa8 || op == 0x3c)
        near = x86_take(&x, 1, b_true);
    else if (op == 0xe9 || (op >= 0x0f80 && op < 0x0f90) || op == 0x05 || op == 0x25 || op == 0x2d || op == 0x3d)
        near = x86_take(&x, op >= 0x0f80 || op == 0xe9 ? 4 : imm, b_true);
    else if (op >= 0xb8 && op < 0xc0)
        near = x86_take(&x, x.wide ? 8 : imm, b_false);
    if (x.short_end)
        return b_false;
    u64 next = s->pc = s->pc + (operands ? after : (u64)(x.at - bytes));

    SelValue v = { 0 }, of = { 0 };
    b32 kept, yes, bytewide = op == 0x88 || op == 0x8a || op == 0x80 || op == 0x84 || op == 0xf6;
    if (bytewide && !x.rex && ((!x.memory && x.rm > 3) || (op != 0x80 && op != 0xf6 && x.reg > 3)))
        return b_false; /* ah, ch, dh, bh: never GHC's */
    switch (op) {
    case 0x90:
    case 0x0f1f:
        return b_true;
    case 0x8a:
    case 0x8b:
        len = op == 0x8a ? 1 : len;
        if (!x.memory)
            v = sel_low(s->reg[x.rm], len);
        else if (!sel_load(s, x.where, len, &v))
            return b_false;
        s->reg[x.reg] = v;
        return b_true;
    case 0x0fb6:
    case 0x0fbe:
    case 0x0fb7:
    case 0x0fbf:
    case 0x63: {
        u32 from = op == 0x63 ? 4 : op == 0x0fb6 || op == 0x0fbe ? 1 : 2;
        if (!x.memory)
            v = sel_low(s->reg[x.rm], from);
        else if (!sel_load(s, x.where, from, &v))
            return b_false;
        if (v.kind == Sel_Number && op != 0x0fb6 && op != 0x0fb7 && (v.v >> (from * 8 - 1) & 1))
            v.v |= ~0ull << from * 8;
        s->reg[x.reg] = sel_low(v, len);
        return b_true;
    }
    case 0x88:
    case 0x89:
        len = op == 0x88 ? 1 : len;
        v = sel_low(s->reg[x.reg], len);
        if (x.memory)
            return sel_store(s, x.where, v, len);
        s->reg[x.rm] = v;
        return b_true;
    case 0xc7:
        if (x.reg & 7)
            return b_false;
        v = sel_low(sel_number(number), len);
        if (x.memory)
            return sel_store(s, x.where, v, len);
        s->reg[x.rm] = v;
        return b_true;
    case 0x8d:
        if (!x.memory || x.where.kind != Sel_Number)
            return b_false;
        s->reg[x.reg] = sel_low(x.where, len);
        return b_true;
    case 0x0f10:
    case 0x0f11:
    case 0x0f28:
        len = repeat == 0xf2 ? 8 : repeat == 0xf3 ? 4 : 0;
        if (op == 0x0f11 && x.memory)
            return len && sel_store(s, x.where, s->real[x.reg], len);
        if (op == 0x0f11)
            return b_false;
        if (!x.memory)
            v = s->real[x.rm];
        else if (!len || !sel_load(s, x.where, len, &v))
            return b_false;
        s->real[x.reg] = v;
        return b_true;
    case 0x80:
    case 0x81:
    case 0x83:
        len = op == 0x80 ? 1 : len;
        if (x.memory && !sel_load(s, x.where, len, &of))
            return b_false;
        if (!x.memory)
            of = s->reg[x.rm];
        if (!x86_arithmetic(s, x.reg & 7, of, sel_number(number), len, &v, &kept) || (kept && x.memory))
            return b_false;
        if (kept)
            s->reg[x.rm] = v;
        return b_true;
    case 0x01:
    case 0x03:
    case 0x39:
    case 0x3b:
        if (x.memory && !sel_load(s, x.where, len, &of))
            return b_false;
        if (!x.memory)
            of = s->reg[x.rm];
        if (!(op & 2) ? !x86_arithmetic(s, op < 0x39 ? 0 : 7, of, s->reg[x.reg], len, &v, &kept)
                      : !x86_arithmetic(s, op < 0x39 ? 0 : 7, s->reg[x.reg], of, len, &v, &kept))
            return b_false;
        if (kept && x.memory)
            return b_false;
        if (kept)
            s->reg[op & 2 ? x.reg : x.rm] = v;
        return b_true;
    case 0x31:
    case 0x33:
        if (x.memory || x.rm != x.reg)
            return b_false;
        s->reg[x.reg] = sel_number(0);
        s->compared = b_false;
        return b_true;
    case 0x05:
    case 0x25:
    case 0x2d:
    case 0x3d:
        if (!x86_arithmetic(s, op >> 3, s->reg[0], sel_number(near), len, &v, &kept))
            return b_false;
        if (kept)
            s->reg[0] = v;
        return b_true;
    case 0x3c:
        return sel_compare(s, s->reg[0], sel_number(near), 1, b_false);
    case 0xa8:
        return sel_compare(s, s->reg[0], sel_number(near), 1, b_true);
    case 0x84:
    case 0x85:
    case 0xf6:
    case 0xf7:
        if (x.memory || (op >= 0xf6 && (x.reg & 7)))
            return b_false;
        return sel_compare(s, s->reg[x.rm], op >= 0xf6 ? sel_number(number) : s->reg[x.reg], op & 1 ? len : 1, b_true);
    case 0xeb:
    case 0xe9:
        return sel_goto(s, sel_number(next + near));
    case 0xff:
        if ((x.reg & 7) != 4)
            return b_false;
        if (!x.memory)
            return sel_goto(s, s->reg[x.rm]);
        return sel_load(s, x.where, 8, &v) && sel_goto(s, v);
    }
    if ((op >= 0x70 && op < 0x80) || (op >= 0x0f80 && op < 0x0f90)) {
        if (!x86_condition(s, op & 15, &yes))
            return b_false;
        return !yes || sel_goto(s, sel_number(next + near));
    }
    if (op >= 0xb8 && op < 0xc0) {
        s->reg[(op & 7) | (x.rex & 1) << 3] = sel_number(near);
        return b_true;
    }
    return b_false;
}

/* ---- arm64 ---- */

/* the number an `and`, an `orr` has in it: a run of ones, turned, again and again */
internal b32 arm_mask(u32 n, u32 turned, u32 ones, u64 *out) {
    u32 size = 64;
    if (!n)
        for (size = 32; size > 1 && (ones & size); size /= 2)
            ;
    if (size < 2 || (!n && size == 32 && (ones & 32)))
        return b_false;
    u32 count = (ones & (size - 1)) + 1, by = turned & (size - 1);
    if (count == size)
        return b_false;
    u64 full = size == 64 ? ~0ull : (1ull << size) - 1, run = (1ull << count) - 1;
    run = by ? ((run >> by) | (run << (size - by))) & full : run;
    *out = 0;
    for (u32 at = 0; at < 64; at += size)
        *out |= run << at;
    return b_true;
}

internal u64 arm_signed(u64 v, u32 bits) {
    return v >> (bits - 1) & 1 ? v | ~0ull << bits : v;
}

internal b32 arm_condition(Selecting const *s, u32 code, b32 *yes) {
    if (!s->compared || (s->only_zero && code >> 1 != 0))
        return b_false;
    b32 is;
    switch (code >> 1) {
    case 0:
        is = s->zero;
        break;
    case 1:
        is = !s->carry;
        break; /* (arm's carry is x86's, the other way round) */
    case 2:
        is = s->sign;
        break;
    case 4:
        is = !s->carry && !s->zero;
        break;
    case 5:
        is = s->sign == s->over;
        break;
    case 6:
        is = !s->zero && s->sign == s->over;
        break;
    default:
        return b_false;
    }
    *yes = (code & 1) ? !is : is;
    return b_true;
}

internal SelValue arm_reg(Selecting const *s, u32 r) {
    return r == 31 ? sel_number(0) : s->reg[r];
}

/* a load or a store of 1 << scale bytes: opc 0 stores, 1 loads, 2 and 3 load with the sign */
internal b32 arm_move(Selecting *s, u32 r, SelValue at, u32 scale, u32 opc, b32 real) {
    u32 len = 1u << scale;
    if (opc == 0)
        return sel_store(s, at, real ? s->real[r] : sel_low(arm_reg(s, r), len), len);
    SelValue v;
    if ((real && opc != 1) || !sel_load(s, at, len, &v))
        return b_false;
    if (opc > 1 && v.kind == Sel_Number && len < 8)
        v.v = arm_signed(v.v, len * 8);
    if (opc == 3)
        v = sel_low(v, 4);
    if (real)
        s->real[r] = v;
    else if (r != 31)
        s->reg[r] = v;
    return b_true;
}

internal b32 arm_step(Selecting *s) {
    u8 bytes[4];
    if ((s->pc & 3) || !s->from->read(s->from->user, s->pc, bytes, 4))
        return b_false;
    u32 w = (u32)GetLE(bytes, 4), d = w & 31, n = w >> 5 & 31, m = w >> 16 & 31;
    u64 here = s->pc;
    b32 wide = w >> 31, yes;
    u32 len = wide ? 8 : 4;
    s->pc += 4;
    if (w == 0xd503201f)
        return b_true; /* nop */
    if ((w & 0xfffffc1f) == 0xd61f0000)
        return sel_goto(s, arm_reg(s, n)); /* br */
    if ((w & 0xfc000000) == 0x14000000)
        return sel_goto(s, sel_number(here + (arm_signed(w & 0x3ffffff, 26) << 2))); /* b */
    if ((w & 0xff000010) == 0x54000000) {                                            /* b.cond */
        if (!arm_condition(s, w & 15, &yes))
            return b_false;
        return !yes || sel_goto(s, sel_number(here + (arm_signed(w >> 5 & 0x7ffff, 19) << 2)));
    }
    if ((w & 0x7e000000) == 0x34000000) { /* cbz, cbnz */
        SelValue v = sel_low(arm_reg(s, d), len);
        if (v.kind != Sel_Number && v.kind != Sel_Tag)
            return b_false;
        b32 zero = v.kind == Sel_Number && !v.v; /* (a tag: as if it were evaluated) */
        yes = (w >> 24 & 1) ? !zero : zero;
        return !yes || sel_goto(s, sel_number(here + (arm_signed(w >> 5 & 0x7ffff, 19) << 2)));
    }
    if ((w & 0x7e000000) == 0x36000000) { /* tbz, tbnz */
        SelValue v = arm_reg(s, d);
        if (v.kind != Sel_Number)
            return b_false;
        b32 set = v.v >> ((w >> 31) << 5 | (w >> 19 & 31)) & 1;
        yes = (w >> 24 & 1) ? set : !set;
        return !yes || sel_goto(s, sel_number(here + (arm_signed(w >> 5 & 0x3fff, 14) << 2)));
    }
    if ((w & 0x1f000000) == 0x10000000) { /* adr, adrp */
        u64 by = arm_signed((w >> 5 & 0x7ffff) << 2 | (w >> 29 & 3), 21);
        if (d != 31)
            s->reg[d] = sel_number(wide ? (here & ~0xfffull) + (by << 12) : here + by);
        return b_true;
    }
    if ((w & 0x1f800000) == 0x11000000 || (w & 0x1f200000) == 0x0b000000) { /* add, sub: a number, a register */
        b32 number = (w & 0x1f800000) == 0x11000000, minus = w >> 30 & 1, flags = w >> 29 & 1;
        if (number ? n == 31 || (d == 31 && !flags) : (w >> 22 & 3) != 0)
            return b_false; /* (sp; a shift other than to the left) */
        SelValue a = arm_reg(s, n);
        SelValue b = number ? sel_number((u64)(w >> 10 & 0xfff) << (w >> 22 & 1 ? 12 : 0)) : arm_reg(s, m);
        if (!number && b.kind == Sel_Number)
            b.v <<= w >> 10 & 63;
        if (flags && d == 31)
            return minus && sel_compare(s, a, b, len, b_false);
        if (flags || a.kind != Sel_Number || b.kind != Sel_Number)
            return b_false;
        s->reg[d == 31 ? 0 : d] = d == 31 ? s->reg[0] : sel_low(sel_number(minus ? a.v - b.v : a.v + b.v), len);
        return b_true;
    }
    if ((w & 0x1f800000) == 0x12800000) { /* movn, movz, movk */
        u32 by = (w >> 21 & 3) * 16, opc = w >> 29 & 3;
        u64 v = (u64)(w >> 5 & 0xffff) << by;
        if (opc == 1 || d == 31 || (opc == 3 && s->reg[d].kind != Sel_Number))
            return b_false;
        v = opc == 0 ? ~v : opc == 2 ? v : (s->reg[d].v & ~(0xffffull << by)) | v;
        s->reg[d] = sel_low(sel_number(v), len);
        return b_true;
    }
    if ((w & 0x1f800000) == 0x12000000 || (w & 0x1f000000) == 0x0a000000) { /* and, orr, tst; mov */
        b32 number = (w & 0x1f800000) == 0x12000000;
        u32 opc = w >> 29 & 3;
        SelValue a = arm_reg(s, n), b = number ? sel_number(0) : arm_reg(s, m), v;
        if (number ? !arm_mask(w >> 22 & 1, w >> 16 & 63, w >> 10 & 63, &b.v) : (w & 0x00e0fc00) != 0)
            return b_false; /* (a register shifted, or its bits turned round) */
        if (opc == 3 && d == 31)
            return sel_compare(s, a, b, len, b_true);
        if (opc == 1 && !number && n == 31)
            v = sel_low(b, len);
        else if (opc == 0 && a.kind == Sel_Field && a.len == 8 && wide && b.kind == Sel_Number && b.v == ~7ull)
            v = a; /* the pointer without its tag */
        else if (opc == 0 && a.kind == Sel_Field && a.len == 8 && b.kind == Sel_Number && b.v == 7)
            v = (SelValue){ Sel_Tag, 8, a.v };
        else if (opc < 2 && a.kind == Sel_Number && b.kind == Sel_Number)
            v = sel_low(sel_number(opc ? a.v | b.v : a.v & b.v), len);
        else
            return b_false;
        if (d == 31)
            return b_false;
        s->reg[d] = v;
        return b_true;
    }
    if ((w & 0x3f800000) == 0x13000000) { /* ubfx, sbfx, uxtb, sxtw: the lowest bits */
        u32 from = w >> 16 & 63, to = w >> 10 & 63;
        SelValue v = arm_reg(s, n);
        b32 unsigned_ = w >> 30 & 1;
        if (d == 31 || from > to)
            return b_false;
        if (v.kind == Sel_Number) {
            u32 bits = to - from + 1;
            v.v >>= from;
            if (bits < 64)
                v.v &= (1ull << bits) - 1;
            if (!unsigned_ && bits < 64)
                v.v = arm_signed(v.v, bits);
            v = sel_low(v, len);
        } else if (v.kind != Sel_Field || from || to + 1 < v.len * 8u) {
            return b_false;
        }
        s->reg[d] = v;
        return b_true;
    }
    if ((w & 0x3a000000) == 0x38000000) { /* loads and stores, of numbers and (bit 26) of floats */
        u32 scale = w >> 30, opc = w >> 22 & 3;
        b32 real = w >> 26 & 1;
        SelValue at = arm_reg(s, n);
        u64 by;
        if (n == 31 || (real && scale < 2))
            return b_false;
        if (w >> 24 & 1)
            by = (u64)(w >> 10 & 0xfff) << scale;
        else if ((w & 0x00200c00) == 0)
            by = arm_signed(w >> 12 & 0x1ff, 9);
        else if ((w & 0x00200c00) == 0x00200800 && (w >> 13 & 3) == 3 && arm_reg(s, m).kind == Sel_Number)
            by = arm_reg(s, m).v << (w >> 12 & 1 ? scale : 0);
        else
            return b_false;
        if (at.kind == Sel_Number)
            at.v += by;
        else if (by)
            return b_false;
        return arm_move(s, d, at, scale, opc, real);
    }
    if ((w & 0xffbffc00) == 0x1e204000) { /* fmov, from one to another */
        s->real[d] = s->real[n];
        return b_true;
    }
    return b_false;
}

/* ---- followed ---- */

/* The selector at `code`, called with an object of the constructor whose info pointer is `info`, the `index`th of its
 * type (0 the first), of `size` bytes: true, and what it returns in s->result. A constructor that has no such field:
 * false too, as an error is all that comes out */
internal b32 Select_Follow(Selecting *s, SelectFrom const *from, u64 code, u64 info, u32 index, u32 size) {
    enum {
        TOP = SEL_WORDS / 2
    };
    b32 x86 = from->arch == Select_x86_64;
    *s = (Selecting){ .from = from, .pc = code, .info = info, .size = size };
    s->stack[TOP] = sel_number(SEL_RETURN);
    /* GHC's registers: the first argument (R2), the stack, the heap (its last word in use), the others, the stack's end */
    s->reg[x86 ? 14 : 23] = sel_number(SEL_OBJECT + Min(index + 1, 7u));
    u8 const more[2][4] = { { 6, 7, 8, 9 }, { 24, 25, 26, 27 } }; /* R3 to R6 */
    for (u32 i = 0; i < 4; i++)
        s->reg[more[!x86][i]] = (SelValue){ Sel_Given, 8, 0 };
    s->reg[x86 ? 5 : 20] = sel_number(SEL_STACK + TOP * 8);
    s->reg[x86 ? 12 : 21] = sel_number(SEL_HEAP);
    s->reg[x86 ? 13 : 19] = sel_number(SEL_BASE + 0x800);
    s->reg[x86 ? 15 : 28] = sel_number(0);
    for (u32 step = 0; step < SEL_STEPS && !s->done; step++)
        if (!(x86 ? x86_step(s) : arm_step(s)))
            return b_false;
    if (!s->done)
        return b_false;
    return s->result.kind == Sel_Field || (s->result.kind == Sel_Number && SEL_AREA(s->result.v) == SEL_HEAP);
}
