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
 * What a rule says can only go wrong if other code comes to lie at its address. The files that were there when the program began
 * stay. One loaded later may go, and another come in its place: so its rule holds only while the very bytes of the tables that
 * it was read from are still there (entry_sum).
 *
 * Whatever isn't that simple is walked by backtrace, from the beginning: a signal's frame, one whose place is given by an
 * expression, a stack that isn't the thread's own. Where there are no tables, a JIT's code say, backtrace would end, too, and so
 * does the walk (ends_at).
 *
 * All this happens within the program's malloc, where it may hold any lock. So nothing here waits for anybody: the loader is
 * asked under its lock (dl_iterate_phdr) only once, at the start, and later by _dl_find_object, which has none.
 *
 * One case still takes that lock: glibc before 2.35 has no _dl_find_object. There, code loaded later is backtrace's, and libgcc
 * asks for its tables by dl_iterate_phdr.
 */

#define _GNU_SOURCE
#include "tap_walk.h"

#include <dlfcn.h>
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
    b32 plain;   /* the frame begins at a register + off */
    b32 sp_told; /* the caller's sp isn't simply where the frame begins: another stack's */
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
    else if (reg == DW_SP)
        row->sp_told = b_true;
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

/* a file's unwind tables: `header` is its .eh_frame_hdr */
typedef struct {
    u64 header, size;
} Tables;

/* what they have for one function, each from behind its length on */
typedef struct {
    u64 begin; /* where the function does */
    Bytes fde, cie;
} Entry;

/* The list of functions in the header: where one begins, and where its entry is, two numbers each. 0: there is none that is
 * understood */
internal i32 const *functions(Tables of, u32 *count) {
    enum {
        U4 = 0x03,
        HDR_S4 = 0x3b /* 4 bytes, from the header's beginning on */
    };
    Bytes head = { (u8 const *)of.header, (u8 const *)of.header + of.size, b_false };
    *count = 0;
    if (!of.header || take(&head, 1) != 1)
        return 0;
    u32 frames_size = pointer_size((u8)take(&head, 1));
    if (take(&head, 1) != U4 || take(&head, 1) != HDR_S4 || !frames_size)
        return 0;
    skip(&head, frames_size);
    u32 n = (u32)take(&head, 4);
    if (head.bad || (u64)(head.end - head.at) / 8 < n)
        return 0;
    *count = n;
    return (i32 const *)head.at;
}

