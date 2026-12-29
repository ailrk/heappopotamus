/*
 * The names of a Haskell record's fields (part of ghc.c, which includes it).
 *
 * An object keeps its fields without their names, and in GHC's order: pointers first, then the words. The names are had
 * from the program's selectors, a function for each field of each type (GHC 9.8 on `$fld:Session:userAgent`; before that
 * `$sel:userAgent:Session`, and only with DuplicateRecordFields: else it is called as any other function, and there are
 * no names). ghc_select.h follows such a function to the field's place. The constructor in its name is the type's first,
 * for every one of its fields: which others are of the same type is said by what GHC keeps for Typeable (`$tc'Square`).
 * That is asked for the first one, too: where a GADT's types say that a constructor can't be there, the function doesn't
 * look whether it is, and would find another one's field in it.
 *
 * What the function wraps the field in, to give it back, says what the field is: `D#`, a Double. A field that is unpacked
 * comes out as what it was, in a pair or a record of its own, and its parts are `created.1`, `from.px`.
 *
 * Everything here is certain or left out: a field no selector leads to, or two do, has no name.
 */
#pragma once
#include "arch.h"
#include "ghc_select.h"

#define GHC_DEEP 4 /* records unpacked into records into records */

typedef struct {
    String8 name;
    u32 off, len;   /* in the object, in bytes */
    String8 box;    /* the constructor its value would be in, had it been left as it was: "I#"; empty for a pointer */
    String8 within; /* the types of the records it was unpacked from, "Line.Point"; empty: of none that has a name */
} GhcField;

typedef struct {
    GhcField *fields; /* by place */
    u32 count;
} GhcNames;

typedef struct {
    String8 con, field;
    u64 closure;
} GhcSelector;

/* a constructor's type, as Typeable has it: `$tc'Square` is of Double -> String -> Shape */
typedef struct {
    String8 con;
    u64 type;       /* its TyCon; 0: not known (GHC keeps none of a type it can't write so, `forall a. a -> a` in it) */
    String8 args;   /* what that is given, as text: the same for the same */
    b32 ordinary;   /* given variables, each another: not a GADT's `T Int`, nor one instance of a data family */
    b32 first, led; /* selectors are called by it; or by one of the same type and arguments */
} GhcRep;

/* what a module's symbols say of its records */
typedef struct {
    GhcSelector *items;
    u32 count;
    GhcRep *reps; /* its constructors */
    u32 rep_count;
} GhcSelectors;

/* a constructor's type, for people: "Shape" of a `Circle` */
typedef struct {
    String8 name; /* empty: it isn't known */
    b32 alone;    /* it is given no other types, as Maybe is: the name says all of it */
} GhcTypeName;

/* what was found, kept while the program runs: it doesn't change */
typedef struct {
    RtCache types;   /* a constructor's info pointer -> its GhcTypeName* */
    RtCache fields;  /* a constructor's info pointer -> its GhcNames* */
    RtCache modules; /* a module as symbols have it, its hash -> its GhcSelectors* */
    String8 *names;  /* the program's symbols that matter here: selectors, constructors' tables and their types */
    u64 *addrs;
    u32 count;
    u64 applies[12]; /* where the runtime's functions are that apply another to arguments */
} GhcRecords;

/* a symbol of a selector, of a constructor's table or of its type: [PACKAGE_]Module_ and, without a `_` of its own, what it
 * is. (Looked at where that begins: searching through all the names took a quarter of a second) */
internal b32 ghc_matters(String8 name) {
    if (ends_with(name, Str8Lit("_con_info")))
        return b_true;
    if (!ends_with(name, Str8Lit("_closure")))
        return b_false;
    String8 starts[] = { Str8Lit("zdfldZC"), Str8Lit("zdselZC"), Str8Lit("zdtczq") };
    for (u32 part = 0; part < 2; part++) {
        Str8Eat(&name, '_');
        for (u32 i = 0; i < ArrayCount(starts); i++)
            if (Str8HasPrefix(name, starts[i]))
                return b_true;
    }
    return b_false;
}

