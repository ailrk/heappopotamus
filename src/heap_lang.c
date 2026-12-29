/* The languages that a program's units may be written in, each found by the number its unit has for it; and the plain answers */

#include "heap_lang.h"

extern Language const Language_Rust, Language_Cpp;

global Language const plain = { .name = "C",
                                .units = { 0x01, 0x02, 0x0c, 0x1d, 0x2c } }; /* (of 1989, any, of 1999, 2011, 2017) */
/* (in this order they are asked who made a chunk: Rust's functions may call C++'s) */
global Language const *const languages[] = { &plain, &Language_Rust, &Language_Cpp };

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

i64 Lang_MemberType(DwFile *df, i64 of, Die const *m) {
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
