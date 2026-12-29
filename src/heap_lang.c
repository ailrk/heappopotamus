/* The languages that a program's units may be written in, each found by the number its unit has for it; and the plain answers */

#include "heap_dwarf_heap.h"

extern Language const Language_Rust, Language_Cpp;

global Language const plain = { .name = "C",
                                .units = { 0x01, 0x02, 0x0c, 0x1d, 0x2c } }; /* (of 1989, any, of 1999, 2011, 2017) */
/* (in this order they are asked who made a chunk: Rust's functions may call C++'s) */
global Language const *const languages[LANGUAGES] = { &plain, &Language_Rust, &Language_Cpp };

u32 Lang_Count(void) {
    return ArrayCount(languages) - 1;
}

Language const *Lang_At(u32 lang) {
    return languages[lang < ArrayCount(languages) ? lang : 0];
}

u32 Lang_OfUnit(u64 said) {
    for (u32 i = 0; i < ArrayCount(languages); i++)
        for (u32 k = 0; k < ArrayCount(languages[i]->units) && languages[i]->units[k]; k++)
            if (languages[i]->units[k] == said)
                return i;
    u32 other = 0;
    while (languages[other] != &Language_Cpp)
        other++;
    return other;
}

Language const *Lang_Of(Die const *d) {
    return Lang_At(d->lang);
}

String8 Lang_ShortName(Language const *lang, Arena *arena, String8 name) {
    return lang->short_name ? lang->short_name(arena, name) : name;
}

b32 Lang_Short(ShortIn const *in, i64 core, u8 const *b, u64 size, u32 deep, Short *out) {
    Language const *lang = Lang_Of(&in->df->dies[core]);
    return lang->in_short && lang->in_short(in, core, b, size, deep, out);
}

b32 Lang_IsWhole(DwFile *df, i64 core) {
    Language const *lang = Lang_Of(&df->dies[core]);
    return lang->is_whole && lang->is_whole(df, core);
}

String8 Lang_Path(Language const *lang, String8 path) {
    return lang->path ? lang->path(path) : path;
}

i64 Lang_RoomFor(DwFile *df, i64 i) {
    Language const *lang = Lang_Of(&df->dies[i]);
    return lang->room_for ? lang->room_for(df, i) : -1;
}

i64 Lang_MemberType(DwFile *df, i64 of, i64 m) {
    Language const *lang = Lang_Of(&df->dies[of]);
    return lang->member_type ? lang->member_type(df, of, m) : -1;
}

b32 Lang_OneOf(DwFile *df, i64 i, OneOf *out) {
    Language const *lang = Lang_Of(&df->dies[i]);
    return lang->one_of && lang->one_of(df, i, out);
}

u32 Lang_VariantsOf(DwFile *df, i64 i, i64 *types, u32 most) {
    Language const *lang = Lang_Of(&df->dies[i]);
    return lang->variants_of ? lang->variants_of(df, i, types, most) : 0;
}

/* ---- what a language may ask of an entry ---- */

u32 Die_Tag(DwFile const *df, i64 i) {
    return i < 0 ? 0 : df->dies[i].tag;
}

String8 Die_Name(DwFile const *df, i64 i) {
    return i < 0 ? Str8(0, 0) : df->dies[i].name;
}

i64 Die_Type(DwFile *df, i64 i) {
    return i < 0 || !df->dies[i].type ? -1 : Dw_At(df, df->dies[i].type);
}

i64 Die_Value(DwFile const *df, i64 i) {
    return i < 0 ? -1 : df->dies[i].value;
}

b32 Die_IsDeclared(DwFile const *df, i64 i) {
    return i >= 0 && df->dies[i].decl;
}

u64 Die_Size(DwFile const *df, i64 i) {
    return i < 0 ? ~0ull : df->dies[i].size;
}

u32 Die_Depth(DwFile const *df, i64 i) {
    return i < 0 ? 0 : df->dies[i].depth;
}

b32 Die_Is(DwFile const *df, i64 i, Language const *lang) {
    return i >= 0 && Lang_Of(&df->dies[i]) == lang;
}

b32 Die_IsC(DwFile const *df, i64 i) {
    return i >= 0 && df->dies[i].c;
}

i64 Die_Child(DwFile const *df, i64 i) {
    /* (what is in an entry that wasn't kept is deeper than its place says: it is nobody's child here) */
    for (i64 k = i + 1; i >= 0 && k < df->count && df->dies[k].depth > df->dies[i].depth; k++)
        if (df->dies[k].depth == df->dies[i].depth + 1)
            return k;
    return -1;
}

