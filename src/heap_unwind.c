/*
 * Unwind tables (.eh_frame): what a compiler writes down for exceptions and debuggers, of each function where in
 * its frame it has saved its caller's registers, by the address it has come to. Read for one register at a time;
 * what a frame is, heap_dwarf.c and runtimes/stack.c say.
 *
 * The section is entries one after another. A CIE has what several functions share, with the instructions they
 * all begin with; an FDE is one function's, its range and its own instructions. They are for a small machine:
 * "from this address on, register N is saved at the canonical frame address and so much".
 */
#include "heap_unwind.h"
#include "base_sort.h"

/* a place in the section; what is read past its end is 0, and `bad` says so */
typedef struct {
    String8 s;
    u64 at;
    b32 bad;
} Reader;

internal u64 rd_fixed(Reader *r, u32 n) {
    if (r->at > r->s.size || n > r->s.size - r->at) {
        r->bad = b_true;
        return 0;
    }
    u64 v = GetLE(r->s.str + r->at, n);
    r->at += n;
    return v;
}

internal u64 rd_leb(Reader *r, b32 has_sign) {
    u64 v = 0;
    for (u32 shift = 0; !r->bad;) {
        u64 b = rd_fixed(r, 1);
        if (shift < 64)
            v |= (b & 0x7f) << shift;
        shift += 7;
        if (!(b & 0x80)) {
            if (has_sign && shift < 64 && (b & 0x40))
                v |= ~0ull << shift;
            break;
        }
    }
    return v;
}

internal void rd_skip(Reader *r, u64 n) {
    if (r->at > r->s.size || n > r->s.size - r->at)
        r->bad = b_true;
    else
        r->at += n;
}

/* an address or a length in the encoding the CIE says (DW_EH_PE_*): its low half how it is written, its high half
 * from where it counts: from nothing, or from its own place */
internal u64 rd_encoded(Reader *r, u64 section_address, u32 encoding, b32 length) {
    u64 place = section_address + r->at, v = 0;
    switch (encoding & 0x0f) {
    case 0x00: /* an address as it is */
    case 0x04:
    case 0x0c:
        v = rd_fixed(r, 8);
        break;
    case 0x02:
        v = rd_fixed(r, 2);
        break;
    case 0x0a:
        v = (u64)(i64)(i16)rd_fixed(r, 2);
        break;
    case 0x03:
        v = rd_fixed(r, 4);
        break;
    case 0x0b:
        v = (u64)(i64)(i32)rd_fixed(r, 4);
        break;
    default:
        r->bad = b_true;
    }
    if (length)
        return v;
    if ((encoding & 0xf0) == 0x10)
        return v + place;
    if (encoding & 0xf0)
        r->bad = b_true;
    return v;
}

typedef struct {
    Reader code; /* the instructions all of its functions begin with */
    u64 code_step;
    i64 data_step;
    u32 encoding;  /* of addresses */
    b32 augmented; /* its functions' entries have more, with its length before it */
    u32 returns;   /* the register whose place is the return address's */
} Cie;

/* a number of the table's in bytes. (What a broken one says may be of any size: it wraps) */
internal i64 stepped(u64 number, Cie const *cie) {
    return (i64)(number * (u64)cie->data_step);
}

/* the entry at `at`: a reader of it alone, past its length; *next where the one after it begins */
internal b32 entry_open(String8 section, u64 at, Reader *entry, u64 *next) {
    Reader r = { section, at, b_false };
    u64 length = rd_fixed(&r, 4);
    if (r.bad || !length || length >= 0xfffffff0 || length > section.size - r.at)
        return b_false; /* the end; or 64-bit DWARF: not read */
    *next = r.at + length;
    *entry = (Reader){ Str8Prefix(section, *next), r.at, b_false };
    return b_true;
}

