/*
 * The way from a call of malloc to its callers.
 *
 * libgcc's backtrace works out anew, for each return address and each time, what the unwind tables (.eh_frame) say there: some
 * 130 ns an address. But that is the same whenever the program is at that address again, and nearly always it is as simple as
 * "the caller's frame begins so many bytes above sp (or fp), and right below that lie its return address and its fp". So such
 * a rule is worked out once for each address and kept. A walk goes by the rules and by the registers as they are now. Nothing of
 * a stack is remembered, so nothing about one can be out of date: not where a frame's size changes, nor after a longjmp or an
 * exception, nor on another stack.
 *
 * What a rule says can only go wrong if other code comes to lie at its address. So one is kept only for code that the loader
 * has mapped, and holds until the loader unmaps something. What it mapped before the program began stays (rule_find).
 *
 * Whatever isn't that simple is walked by backtrace, from the beginning: a signal's frame, one whose place is given by an
 * expression, code without tables, code that no file has (a JIT's).
 */

#define _GNU_SOURCE
#include "tap_walk.h"

#include <execinfo.h>
#include <link.h>
#include <string.h>
#include <sys/auxv.h>

/* ---- the unwind tables: what they say of one address ---- */

typedef enum {
    Rule_Full = 0, /* backtrace is to walk this stack */
    Rule_Step,     /* the caller is found by the rest of the rule */
    Rule_End,      /* nobody called this: the stack ends here */
} RuleKind;

typedef struct {
    u8 kind;
    u8 by_fp;    /* the caller's frame begins at fp + cfa, not at sp + cfa */
    u8 fp_saved; /* the caller's fp lies at that place + fp; else it is the same */
    i32 cfa, ra, fp;
} Rule;

typedef struct {
    u8 const *at, *end;
    b32 bad; /* it ended too early, or there is something that isn't understood */
} Bytes;

internal u64 take(Bytes *b, u32 size) {
    u64 v = 0;
    if ((u64)(b->end - b->at) < size) {
        b->bad = b_true;
        return 0;
    }
    memcpy(&v, b->at, size);
    b->at += size;
    return v;
}

internal u64 take_uleb(Bytes *b) {
    u64 v = 0;
    for (u32 shift = 0; shift < 64; shift += 7) {
        u64 is = take(b, 1);
        v |= (is & 0x7f) << shift;
        if (!(is & 0x80))
            return v;
    }
    b->bad = b_true;
    return 0;
}

internal i64 take_sleb(Bytes *b) {
    u64 v = 0;
    for (u32 shift = 0; shift < 64;) {
        u64 is = take(b, 1);
        v |= (is & 0x7f) << shift;
        shift += 7;
        if (!(is & 0x80))
            return (i64)(is & 0x40 && shift < 64 ? v | ~0ull << shift : v);
    }
    b->bad = b_true;
    return 0;
}

internal void skip(Bytes *b, u64 size) {
    if ((u64)(b->end - b->at) < size)
        b->bad = b_true;
    else
        b->at += size;
}

/* how many bytes a pointer has that is written so (DW_EH_PE_...); 0: that isn't known beforehand */
internal u32 pointer_size(u8 encoding) {
    switch (encoding == 0x50 ? 0xff : encoding & 0x0f) {
    case 0x00:
    case 0x04:
    case 0x0c:
        return 8;
    case 0x02:
    case 0x0a:
        return 2;
    case 0x03:
    case 0x0b:
        return 4;
    default:
        return 0;
    }
}

typedef enum {
    Where_Same = 0,  /* the caller's is what it is now */
    Where_At,        /* it lies at the frame's beginning + off */
    Where_Undefined, /* there is none */
    Where_Else,      /* some other way */
} WhereKind;

typedef struct {
    WhereKind kind;
    i64 off;
} Where;

typedef struct {
    b32 plain; /* the frame begins at a register + off */
    u64 reg;
    i64 off;
    Where ra, fp;
} Row;

typedef struct {
    u64 code_unit;
    i64 data_unit;
} Units;

