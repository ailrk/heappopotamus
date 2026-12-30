#include "heap_callers.h"
#include "arch.h"
#include "heap_elf.h"

#include <unistd.h>

/* ---- the walk ---- */

/* Two ways side by side. By the numbers: the registers as they are in each function, as far as the words say; and by the kernel's
 * list, whose next entry is the return address in the record that the frame pointer leads to, however far away. The list's place is
 * known only while the frame pointer is the one that the kernel went by */
typedef struct {
    u64 sp, fp;
    b32 sp_known, fp_known;
    b32 listed; /* the frame pointer is the record's that kernel[next] is out of */
    u32 next;
} At;

internal b32 word_at(CallSeen const *s, u64 at, u64 *out) {
    if (at < s->low || at & 7 || (at - s->low) / 8 >= s->word_count)
        return b_false;
    *out = s->words[(at - s->low) / 8];
    return b_true;
}

/* Does the function keep a record at its frame pointer: its caller's, then the address it returns to? Where a call leaves that
 * address in a register the two are put aside together, and the frame pointer is set to them, though the tables may go by the stack
 * pointer on */
internal b32 keeps_record(UnwindFrame const *f) {
    if (Arch_Here()->link_step && f->fp_saved && f->returns == f->fp + 8)
        return b_true;
    return f->by_fp && f->fp_saved && f->canonical + f->fp == 0 && f->canonical + f->returns == 8;
}

/* by the numbers alone; false: they aren't known so far out */
internal b32 step_numbers(CallSeen const *s, UnwindFrame const *f, At *at, u64 *ret) {
    u64 canonical, fp = at->fp;
    if (f->by_fp ? at->fp_known : at->sp_known)
        canonical = (f->by_fp ? at->fp : at->sp) + (u64)f->canonical;
    else if (at->fp_known && keeps_record(f))
        canonical = at->fp - (u64)f->fp;
    else
        return b_false;
    if (canonical <= s->low || !word_at(s, canonical + (u64)f->returns, ret))
        return b_false;
    at->sp = canonical;
    at->sp_known = b_true;
    if (!f->fp_saved)
        return b_true;
    b32 was = at->fp_known;
    at->fp_known = word_at(s, canonical + (u64)f->fp, &fp);
    /* (a function may have put it aside to use the register for something else, or just as it goes on in another: only if it is the
     * same number, the kernel went by it) */
    at->listed = at->listed && at->fp_known && was && fp == at->fp;
    at->fp = fp;
    return b_true;
}

u32 Callers_Walk(CallSeen const *s, CallerRules *rules, void *ctx, u64 *out, u32 cap, b32 *cut) {
    Arch const *arch = Arch_Here();
    *cut = b_false;
    if (!s->count || !cap)
        return 0;
    At at = { s->sp, s->fp, b_true, b_true, b_true, 1 };
    u32 n = 0;
    out[n++] = s->kernel[0];
    while (n < cap) {
        CallerRule rule = rules(ctx, out[n - 1]);
        UnwindFrame const *f = &rule.frame;
        if (!rule.code) { /* (a list that led astray: this one isn't a caller) */
            *cut = b_true;
            return n > 1 ? n - 1 : n;
        }
        if (f->kind == Unwind_Ends)
            return n;
        b32 record = f->kind == Unwind_Unknown || (f->kind == Unwind_Step && keeps_record(f));
        u64 ret = 0, up = 0, said;
        if (record && at.listed) {
            if (at.next >= s->count) { /* (code without tables is only guessed at: there the list's end is the end) */
                *cut = s->full || f->kind == Unwind_Step;
                return n;
            }
            ret = s->kernel[at.next++];
            b32 up_known = at.fp_known && word_at(s, at.fp, &up);
            if (at.fp_known && word_at(s, at.fp + 8, &said) &&
                Arch_ReturnAddress(arch, said) != Arch_ReturnAddress(arch, ret)) {
                *cut = b_true; /* (they aren't of one moment) */
                return n;
            }
            at.sp_known = at.fp_known && (f->kind == Unwind_Step || Arch_FrameBase(arch, at.fp, &at.sp));
            if (f->kind == Unwind_Step)
                at.sp = at.fp - (u64)f->fp;
            at.fp = up;
            at.fp_known = up_known;
        } else if (f->kind != Unwind_Step || !step_numbers(s, f, &at, &ret)) {
            *cut = b_true;
            return n;
        }
        ret = Arch_ReturnAddress(arch, ret);
        if (!ret)
            return n;
        out[n++] = ret;
    }
    return n;
}

