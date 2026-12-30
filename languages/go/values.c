/* Go's strings and slices, which its debug info describes as structs of the runtime's: a pointer, and how many */

#include "heap_lang.h"

internal u32 go_parts(Proc *p, DwFile *df, i64 core, u8 const *b, Arena *arena, Part *out) {
    enum {
        TEXT = 80
    };
    String8 name = Die_Name(df, core);
    u64 size = Die_Size(df, core), len = b ? GetLE(b + 8, 8) : 0;
    if (Dw_Member(df, core, "len") < 0)
        return 0;
    if (Str8Match(name, Str8Lit("string")) && size == 16 && Dw_Member(df, core, "str") >= 0) {
        if (!b)
            return 1;
        u64 at = GetLE(b, 8);
        u32 want = (u32)Min(len, (u64)TEXT);
        u8 *text = at && want ? Rt_ReadBytes(p, arena, at, want) : 0;
        String8 says = Str8F(arena, "\"%.*s\"%s", Str8Expand(text ? Rt_Text(arena, text, want, want) : Str8Lit("")),
                             len > want ? "..." : "");
        String8 type = Str8F(arena, "string, %llu bytes", (unsigned long long)len);
        out[0] = (Part){ .len = 16,
                         .value = says,
                         .type = type,
                         .note = Str8F(arena, " = %.*s (%.*s)", Str8Expand(says), Str8Expand(type)) };
        return 1;
    }
    if (!Str8HasPrefix(name, Str8Lit("[]")) || size != 24 || Dw_Member(df, core, "array") < 0 ||
        Dw_Member(df, core, "cap") < 0)
        return 0;
    if (!b)
        return 1;
    u64 cap = GetLE(b + 16, 8);
    String8 type =
        Str8F(arena, "%.*s, len %llu, cap %llu", Str8Expand(name), (unsigned long long)len, (unsigned long long)cap);
    out[0] = (Part){ .len = 8, .pointer = b_true, .type = type, .note = Str8F(arena, " (%.*s) ->", Str8Expand(type)) };
    out[1] = (Part){ .off = 8, .len = 8, .note = Str8F(arena, ": len %llu", (unsigned long long)len) };
    out[2] = (Part){ .off = 16, .len = 8, .note = Str8F(arena, ": cap %llu", (unsigned long long)cap) };
    return 3;
}

internal Language const Language_Go = {
    .name = "Go",
    .units = { 0x16 },
    .own_heap = b_true,
    .bases = b_true,
    .parts = go_parts,
};
HEAP_LANGUAGE_EXPORT(Language_Go);