/* (g's arena is to be the kept one, as the census's is: what is found is put there) */
internal GhcRecords *ghc_records(GhcCtx *g) {
    enum {
        MOST = 1 << 15,
        SYMBOLS = 1 << 21
    };
    b32 fresh;
    GhcRecords *r = Rt_Kept(g->p, "ghc records", sizeof(GhcRecords), &fresh);
    if (fresh) {
        r->types = Rt_CacheMake(g->arena, MOST);
        r->fields = Rt_CacheMake(g->arena, MOST);
        r->modules = Rt_CacheMake(g->arena, MOST);
        char const *applies[] = { "v", "p", "pv", "pp", "ppv", "ppp", "pppv", "pppp", "ppppp", "pppppp" };
        for (u32 i = 0; i < ArrayCount(applies); i++)
            r->applies[i] = Proc_SymbolAddress(g->p, Str8F(g->arena, "stg_ap_%s_fast", applies[i]));
        /* gone through once: there are hundreds of thousands, and every module's are asked for */
        ArenaTemp t = ScratchGet(&g->arena, 1);
        String8 *names = PushArrayNoZero(t.arena, String8, SYMBOLS);
        u64 *addrs = PushArrayNoZero(t.arena, u64, SYMBOLS);
        u32 n = Proc_SymbolsStarting(g->p, Str8(0, 0), names, addrs, SYMBOLS);
        for (u32 i = 0; i < n; i++)
            if (ghc_matters(names[i])) {
                names[r->count] = names[i];
                addrs[r->count++] = addrs[i];
            }
        r->names = PushArrayNoZero(g->arena, String8, r->count + 1);
        r->addrs = PushArrayNoZero(g->arena, u64, r->count + 1);
        MemCopy(r->names, names, r->count * sizeof(String8));
        MemCopy(r->addrs, addrs, r->count * sizeof(u64));
        ScratchRelease(t);
    }
    return r;
}

/* those of them that begin so */
internal u32 ghc_symbols(GhcCtx *g, String8 begin, String8 *names, u64 *addrs, u32 max) {
    GhcRecords const *r = ghc_records(g);
    u32 n = 0;
    for (u32 i = 0; i < r->count && n < max; i++)
        if (Str8HasPrefix(r->names[i], begin)) {
            names[n] = r->names[i];
            addrs[n++] = r->addrs[i];
        }
    return n;
}

/* a package's, a module's or a constructor's name as symbols have it: ghc_zdecode, the other way */
internal String8 ghc_zencode(Arena *arena, String8 name) {
    char const *from = "z._'-+*/%^=><!#&|\\$Z:()[]";
    char const *to[] = { "zz", "zi", "zu", "zq", "zm", "zp", "zt", "zs", "zv", "zc", "ze", "zg", "zl",
                         "zn", "zh", "za", "zb", "zr", "zd", "ZZ", "ZC", "ZL", "ZR", "ZM", "ZN" };
    u8 *out = PushArrayNoZero(arena, u8, name.size * 2 + 1);
    usize n = 0;
    for (usize i = 0; i < name.size; i++) {
        char const *at = name.str[i] ? strchr(from, name.str[i]) : 0;
        if (at) {
            out[n++] = (u8)to[at - from][0];
            out[n++] = (u8)to[at - from][1];
        } else {
            out[n++] = name.str[i];
        }
    }
    return Str8(out, n);
}

/* how the symbols of a module begin: [PACKAGE_]Module_ */
internal String8 ghc_symbols_of(Arena *arena, GhcCon con) {
    String8 module = ghc_zencode(arena, con.module);
    if (Str8Match(con.unit, Str8Lit("main")))
        return Str8F(arena, "%.*s_", Str8Expand(module));
    String8 unit = ghc_zencode(arena, con.unit);
    return Str8F(arena, "%.*s_%.*s_", Str8Expand(unit), Str8Expand(module));
}

/* a constant of the program: its constructor's own name, and its first words */
internal b32 ghc_constant(GhcCtx *g, u64 at, String8 *name, u64 words[4]) {
    u8 bytes[32], *to = bytes;
    u32 len = sizeof(bytes), got = 0;
    at &= ~7ull;
    if (at)
        Proc_ReadMany(g->p, &at, &to, &len, &got, 1);
    GhcInfo *gi = got == len ? ghc_info(g, GetLE(bytes, 8)) : 0;
    if (!gi || !gi->name.size)
        return b_false;
    *name = ghc_con(gi->name).name;
    for (u32 i = 0; i < 4; i++)
        words[i] = GetLE(bytes + i * 8, 8);
    return b_true;
}

enum {
    GHC_ARGUMENTS = 200 /* of a constructor, of a type: more are not looked at */
};

