/*
 * A function's name as people read it (Sym_Readable): C++ (Itanium) and Rust (legacy and v0) names
 * demangled to the name alone ("_ZN2os6mallocEm..." -> "os::malloc"), template arguments and parameters
 * left out, and the compiler's clones' suffixes dropped ("foo.isra.0" -> "foo"). Text in, text out: no
 * program is read here.
 */

#define _GNU_SOURCE
#include "heap.h"

/* <len><identifier> at *at in s: the identifier, *at past it; empty if none */
internal String8 mangled_ident(String8 s, usize *at) {
    usize i = *at, len = 0;
    if (i >= s.size || s.str[i] < '0' || s.str[i] > '9')
        return Str8(0, 0);
    while (i < s.size && s.str[i] >= '0' && s.str[i] <= '9')
        len = len * 10 + (usize)(s.str[i++] - '0');
    if (i + len > s.size)
        return Str8(0, 0);
    *at = i + len;
    return Str8(s.str + i, len);
}

/* Itanium C++ (and Rust's legacy) mangling, the name only: "_ZN2os6mallocEm..." -> "os::malloc";
 * template arguments and parameters left out */
internal String8 demangle_itanium(Arena *arena, String8 s) {
    usize i = 2;
    if (i < s.size && s.str[i] == 'L')
        i++; /* a static function */
    if (i < s.size && s.str[i] != 'N') {
        String8 one = mangled_ident(s, &i);
        return one.size ? Str8Copy(arena, one) : Str8(0, 0);
    }
    i++;
    String8 out = Str8(0, 0);
    while (i < s.size && s.str[i] != 'E') {
        u8 c = s.str[i];
        if (c >= '0' && c <= '9') {
            String8 id = mangled_ident(s, &i);
            if (!id.size)
                break;
            /* Rust's legacy names end in a hash: h0123456789abcdef */
            if (id.size == 17 && id.str[0] == 'h')
                continue;
            out = out.size ? Str8F(arena, "%.*s::%.*s", Str8Expand(out), Str8Expand(id)) : Str8Copy(arena, id);
        } else if (c == 'I') {
            /* template arguments: skipped, balanced (nested names and arguments open, E closes; an
             * identifier is stepped over whole, its letters being no codes) */
            u32 depth = 0;
            do {
                u8 k = s.str[i];
                if (k >= '0' && k <= '9') {
                    if (!mangled_ident(s, &i).size)
                        break;
                    continue;
                }
                if (k == 'S') {
                    /* a substitution: S and a lowercase letter (St, Sa...), or S<seq>_ */
                    if (i + 1 < s.size && s.str[i + 1] >= 'a' && s.str[i + 1] <= 'z')
                        i += 2;
                    else {
                        while (i < s.size && s.str[i] != '_')
                            i++;
                        i++;
                    }
                    continue;
                }
                if (k == 'I' || k == 'N')
                    depth++;
                else if (k == 'E')
                    depth--;
                i++;
            } while (i < s.size && depth);
        } else if (c == 'C' || c == 'D') {
            /* a constructor is named as its class, a destructor ~so (as c++filt shows them) */
            usize colon = Str8FindByteRev(out, ':');
            String8 cls = colon == STR8_NOT_FOUND ? out : Str8Skip(out, colon + 1);
            out = Str8F(arena, "%.*s::%s%.*s", Str8Expand(out), c == 'C' ? "" : "~", Str8Expand(cls));
            i += 2;
        } else if (c == 'S' && i + 1 < s.size && s.str[i + 1] == 't') {
            out = out.size ? out : Str8Lit("std");
            i += 2;
        } else if (c == 'S') {
            /* a substitution (an earlier part of the name, again): skipped */
            if (i + 1 < s.size && s.str[i + 1] >= 'a' && s.str[i + 1] <= 'z')
                i += 2;
            else {
                while (i < s.size && s.str[i] != '_')
                    i++;
                i++;
            }
        } else if (c >= 'a' && c <= 'z' && i + 1 < s.size &&
                   ((s.str[i + 1] >= 'a' && s.str[i + 1] <= 'z') || (s.str[i + 1] >= 'A' && s.str[i + 1] <= 'Z'))) {
            /* an operator: the allocating ones by name, the rest as "operator" */
            char const *op = "operator";
            if (s.str[i] == 'n' && s.str[i + 1] == 'w')
                op = "operator new";
            else if (s.str[i] == 'n' && s.str[i + 1] == 'a')
                op = "operator new[]";
            else if (s.str[i] == 'd' && s.str[i + 1] == 'l')
                op = "operator delete";
            else if (s.str[i] == 'd' && s.str[i + 1] == 'a')
                op = "operator delete[]";
            out = out.size ? Str8F(arena, "%.*s::%s", Str8Expand(out), op) : Str8C(op);
            break; /* an operator is the name's last part */
        } else if (c == 'K' || c == 'V' || c == 'r' || c == 'L') {
            i++;
        } else {
            break;
        }
    }
    return out;
}