internal void row_set(Row *row, u64 reg, Where where) {
    if (reg == DW_RA)
        row->ra = where;
    else if (reg == DW_FP)
        row->fp = where;
}

/* The instructions, up to the row for `target` (the function begins at `at`). `first`: the row to begin with, and to which a register is
 * restored; 0: these are what makes that one */
internal void row_run(Bytes *b, Units u, u64 at, u64 target, Row const *first, Row *row) {
    Row kept[8];
    u32 depth = 0;
    while (b->at < b->end && !b->bad) {
        u8 op = (u8)take(b, 1), low = op & 0x3f;
        u64 reg, on = 0;
        switch (op & 0xc0 ? op & 0xc0 : op) {
        case 0x40:
            on = low;
            break; /* advance_loc */
        case 0x80:
            row_set(row, low, (Where){ Where_At, (i64)take_uleb(b) * u.data_unit });
            break; /* offset */
        case 0x06: /* restore_extended */
        case 0xc0: /* restore */
            reg = op == 0x06 ? take_uleb(b) : low;
            if (first)
                row_set(row, reg, reg == DW_RA ? first->ra : first->fp);
            else
                b->bad = b_true;
            break;
        case 0x00:
            break; /* nop */
        case 0x02:
            on = take(b, 1);
            break;
        case 0x03:
            on = take(b, 2);
            break;
        case 0x04:
            on = take(b, 4);
            break;
        case 0x05: /* offset_extended */
            reg = take_uleb(b);
            row_set(row, reg, (Where){ Where_At, (i64)take_uleb(b) * u.data_unit });
            break;
        case 0x11: /* offset_extended_sf */
            reg = take_uleb(b);
            row_set(row, reg, (Where){ Where_At, take_sleb(b) * u.data_unit });
            break;
        case 0x07:
            row_set(row, take_uleb(b), (Where){ .kind = Where_Undefined });
            break;
        case 0x08:
            row_set(row, take_uleb(b), (Where){ .kind = Where_Same });
            break;
        case 0x09: /* register: it is in another one */
        case 0x14: /* val_offset */
            reg = take_uleb(b);
            take_uleb(b);
            row_set(row, reg, (Where){ .kind = Where_Else });
            break;
        case 0x15: /* val_offset_sf */
            reg = take_uleb(b);
            take_sleb(b);
            row_set(row, reg, (Where){ .kind = Where_Else });
            break;
        case 0x10: /* expression */
        case 0x16: /* val_expression */
            reg = take_uleb(b);
            skip(b, take_uleb(b));
            row_set(row, reg, (Where){ .kind = Where_Else });
            break;
        case 0x0a: /* remember_state */
            if (depth == ArrayCount(kept))
                b->bad = b_true;
            else
                kept[depth++] = *row;
            break;
        case 0x0b: /* restore_state */
            if (!depth)
                b->bad = b_true;
            else
                *row = kept[--depth];
            break;
        case 0x0c: /* def_cfa */
            row->plain = b_true;
            row->reg = take_uleb(b);
            row->off = (i64)take_uleb(b);
            break;
        case 0x12: /* def_cfa_sf */
            row->plain = b_true;
            row->reg = take_uleb(b);
            row->off = take_sleb(b) * u.data_unit;
            break;
        case 0x0d:
            row->reg = take_uleb(b);
            break; /* def_cfa_register */
        case 0x0e:
            row->off = (i64)take_uleb(b);
            break;
        case 0x13:
            row->off = take_sleb(b) * u.data_unit;
            break;
        case 0x0f: /* def_cfa_expression */
            skip(b, take_uleb(b));
            row->plain = b_false;
            break;
        case 0x2d: /* arm64's negate_ra_state: the return address is signed from here on, or not any more */
            b->bad = b->bad || !DW_SIGNS;
            break;
        case 0x2e:
            take_uleb(b);
            break; /* GNU_args_size */
        default:
            b->bad = b_true;
        }
        at += on * u.code_unit;
        if (at > target) /* (what comes next is for later addresses) */
            return;
    }
}