/* a type as Typeable has it (a KindRep), as text; what isn't known of it by its address, which is another's never */
internal void ghc_type_text(GhcCtx *g, u64 at, Out *o, u32 deep) {
    String8 name;
    u64 words[4];
    b32 known = deep && ghc_constant(g, at, &name, words);
    if (known && Str8Match(name, Str8Lit("KindRepVar"))) {
        OutF(o, "$%llu", (unsigned long long)words[1]);
    } else if (known && Str8Match(name, Str8Lit("KindRepTyConApp"))) {
        OutF(o, "(%llx", (unsigned long long)words[1] & ~7ull);
        u64 list = words[2];
        for (u32 i = 0; i < GHC_ARGUMENTS && ghc_constant(g, list, &name, words) && Str8Match(name, Str8Lit(":"));
             i++) {
            list = words[2];
            OutStr(o, Str8Lit(" "));
            ghc_type_text(g, words[1], o, deep - 1);
        }
        OutStr(o, Str8Lit(")"));
    } else {
        OutF(o, "@%llx", (unsigned long long)at & ~7ull);
    }
}

/* the type of a constructor whose TyCon (`$tc'Square`, it has one as types have) is at `at` */
internal void ghc_type_of(GhcCtx *g, u64 at, GhcRep *rep) {
    String8 name;
    u64 words[4];
    if (!ghc_constant(g, at, &name, words) || !Str8Match(name, Str8Lit("TyCon")))
        return;
    /* TyCon: its module, its name, its kind; and what isn't a pointer */
    at = words[3];
    for (u32 i = 0; i < GHC_ARGUMENTS; i++) {
        if (!ghc_constant(g, at, &name, words))
            return;
        if (!Str8Match(name, Str8Lit("KindRepFun")))
            break;
        at = words[2];
    }
    if (!Str8Match(name, Str8Lit("KindRepTyConApp")))
        return;
    u64 type = words[1] & ~7ull, list = words[2], seen[GHC_ARGUMENTS];
    Out o = OutMake();
    b32 ordinary = b_true, ended = b_false;
    for (u32 i = 0; i < GHC_ARGUMENTS && !ended && ghc_constant(g, list, &name, words); i++) {
        ended = Str8Match(name, Str8Lit("[]"));
        if (ended || !Str8Match(name, Str8Lit(":")))
            break;
        u64 argument = words[1];
        list = words[2];
        OutStr(&o, Str8Lit(" "));
        ghc_type_text(g, argument, &o, 8);
        ordinary = ordinary && ghc_constant(g, argument, &name, words) && Str8Match(name, Str8Lit("KindRepVar"));
        seen[i] = words[1];
        for (u32 k = 0; k < i && ordinary; k++)
            ordinary = seen[k] != seen[i];
    }
    if (ended) {
        rep->type = type;
        rep->args = Str8Copy(g->arena, OutString(&o));
        rep->ordinary = ordinary;
    }
    OutRelease(&o);
}

/* a type's own name, from its TyCon; empty: it can't be read */
internal String8 ghc_tycon_name(GhcCtx *g, u64 at) {
    enum {
        LONGEST = 128
    };
    String8 name;
    u64 words[4];
    if (!ghc_constant(g, at, &name, words) || !Str8Match(name, Str8Lit("TyCon")) ||
        !ghc_constant(g, words[2], &name, words) || !Str8Match(name, Str8Lit("TrNameS")))
        return Str8(0, 0);
    u8 bytes[LONGEST], *to = bytes;
    u32 len = LONGEST, got = 0;
    Proc_ReadMany(g->p, &words[1], &to, &len, &got, 1);
    usize end = Str8FindByte(Str8(bytes, got), 0);
    return end == STR8_NOT_FOUND ? Str8(0, 0) : Str8Copy(g->arena, Str8(bytes, end));
}

/* The type of constructors that are in most programs: GHC keeps nothing of its own ones' (`I#`, `Just`), and a program
 * without symbols doesn't say where it keeps the others' */