internal b32 cie_read(String8 section, u64 at, Cie *cie) {
    Reader r;
    u64 next;
    MemZero(cie, sizeof(*cie));
    if (!entry_open(section, at, &r, &next) || rd_fixed(&r, 4) != 0)
        return b_false;
    u64 version = rd_fixed(&r, 1);
    u8 says[8] = { 0 };
    for (u32 i = 0; !r.bad; i++) {
        u8 c = (u8)rd_fixed(&r, 1);
        if (!c)
            break;
        if (i + 1 >= sizeof(says))
            return b_false;
        says[i] = c;
    }
    if (version != 1 && version != 3)
        return b_false;
    cie->code_step = rd_leb(&r, b_false);
    cie->data_step = (i64)rd_leb(&r, b_true);
    if (version == 1)
        cie->returns = (u32)rd_fixed(&r, 1);
    else
        cie->returns = (u32)rd_leb(&r, b_false);
    if (says[0] == 'z') {
        cie->augmented = b_true;
        u64 more = rd_leb(&r, b_false), begins = r.at;
        for (u32 i = 1; says[i] && !r.bad; i++) {
            if (says[i] == 'R') {
                cie->encoding = (u32)rd_fixed(&r, 1);
            } else if (says[i] == 'L') {
                rd_fixed(&r, 1);
            } else if (says[i] == 'P') {
                u32 encoding = (u32)rd_fixed(&r, 1);
                rd_encoded(&r, 0, encoding & 0x0f, b_true);
            } else if (says[i] != 'S' && says[i] != 'B' && says[i] != 'G') {
                return b_false; /* (S a signal's frame; B, G arm64's signed returns: nothing follows them) */
            }
        }
        r.at = begins;
        rd_skip(&r, more);
    } else if (says[0]) {
        return b_false;
    }
    cie->code = r;
    return !r.bad;
}

/* a function's entry: its CIE, its range, and `code` at its own instructions */
internal b32 fde_read(UnwindTables const *t, u64 at, Cie *cie, Reader *code, u64 *from, u64 *to, u64 *next) {
    Reader r;
    if (!entry_open(t->section, at, &r, next))
        return b_false;
    u64 place = r.at, back = rd_fixed(&r, 4);
    if (!back || back > place || !cie_read(t->section, place - back, cie))
        return b_false;
    *from = rd_encoded(&r, t->address, cie->encoding, b_false);
    *to = *from + rd_encoded(&r, t->address, cie->encoding, b_true);
    if (cie->augmented)
        rd_skip(&r, rd_leb(&r, b_false));
    *code = r;
    return !r.bad && *to > *from;
}

internal int range_cmp(void const *a, void const *b, void *ctx) {
    Unused(ctx);
    u64 x = ((UnwindRange const *)a)->from, y = ((UnwindRange const *)b)->from;
    return x < y ? -1 : x > y;
}

UnwindTables Unwind_Read(Arena *arena, String8 section, u64 address) {
    UnwindTables t = { section, address, 0, 0 };
    Reader r;
    u32 entries = 0;
    for (u64 at = 0, next; entry_open(section, at, &r, &next); at = next)
        entries++;
    t.ranges = PushArrayNoZero(arena, UnwindRange, entries + 1);
    for (u64 at = 0, next; entry_open(section, at, &r, &next); at = next) {
        Cie cie;
        u64 from, to, unused;
        if (fde_read(&t, at, &cie, &r, &from, &to, &unused))
            t.ranges[t.count++] = (UnwindRange){ from, to, at };
    }
    Sort(t.ranges, t.count, sizeof(UnwindRange), range_cmp, 0);
    return t;
}

/* where the register is: saved, so far from the canonical address; or not said to be */
typedef enum {
    Is_Same = 0, /* it wasn't touched, or nothing is said */
    Is_Saved,
    Is_Undefined,
    Is_Else, /* somewhere else, in a way that isn't worked out */
} RuleIs;
typedef struct {
    b32 saved;
    i64 offset;
    RuleIs is;
} Rule;

/* how the canonical address is found: a register and so much more */
typedef struct {
    b32 known;
    u32 reg;
    i64 offset;
    u64 since; /* the address from which on it is this register */
} Canonical;

