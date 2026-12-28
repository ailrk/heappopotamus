/*
 * Allocators other than glibc's malloc, as their specs say (allocators/,
 * built in; then ~/.config/heappopotamus/allocators/NAME.spec, the user's):
 * how to tell one is there, which functions give out and take back its
 * chunks and where in their arguments the sizes and addresses are, which
 * frames of a stack are its own and not the call site. heap_bpf.c puts the
 * probes in from these; heap_map.c names the groups and call sites by them.
 *
 * glibc's malloc is allocator 0: the tap's and the probes' own (heap_bpf.bpf.c).
 */

#define _GNU_SOURCE
#include "heap.h"

#include <elf.h>
#include <string.h>

#include "allocators_txt.h" /* dist/: allocators/NAME.spec, one after another (just build) */

#define ALLOC_MAX 64

global Arena *g_alloc_arena;
global Allocator g_allocs[ALLOC_MAX];
global u32 g_alloc_count;
global String8 g_alloc_problems;

internal void problem(String8 source, u32 line, String8 what) {
    g_alloc_problems = Str8F(g_alloc_arena, "%.*s%.*s:%u: %.*s\n", Str8Expand(g_alloc_problems), Str8Expand(source),
                             line, Str8Expand(what));
}

/* the words of a line, `#` on dropped */
internal String8 *words_of(Arena *arena, String8 line, u32 *count) {
    usize hash = Str8FindByte(line, '#');
    if (hash != STR8_NOT_FOUND)
        line = Str8Prefix(line, hash);
    String8 *w = PushArrayNoZero(arena, String8, line.size / 2 + 2);
    u32 n = 0;
    while (line.size) {
        line = Str8Trim(line);
        if (!line.size)
            break;
        usize end = 0;
        while (end < line.size && line.str[end] != ' ' && line.str[end] != '\t')
            end++;
        w[n++] = Str8Prefix(line, end);
        line = Str8Skip(line, end);
    }
    *count = n;
    return w;
}

/* a term: argN, ret, a number, [argN+OFF], [ret+OFF]:W */
internal b32 term_parse(String8 s, AllocTerm *t) {
    MemZero(t, sizeof(*t));
    if (s.size && s.str[0] == '[') {
        usize close = Str8FindByte(s, ']');
        if (close == STR8_NOT_FOUND)
            return b_false;
        String8 inside = Str8Prefix(Str8Skip(s, 1), close - 1);
        String8 after = Str8Skip(s, close + 1);
        t->deref = 1;
        t->width = 8;
        if (after.size) {
            if (after.str[0] != ':')
                return b_false;
            u64 w = Str8ToU64(Str8Skip(after, 1), 10);
            if (w != 1 && w != 2 && w != 4 && w != 8)
                return b_false;
            t->width = (u8)w;
        }
        usize plus = Str8FindByte(inside, '+');
        String8 base = plus == STR8_NOT_FOUND ? inside : Str8Prefix(inside, plus);
        if (plus != STR8_NOT_FOUND) {
            String8 off = Str8Trim(Str8Skip(inside, plus + 1));
            t->off = Str8HasPrefix(off, Str8Lit("0x")) ? (i32)Str8ToU64(Str8Skip(off, 2), 16) : (i32)Str8ToU64(off, 10);
        }
        AllocTerm b;
        if (!term_parse(Str8Trim(base), &b) || b.deref || b.src == 8)
            return b_false;
        t->src = b.src;
        return b_true;
    }
    if (Str8Match(s, Str8Lit("ret"))) {
        t->src = 7;
        return b_true;
    }
    if (Str8HasPrefix(s, Str8Lit("arg")) && s.size == 4 && s.str[3] >= '1' && s.str[3] <= '6') {
        t->src = (u8)(s.str[3] - '0');
        return b_true;
    }
    if (s.size && s.str[0] >= '0' && s.str[0] <= '9') {
        t->src = 8;
        t->off = Str8HasPrefix(s, Str8Lit("0x")) ? (i32)Str8ToU64(Str8Skip(s, 2), 16) : (i32)Str8ToU64(s, 10);
        return b_true;
    }
    return b_false;
}