internal GhcTypeName ghc_known_type(GhcCtx *g, GhcCon con) {
    struct {
        char const *module, *con, *type;
        b32 alone;
    } const known[] = {
        { "GHC.Types", "I#", "Int", b_true },
        { "GHC.Types", "W#", "Word", b_true },
        { "GHC.Types", "D#", "Double", b_true },
        { "GHC.Types", "F#", "Float", b_true },
        { "GHC.Types", "C#", "Char", b_true },
        { "GHC.Types", "True", "Bool", b_true },
        { "GHC.Types", "False", "Bool", b_true },
        { "GHC.Int", "I8#", "Int8", b_true },
        { "GHC.Word", "W8#", "Word8", b_true },
        { "GHC.Int", "I16#", "Int16", b_true },
        { "GHC.Word", "W16#", "Word16", b_true },
        { "GHC.Int", "I32#", "Int32", b_true },
        { "GHC.Word", "W32#", "Word32", b_true },
        { "GHC.Int", "I64#", "Int64", b_true },
        { "GHC.Word", "W64#", "Word64", b_true },
        { "GHC.Num.Integer", "IS", "Integer", b_true },
        { "GHC.Num.Integer", "IP", "Integer", b_true },
        { "GHC.Num.Integer", "IN", "Integer", b_true },
        { "GHC.Num.Natural", "NS", "Natural", b_true },
        { "GHC.Num.Natural", "NB", "Natural", b_true },
        { "GHC.Maybe", "Nothing", "Maybe", b_false },
        { "GHC.Maybe", "Just", "Maybe", b_false },
        { "Data.Either", "Left", "Either", b_false },
        { "Data.Either", "Right", "Either", b_false },
        { "GHC.Data.Either", "Left", "Either", b_false },
        { "GHC.Data.Either", "Right", "Either", b_false },
        { "Data.Text.Internal", "Text", "Text", b_true },
        { "Data.Text.Internal.Lazy", "Chunk", "Text", b_true },
        { "Data.Text.Internal.Lazy", "Empty", "Text", b_true },
        { "Data.ByteString.Internal.Type", "BS", "ByteString", b_true },
        { "Data.ByteString.Internal", "BS", "ByteString", b_true },
        { "Data.ByteString.Lazy.Internal", "Chunk", "ByteString", b_true },
        { "Data.ByteString.Lazy.Internal", "Empty", "ByteString", b_true },
        { "Data.Map.Internal", "Bin", "Map", b_false },
        { "Data.Map.Internal", "Tip", "Map", b_false },
        { "Data.Set.Internal", "Bin", "Set", b_false },
        { "Data.Set.Internal", "Tip", "Set", b_false },
    };
    String8 module = con.module, inside = Str8Lit("GHC.Internal.");
    if (Str8HasPrefix(module, inside)) /* (GHC 9.10 has moved them there) */
        module = Str8F(g->arena, "GHC.%.*s", Str8Expand(Str8Skip(module, inside.size)));
    for (u32 i = 0; i < ArrayCount(known) && !Str8Match(con.unit, Str8Lit("main")); i++)
        if (Str8Match(module, Str8C(known[i].module)) && Str8Match(con.name, Str8C(known[i].con)))
            return (GhcTypeName){ Str8C(known[i].type), known[i].alone };
    return (GhcTypeName){ 0 };
}

/* What type a constructor is of, as its writer called it, by what GHC keeps for Typeable; a tuple's is its constructor. Not
 * known: the name is empty */
internal GhcTypeName ghc_type_name_of(GhcCtx *g, u64 info) {
    b32 found;
    u64 *slot = Rt_CacheSlot(&ghc_records(g)->types, info, &found);
    if (found && *slot)
        return *(GhcTypeName *)*slot;
    GhcTypeName *is = PushStruct(g->arena, GhcTypeName);
    GhcInfo *gi = ghc_info(g, info);
    if (gi && gi->name.size) {
        GhcCon con = ghc_con(gi->name);
        ArenaTemp t = ScratchGet(&g->arena, 1);
        String8 module = ghc_symbols_of(t.arena, con), called = ghc_zencode(t.arena, con.name);
        u64 at =
            Proc_SymbolAddress(g->p, Str8F(t.arena, "%.*szdtczq%.*s_closure", Str8Expand(module), Str8Expand(called)));
        GhcRep rep = { 0 };
        if (con.name.str[0] == '(')
            is->name = Str8Copy(g->arena, con.name);
        else if (at)
            ghc_type_of(g, at, &rep);
        if (rep.type) {
            is->name = ghc_tycon_name(g, rep.type);
            is->alone = is->name.size && !rep.args.size;
        }
        if (!is->name.size)
            *is = ghc_known_type(g, con);
        /* (both kinds of them have one name) */
        b32 lazy = (Str8Match(con.name, Str8Lit("Chunk")) || Str8Match(con.name, Str8Lit("Empty"))) &&
                   (Str8HasPrefix(con.module, Str8Lit("Data.Text.")) ||
                    Str8HasPrefix(con.module, Str8Lit("Data.ByteString.")));
        if (lazy && is->name.size)
            is->name = Str8F(g->arena, "lazy %.*s", Str8Expand(is->name));
        ScratchRelease(t);
    }
    if (slot)
        *slot = (u64)is;
    return *is;
}

