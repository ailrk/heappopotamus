#!/bin/sh
# agnostic.sh [DIR]: src/ knows no language by name. What one needs is in its plugin (runtimes/NAME.c) and its spec
# (allocators/NAME.spec); nothing in src/ asks which it is, nor has its numbers. A comment may explain a general
# thing by an example. Let through: the endings of source files' names (heap_page.c), the English word (let_go, "go
# on"), and what is still to be moved, with the next change of heap_rt.h (then they go from here): emit_go
# (heap_dwarf_say.c), Go's strings and slices by its debug info; go_type (heap.h), where the program itself describes
# a type; and the files in `to_move`. Prints each line that does; exits 1 if any
cd "${1:-.}" || exit 2

# These know Rust's or C++'s own library. That goes to plugins with ABI 7. The list only gets shorter: a file that has
# none any more is to be taken out, and it is empty before the version after 0.5.0
to_move='
heap_dwarf_cpp.c heap_dwarf_cpp_short.c heap_dwarf.h heap_dwarf_heap.h heap_dwarf_census.c heap_dwarf_makers.c heap_dwarf_read.c
heap_dwarf_libcxx.c heap_dwarf_rust.c heap_dwarf_rust_short.c heap_dwarf_say.c heap_dwarf_short.c heap_look.c
'
# and this one stays: how a compiler writes a function's name into a file is that format's, as C++'s and Rust's manglings
stays=heap_names.c

code=$(for f in src/*.c src/*.h; do
    # comments out, the lines kept as many as they were
    awk -v f="$f" '
        { line = $0; out = ""
          while (line != "") {
              if (inside) { e = index(line, "*/"); if (!e) { line = ""; break } line = substr(line, e + 2); inside = 0; continue }
              b = index(line, "/*"); if (!b) { out = out line; break }
              out = out substr(line, 1, b - 1); line = substr(line, b + 2); inside = 1 }
          print f ":" NR ": " out }' "$f"
done | grep -vE 'Str8Lit\("c h cc cpp |"f f90 f95 |emit_go\(|\<go_type\>|let_go|you go on' | sed 's/^\(src[^ ]*\) /\1\t/')

found=$(echo "$code" |
    grep -iE '	.*(^|[^a-z])(go|golang|python|cpython|pymalloc|haskell|ghc|jvm|java|hotspot|dotnet|coreclr|ocaml|erlang|php|zend|v8|nodejs)([^a-z]|$)')

libraries=$(echo "$code" |
    grep -E '	.*((^|[^A-Za-z])([Rr]ust|RUST|rustc|[Hh]ashbrown|RawVec|RawTable|VecDeque|HashMap|BTreeMap)([^a-z]|$)|"Vec<|std::|"_M_|__gnu_cxx|__cxx11|libstdc\+\+|libc\+\+)' |
    grep -v "^src/$stays:")
for f in $to_move; do
    echo "$libraries" | grep -q "^src/$f:" || found="$found
tests/agnostic.sh: src/$f knows no language's library any more: take it out of to_move"
    libraries=$(echo "$libraries" | grep -v "^src/$f:")
done
found=$(printf '%s\n%s\n' "$found" "$libraries" | grep .)
[ -z "$found" ] || { echo "$found"; exit 1; }
exit 0