/* Rust's v0 mangling: "_RNvCs..._7___rustc12___rust_alloc" -> "__rustc::__rust_alloc", near enough:
 * each identifier is <length>[_]<bytes> (the _ when the bytes start with _ or a digit); a crate's is
 * after its disambiguator, Cs<base62>_ */
/* Rust's v0 mangling (_R...): a path of identifiers, nested (N), in an impl (M, X, Y), with generic
 * arguments (I...E) and back references (B) to what came before. The path alone: `alloc::raw_vec::
 * RawVecInner::finish_grow`; types are stepped over, crates' disambiguators dropped. */
typedef struct {
    String8 s;
    usize at;
    u32 depth;
    b32 bad;
} RustV0;

internal u8 rv_peek(RustV0 *r) {
    return r->at < r->s.size ? r->s.str[r->at] : 0;
}
internal b32 rv_eat(RustV0 *r, u8 c) {
    if (rv_peek(r) != c)
        return b_false;
    r->at++;
    return b_true;
}
/* base-62 number ending in _ ("_" alone is 0) */
internal u64 rv_b62(RustV0 *r) {
    if (rv_eat(r, '_'))
        return 0;
    u64 x = 0;
    for (;;) {
        u8 c = rv_peek(r);
        if (!c) {
            r->bad = b_true;
            return 0;
        }
        r->at++;
        if (c == '_')
            return x + 1;
        u64 d = c >= '0' && c <= '9'   ? (u64)(c - '0')
                : c >= 'a' && c <= 'z' ? (u64)(c - 'a' + 10)
                : c >= 'A' && c <= 'Z' ? (u64)(c - 'A' + 36)
                                       : 0;
        x = x * 62 + d;
    }
}
internal String8 rv_ident(RustV0 *r) {
    if (rv_eat(r, 's'))
        rv_b62(r);
    rv_eat(r, 'u');
    usize len = 0;
    if (!(rv_peek(r) >= '0' && rv_peek(r) <= '9')) {
        r->bad = b_true;
        return Str8(0, 0);
    }
    while (rv_peek(r) >= '0' && rv_peek(r) <= '9')
        len = len * 10 + (usize)(r->s.str[r->at++] - '0');
    rv_eat(r, '_');
    if (r->at + len > r->s.size) {
        r->bad = b_true;
        return Str8(0, 0);
    }
    String8 id = Str8(r->s.str + r->at, len);
    r->at += len;
    return id;
}
internal String8 rv_path(Arena *arena, RustV0 *r);
internal void rv_type(Arena *arena, RustV0 *r);
internal void rv_args(Arena *arena, RustV0 *r) {
    while (!r->bad && r->at < r->s.size && !rv_eat(r, 'E')) {
        if (rv_eat(r, 'L')) /* a lifetime */
            rv_b62(r);
        else if (rv_eat(r, 'K')) { /* a const */
            if (rv_eat(r, 'p'))
                continue;
            rv_type(arena, r);
            while (rv_peek(r) && rv_peek(r) != '_')
                r->at++;
            rv_eat(r, '_');
        } else
            rv_type(arena, r);
    }
}
internal void rv_type(Arena *arena, RustV0 *r) {
    if (++r->depth > 64) {
        r->bad = b_true;
        return;
    }
    u8 c = rv_peek(r);
    if (c >= 'a' && c <= 'z' && c != 'u') {
        r->at++; /* a basic type */
    } else if (c == 'u' && 0) {
    } else if (rv_eat(r, 'R') || rv_eat(r, 'Q')) {
        if (rv_eat(r, 'L'))
            rv_b62(r);
        rv_type(arena, r);
    } else if (rv_eat(r, 'P') || rv_eat(r, 'O') || rv_eat(r, 'S')) {
        rv_type(arena, r);
    } else if (rv_eat(r, 'A')) {
        rv_type(arena, r);
        if (rv_eat(r, 'K'))
            while (rv_peek(r) && !rv_eat(r, '_'))
                r->at++;
    } else if (rv_eat(r, 'T')) {
        while (!r->bad && r->at < r->s.size && !rv_eat(r, 'E'))
            rv_type(arena, r);
    } else if (rv_eat(r, 'F')) {
        if (rv_eat(r, 'G'))
            rv_b62(r);
        rv_eat(r, 'U');
        if (rv_eat(r, 'K'))
            rv_ident(r);
        while (!r->bad && r->at < r->s.size && !rv_eat(r, 'E'))
            rv_type(arena, r);
        rv_type(arena, r);
    } else if (rv_eat(r, 'D')) {
        if (rv_eat(r, 'G'))
            rv_b62(r);
        while (!r->bad && r->at < r->s.size && !rv_eat(r, 'E')) {
            rv_path(arena, r);
            while (rv_eat(r, 'p')) {
                rv_ident(r);
                rv_type(arena, r);
            }
        }
        if (rv_eat(r, 'L'))
            rv_b62(r);
    } else if (rv_eat(r, 'B')) {
        rv_b62(r);
    } else {
        rv_path(arena, r);
    }
    r->depth--;
}
internal String8 rv_path(Arena *arena, RustV0 *r) {
    if (++r->depth > 64 || r->bad) {
        r->bad = b_true;
        return Str8(0, 0);
    }
    String8 out = Str8(0, 0);
    u8 c = rv_peek(r);
    r->at++;
    switch (c) {
    case 'C': /* a crate root */
        out = rv_ident(r);
        break;
    case 'N': { /* nested: namespace, the path it is in, its name */
        u8 ns = rv_peek(r);
        r->at++;
        String8 in = rv_path(arena, r);
        String8 id = rv_ident(r);
        if (ns == 'C' && !id.size)
            id = Str8Lit("{closure}");
        else if (ns == 'C')
            id = Str8F(arena, "{closure:%.*s}", Str8Expand(id));
        out = in.size ? Str8F(arena, "%.*s::%.*s", Str8Expand(in), Str8Expand(id)) : id;
        break;
    }
    case 'M': /* an inherent impl: the type's path is what it reads as */
        if (rv_eat(r, 's'))
            rv_b62(r);
        rv_path(arena, r);
        {
            usize from = r->at;
            rv_type(arena, r);
            RustV0 t = { r->s, from, r->depth, b_false };
            /* a path type reads as itself; a basic one (`<[T]>`) as the impl's crate */
            u8 tc = rv_peek(&t);
            out = tc == 'C' || tc == 'N' || tc == 'I' || tc == 'B' ? rv_path(arena, &t) : Str8Lit("<impl>");
        }
        break;
    case 'X': /* a trait impl: <Type as Trait> read as the type */
        if (rv_eat(r, 's'))
            rv_b62(r);
        rv_path(arena, r);
        {
            usize from = r->at;
            rv_type(arena, r);
            RustV0 t = { r->s, from, r->depth, b_false };
            u8 tc = rv_peek(&t);
            out = tc == 'C' || tc == 'N' || tc == 'I' || tc == 'B' ? rv_path(arena, &t) : Str8Lit("<impl>");
            rv_path(arena, r);
        }
        break;
    case 'Y': {
        usize from = r->at;
        rv_type(arena, r);
        RustV0 t = { r->s, from, r->depth, b_false };
        u8 tc = rv_peek(&t);
        out = tc == 'C' || tc == 'N' || tc == 'I' || tc == 'B' ? rv_path(arena, &t) : Str8Lit("<impl>");
        rv_path(arena, r);
        break;
    }
    case 'I': /* generic: the path, its arguments stepped over */
        out = rv_path(arena, r);
        rv_args(arena, r);
        break;
    case 'B': { /* back reference: the path at that offset (from after _R) */
        u64 to = rv_b62(r);
        if (to + 2 < r->at - 1) {
            RustV0 t = { r->s, (usize)to + 2, r->depth, b_false };
            out = rv_path(arena, &t);
        } else
            r->bad = b_true;
        break;
    }
    default:
        r->bad = b_true;
    }
    r->depth--;
    return out;
}