/* runs instructions up to pc, from address *at on; `first`: the rule they all begin with (what "restore" means) */
internal b32 rules_run(Reader *r, Cie const *cie, u64 section_address, u64 pc, u32 reg, u64 *at, Rule first, Rule *rule,
                       Canonical *cfa) {
    enum {
        DEEPEST = 16
    };
    Rule kept[DEEPEST];
    Canonical kept_cfa[DEEPEST], next = *cfa;
    u32 depth = 0;
    while (r->at < r->s.size && !r->bad) {
        u32 op = (u32)rd_fixed(r, 1), low = op & 0x3f;
        u64 to = *at, which = ~0ull;
        Rule now = { 0 };
        switch (op & 0xc0) {
        case 0x40: /* advance_loc */
            to += low * cie->code_step;
            break;
        case 0x80: /* offset */
            which = low;
            now = (Rule){ b_true, stepped(rd_leb(r, b_false), cie), Is_Saved };
            break;
        case 0xc0: /* restore */
            which = low;
            now = first;
            break;
        default:
            switch (op) {
            case 0x00: /* nop */
            case 0x2c: /* arm64: the return address is signed from here on, or is not any more */
            case 0x2d:
                break;
            case 0x01: /* set_loc */
                to = rd_encoded(r, section_address, cie->encoding, b_false);
                break;
            case 0x02: /* advance_loc1, 2, 4 */
                to += rd_fixed(r, 1) * cie->code_step;
                break;
            case 0x03:
                to += rd_fixed(r, 2) * cie->code_step;
                break;
            case 0x04:
                to += rd_fixed(r, 4) * cie->code_step;
                break;
            case 0x05: /* offset_extended */
                which = rd_leb(r, b_false);
                now = (Rule){ b_true, stepped(rd_leb(r, b_false), cie), Is_Saved };
                break;
            case 0x11: /* offset_extended_sf */
                which = rd_leb(r, b_false);
                now = (Rule){ b_true, stepped(rd_leb(r, b_true), cie), Is_Saved };
                break;
            case 0x06: /* restore_extended */
                which = rd_leb(r, b_false);
                now = first;
                break;
            case 0x07: /* undefined, same_value */
            case 0x08:
                which = rd_leb(r, b_false);
                now.is = op == 0x07 ? Is_Undefined : Is_Same;
                break;
            case 0x09: /* register; val_offset, val_offset_sf: a value, and nowhere saved */
            case 0x14:
            case 0x15:
                which = rd_leb(r, b_false);
                rd_leb(r, b_false);
                now.is = Is_Else;
                break;
            case 0x10: /* expression, val_expression: not worked out */
            case 0x16:
                which = rd_leb(r, b_false);
                rd_skip(r, rd_leb(r, b_false));
                now.is = Is_Else;
                break;
            case 0x0a: /* remember_state */
                if (depth == DEEPEST)
                    return b_false;
                kept_cfa[depth] = *cfa;
                kept[depth++] = *rule;
                break;
            case 0x0b: /* restore_state */
                if (!depth)
                    return b_false;
                *rule = kept[--depth];
                next = kept_cfa[depth];
                break;
            case 0x0c: /* def_cfa, def_cfa_sf: how the canonical address is found */
            case 0x12: {
                u32 from = (u32)rd_leb(r, b_false);
                i64 more = op == 0x0c ? (i64)rd_leb(r, b_false) : stepped(rd_leb(r, b_true), cie);
                next = (Canonical){ b_true, from, more, next.known && next.reg == from ? next.since : *at };
                break;
            }
            case 0x0d: /* def_cfa_register */
                next.reg = (u32)rd_leb(r, b_false);
                next.since = *at;
                break;
            case 0x0e: /* def_cfa_offset, def_cfa_offset_sf */
                next.offset = (i64)rd_leb(r, b_false);
                break;
            case 0x13:
                next.offset = stepped(rd_leb(r, b_true), cie);
                break;
            case 0x2e: /* GNU_args_size */
                rd_leb(r, b_false);
                break;
            case 0x0f: /* def_cfa_expression: not worked out */
                rd_skip(r, rd_leb(r, b_false));
                next.known = b_false;
                break;
            default:
                return b_false;
            }
        }
        if (to > pc)
            return !r->bad; /* what comes now is of later on */
        *at = to;
        *cfa = next;
        if (which == reg)
            *rule = now;
    }
    return !r->bad;
}

