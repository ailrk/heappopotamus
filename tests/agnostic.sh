#!/bin/sh
# agnostic.sh [DIR]: src/ knows no language by name. What one needs is in its plugin (runtimes/NAME.c; its library, by debug
# info: languages/NAME/) and its spec (allocators/NAME.spec); nothing in src/ asks which it is, nor has its numbers or its
# library's names. A comment may explain a general thing by an example. Let through: the endings of source files' names
# (heap_page.c) and the English word (let_go, "go on"). Prints each line that does; exits 1 if any
cd "${1:-.}" || exit 2

# this one stays: how a compiler writes a function's name into a file is that format's, as C++'s and Rust's manglings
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
done | grep -vE 'Str8Lit\("c h cc cpp |"f f90 f95 |let_go|[^a-z]go on[^a-z]' | sed 's/^\(src[^ ]*\) /\1\t/')

found=$(echo "$code" |
    grep -iE '	.*(^|[^a-z])(go|golang|python|cpython|pymalloc|haskell|ghc|jvm|java|hotspot|dotnet|coreclr|ocaml|erlang|php|zend|v8|nodejs)([^a-z]|$)')

libraries=$(echo "$code" |
    grep -E '	.*((^|[^A-Za-z])([Rr]ust|RUST|rustc|[Hh]ashbrown|RawVec|RawTable|VecDeque|HashMap|BTreeMap|Cpp|Libcxx)([^a-z]|$)|"Vec<|std::|"_M_|__gnu_cxx|__cxx11|libstdc\+\+|libc\+\+)' |
    grep -v "^src/$stays:")
found=$(printf '%s\n%s\n' "$found" "$libraries" | grep .)
[ -z "$found" ] || { echo "$found"; exit 1; }
exit 0