/* a value: TERM[*TERM][<<N] */
internal b32 value_parse(String8 s, AllocValue *v) {
    MemZero(v, sizeof(*v));
    usize shift = Str8FindSubstr(s, Str8Lit("<<"));
    if (shift != STR8_NOT_FOUND) {
        v->shift = (u32)Str8ToU64(Str8Skip(s, shift + 2), 10);
        if (v->shift > 63)
            return b_false;
        s = Str8Prefix(s, shift);
    }
    usize star = STR8_NOT_FOUND;
    for (usize i = 0, depth = 0; i < s.size; i++) {
        depth += s.str[i] == '[';
        depth -= s.str[i] == ']';
        if (s.str[i] == '*' && !depth) {
            star = i;
            break;
        }
    }
    if (star == STR8_NOT_FOUND)
        return term_parse(s, &v->a);
    return term_parse(Str8Prefix(s, star), &v->a) && term_parse(Str8Skip(s, star + 1), &v->b);
}

internal String8 *copy_words(String8 *w, u32 n) {
    String8 *out = PushArrayNoZero(g_alloc_arena, String8, n + 1);
    for (u32 i = 0; i < n; i++)
        out[i] = Str8Copy(g_alloc_arena, w[i]);
    return out;
}

/* the specs in `text` (one or more, each from its `allocator` line), into the table: one of a
 * name already there takes its place */
internal void specs_read(String8 text, String8 source) {
    ArenaTemp t = ScratchGet(&g_alloc_arena, 1);
    Allocator *a = 0;
    /* probes are collected in scratch, then copied */
    AllocProbe *probes = PushArrayNoZero(t.arena, AllocProbe, 256);
    u32 line_no = 0;
    for (;;) {
        b32 end = !text.size;
        String8 line = end ? Str8(0, 0) : Str8Eat(&text, '\n');
        line_no++;
        u32 n = 0;
        String8 *w = end ? 0 : words_of(t.arena, line, &n);
        b32 starts = end || (n >= 1 && Str8Match(w[0], Str8Lit("allocator")));
        if (starts && a) {
            a->probes = PushArrayNoZero(g_alloc_arena, AllocProbe, a->probe_count + 1);
            MemCopy(a->probes, probes, a->probe_count * sizeof(AllocProbe));
            if (!a->title.size)
                a->title = a->name;
            a = 0;
        }
        if (end)
            break;
        if (!n)
            continue;
        if (starts) {
            if (n != 2) {
                problem(source, line_no, Str8Lit("`allocator NAME`"));
                continue;
            }
            u32 id = 0;
            for (u32 i = 1; i < g_alloc_count && !id; i++)
                if (Str8Match(g_allocs[i].name, w[1]))
                    id = i;
            if (!id) {
                if (g_alloc_count >= ALLOC_MAX) {
                    problem(source, line_no, Str8Lit("too many allocators"));
                    continue;
                }
                id = g_alloc_count++;
            }
            a = &g_allocs[id];
            MemZero(a, sizeof(*a));
            a->id = id;
            a->name = Str8Copy(g_alloc_arena, w[1]);
            a->source = Str8Copy(g_alloc_arena, source);
            continue;
        }
        if (!a) {
            problem(source, line_no, Str8Lit("before any `allocator` line"));
            continue;
        }
        String8 word = w[0];
        if (Str8Match(word, Str8Lit("title"))) {
            String8 rest = Str8Trim(Str8Skip(Str8Trim(line), word.size));
            usize hash = Str8FindByte(rest, '#');
            a->title = Str8Copy(g_alloc_arena, Str8Trim(hash == STR8_NOT_FOUND ? rest : Str8Prefix(rest, hash)));
        } else if (Str8Match(word, Str8Lit("detect"))) {
            a->detect = copy_words(w + 1, n - 1);
            a->detect_count = n - 1;
        } else if (Str8Match(word, Str8Lit("abi")) && n == 2) {
            /* (a spec from before said it; there is no other any more) */
            if (!Str8Match(w[1], Str8Lit("sysv")))
                problem(source, line_no,
                        Str8Lit("`abi`: arguments are read as C passes them, no other way: a function that takes them "
                                "otherwise can't be probed. Leave the line out"));
        } else if (Str8Match(word, Str8Lit("runtime")) && n >= 3) {
            b32 module = Str8Match(w[1], Str8Lit("module"));
            if (!module && !Str8Match(w[1], Str8Lit("function"))) {
                problem(source, line_no, Str8Lit("`runtime module GLOB...` or `runtime function GLOB...`"));
                continue;
            }
            String8 **list = module ? &a->rt_modules : &a->rt_functions;
            u32 *count = module ? &a->rt_module_count : &a->rt_function_count;
            String8 *grown = PushArrayNoZero(g_alloc_arena, String8, *count + n);
            if (*count) /* (nothing may not be copied from nowhere) */
                MemCopy(grown, *list, *count * sizeof(String8));
            for (u32 i = 2; i < n; i++)
                grown[(*count)++] = Str8Copy(g_alloc_arena, w[i]);
            *list = grown;
        } else if (Str8Match(word, Str8Lit("describe")) && n == 2) {
            a->describe = Str8Copy(g_alloc_arena, w[1]);
        } else if (Str8Match(word, Str8Lit("helper")) && n >= 2) {
            a->helper = copy_words(w + 1, n - 1);
            a->helper_argc = n - 1;
        } else if (Str8Match(word, Str8Lit("alloc")) || Str8Match(word, Str8Lit("free")) ||
                   Str8Match(word, Str8Lit("realloc"))) {
            if (a->probe_count >= 256) {
                problem(source, line_no, Str8Lit("too many probes"));
                continue;
            }
            AllocProbe *pr = &probes[a->probe_count];
            MemZero(pr, sizeof(*pr));
            pr->kind = word.str[0] == 'a' ? Probe_Alloc : word.str[0] == 'f' ? Probe_Free : Probe_Realloc;
            u32 names = 0;
            b32 ok = b_true;
            for (u32 i = 1; i < n && ok; i++) {
                usize eq = Str8FindByte(w[i], '=');
                if (eq == STR8_NOT_FOUND) {
                    names++;
                    continue;
                }
                String8 key = Str8Prefix(w[i], eq), val = Str8Skip(w[i], eq + 1);
                AllocValue *v = Str8Match(key, Str8Lit("size"))   ? &pr->size
                                : Str8Match(key, Str8Lit("addr")) ? &pr->addr
                                : Str8Match(key, Str8Lit("old"))  ? &pr->old
                                                                  : 0;
                if (!v || !value_parse(val, v)) {
                    problem(source, line_no, Str8F(t.arena, "not understood: %.*s", Str8Expand(w[i])));
                    ok = b_false;
                }
                /* a free's values are known when it is called: nothing returned yet */
                if (ok && pr->kind == Probe_Free && v && (v->a.src == 7 || v->b.src == 7)) {
                    problem(source, line_no, Str8Lit("a free has no `ret`: it is read when called"));
                    ok = b_false;
                }
            }
            if (!names || !pr->addr.a.src || (pr->kind == Probe_Realloc && !pr->old.a.src)) {
                problem(source, line_no, Str8Lit("needs its function's names, addr= (and old= for realloc)"));
                ok = b_false;
            }
            if (!ok)
                continue;
            pr->names = PushArrayNoZero(g_alloc_arena, String8, names + 1);
            for (u32 i = 1; i < n; i++)
                if (Str8FindByte(w[i], '=') == STR8_NOT_FOUND)
                    pr->names[pr->name_count++] = Str8Copy(g_alloc_arena, w[i]);
            a->probe_count++;
        } else {
            problem(source, line_no, Str8F(t.arena, "not understood: %.*s", Str8Expand(word)));
        }
    }
    ScratchRelease(t);
}