/* ---- the program's tables ---- */

enum {
    KEPT = 1 << 14, /* addresses */
    FILES = 512,
    STACK_MOST = 1 << 20, /* bytes of a stack read, for where a thread began */
    TRIES = 8,
    AGAIN_MS = 1000, /* its mappings are looked at again */
    SOON_MS = 20,    /* and an address that is in none of them asks for that so often at most */
};

typedef struct {
    u64 inode, path;
    UnwindTables tables;
    struct {
        u64 offset, vaddr, size;
    } loads[8];
    u32 load_count;
} TablesOf;

struct Callers {
    Arena *arena, *maps_arena; /* the tables; the mappings as they are now */
    Proc *p;
    Mappings maps;
    struct {
        u64 pc, mark;
        u32 tries;
        b32 is;
    } starts[64];
    u64 mark, read_ms;
    b32 maps_read;
    TablesOf files[FILES];
    u32 file_count;
    struct {
        u64 pc, mark;
        CallerRule rule;
    } kept[KEPT];
    u64 now_ms;
};

Callers *Callers_Make(Arena *arena, Proc *p) {
    Callers *c = PushStruct(arena, Callers);
    c->arena = ArenaAlloc(GB(4));
    c->maps_arena = ArenaAlloc(MB(256));
    c->p = p;
    return c;
}

void Callers_Release(Callers *c) {
    ArenaRelease(c->arena);
    ArenaRelease(c->maps_arena);
}

/* what is mapped now. What was kept of addresses holds as long as the files with code are the same */
internal void maps_again(Callers *c) {
    ArenaClear(c->maps_arena);
    c->maps = Proc_Maps(c->p, c->maps_arena);
    u64 mark = 1;
    for (u32 i = 0; i < c->maps.count; i++) {
        Mapping const *m = &c->maps.maps[i];
        if (m->executable && m->inode)
            mark = ((((mark ^ m->lo) * 0x9e3779b97f4a7c15ull) ^ m->inode) * 0x9e3779b97f4a7c15ull ^ m->hi) + m->offset;
    }
    c->mark = mark | 1;
    c->read_ms = c->now_ms;
    c->maps_read = b_true;
}

internal TablesOf *tables_of(Callers *c, Mapping const *m) {
    u64 path = Str8Hash(m->path);
    for (u32 i = 0; i < c->file_count; i++)
        if (c->files[i].inode == m->inode && c->files[i].path == path)
            return &c->files[i];
    if (c->file_count == FILES)
        return 0;
    TablesOf *t = &c->files[c->file_count++];
    t->inode = m->inode;
    t->path = path;
    ArenaTemp temp = ScratchGet(&c->arena, 1);
    ElfFile file = Elf_Open(temp.arena, Proc_OpenFile(c->p, m));
    if (file.there) {
        u32 count;
        Elf64_Phdr const *parts = Elf_Segments(temp.arena, &file, &count);
        for (u32 i = 0; i < count && t->load_count < ArrayCount(t->loads); i++)
            if (parts[i].p_type == PT_LOAD && parts[i].p_flags & PF_X) {
                t->loads[t->load_count].offset = parts[i].p_offset;
                t->loads[t->load_count].vaddr = parts[i].p_vaddr;
                t->loads[t->load_count++].size = parts[i].p_filesz;
            }
        t->tables =
            Unwind_Read(c->arena, Elf_Section(c->arena, &file, ".eh_frame"), Elf_SectionAddress(&file, ".eh_frame"));
    }
    Elf_Close(&file);
    ScratchRelease(temp);
    return t;
}