i64 Die_Next(DwFile const *df, i64 i) {
    if (i < 0)
        return -1;
    u32 const depth = df->dies[i].depth;
    for (i++; i < df->count && df->dies[i].depth > depth;)
        i++;
    return i < df->count && df->dies[i].depth == depth ? i : -1;
}

i64 Die_Count(DwFile const *df) {
    return df->count;
}

i64 Die_From(DwFile const *df, i64 from, u32 tag, u32 or) {
    for (i64 i = from; i < df->count; i++)
        if (df->dies[i].tag == tag || df->dies[i].tag == or)
            return i;
    return -1;
}

u32 Die_DeclaredAt(DwFile const *df, i64 i, u32 *line) {
    *line = i < 0 ? 0 : df->dies[i].decl_line;
    return i < 0 ? 0 : df->dies[i].decl_file;
}

i64 Dw_FunctionBegins(DwFile *df, u64 vaddr) {
    i64 fn = Dw_Function(df, vaddr), innermost;
    /* (Dw_Scopes says the innermost first; the function itself is what its origins lead to) */
    return fn < 0 || df->dies[fn].low != vaddr || !Dw_Scopes(df, fn, vaddr, &innermost, 1) ? -1 : Dw_Origin(df, fn);
}

i64 Dw_OfTable(DwFile *df, u64 vaddr, Language const *lang) {
    for (u32 i = 0; i < df->global_count; i++) {
        i64 v = df->globals[i], table = df->dies[v].addr == vaddr && Die_Is(df, v, lang) ? Die_Type(df, v) : -1;
        if (table >= 0 && df->dies[table].tag == T_struct && df->dies[table].origin)
            return Dw_At(df, df->dies[table].origin);
    }
    return -1;
}

b32 Dw_IsOptimized(DwFile const *df, i64 unit) {
    u32 kept = 0, all = 0, in = 0; /* (in: the function with code that this is in; 0: none) */
    for (u32 i = (u32)unit + 1; i < df->count && df->dies[i].depth > df->dies[unit].depth; i++) {
        Die const *d = &df->dies[i];
        if (in && d->depth <= df->dies[in].depth)
            in = 0;
        if (d->tag == T_subprogram)
            in = d->high > d->low ? i : 0;
        if (!in || d->tag != T_param || d->depth != df->dies[in].depth + 1)
            continue;
        all++;
        kept += d->loc != L_none;
    }
    return all && kept * 2 < all;
}

String8 Dw_Path(DwFile const *df) {
    return df->path;
}

u32 Dw_FileCount(DwState const *s) {
    return s->file_count;
}

DwFile *Dw_FileAt(DwState *s, u32 file) {
    return &s->files[file];
}

u32 Dw_FileNumber(DwState const *s, DwFile const *df) {
    return (u32)(df - s->files);
}

/* ---- and of the census ---- */

Kind const *Kind_At(Census const *c, u32 kind) {
    return &c->kinds[kind];
}

u32 Kind_Count(Census const *c) {
    return c->kind_count;
}

DwType const *Census_Type(Census const *c, u32 file, u32 type) {
    return &c->types[file].types[type];
}

i64 Census_Entry(Census const *c, u32 file, u32 type) {
    return c->trees[file].die_of[type];
}

Arena *Census_Arena(Census *c) {
    return c->data;
}

ArenaTemp Census_Scratch(Census *c) {
    return ScratchGet(&c->data, 1);
}

Proc *Census_Proc(Census const *c) {
    return c->p;
}

void *Census_Kept(Census *c, Language const *lang, usize size) {
    u32 at = 0;
    while (at < LANGUAGES && languages[at] != lang)
        at++;
    if (at == LANGUAGES)
        return 0;
    if (!c->of_lang[at])
        c->of_lang[at] = PushArray(c->data, u8, size);
    return c->of_lang[at];
}

void Census_CatchUp(Census *c) {
    if (c->model)
        Model_CatchUp(c->model);
}

b32 Census_Lives(Census const *c, u32 chunk) {
    return Known_Lives(c->model, &c->all[chunk]);
}

b32 Census_IsChosen(Census const *c, u32 chunk) {
    return c->said[chunk].chosen;
}

void Census_SaysItself(Census *c, u32 chunk, u32 kind, u32 many) {
    c->said[chunk].itself = kind;
    c->said[chunk].itself_many = many;
}