internal String8 demangle_rust_v0(Arena *arena, String8 s) {
    RustV0 r = { s, 2, 0, b_false };
    if (rv_peek(&r) >= '0' && rv_peek(&r) <= '9') /* an encoding version */
        while (rv_peek(&r) >= '0' && rv_peek(&r) <= '9')
            r.at++;
    String8 out = rv_path(arena, &r);
    return r.bad ? Str8(0, 0) : out;
}

String8 Sym_Readable(Arena *arena, String8 name) {
    String8 out = name;
    if (Str8HasPrefix(name, Str8Lit("_Z"))) {
        String8 d = demangle_itanium(arena, name);
        if (d.size)
            out = d;
    } else if (Str8HasPrefix(name, Str8Lit("_R"))) {
        String8 d = demangle_rust_v0(arena, name);
        if (d.size)
            out = d;
    }
    /* a symbol's version (`pthread_once@GLIBC_2.2.5`, `memcpy@@GLIBC_2.14`): the name alone */
    usize ver = Str8FindByte(out, '@');
    if (ver != STR8_NOT_FOUND && ver > 0)
        out = Str8Prefix(out, ver);
    /* the compiler's copies of a function (inlined into, specialized, split): its name alone */
    char const *clones[] = { ".isra.", ".part.", ".constprop.", ".lto_priv.", ".cold", ".llvm." };
    for (u32 k = 0; k < ArrayCount(clones); k++) {
        usize at = Str8FindSubstr(out, Str8C(clones[k]));
        if (at != STR8_NOT_FOUND && at > 0)
            out = Str8Prefix(out, at);
    }
    return Str8Copy(arena, out);
}