/* what the tables of one file say of the code at `target` (which is in that file): `header` is its .eh_frame_hdr */
internal Rule rule_read(u8 const *header, u64 size, u64 target) {
    enum {
        U4 = 0x03,
        HDR_S4 = 0x3b /* 4 bytes, from the header's beginning on */
    };
    Rule const none = { .kind = Rule_Full };
    Bytes head = { header, header + size, b_false };
    if (take(&head, 1) != 1)
        return none;
    u32 frames_size = pointer_size((u8)take(&head, 1));
    if (take(&head, 1) != U4 || take(&head, 1) != HDR_S4 || !frames_size)
        return none;
    skip(&head, frames_size);
    u32 count = (u32)take(&head, 4);
    if (head.bad || (u64)(head.end - head.at) / 8 < count)
        return none;

    /* the last function that begins at or before it */
    i32 const *table = (i32 const *)head.at; /* where it begins, where its entry is: two each */
    i64 want = (i64)(target - (u64)header);
    u32 lo = 0, hi = count;
    while (lo < hi) {
        u32 mid = lo + (hi - lo) / 2;
        if (table[2 * mid] <= want)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (!lo)
        return none;
    u64 begin = (u64)header + (u64)(i64)table[2 * (lo - 1)];
    u8 const *entry = header + table[2 * (lo - 1) + 1];

    Bytes fde = { entry, entry + 8, b_false };
    u32 length = (u32)take(&fde, 4);
    if (length < 4 || length >= 0xfffffff0)
        return none;
    u8 const *back = fde.at;
    fde.end = back + length;
    Bytes cie = { back - (u32)take(&fde, 4), 0, b_false };
    cie.end = cie.at + 8;
    length = (u32)take(&cie, 4);
    if (length < 4 || length >= 0xfffffff0)
        return none;
    cie.end = cie.at + length;
    u32 is_cie = (u32)take(&cie, 4), version = (u32)take(&cie, 1);
    if (is_cie != 0 || (version != 1 && version != 3))
        return none;
    char const *how = (char const *)cie.at;
    while (take(&cie, 1) != 0) {
    }
    Units units = { take_uleb(&cie), take_sleb(&cie) };
    u64 ra = version == 1 ? take(&cie, 1) : take_uleb(&cie);
    if (cie.bad || ra != DW_RA || how[0] != 'z')
        return none;
    u64 more = take_uleb(&cie);
    u8 encoding = 0;
    Bytes said = cie;
    skip(&cie, more);
    for (how++; *how; how++) {
        if (*how == 'R')
            encoding = (u8)take(&said, 1);
        else if (*how == 'L')
            skip(&said, 1);
        else if (*how == 'P') {
            u32 its = pointer_size((u8)take(&said, 1));
            said.bad = said.bad || !its;
            skip(&said, its);
        } else if (*how != 'B' &&
                   *how != 'G') /* (arm64: by which key a return address is signed, and that the stack is tagged) */
            return none;        /* (S: a signal's frame) */
    }
    u32 its = pointer_size(encoding);
    if (cie.bad || said.bad || !its)
        return none;
    skip(&fde, its);
    u64 long_is = take(&fde, its);
    skip(&fde, take_uleb(&fde));
    if (fde.bad || target - begin >= long_is)
        return none;

    Row first = { 0 };
    row_run(&cie, units, 0, 0, 0, &first);
    Row row = first;
    row_run(&fde, units, begin, target, &first, &row);
    if (cie.bad || fde.bad)
        return none;
    if (row.ra.kind == Where_Undefined)
        return (Rule){ .kind = Rule_End };
    if (!row.plain || (row.reg != DW_SP && row.reg != DW_FP) || row.ra.kind != Where_At ||
        (row.fp.kind != Where_At && row.fp.kind != Where_Same) || row.off != (i32)row.off ||
        row.ra.off != (i32)row.ra.off || row.fp.off != (i32)row.fp.off)
        return none;
    return (
        Rule){ Rule_Step, row.reg == DW_FP, row.fp.kind == Where_At, (i32)row.off, (i32)row.ra.off, (i32)row.fp.off };
}

/* ---- the rules that are kept ---- */

/* `seq` is odd while somebody writes. Who dies in that leaves it so, and then this place has no rule any more */
typedef union {
    struct {
        u64 pc;       /* 0: none */
        u64 unmapped; /* so many files the loader had unmapped by then */
        Rule rule;
        b32 stays; /* its file is never unmapped */
    } is;
    u64 words[5];
} Kept;
_Static_assert(sizeof(Kept) == 5 * sizeof(u64), "copied word by word");

global struct {
    u64 seq;
    Kept kept;
} g_rules[2048];
global u64 g_loader; /* where the loader itself is mapped; 0: not known */

internal b32 kept_read(u32 at, Kept *out) {
    u64 seq = __atomic_load_n(&g_rules[at].seq, __ATOMIC_ACQUIRE);
    for (u32 i = 0; i < ArrayCount(out->words); i++)
        out->words[i] = __atomic_load_n(&g_rules[at].kept.words[i], __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return !(seq & 1) && __atomic_load_n(&g_rules[at].seq, __ATOMIC_RELAXED) == seq;
}

internal void kept_write(u32 at, Kept const *in) {
    u64 seq = __atomic_load_n(&g_rules[at].seq, __ATOMIC_RELAXED);
    if (seq & 1 || !__atomic_compare_exchange_n(&g_rules[at].seq, &seq, seq + 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        return;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    for (u32 i = 0; i < ArrayCount(in->words); i++)
        __atomic_store_n(&g_rules[at].kept.words[i], in->words[i], __ATOMIC_RELAXED);
    __atomic_store_n(&g_rules[at].seq, seq + 2, __ATOMIC_RELEASE);
}

internal int unmapped_so_far(struct dl_phdr_info *file, size_t size, void *out) {
    (void)size;
    *(u64 *)out = file->dlpi_subs;
    return 1;
}

typedef struct {
    u64 target;
    Kept found;
    b32 is, past_loader;
} Find;

/* The loader lists the program first, then what is mapped with it, itself among them, and at the end what is loaded later. So what
 * comes before the loader was there from the start, and that is never unmapped */
internal int rule_find(struct dl_phdr_info *file, size_t size, void *data) {
    (void)size;
    Find *f = data;
    b32 has = b_false;
    ElfW(Phdr) const *tables = 0;
    for (u32 i = 0; i < file->dlpi_phnum; i++) {
        ElfW(Phdr) const *part = &file->dlpi_phdr[i];
        has = has || (part->p_type == PT_LOAD && f->target - (file->dlpi_addr + part->p_vaddr) < part->p_memsz);
        if (part->p_type == PT_GNU_EH_FRAME)
            tables = part;
    }
    if (has) {
        f->is = b_true;
        f->found.is.stays = !f->past_loader;
        f->found.is.unmapped = file->dlpi_subs;
        if (tables)
            f->found.is.rule = rule_read((u8 const *)(file->dlpi_addr + tables->p_vaddr), tables->p_memsz, f->target);
    }
    f->past_loader = f->past_loader || !g_loader || file->dlpi_addr == g_loader;
    return has;
}

/* how to get to the caller from code that a call returns to, at pc. *unmapped: as asked already in this walk, ~0: not yet */
internal Rule rule_of(u64 pc, u64 *unmapped) {
    u32 at = (u32)((pc * 0x9e3779b97f4a7c15ull) >> 53);
    _Static_assert(ArrayCount(g_rules) == 1u << (64 - 53), "the hash's upper bits");
    Kept kept;
    if (kept_read(at, &kept) && kept.is.pc == pc) {
        if (kept.is.stays)
            return kept.is.rule;
        if (*unmapped == ~0ull)
            dl_iterate_phdr(unmapped_so_far, unmapped);
        if (kept.is.unmapped == *unmapped)
            return kept.is.rule;
    }
    /* (the call is what counts, and it may be the function's last instruction) */
    Find f = { .target = pc - 1, .found.is.pc = pc };
    dl_iterate_phdr(rule_find, &f);
    if (!f.is)
        return (Rule){ .kind = Rule_Full };
    kept_write(at, &f.found);
    return f.found.is.rule;
}

/* ---- the walk ---- */

__attribute__((noinline)) internal u32 walk_full(TapCaller const *from, u64 *frames, u32 cap) {
    enum {
        OWN = 6 /* (the tap's own, before it) */
    };
    void *raw[64];
    u32 got = (u32)Max(0, backtrace(raw, (int)Min(cap + OWN, (u32)ArrayCount(raw)))), first = 0;
    while (first < got && (u64)raw[first] != from->pc)
        first++;
    if (first == got) { /* (the tables don't even lead out of the tap: what is sure is the call itself) */
        frames[0] = from->pc;
        return 1;
    }
    u32 n = 0;
    for (u32 i = first; i < got && n < cap; i++)
        frames[n++] = (u64)raw[i];
    return n;
}

/* 0: there is something on the way that the rules can't tell */
internal u32 walk_by_rules(TapCaller const *from, u64 *frames, u32 cap) {
    /* (from within the tap's own function on: where its caller's frame begins, only the tables say) */
    u64 pc = from->at, sp = from->sp, fp = from->record, unmapped = ~0ull;
    for (u32 n = 0;;) {
        Rule rule = rule_of(pc, &unmapped);
        if (rule.kind == Rule_End)
            return n;
        u64 up = (rule.by_fp ? fp : sp) + (u64)(i64)rule.cfa;
        if (rule.kind != Rule_Step || up <= sp || up & 7)
            return 0;
        pc = unsigned_return(*(u64 const *)(up + (u64)(i64)rule.ra));
        if (rule.fp_saved)
            fp = *(u64 const *)(up + (u64)(i64)rule.fp);
        sp = up;
        if (!pc)
            return n;
        if (!n && pc != from->pc)
            return 0;
        frames[n++] = pc;
        if (n == cap)
            return n;
    }
}

#ifdef TAP_BOTH_WAYS
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
global u64 g_by_rules, g_in_full;

__attribute__((destructor)) internal void walks_said(void) {
    char out[128];
    int n = snprintf(out, sizeof(out), "walks: %llu by the rules, %llu in full\n", (unsigned long long)g_by_rules,
                     (unsigned long long)g_in_full);
    (void)!write(2, out, (size_t)n);
}

internal void walks_differ(u64 const *rules, u32 n, u64 const *full, u32 m) {
    fprintf(stderr, "walks differ: %u by the rules, %u in full\n", n, m);
    for (u32 i = 0; i < Max(n, m); i++)
        fprintf(stderr, "  %2u %12llx %12llx\n", i, i < n ? (unsigned long long)rules[i] : 0,
                i < m ? (unsigned long long)full[i] : 0);
    abort();
}
#endif

void Tap_WalkStart(void) {
    g_loader = getauxval(AT_BASE);
    /* backtrace loads libgcc_s the first time, which allocates */
    void *one[2];
    backtrace(one, 2);
}

u32 Tap_Walk(TapCaller const *from, u64 *frames, u32 cap) {
    u32 n = wide_stack(from->record, frames, cap);
    if (n)
        return n;
    n = walk_by_rules(from, frames, cap);
#ifdef TAP_BOTH_WAYS /* for tests: whatever the rules say, backtrace has to say, too */
    u64 full[64];
    u32 m = walk_full(from, full, cap);
    __atomic_fetch_add(n ? &g_by_rules : &g_in_full, 1, __ATOMIC_RELAXED);
    if (n && (n != m || memcmp(full, frames, n * sizeof(u64)) != 0))
        walks_differ(frames, n, full, m);
#endif
    return n ? n : walk_full(from, frames, cap);
}