internal b32 ghc_same_type(GhcRep const *a, GhcRep const *b) {
    return a->type && a->type == b->type && Str8Match(a->args, b->args);
}

/* a module's constructors, their types, and which of them its selectors are called by */
internal void ghc_reps(GhcCtx *g, String8 module, GhcSelectors *is, String8 *names, u64 *addrs, u32 most) {
    String8 end = Str8Lit("_con_info");
    ArenaTemp t = ScratchGet(&g->arena, 1);
    u32 n = ghc_symbols(g, module, names, addrs, most);
    is->reps = PushArray(g->arena, GhcRep, n + 1);
    for (u32 i = 0; i < n; i++) {
        if (!ends_with(names[i], end))
            continue;
        String8 con = Str8Substr(names[i], module.size, names[i].size - end.size);
        if (!con.size || Str8FindByte(con, '_') != STR8_NOT_FOUND)
            continue; /* (`Node_Main_3`: a table for one place that makes them, -fdistinct-constructor-tables) */
        GhcRep *rep = &is->reps[is->rep_count++];
        rep->con = ghc_zdecode(g->arena, con);
        String8 type = Str8F(t.arena, "%.*szdtczq%.*s_closure", Str8Expand(module), Str8Expand(con));
        for (u32 k = 0; k < n && !rep->type; k++)
            if (Str8Match(names[k], type))
                ghc_type_of(g, addrs[k], rep);
        for (u32 k = 0; k < is->count && !rep->first; k++)
            rep->first = Str8Match(is->items[k].con, rep->con);
    }
    for (u32 i = 0; i < is->rep_count; i++) {
        is->reps[i].led = is->reps[i].first;
        for (u32 k = 0; k < is->rep_count && !is->reps[i].led; k++)
            is->reps[i].led = is->reps[k].first && ghc_same_type(&is->reps[i], &is->reps[k]);
    }
    ScratchRelease(t);
}

/* May the selectors called by `first` be asked where in a `con` their fields are? If it is of the same type; and if none of
 * them can be the field of a third one, in whose type (a GADT's) there can be no `con`, and so isn't looked whether it is one */
internal b32 ghc_led_by(GhcSelectors const *is, GhcRep const *con, String8 first) {
    if (!con)
        return b_false;
    if (!Str8Match(con->con, first)) {
        b32 same = b_false;
        for (u32 i = 0; i < is->rep_count && !same; i++)
            same = Str8Match(is->reps[i].con, first) && ghc_same_type(&is->reps[i], con);
        if (!same)
            return b_false;
    }
    if (con->ordinary)
        return b_true;
    for (u32 i = 0; i < is->rep_count; i++) {
        GhcRep const *third = &is->reps[i];
        if (third != con && !third->ordinary && !third->led && (!con->type || !third->type || con->type == third->type))
            return b_false;
    }
    return b_true;
}

/* a module's selectors */
internal GhcSelectors *ghc_selectors(GhcCtx *g, String8 module) {
    enum {
        MOST = 1 << 16
    };
    b32 found;
    u64 *slot = Rt_CacheSlot(&ghc_records(g)->modules, Str8Hash(module), &found);
    if (found)
        return (GhcSelectors *)*slot;
    GhcSelectors *is = PushStruct(g->arena, GhcSelectors);
    ArenaTemp t = ScratchGet(&g->arena, 1);
    String8 *names = PushArrayNoZero(t.arena, String8, MOST), end = Str8Lit("_closure");
    u64 *addrs = PushArrayNoZero(t.arena, u64, MOST);
    for (u32 way = 0; way < 2 && !is->count; way++) {
        String8 begin = Str8F(t.arena, "%.*s%s", Str8Expand(module), way ? "zdselZC" : "zdfldZC");
        u32 n = ghc_symbols(g, begin, names, addrs, MOST);
        is->items = PushArrayNoZero(g->arena, GhcSelector, n + 1);
        for (u32 i = 0; i < n; i++) {
            if (!ends_with(names[i], end) || names[i].size <= begin.size + end.size)
                continue;
            String8 rest = Str8Skip(names[i], begin.size);
            rest = ghc_zdecode(g->arena, Str8Prefix(rest, rest.size - end.size));
            /* (a constructor may be an operator, `:+:`, and a field one without a colon in front: cut where only one of
             * them can be; cut wrongly it is a constructor that there isn't) */
            usize colon = way ? Str8FindByte(rest, ':') : Str8FindByteRev(rest, ':');
            if (colon == STR8_NOT_FOUND || !colon || colon + 1 == rest.size)
                continue;
            String8 first = Str8Prefix(rest, colon), second = Str8Skip(rest, colon + 1);
            is->items[is->count++] = (GhcSelector){ way ? second : first, way ? first : second, addrs[i] };
        }
    }
    if (is->count)
        ghc_reps(g, module, is, names, addrs, MOST);
    ScratchRelease(t);
    if (slot)
        *slot = (u64)is;
    return is;
}

