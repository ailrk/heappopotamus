#!/bin/sh
# agnostic.sh [DIR]: src/ knows no language by name. What one needs is in its plugin (runtimes/NAME.c) and its spec
# (allocators/NAME.spec); nothing in src/ asks which it is, nor has its numbers. A comment may explain a general
# thing by an example. Let through: the endings of source files' names (heap_page.c), the English word (let_go, "go
# on"), and what is still to be moved, with the next change of heap_rt.h (then they go from here): emit_go
# (heap_dwarf.c), Go's strings and slices by its debug info; go_type (heap.h), where the program itself describes a
# type. Prints each line that does; exits 1 if any
cd "${1:-.}" || exit 2
found=$(for f in src/*.c src/*.h; do
    # comments out, the lines kept as many as they were
    awk -v f="$f" '
        { line = $0; out = ""
          while (line != "") {
              if (inside) { e = index(line, "*/"); if (!e) { line = ""; break } line = substr(line, e + 2); inside = 0; continue }
              b = index(line, "/*"); if (!b) { out = out line; break }
              out = out substr(line, 1, b - 1); line = substr(line, b + 2); inside = 1 }
          print f ":" NR ": " out }' "$f"
done | grep -vE 'Str8Lit\("c h cc cpp |"f f90 f95 |emit_go\(|\<go_type\>|let_go|you go on' | sed 's/^\(src[^ ]*\) /\1\t/' |
    grep -iE '	.*(^|[^a-z])(go|golang|python|cpython|pymalloc|haskell|ghc|jvm|java|hotspot|dotnet|coreclr|ocaml|erlang|php|zend|v8|nodejs)([^a-z]|$)')
[ -z "$found" ] || { echo "$found"; exit 1; }