void Alloc_Load(void) {
    if (g_alloc_arena)
        return;
    g_alloc_arena = ArenaAlloc(MB(64));
    Allocator *g = &g_allocs[0];
    g->name = Str8Lit("glibc");
    g->title = Str8Lit("glibc malloc");
    g->source = Str8Lit("built in");
    g_alloc_count = 1;
    specs_read(Str8(allocators_txt, allocators_txt_len), Str8Lit("allocators"));
    ArenaTemp t = ScratchGet(&g_alloc_arena, 1);
    String8 dir = Str8F(t.arena, "%.*s/heappopotamus/allocators", Str8Expand(OS_UserDir(t.arena, OS_Dir_Config)));
    OS_DirEntries files = OS_DirListKinds(t.arena, dir);
    for (u32 i = 0; i < files.count; i++) {
        if (!Str8Match(Str8Suffix(files.names[i], 5), Str8Lit(".spec")))
            continue;
        String8 path = Str8F(t.arena, "%.*s/%.*s", Str8Expand(dir), Str8Expand(files.names[i]));
        specs_read(OS_FileRead(t.arena, path), path);
    }
    ScratchRelease(t);
}

String8 Alloc_Problems(void) {
    Alloc_Load();
    return g_alloc_problems;
}

u32 Alloc_Count(void) {
    Alloc_Load();
    return g_alloc_count;
}

Allocator const *Alloc_Get(u32 id) {
    Alloc_Load();
    return id < g_alloc_count ? &g_allocs[id] : &g_allocs[0];
}

Allocator const *Alloc_Named(String8 name) {
    Alloc_Load();
    for (u32 i = 0; i < g_alloc_count; i++)
        if (Str8Match(g_allocs[i].name, name))
            return &g_allocs[i];
    return 0;
}

