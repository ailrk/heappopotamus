#!/bin/sh
# layers.sh [DIR]: what each part of src/ may ask of the others. The program is at the bottom (what it has in memory: a
# look, its bytes), over it what that memory means (the runtimes' and the languages' plugins, debug info), then the map and its pages, then
# lopan's protocol. Below, a line for each file, or a few of one kind: the families of functions it does NOT call, by the
# beginning of their names. Calls are looked for outside comments.
#
# What breaks a rule today stands under it, FILE FAMILY COUNT: so many calls, and no more. A count that is too high now,
# or an exception nobody needs any more, is an error too, so that the list gets shorter and never longer.
cd "${1:-.}" || exit 2
rules='
proc hold halt gdb model walk bpf callers alloc names helper unwind lines out elf | Source_ Look_ Watch_ Map_ Types_ Dwarf_ Runtime_
copies | Proc_ Model_ Source_ Look_ Watch_ Map_ Types_ Dwarf_ Runtime_
look memory held shape spread whose | Map_ Types_ Dwarf_ Source_
code | Map_ Types_ Source_ Watch_ Runtime_
search | Source_ Look_ Watch_ Map_ Types_ Dwarf_ Runtime_
same when | Proc_ Model_ Bpf_ Source_ Look_ Watch_ Map_ Types_ Dwarf_ Dw_ Runtime_ Rt_
source | Map_ Types_ Proc_ Model_ Dw_ Watch_
halts | Map_ Dwarf_ Dw_ Bpf_
folders running | Model_ Bpf_ Source_ Look_ Watch_ Map_ Types_ Dw_ Runtime_
dwarf runtime | Look_ Watch_ Map_ Types_
dwarf_read | Proc_ Look_ Watch_ Map_ Types_ Runtime_
dwarf_types dwarf_find dwarf_pick dwarf_say dwarf_heap dwarf_census dwarf_makers dwarf_short dwarf_places lang | Look_ Watch_ Map_ Types_ Runtime_
pen | Proc_ Model_ Dwarf_ Dw_ Bpf_ Watch_ Look_ Map_ Types_ Source_ Runtime_
groups text flow shown layers map types order objects chosen | Proc_ Model_ Dwarf_ Dw_ Bpf_
page page_write page_source page_read page_panel page_values page_types page_object page_search | Proc_ Dwarf_ Dw_ Bpf_ Watch_ Model_
serve links | Dwarf_ Dw_ Rt_
runtimes | Look_ Watch_ Map_ Types_ Model_ Bpf_ Dw_
languages | Look_ Watch_ Map_ Types_ Model_ Bpf_ Source_ Dwarf_ Runtime_
'
allowed='
bpf Runtime_ 1
lang Runtime_ 1
page Dwarf_ 1
page Proc_ 6
page_panel Dwarf_ 6
page_panel Model_ 1
page_panel Proc_ 6
page_source Dwarf_ 1
page_source Proc_ 1
page_types Proc_ 1
page_values Dwarf_ 2
page_write Dwarf_ 1
page_write Model_ 1
page_write Proc_ 7
'
calls() { # FILE FAMILY: how often it calls one of them, outside comments and its own definitions
    awk '{ line = $0; out = ""
           while (line != "") {
               if (inside) { e = index(line, "*/"); if (!e) { line = ""; break } line = substr(line, e + 2); inside = 0; continue }
               b = index(line, "/*"); if (!b) { out = out line; break }
               out = out substr(line, 1, b - 1); line = substr(line, b + 2); inside = 1 }
           print out }' "$1" | grep -oE "(^|[^A-Za-z0-9_])$2[A-Za-z0-9]+\(" | wc -l
}
wrong=0
seen=$(mktemp)
trap 'rm -f "$seen"' EXIT
echo "$rules" | while IFS='|' read -r files families; do
    for file in $files; do
        at=src/heap_$file.c
        [ "$file" = runtimes ] && at=$(echo runtimes/*.c)
        [ "$file" = languages ] && at=$(echo languages/*/*.c)
        for one in $at; do
            [ -f "$one" ] || { echo "$one is in the rules and there is no such file"; continue; }
            name=$file; [ "$file" = runtimes ] || [ "$file" = languages ] && name=$one
            for family in $families; do
                n=$(calls "$one" "$family")
                [ "$n" = 0 ] || echo "$name $family $n"
            done
        done
    done
done > "$seen"
# a new file has to be in a rule
for f in src/heap_*.c; do
    case "$f" in *.bpf.c) continue ;; esac
    name=${f#src/heap_}; name=${name%.c}
    echo "$rules" | sed 's/|.*//' | tr ' ' '\n' | grep -qx "$name" || echo "$f is in no rule" >> "$seen"
done
echo "$allowed" | grep . | sort > "$seen.allowed"
sort "$seen" > "$seen.now"
trap 'rm -f "$seen" "$seen.allowed" "$seen.now"' EXIT
diff "$seen.allowed" "$seen.now" > "$seen" || {
    echo "layers: < is allowed (tests/layers.sh), > is so"
    grep '^[<>]' "$seen"
    wrong=1
}
exit $wrong