internal CallerRule rule_read(Callers *c, u64 returns_to) {
    CallerRule out = { 0 };
    u64 pc = returns_to - 1; /* (the call is what counts, and it may be the function's last instruction) */
    Mapping const *m = Maps_Find(c->maps, pc);
    if ((!m || !m->executable) && c->now_ms - c->read_ms >= SOON_MS) {
        maps_again(c);
        m = Maps_Find(c->maps, pc);
    }
    out.code = m && m->executable;
    TablesOf *t = out.code && m->inode ? tables_of(c, m) : 0;
    u64 at = m ? pc - m->lo + m->offset : 0;
    for (u32 i = 0; t && i < t->load_count; i++)
        if (at - t->loads[i].offset < t->loads[i].size)
            out.frame = Unwind_Frame(&t->tables, at - t->loads[i].offset + t->loads[i].vaddr, Arch_Here()->dwarf_fp,
                                     Arch_Here()->dwarf_sp);
    return out;
}

internal CallerRule rule_of(void *ctx, u64 returns_to) {
    Callers *c = ctx;
    u32 slot = (u32)((returns_to * 0x9e3779b97f4a7c15ull) >> 50);
    _Static_assert(KEPT == 1 << (64 - 50), "the hash's upper bits");
    if (c->kept[slot].pc == returns_to && c->kept[slot].mark == c->mark)
        return c->kept[slot].rule;
    CallerRule rule = rule_read(c, returns_to);
    if (rule.code) {
        c->kept[slot].pc = returns_to;
        c->kept[slot].mark = c->mark;
        c->kept[slot].rule = rule;
    }
    return rule;
}

/* From this address of the stack on, does nothing follow but what the C library itself began the thread or the program with? The place is
 * looked for in the thread's stack as it is now: what a thread began with lies there as long as it runs. false: no, or it wasn't
 * found */
internal b32 begins_here(Callers *c, u64 pc, u64 sp) {
    Mapping const *m = Maps_Find(c->maps, sp), *in = Maps_Find(c->maps, pc - 1);
    if (!m || !in || !in->inode)
        return b_false;
    ArenaTemp t = ScratchGet(&c->arena, 1);
    u32 len = (u32)Min(m->hi - (sp & ~7ull), (u64)STACK_MOST), got = 0;
    u64 from = sp & ~7ull, callers[16];
    u8 *words = PushArrayNoZero(t.arena, u8, len + 8);
    Proc_ReadNow(c->p, &from, &words, &len, &got, 1);
    b32 is = b_false;
    for (u32 at = 8; at + 8 <= got && !is; at += 8) {
        if (Arch_ReturnAddress(Arch_Here(), GetLE(words + at, 8)) != pc)
            continue;
        CallSeen seen = { .kernel = &pc,
                          .count = 1,
                          .sp = from + at + 8,
                          .fp = GetLE(words + at - 8, 8),
                          .words = (u64 const *)(void *)words,
                          .word_count = got / 8,
                          .low = from };
        b32 cut;
        u32 n = Callers_Walk(&seen, rule_of, c, callers, ArrayCount(callers), &cut);
        is = !cut && n < ArrayCount(callers);
        for (u32 i = 1; i < n && is; i++) {
            Mapping const *other = Maps_Find(c->maps, callers[i] - 1);
            is = (other && other->inode == in->inode) ||
                 (i + 1 == n && rule_of(c, callers[i]).frame.kind == Unwind_Ends);
        }
    }
    ScratchRelease(t);
    return is;
}

internal b32 is_start(Callers *c, u64 pc, u64 sp) {
    u32 slot = (u32)((pc * 0x9e3779b97f4a7c15ull) >> 58);
    _Static_assert(ArrayCount(c->starts) == 1 << (64 - 58), "the hash's upper bits");
    if (c->starts[slot].pc != pc || c->starts[slot].mark != c->mark) {
        c->starts[slot].pc = pc;
        c->starts[slot].mark = c->mark;
        c->starts[slot].tries = 0;
        c->starts[slot].is = b_false;
    }
    if (!c->starts[slot].is && c->starts[slot].tries < TRIES) {
        c->starts[slot].tries++;
        c->starts[slot].is = begins_here(c, pc, sp);
    }
    return c->starts[slot].is;
}

u32 Callers_Of(Callers *c, CallSeen const *seen, u64 now_ms, u64 *out, u32 cap, b32 *cut) {
    c->now_ms = now_ms;
    if (!c->maps_read || now_ms - c->read_ms >= AGAIN_MS)
        maps_again(c);
    u32 n = Callers_Walk(seen, rule_of, c, out, cap, cut);
    if (*cut && n)
        *cut = !is_start(c, out[n - 1], seen->sp);
    return n;
}