String8 Alloc_Names(u64 bits, Arena *arena) {
    Alloc_Load();
    String8 out = Str8(0, 0);
    for (u32 id = 1; id < g_alloc_count; id++) {
        /* what every program has (`detect *`: the stacks) is not an allocator of this one's to name */
        b32 any = g_allocs[id].detect_count == 1 && Str8Match(g_allocs[id].detect[0], Str8Lit("*"));
        if ((bits >> id & 1) && !any)
            out = Str8F(arena, "%.*s%s%.*s", Str8Expand(out), out.size ? ", " : "", Str8Expand(g_allocs[id].name));
    }
    return out;
}

/* GLOB: exact, a prefix and `*`, or `*` and a suffix */
/* a name against a spec's glob: `*` any run of characters, anywhere, any number of them */
internal b32 glob_match(String8 glob, String8 s) {
    usize g = 0, i = 0, star = STR8_NOT_FOUND, mark = 0;
    while (i < s.size) {
        if (g < glob.size && glob.str[g] == '*') {
            star = g++;
            mark = i;
        } else if (g < glob.size && glob.str[g] == s.str[i]) {
            g++;
            i++;
        } else if (star != STR8_NOT_FOUND) {
            g = star + 1;
            i = ++mark;
        } else {
            return b_false;
        }
    }
    while (g < glob.size && glob.str[g] == '*')
        g++;
    return g == glob.size;
}

b32 Alloc_RuntimeModule(String8 base) {
    Alloc_Load();
    for (u32 i = 1; i < g_alloc_count; i++)
        for (u32 k = 0; k < g_allocs[i].rt_module_count; k++)
            if (glob_match(g_allocs[i].rt_modules[k], base))
                return b_true;
    return b_false;
}

b32 Alloc_RuntimeFunction(String8 name) {
    Alloc_Load();
    if (!name.size)
        return b_false;
    for (u32 i = 1; i < g_alloc_count; i++)
        for (u32 k = 0; k < g_allocs[i].rt_function_count; k++)
            if (glob_match(g_allocs[i].rt_functions[k], name))
                return b_true;
    return b_false;
}

/* ---- which functions a file has ---- */

/* each function's name in an ELF file, .symtab and .dynsym both: into `out`, a name a line */
internal void elf_functions(Arena *arena, String8 path, Out *out) {
    ArenaTemp t = ScratchGet(&arena, 1);
    String8 file = OS_FileRead(t.arena, path);
    if ((usize)file.str & 15) {
        u8 *aligned = (u8 *)ArenaPushAligned(t.arena, file.size, 16);
        MemCopy(aligned, file.str, file.size);
        file.str = aligned;
    }
    if (file.size < sizeof(Elf64_Ehdr) || !MemMatch(file.str, ELFMAG, SELFMAG) || file.str[EI_CLASS] != ELFCLASS64) {
        ScratchRelease(t);
        return;
    }
    Elf64_Ehdr *eh = (Elf64_Ehdr *)file.str;
    if (eh->e_shoff + (u64)eh->e_shnum * sizeof(Elf64_Shdr) > file.size) {
        ScratchRelease(t);
        return;
    }
    Elf64_Shdr *sh = (Elf64_Shdr *)(file.str + eh->e_shoff);
    for (u32 i = 0; i < eh->e_shnum; i++) {
        if (sh[i].sh_type != SHT_SYMTAB && sh[i].sh_type != SHT_DYNSYM)
            continue;
        if (sh[i].sh_link >= eh->e_shnum)
            continue;
        Elf64_Shdr *strs = &sh[sh[i].sh_link];
        if (sh[i].sh_offset + sh[i].sh_size > file.size || strs->sh_offset + strs->sh_size > file.size)
            continue;
        Elf64_Sym *syms = (Elf64_Sym *)(file.str + sh[i].sh_offset);
        u64 n = sh[i].sh_size / sizeof(Elf64_Sym);
        for (u64 k = 0; k < n; k++) {
            if (ELF64_ST_TYPE(syms[k].st_info) != STT_FUNC || !syms[k].st_value || syms[k].st_name >= strs->sh_size)
                continue;
            char const *name = (char const *)file.str + strs->sh_offset + syms[k].st_name;
            OutStr(out, Str8(name, strnlen(name, strs->sh_size - syms[k].st_name)));
            OutStr(out, Str8Lit("\n"));
        }
    }
    ScratchRelease(t);
}