/* which of them is the last that begins at or before `target`; ~0: none */
internal u32 function_at(Tables of, u64 target) {
    u32 count, lo = 0;
    i32 const *list = functions(of, &count);
    i64 want = (i64)(target - of.header);
    for (u32 hi = count; lo < hi;) {
        u32 mid = lo + (hi - lo) / 2;
        if (list[2 * mid] <= want)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo - 1;
}

/* the entry of function `index`, if that is the one for `target` */
internal b32 entry_of(Tables of, u32 index, u64 target, Entry *out) {
    u32 count;
    i32 const *list = functions(of, &count);
    i64 want = (i64)(target - of.header);
    if (index >= count || list[2 * index] > want || (index + 1 < count && list[2 * index + 2] <= want))
        return b_false;
    out->begin = of.header + (u64)(i64)list[2 * index];
    u8 const *entry = (u8 const *)of.header + list[2 * index + 1];
    Bytes fde = { entry, entry + 8, b_false };
    u32 length = (u32)take(&fde, 4);
    if (length < 4 || length >= 0xfffffff0)
        return b_false;
    out->fde = (Bytes){ fde.at, fde.at + length, b_false };
    Bytes cie = { fde.at - (u32)take(&fde, 4), 0, b_false };
    cie.end = cie.at + 8;
    length = (u32)take(&cie, 4);
    if (length < 4 || length >= 0xfffffff0)
        return b_false;
    out->cie = (Bytes){ cie.at, cie.at + length, b_false };
    return b_true;
}

/* all that a rule is read from, in one number */
internal u64 entry_sum(Entry const *e) {
    u64 sum = e->begin;
    Bytes const parts[] = { e->fde, e->cie };
    for (u32 i = 0; i < ArrayCount(parts); i++) {
        Bytes b = parts[i];
        for (u64 left; (left = (u64)(b.end - b.at)) != 0;) {
            sum = (sum ^ take(&b, (u32)Min(left, (u64)8))) * 0x9e3779b97f4a7c15ull;
            sum ^= sum >> 32;
        }
        sum += parts[i].end - parts[i].at;
    }
    return sum;
}

/* what an entry says of the code at `target` */
internal Rule rule_read(Entry const *e, u64 target) {
    Rule const none = { .kind = Rule_Full };
    Bytes fde = e->fde, cie = e->cie;
    skip(&fde, 4); /* (where the cie is) */
    u32 is_cie = (u32)take(&cie, 4), version = (u32)take(&cie, 1);
    if (is_cie != 0 || (version != 1 && version != 3))
        return none;
    char const *how = (char const *)cie.at;
    while (take(&cie, 1) != 0) {
    }
    Units units;
    units.code_unit = take_uleb(&cie);
    units.data_unit = take_sleb(&cie);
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
    if (fde.bad || target - e->begin >= long_is)
        return none;

    Row first = { 0 };
    row_run(&cie, units, 0, 0, 0, &first);
    Row row = first;
    row_run(&fde, units, e->begin, target, &first, &row);
    if (cie.bad || fde.bad)
        return none;
    if (row.ra.kind == Where_Undefined)
        return (Rule){ .kind = Rule_End };
    if (!row.plain || row.sp_told || (row.reg != DW_SP && row.reg != DW_FP) || row.ra.kind != Where_At ||
        (row.fp.kind != Where_At && row.fp.kind != Where_Same) || row.off != (i32)row.off ||
        row.ra.off != (i32)row.ra.off || row.fp.off != (i32)row.fp.off)
        return none;
    return (
        Rule){ Rule_Step, row.reg == DW_FP, row.fp.kind == Where_At, (i32)row.off, (i32)row.ra.off, (i32)row.fp.off };
}

/* ---- the files ---- */

/* code of the files that were there when the program began, by address: these stay as long as it runs. What there is no room for is
 * taken for loaded later */
global struct {
    u64 from, to;
    Tables tables;
} g_files[256];
global u32 g_file_count;

/* What _dl_find_object fills in (glibc 2.35 and later, dlfcn.h there): by hand, as the tap is built for older ones, too */
typedef struct {
    unsigned long long flags;
    void *from, *to;
    struct link_map *map;
    void *header;
    unsigned long long later[8];
} Loaded;
global int (*g_loaded_at)(void *pc, Loaded *out); /* 0: this C library has none */

/* By its oldest version, and weak: before 2.34 it is in a library of its own, which needn't be there (nor is the above then) */
extern void *find_symbol(void *in, char const *name) __attribute__((weak));
extern void *find_file(char const *name, int how) __attribute__((weak));
__asm__(".symver find_symbol, dlsym@" TAP_OLDEST);
__asm__(".symver find_file, dlopen@" TAP_OLDEST);

/* What backtrace asks for the tables of an address: libgcc, which knows of those that a program made and registered itself, too.
 * 0: it isn't at hand */
global void const *(*g_registered)(void *pc, void *bases[3]);

/* What the loader keeps for a debugger (struct r_debug, link.h), one for each of its namespaces. 0: not found */
typedef struct LoaderSays {
    struct r_debug is;
    struct LoaderSays *next; /* from version 2 on (glibc 2.35) */
} LoaderSays;
global LoaderSays const *g_loader_says;

/* Is the loader taking files away just now? For a moment then, _dl_find_object still names a file that is unmapped already, and its
 * tables are gone. If somebody has put code of their own at its address and that calls us, reading them would end the program;
 * backtrace does read them. But the loader says that it deletes before it unmaps, and that it is through after it has
 * forgotten the file. So asked before a walk, this can't miss: the frame of such code is there already, and so is that word */
internal b32 files_leave(void) {
    for (LoaderSays const *l = g_loader_says; l;
         l = l->is.r_version >= 2 ? __atomic_load_n(&l->next, __ATOMIC_ACQUIRE) : 0)
        if (__atomic_load_n((int const *)&l->is.r_state, __ATOMIC_ACQUIRE) == RT_DELETE)
            return b_true;
    return b_false;
}

/* the program's own list of what the loader is to know has a place for that */
internal void loader_found(struct dl_phdr_info const *program) {
    for (u32 i = 0; i < program->dlpi_phnum; i++) {
        if (program->dlpi_phdr[i].p_type != PT_DYNAMIC)
            continue;
        for (ElfW(Dyn) const *d = (ElfW(Dyn) const *)(program->dlpi_addr + program->dlpi_phdr[i].p_vaddr); d->d_tag;
             d++)
            if (d->d_tag == DT_DEBUG)
                g_loader_says = (LoaderSays const *)d->d_un.d_ptr;
    }
}

/* The loader lists the program first, then what is mapped with it, itself among them, and at the end what was loaded by the
 * program: that may go again */
internal int file_noted(struct dl_phdr_info *file, size_t size, void *loader) {
    (void)size;
    ElfW(Phdr) const *tables = 0;
    if (!g_file_count && !g_loader_says)
        loader_found(file);
    for (u32 i = 0; i < file->dlpi_phnum; i++)
        if (file->dlpi_phdr[i].p_type == PT_GNU_EH_FRAME)
            tables = &file->dlpi_phdr[i];
    for (u32 i = 0; i < file->dlpi_phnum && g_file_count < ArrayCount(g_files); i++) {
        ElfW(Phdr) const *part = &file->dlpi_phdr[i];
        if (part->p_type != PT_LOAD || !(part->p_flags & PF_X))
            continue;
        u64 from = file->dlpi_addr + part->p_vaddr;
        u32 at = g_file_count++;
        for (; at && g_files[at - 1].from > from; at--)
            g_files[at] = g_files[at - 1];
        g_files[at].from = from;
        g_files[at].to = from + part->p_memsz;
        g_files[at].tables = tables ? (Tables){ file->dlpi_addr + tables->p_vaddr, tables->p_memsz } : (Tables){ 0 };
    }
    return !*(u64 *)loader || file->dlpi_addr == *(u64 *)loader;
}

/* ---- the rules that are kept ---- */

/* `seq` is odd while somebody writes. Who dies in that leaves it so, and then this place has no rule any more */
typedef union {
    struct {
        u64 pc; /* 0: none */
        /* of a file loaded later: what the rule was read from, the entry's number and its sum. 0: the file stays */
        u64 header, sum;
        u32 index, unused;
        Rule rule;
    } is;
    u64 words[6];
} Kept;
_Static_assert(sizeof(Kept) == 6 * sizeof(u64), "copied word by word");

global struct {
    u64 seq;
    Kept kept;
} g_rules[2048];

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

/* The tables for the code at `target`, in a file loaded later. The last answer is as good for all of its file: that has a frame on this
 * very stack, so it can't go meanwhile (that it isn't gone already, files_leave tells). false: no file has it, or there is nobody to ask */
internal b32 loaded_tables(u64 target, Loaded *last, Tables *out) {
    if (target < (u64)last->from || target >= (u64)last->to) {
        MemZero(last, sizeof(*last));
        if (!g_loaded_at || g_loaded_at((void *)target, last) != 0 || !last->header) {
            last->from = last->to = 0;
            return b_false;
        }
    }
    *out = (Tables){ (u64)last->header, (u64)last->to - (u64)last->header };
    return out->header < (u64)last->to;
}

/* Code at pc that has no tables: would backtrace end there? Not if somebody registered some, or if a signal's handler returns there:
 * that it knows by the code itself */
internal Rule rule_without(u64 pc) {
    void *bases[3];
    b32 ends = g_registered && !g_registered((void *)(pc - 1), bases) && !returns_from_signal(pc);
    return (Rule){ .kind = ends ? Rule_End : Rule_Full };
}

/* How to get to the caller from code that a call returns to, at pc. leaving: files are taken away just now, so of what was loaded later
 * nothing is read */
internal Rule rule_of(u64 pc, Loaded *last, b32 leaving) {
    u32 at = (u32)((pc * 0x9e3779b97f4a7c15ull) >> 53);
    _Static_assert(ArrayCount(g_rules) == 1u << (64 - 53), "the hash's upper bits");
    u64 target = pc - 1; /* (the call is what counts, and it may be the function's last instruction) */
    Kept kept;
    Tables tables;
    Entry entry;
    b32 is = kept_read(at, &kept) && kept.is.pc == pc;
    if (is && !kept.is.header)
        return kept.is.rule;
    if (is && !leaving && loaded_tables(target, last, &tables) && tables.header == kept.is.header &&
        entry_of(tables, kept.is.index, target, &entry) && entry_sum(&entry) == kept.is.sum)
        return kept.is.rule;

    kept = (Kept){ .is.pc = pc };
    u32 after = 0; /* the first file that begins behind it */
    for (u32 hi = g_file_count; after < hi;) {
        u32 mid = after + (hi - after) / 2;
        if (g_files[mid].from <= target)
            after = mid + 1;
        else
            hi = mid;
    }
    b32 stays = after && target < g_files[after - 1].to;
    if (stays)
        tables = g_files[after - 1].tables;
    else if (leaving)
        return (Rule){ .kind = Rule_Full };
    else if (!loaded_tables(target, last, &tables))
        return rule_without(pc);
    kept.is.index = function_at(tables, target);
    if (entry_of(tables, kept.is.index, target, &entry)) {
        kept.is.rule = rule_read(&entry, target);
        kept.is.sum = entry_sum(&entry);
    } else {
        Rule without = leaving ? (Rule){ .kind = Rule_Full } : rule_without(pc);
        if (!stays || leaving)
            return without;
        kept.is.rule = without;
    }
    kept.is.header = stays ? 0 : tables.header;
    kept_write(at, &kept);
    return kept.is.rule;
}

/* ---- the thread's own stack ---- */

/* The part of it that is known to be mapped: from t_low up to t_top. The top is where the C library keeps what it has of the
 * thread, at the upper end of its stack; the first thread's is what the kernel put there (Tap_WalkStart). Downwards it is asked
 * for page by page, each once: a stack's pages stay as long as its thread. All in one piece, so another stack, a coroutine's or
 * a signal's, isn't taken for it: nothing of those is read here */
global __thread u64 t_low, t_top;
global __thread u64 t_other; /* the page a walk last began in that isn't of this piece */

internal b32 stack_known(u64 sp) {
    enum {
        PAGE = 4096, /* (the smallest there is) */
        MOST = 4096  /* pages asked for in one go: 16 MB */
    };
    if (!t_top)
        t_low = t_top = thread_pointer();
    if (sp >= t_low)
        return sp < t_top;
    u64 page = sp / PAGE * PAGE, low = t_low / PAGE * PAGE;
    if (page == t_other || (low - page) / PAGE > MOST)
        return b_false;
    /* (from above: the gap to another stack is met at once, right below this one's end) */
    while (low > page && is_readable(low - PAGE))
        low -= PAGE;
    t_low = Min(t_low, low);
    if (low == page)
        return b_true;
    t_other = page;
    return b_false;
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

/* 0: there is something on the way that the rules can't tell. While files are taken away it isn't backtrace's either (files_leave), and the
 * walk ends there */
internal u32 walk_by_rules(TapCaller const *from, u64 *frames, u32 cap, b32 leaving, b32 *cut) {
    /* (from within the tap's own function on: where its caller's frame begins, only the tables say) */
    u64 pc = from->at, sp = from->sp, fp = from->record;
    Loaded last;
    last.from = last.to = 0;
    if (!stack_known(sp))
        return *cut = leaving;
    for (u32 n = 0;;) {
        Rule rule = rule_of(pc, &last, leaving);
        if (rule.kind == Rule_End)
            return n;
        u64 up = (rule.by_fp ? fp : sp) + (u64)(i64)rule.cfa;
        /* (what is read lies in the frame, and that on this thread's stack) */
        u64 ra_at = up + (u64)(i64)rule.ra, fp_at = rule.fp_saved ? up + (u64)(i64)rule.fp : sp;
        if (rule.kind != Rule_Step || up <= sp || up & 7 || up > t_top || ra_at < sp || ra_at > up - 8 || fp_at < sp ||
            fp_at > up - 8)
            return (*cut = leaving) ? Max(n, 1u) : 0;
        pc = unsigned_return(*(u64 const *)ra_at);
        if (rule.fp_saved)
            fp = *(u64 const *)fp_at;
        sp = up;
        if (!pc)
            return n;
        if (!n && pc != from->pc)
            return *cut = leaving;
        frames[n++] = pc;
        if (n == cap)
            return n;
    }
}

#ifdef TAP_BOTH_WAYS
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
global u64 g_walks_by_rules, g_walks_in_full;

__attribute__((destructor)) internal void walks_said(void) {
    char out[128];
    int n = snprintf(out, sizeof(out), "walks: %llu by the rules, %llu in full\n", (unsigned long long)g_walks_by_rules,
                     (unsigned long long)g_walks_in_full);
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
    u64 loader = getauxval(AT_BASE);
    dl_iterate_phdr(file_noted, &loader);
    t_low = t_top = getauxval(AT_RANDOM) & ~7ull; /* (above main's frame, and all that main is given lies below) */
    /* backtrace loads libgcc_s the first time, which allocates */
    void *one[2];
    backtrace(one, 2);
    if (find_symbol && find_file) {
        /* (only together with what the loader says: without that, code loaded later is backtrace's, as it was) */
        if (g_loader_says)
            *(void **)&g_loaded_at = find_symbol(RTLD_DEFAULT, "_dl_find_object");
        void *libgcc = find_file("libgcc_s.so.1", RTLD_LAZY | RTLD_NOLOAD);
        if (libgcc && g_loaded_at)
            *(void **)&g_registered = find_symbol(libgcc, "_Unwind_Find_FDE");
    }
}

u32 Tap_Walk(TapCaller const *from, u64 *frames, u32 cap, b32 *cut) {
    *cut = b_false;
    u32 n = wide_stack(from->record, frames, cap);
    if (n)
        return n;
    frames[0] = from->pc;
    b32 leaving = files_leave();
    n = walk_by_rules(from, frames, cap, leaving, cut);
#ifdef TAP_BOTH_WAYS /* for tests: whatever the rules say, backtrace has to say, too */
    if (leaving)
        return n;
    u64 full[64];
    u32 m = walk_full(from, full, cap);
    __atomic_fetch_add(n ? &g_walks_by_rules : &g_walks_in_full, 1, __ATOMIC_RELAXED);
    if (n && (n != m || memcmp(full, frames, n * sizeof(u64)) != 0))
        walks_differ(frames, n, full, m);
#endif
    return n ? n : walk_full(from, frames, cap);
}