internal b32 ghc_code_read(void *user, u64 addr, u8 *out, u32 len) {
    u32 got = 0;
    Proc_ReadMany(((GhcCtx *)user)->p, &addr, &out, &len, &got, 1);
    return got == len;
}
internal b32 ghc_code_applies(void *user, u64 addr) {
    GhcRecords *r = ghc_records(user);
    b32 is = b_false;
    for (u32 i = 0; i < ArrayCount(r->applies) && !is; i++)
        is = addr && r->applies[i] == addr;
    return is;
}

internal GhcNames *ghc_names(GhcCtx *g, u64 info, u32 deep);

/* what a selector gave back, into `out`: the field itself, or what it was wrapped in, whose parts are the object's bytes.
 * false: something in it isn't */
internal b32 ghc_unwrap(GhcCtx *g, Selecting const *s, SelValue v, String8 name, String8 box, String8 within,
                        GhcNames *out, u32 most, u32 deep) {
    if (v.kind == Sel_Field) {
        if (out->count == most)
            return b_false;
        out->fields[out->count++] = (GhcField){ name, (u32)v.v, v.len, box, within };
        return b_true;
    }
    u64 word = (v.v & ~SEL_AREA(v.v)) / 8;
    if (v.kind != Sel_Number || SEL_AREA(v.v) != SEL_HEAP || word >= SEL_WORDS || !deep ||
        s->heap[word * 8].kind != Sel_Number)
        return b_false;
    u64 info = s->heap[word * 8].v;
    GhcInfo *gi = ghc_info(g, info);
    if (!gi || !gi->name.size || word + 1 + gi->ptrs + gi->nptrs > SEL_WORDS)
        return b_false;
    /* its parts: a word each, or less */
    SelValue const *in = &s->heap[(word + 1) * 8];
    u32 bytes = (gi->ptrs + gi->nptrs) * 8, parts = 0, number = 0;
    b32 ordered = !gi->ptrs || !gi->nptrs;
    u8 len = 0;
    for (u32 i = 0; i < bytes; i++) {
        if (in[i].kind == Sel_Unknown)
            continue;
        ordered = ordered && (!parts || len == in[i].len);
        len = in[i].len;
        parts++;
    }
    /* its own fields' names, else their numbers; those only where GHC can't have put them in another order (it puts
     * pointers first, then the longer before the shorter) */
    GhcNames *names = ghc_names(g, info, deep - 1);
    for (u32 i = 0; i < bytes; i++) {
        if (in[i].kind == Sel_Unknown)
            continue;
        number++;
        String8 called = name, wrapped = ghc_con(gi->name).name, records = within;
        GhcField const *of = 0;
        for (u32 k = 0; k < names->count; k++)
            if (names->fields[k].off == 8 + i)
                of = &names->fields[k];
        if (of && of->box.size)
            wrapped = of->box;
        if (parts > 1 && of)
            called = Str8F(g->arena, "%.*s.%.*s", Str8Expand(name), Str8Expand(of->name));
        else if (parts > 1 && ordered)
            called = Str8F(g->arena, "%.*s.%u", Str8Expand(name), number);
        if (parts > 1 && (of || ordered)) {
            String8 type = ghc_type_name_of(g, info).name, more = of ? of->within : Str8(0, 0);
            records =
                Str8F(g->arena, "%.*s%s%.*s%s%.*s", Str8Expand(within), within.size ? "." : "",
                      Str8Expand(type.size ? type : ghc_con(gi->name).name), more.size ? "." : "", Str8Expand(more));
        }
        if (!ghc_unwrap(g, s, in[i], called, i < gi->ptrs * 8 ? Str8(0, 0) : wrapped, records, out, most, deep - 1))
            return b_false;
    }
    return parts != 0;
}