internal UnwindRange const *range_at(UnwindTables const *t, u64 pc) {
    u32 after = 0; /* how many begin at pc or before */
    for (u32 end = t->count; after < end;) {
        u32 mid = after + (end - after) / 2;
        if (t->ranges[mid].from <= pc)
            after = mid + 1;
        else
            end = mid;
    }
    return after && pc < t->ranges[after - 1].to ? &t->ranges[after - 1] : 0;
}

b32 Unwind_Function(UnwindTables const *t, u64 pc, u64 *from) {
    UnwindRange const *in = range_at(t, pc);
    if (in)
        *from = in->from;
    return in != 0;
}

/* the rules for one register at pc, and how the canonical address is found there. reg ~0: the return address's */
internal b32 rules_at(UnwindTables const *t, u64 pc, u32 reg, Rule *rule, Canonical *cfa) {
    UnwindRange const *in = range_at(t, pc);
    if (!in)
        return b_false;
    Cie cie;
    Reader code;
    u64 from, to, next;
    if (!fde_read(t, in->at, &cie, &code, &from, &to, &next))
        return b_false;
    if (reg == ~0u)
        reg = cie.returns;
    Rule first = { 0 };
    *cfa = (Canonical){ 0 };
    u64 at = from;
    if (!rules_run(&cie.code, &cie, t->address, pc, reg, &at, first, &first, cfa))
        return b_false;
    *rule = first;
    return rules_run(&code, &cie, t->address, pc, reg, &at, first, rule, cfa);
}

b32 Unwind_Saved(UnwindTables const *t, u64 pc, u32 reg, i64 *offset) {
    Rule rule;
    Canonical cfa;
    if (!rules_at(t, pc, reg, &rule, &cfa) || !rule.saved)
        return b_false;
    *offset = rule.offset;
    return b_true;
}

b32 Unwind_Returns(UnwindTables const *t, u64 pc, i64 *offset) {
    return Unwind_Saved(t, pc, ~0u, offset);
}

UnwindFrame Unwind_Frame(UnwindTables const *t, u64 pc, u32 fp_reg, u32 sp_reg) {
    Rule ret, fp, sp;
    Canonical cfa;
    if (!range_at(t, pc))
        return (UnwindFrame){ 0 };
    if (!rules_at(t, pc, ~0u, &ret, &cfa) || !rules_at(t, pc, fp_reg, &fp, &cfa) || !rules_at(t, pc, sp_reg, &sp, &cfa))
        return (UnwindFrame){ .kind = Unwind_Unclear };
    if (ret.is == Is_Undefined)
        return (UnwindFrame){ .kind = Unwind_Ends };
    /* (a rule for the stack pointer itself: the caller is on another stack) */
    if (!cfa.known || (cfa.reg != fp_reg && cfa.reg != sp_reg) || ret.is != Is_Saved || sp.is != Is_Same || sp.saved ||
        (fp.is != Is_Saved && fp.is != Is_Same))
        return (UnwindFrame){ .kind = Unwind_Unclear };
    return (UnwindFrame){ Unwind_Step, cfa.reg == fp_reg, fp.is == Is_Saved, cfa.offset, ret.offset, fp.offset };
}

b32 Unwind_Since(UnwindTables const *t, u64 pc, u64 *from) {
    Rule rule;
    Canonical cfa;
    if (!rules_at(t, pc, ~0u, &rule, &cfa) || !cfa.known)
        return b_false;
    *from = cfa.since;
    return b_true;
}

b32 Unwind_Canonical(UnwindTables const *t, u64 pc, u32 *reg, i64 *offset) {
    Rule rule;
    Canonical cfa;
    if (!rules_at(t, pc, ~0u, &rule, &cfa) || !cfa.known)
        return b_false;
    *reg = cfa.reg;
    *offset = cfa.offset;
    return b_true;
}

b32 Unwind_Word(u8 const *stack, u64 len, u64 low, u64 at, u64 *word) {
    if (at < low || len < 8 || at - low > len - 8)
        return b_false;
    *word = GetLE(stack + (at - low), 8);
    return b_true;
}