u64 Elf_Symbol(String8 path, String8 name, b32 *fixed) {
    ArenaTemp t = ScratchGet(0, 0);
    String8 file = OS_FileRead(t.arena, path);
    u64 found = 0;
    *fixed = b_false;
    if ((usize)file.str & 15) {
        u8 *aligned = (u8 *)ArenaPushAligned(t.arena, file.size, 16);
        MemCopy(aligned, file.str, file.size);
        file.str = aligned;
    }
    if (file.size >= sizeof(Elf64_Ehdr) && MemMatch(file.str, ELFMAG, SELFMAG) && file.str[EI_CLASS] == ELFCLASS64) {
        Elf64_Ehdr *eh = (Elf64_Ehdr *)file.str;
        *fixed = eh->e_type == ET_EXEC;
        if (eh->e_shoff + (u64)eh->e_shnum * sizeof(Elf64_Shdr) <= file.size) {
            Elf64_Shdr *sh = (Elf64_Shdr *)(file.str + eh->e_shoff);
            for (u32 i = 0; i < eh->e_shnum && !found; i++) {
                if ((sh[i].sh_type != SHT_SYMTAB && sh[i].sh_type != SHT_DYNSYM) || sh[i].sh_link >= eh->e_shnum)
                    continue;
                Elf64_Shdr *strs = &sh[sh[i].sh_link];
                if (sh[i].sh_offset + sh[i].sh_size > file.size || strs->sh_offset + strs->sh_size > file.size)
                    continue;
                Elf64_Sym *syms = (Elf64_Sym *)(file.str + sh[i].sh_offset);
                u64 n = sh[i].sh_size / sizeof(Elf64_Sym);
                for (u64 k = 0; k < n && !found; k++) {
                    if (!syms[k].st_value || syms[k].st_name >= strs->sh_size)
                        continue;
                    char const *nm = (char const *)file.str + strs->sh_offset + syms[k].st_name;
                    if (Str8Match(Str8(nm, strnlen(nm, strs->sh_size - syms[k].st_name)), name))
                        found = syms[k].st_value;
                }
            }
        }
    }
    ScratchRelease(t);
    return found;
}

u32 Alloc_FindNames(String8 funcs, String8 name, String8 *out, u32 max) {
    u32 n = 0;
    if (!name.size)
        return 0;
    if (name.str[0] != '*') {
        String8 needle = Str8F(g_alloc_arena, "\n%.*s\n", Str8Expand(name));
        if (Str8FindSubstr(funcs, needle) != STR8_NOT_FOUND && max)
            out[n++] = name;
        return n;
    }
    /* "*SUFFIX": each name that ends so (Rust mangles its allocator's: _RNv..._7___rustc12___rust_alloc) */
    String8 suffix = Str8Skip(name, 1);
    for (String8 rest = funcs; rest.size && n < max;) {
        String8 line = Str8Eat(&rest, '\n');
        if (line.size > suffix.size && Str8Match(Str8Suffix(line, suffix.size), suffix)) {
            b32 dup = b_false;
            for (u32 k = 0; k < n && !dup; k++)
                dup = Str8Match(out[k], line);
            if (!dup)
                out[n++] = line;
        }
    }
    return n;
}

String8 Elf_Functions(Arena *arena, String8 path) {
    Out o = OutMake();
    OutStr(&o, Str8Lit("\n"));
    elf_functions(o.arena, path, &o);
    String8 all = Str8Copy(arena, OutString(&o));
    OutRelease(&o);
    return all;
}

b32 Elf_HasFunction(String8 path, String8 name) {
    Out o = OutMake();
    elf_functions(o.arena, path, &o);
    String8 all = OutString(&o);
    b32 found = b_false;
    while (all.size && !found)
        found = Str8Match(Str8Eat(&all, '\n'), name);
    OutRelease(&o);
    return found;
}

u64 Alloc_Detect(String8 const *paths, u32 count) {
    Alloc_Load();
    u64 found = 0;
    for (u32 f = 0; f < count; f++) {
        Out o = OutMake();
        elf_functions(o.arena, paths[f], &o);
        String8 all = OutString(&o);
        while (all.size) {
            String8 name = Str8Eat(&all, '\n');
            for (u32 i = 1; i < g_alloc_count; i++)
                for (u32 k = 0; k < g_allocs[i].detect_count; k++) {
                    String8 d = g_allocs[i].detect[k];
                    b32 hit = d.size && d.str[0] == '*'
                                  ? name.size >= d.size && Str8Match(Str8Suffix(name, d.size - 1), Str8Skip(d, 1))
                                  : Str8Match(d, name);
                    if (hit)
                        found |= 1ull << i;
                }
        }
        OutRelease(&o);
    }
    return found;
}