/* whose instructions the program's selectors are; false: a machine whose are not read, and no field has a name */
internal b32 ghc_selects(SelectArch *arch) {
    static struct {
        char const *machine;
        SelectArch arch;
    } const known[] = { { "x86-64", Select_x86_64 }, { "arm64", Select_arm64 } };
    for (u32 i = 0; i < ArrayCount(known); i++)
        if (Str8Match(Str8C(known[i].machine), Str8C(Arch_Here()->name))) {
            *arch = known[i].arch;
            return b_true;
        }
    return b_false;
}

/* the names of the fields of a constructor's objects; none known: an empty list */
internal GhcNames *ghc_names(GhcCtx *g, u64 info, u32 deep) {
    enum {
        MOST = 256
    };
    b32 found;
    u64 *slot = Rt_CacheSlot(&ghc_records(g)->fields, info, &found);
    if (found && *slot)
        return (GhcNames *)*slot;
    GhcNames *names = PushStruct(g->arena, GhcNames);
    GhcInfo *gi = ghc_info(g, info);
    u8 *table = gi && gi->name.size && gi->ptrs + gi->nptrs ? Rt_ReadBytes(g->p, g->arena, info - 4, 4) : 0;
    SelectArch arch;
    if (table && deep && ghc_selects(&arch)) {
        GhcCon con = ghc_con(gi->name);
        String8 module = ghc_symbols_of(g->arena, con);
        GhcSelectors const *all = ghc_selectors(g, module);
        SelectFrom from = { .arch = arch, .read = ghc_code_read, .applies = ghc_code_applies, .user = g };
        ArenaTemp t = ScratchGet(&g->arena, 1);
        Selecting *s = PushStruct(t.arena, Selecting);
        GhcNames got = { .fields = PushArrayNoZero(t.arena, GhcField, MOST) };
        GhcRep const *rep = 0;
        for (u32 i = 0; i < all->rep_count && !rep; i++)
            rep = Str8Match(all->reps[i].con, con.name) ? &all->reps[i] : 0;
        String8 first = { 0 };
        b32 led = b_false, ok;
        for (u32 i = 0; i < all->count; i++) {
            GhcSelector const *is = &all->items[i];
            if (!Str8Match(is->con, first)) {
                first = is->con;
                led = ghc_led_by(all, rep, first);
            }
            if (!led)
                continue;
            u64 code = Rt_ReadWord(g->p, is->closure, &ok);
            u32 before = got.count;
            if (ok && Select_Follow(s, &from, code, info, (u32)GetLE(table, 4), 8 + (gi->ptrs + gi->nptrs) * 8) &&
                !ghc_unwrap(g, s, s->result, is->field, Str8(0, 0), Str8(0, 0), &got, MOST, GHC_DEEP))
                got.count = before;
        }
        /* by place; bytes that two lay claim to are neither's */
        names->fields = PushArrayNoZero(g->arena, GhcField, got.count + 1);
        for (u32 i = 0; i < got.count; i++) {
            GhcField const *f = &got.fields[i];
            b32 alone = (f->off - 8) / 8 >= gi->ptrs || (f->len == 8 && f->off % 8 == 0);
            for (u32 k = 0; k < got.count; k++)
                alone = alone && (k == i || got.fields[k].off + got.fields[k].len <= f->off ||
                                  got.fields[k].off >= f->off + f->len);
            if (!alone)
                continue;
            u32 at = names->count++;
            for (; at && names->fields[at - 1].off > f->off; at--)
                names->fields[at] = names->fields[at - 1];
            names->fields[at] = *f;
        }
        ScratchRelease(t);
    }
    if (slot && deep)
        *slot = (u64)names;
    return names;
}

/* the first field, by place, that begins at `off` or after it and before `end`; 0: none */
internal GhcField const *ghc_field_in(GhcNames const *names, u32 off, u32 end) {
    for (u32 i = 0; i < names->count; i++)
        if (names->fields[i].off >= off)
            return names->fields[i].off < end ? &names->fields[i] : 0;
    return 0;
}
